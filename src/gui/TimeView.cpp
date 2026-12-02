// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/TimeView.h"

#include "core/Units.h"
#include "gui/PlotUtil.h"
#include "gui/SpectrogramView.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace sd {

namespace {
constexpr int kTop = 6;
constexpr int kBottom = 22;

int traceCount(TimeMode m) {
    return m == TimeMode::IQ ? 2 : 1;
}
} // namespace

TimeView::TimeView(SignalModel* model, QWidget* parent)
    : QWidget(parent), m_model(model), m_worker(std::make_unique<BackgroundWorker>()) {
    setMouseTracking(true);
    setMinimumHeight(80);
    connect(model, &SignalModel::viewChanged, this, &TimeView::scheduleRender);
    connect(model, &SignalModel::displayChanged, this, &TimeView::scheduleRender);
    connect(model, &SignalModel::infoChanged, this, &TimeView::scheduleRender);
    connect(model, &SignalModel::selectionChanged, this, qOverload<>(&QWidget::update));
    connect(model, &SignalModel::cursorChanged, this, qOverload<>(&QWidget::update));
    connect(model, &SignalModel::handToolChanged, this, [this](bool on) {
        if (on) setCursor(Qt::OpenHandCursor);
        else unsetCursor();
    });
    connect(model, &SignalModel::annotationsChanged, this, qOverload<>(&QWidget::update));
}

TimeView::~TimeView() {
    m_worker.reset();
}

QRect TimeView::plotRect() const {
    return QRect(kPlotLeftMargin, kTop, std::max(1, width() - kPlotLeftMargin - kPlotRightMargin),
                 std::max(1, height() - kTop - kBottom));
}

double TimeView::xToSample(double x) const {
    const QRect r = plotRect();
    return m_model->viewStart() + (x - r.left()) / r.width() * m_model->viewLength();
}

double TimeView::sampleToX(double s) const {
    const QRect r = plotRect();
    return r.left() + (s - m_model->viewStart()) / m_model->viewLength() * r.width();
}

double TimeView::valueToY(double v) const {
    const QRect r = plotRect();
    const float lo = m_data ? m_data->lo : -1.0f;
    const float hi = m_data ? m_data->hi : 1.0f;
    return r.bottom() + 1 - (v - lo) / std::max(hi - lo, 1e-12f) * r.height();
}

void TimeView::scheduleRender() {
    if (usePrefetched()) return;
    if (m_pending) return;
    m_pending = true;
    QTimer::singleShot(0, this, &TimeView::startRender);
}

void TimeView::resizeEvent(QResizeEvent*) {
    scheduleRender();
}

void TimeView::showEvent(QShowEvent*) {
    scheduleRender();
}

void TimeView::startRender() {
    m_pending = false;
    if (!m_model->source() || !isVisible()) return;
    if (m_inFlight) {
        m_dirty = true;
        return;
    }
    launch(m_model->viewStart(), false);
}

void TimeView::prefetch(double viewStart) {
    if (!m_model->source() || !isVisible()) return;
    if (m_inFlight) {
        m_prefetchWanted = true;
        m_prefetchStart = viewStart;
        return;
    }
    launch(viewStart, true);
}

bool TimeView::usePrefetched() {
    if (!m_prefetched) return false;
    const Data& d = *m_prefetched;
    const int width = std::max(1, plotRect().width());
    const bool match = d.source == m_model->source().get() && d.mode == m_model->timeMode() && d.sampleRate == m_model->sampleRate() &&
                       d.viewLength == m_model->viewLength() && d.width == width &&
                       std::abs(d.viewStart - m_model->viewStart()) < 1e-3 * d.viewLength / width;
    if (!match) return false;
    m_data = std::move(m_prefetched);
    m_prefetched.reset();
    m_data->prefetch = false;
    ++m_results;
    update();
    return true;
}

void TimeView::launch(double viewStartIn, bool prefetch) {
    m_inFlight = true;
    auto src = m_model->source();
    const TimeMode mode = m_model->timeMode();
    const double fs = m_model->sampleRate();
    const double viewStart = viewStartIn;
    const double viewLength = m_model->viewLength();
    const int width = std::max(1, plotRect().width());
    const int generation = ++m_generation;
    QPointer<TimeView> self(this);
    const std::shared_ptr<const Data> prev = m_data;
    m_worker->request([=](const std::atomic<bool>& cancelled) {
        auto d = std::make_shared<Data>();
        d->source = src.get();
        d->sampleRate = fs;
        d->prefetch = prefetch;
        d->width = width;
        d->mode = mode;
        d->traces = traceCount(mode);
        d->viewStart = viewStart;
        d->viewLength = viewLength;
        const std::uint64_t count = src->sampleCount();
        const double spp = viewLength / width;
        auto values = [&](const cf* x, std::size_t n, cf prev, std::vector<float>* out) {
            for (std::size_t i = 0; i < n; ++i) {
                switch (mode) {
                case TimeMode::IQ:
                    out[0].push_back(x[i].real());
                    out[1].push_back(x[i].imag());
                    break;
                case TimeMode::Magnitude: out[0].push_back(std::abs(x[i])); break;
                case TimeMode::Phase: out[0].push_back(std::arg(x[i])); break;
                case TimeMode::Frequency: {
                    const cf p = i ? x[i - 1] : prev;
                    out[0].push_back(static_cast<float>(std::arg(x[i] * std::conj(p)) * fs / kTwoPi));
                    break;
                }
                }
            }
        };
        float lo = 1e30f, hi = -1e30f;
        std::vector<float> tmp[2];
        std::vector<cf> buf;
        if (spp <= 2.0) {
            const auto first = static_cast<SamplePos>(std::max(0.0, std::floor(viewStart) - 1));
            const auto last = static_cast<SamplePos>(std::min(static_cast<double>(count), std::ceil(viewStart + viewLength) + 1));
            d->first = first;
            buf = src->readVector(first > 0 ? first - 1 : 0, static_cast<std::size_t>(last - first + 1));
            const std::size_t skip = first > 0 ? 1 : 0;
            const cf prev = skip ? buf[0] : (buf.empty() ? cf(1, 0) : buf[0]);
            d->v.assign(static_cast<std::size_t>(d->traces), {});
            if (buf.size() > skip) values(buf.data() + skip, buf.size() - skip, prev, d->v.data());
            for (const auto& t : d->v) {
                for (float v : t) {
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
            }
        } else {
            d->envelope = true;
            d->mn.assign(static_cast<std::size_t>(d->traces), std::vector<float>(static_cast<std::size_t>(width), 0.0f));
            d->mx.assign(static_cast<std::size_t>(d->traces), std::vector<float>(static_cast<std::size_t>(width), 0.0f));
            const std::size_t maxPerColumn = viewLength > 16e6 ? 4096 : static_cast<std::size_t>(std::ceil(spp)) + 1;
            // When the view only moved by whole columns (playback, scrolling), copy the columns already computed.
            long shift = 0;
            bool reuse = prev && prev->envelope && prev->source == src.get() && prev->mode == mode && prev->sampleRate == fs &&
                         prev->viewLength == viewLength && !prev->mn.empty() && static_cast<int>(prev->mn[0].size()) == width;
            if (reuse) {
                const double sh = (viewStart - prev->viewStart) / spp;
                shift = std::lround(sh);
                reuse = std::abs(sh - static_cast<double>(shift)) < 1e-3 && std::abs(shift) < width;
            }
            for (int col = 0; col < width; ++col) {
                if (cancelled) break; // only when the view goes away
                if (reuse && col + shift >= 0 && col + shift < width) {
                    const auto from = static_cast<std::size_t>(col + shift);
                    for (int t = 0; t < d->traces; ++t) {
                        const float mn = prev->mn[static_cast<std::size_t>(t)][from];
                        const float mx = prev->mx[static_cast<std::size_t>(t)][from];
                        d->mn[static_cast<std::size_t>(t)][static_cast<std::size_t>(col)] = mn;
                        d->mx[static_cast<std::size_t>(t)][static_cast<std::size_t>(col)] = mx;
                        lo = std::min(lo, mn);
                        hi = std::max(hi, mx);
                    }
                    ++d->reused;
                    continue;
                }
                const auto a = static_cast<SamplePos>(viewStart + col * spp);
                const std::size_t n = static_cast<std::size_t>(std::min<double>(std::ceil(spp), static_cast<double>(maxPerColumn)));
                buf.resize(n + 1);
                const SamplePos from = a > 0 ? a - 1 : 0;
                const std::size_t got = src->read(from, buf.data(), n + 1);
                const std::size_t skip = a > 0 ? 1 : 0;
                tmp[0].clear();
                tmp[1].clear();
                if (got > skip) values(buf.data() + skip, got - skip, buf[0], tmp);
                for (int t = 0; t < d->traces; ++t) {
                    const auto& v = tmp[t];
                    float mn = 0, mx = 0;
                    if (!v.empty()) {
                        const auto mm = std::minmax_element(v.begin(), v.end());
                        mn = *mm.first;
                        mx = *mm.second;
                    }
                    d->mn[static_cast<std::size_t>(t)][static_cast<std::size_t>(col)] = mn;
                    d->mx[static_cast<std::size_t>(t)][static_cast<std::size_t>(col)] = mx;
                    lo = std::min(lo, mn);
                    hi = std::max(hi, mx);
                }
            }
        }
        if (lo > hi) {
            lo = -1;
            hi = 1;
        }
        switch (mode) {
        case TimeMode::IQ: {
            const float m = std::max({std::abs(lo), std::abs(hi), 1e-9f}) * 1.1f;
            lo = -m;
            hi = m;
            break;
        }
        case TimeMode::Magnitude:
            lo = 0;
            hi = std::max(hi, 1e-9f) * 1.1f;
            break;
        case TimeMode::Phase:
            lo = static_cast<float>(-kPi * 1.05);
            hi = static_cast<float>(kPi * 1.05);
            break;
        case TimeMode::Frequency: {
            const float m = std::max(std::abs(lo), std::abs(hi)) * 1.05f + 1e-9f;
            lo = -m;
            hi = m;
            break;
        }
        }
        d->lo = lo;
        d->hi = hi;
        QMetaObject::invokeMethod(
            self.data(),
            [self, d, generation] {
                if (!self) return;
                if (generation == self->m_generation) {
                    if (d->prefetch) {
                        self->m_prefetched = d;
                    } else {
                        self->m_data = d;
                        ++self->m_results;
                        self->update();
                    }
                }
                self->renderDone();
            },
            Qt::QueuedConnection);
    });
}

void TimeView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const PlotColors c = plotColors();
    p.fillRect(rect(), palette().window());
    const QRect r = plotRect();
    p.fillRect(r, c.background);
    QFont f = font();
    f.setPointSizeF(f.pointSizeF() * 0.85);
    p.setFont(f);
    const QFontMetrics fm(f);
    const double fs = m_model->sampleRate();
    // Time grid
    const auto tt = niceTicks(m_model->viewStart() / fs, m_model->viewEnd() / fs, std::max(2, r.width() / 110));
    const double tstep = tt.size() > 1 ? tt[1] - tt[0] : 1.0;
    for (double t : tt) {
        const double x = sampleToX(t * fs);
        p.setPen(c.grid);
        p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
        p.setPen(c.axisText);
        p.drawText(QRectF(x - 60, r.bottom() + 4, 120, kBottom - 4), Qt::AlignHCenter | Qt::AlignTop, timeLabel(t, tstep));
    }
    if (m_data) {
        for (double v : niceTicks(m_data->lo, m_data->hi, std::max(2, r.height() / 30))) {
            const double y = valueToY(v);
            p.setPen(c.grid);
            p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
            p.setPen(c.axisText);
            QString label = m_data->mode == TimeMode::Frequency ? frequencyLabel(v, (m_data->hi - m_data->lo) / 4)
                                                                 : QString::number(v, 'g', 3);
            p.drawText(QRectF(0, y - fm.height() / 2.0, r.left() - 6, fm.height()), Qt::AlignRight | Qt::AlignVCenter, label);
        }
    }
    p.save();
    p.setClipRect(r);
    // Annotations: thin bars along the top
    for (const Annotation& a : m_model->annotations()) {
        const double x0 = sampleToX(static_cast<double>(a.start)), x1 = sampleToX(static_cast<double>(a.start + a.length));
        if (x1 < r.left() || x0 > r.right()) continue;
        QColor fill = c.annotation;
        fill.setAlpha(120);
        p.fillRect(QRectF(QPointF(x0, r.top()), QPointF(x1, r.top() + 3)), fill);
    }
    // Selection
    if (m_model->hasSelection()) {
        const double x0 = sampleToX(static_cast<double>(m_model->selectionStart()));
        const double x1 = sampleToX(static_cast<double>(m_model->selectionEnd()));
        p.fillRect(QRectF(QPointF(x0, r.top()), QPointF(x1, r.bottom())), c.selection);
        p.setPen(QPen(c.selectionEdge, 1.0));
        p.drawLine(QPointF(x0, r.top()), QPointF(x0, r.bottom()));
        p.drawLine(QPointF(x1, r.top()), QPointF(x1, r.bottom()));
        if (m_model->periods() > 1) {
            p.setPen(QPen(c.selectionEdge, 1.0, Qt::DotLine));
            for (int k = 1; k < m_model->periods(); ++k) {
                const double x = x0 + (x1 - x0) * k / m_model->periods();
                p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
            }
        }
    }
    // Traces
    if (m_data) {
        const Data& d = *m_data;
        const QColor colors[2] = {c.trace, c.trace2};
        if (d.envelope) {
            for (int t = 0; t < d.traces; ++t) {
                QColor col = colors[t];
                p.setPen(QPen(col, 1.0));
                const auto& mn = d.mn[static_cast<std::size_t>(t)];
                const auto& mx = d.mx[static_cast<std::size_t>(t)];
                // Columns are drawn where their samples are now (the window may have moved since the render).
                const double colSamples = d.viewLength / static_cast<double>(std::max<std::size_t>(mn.size(), 1));
                for (std::size_t i = 0; i < mn.size(); ++i) {
                    const double x = sampleToX(d.viewStart + (static_cast<double>(i) + 0.5) * colSamples);
                    if (x < r.left() || x > r.right()) continue;
                    double y0 = valueToY(mx[i]), y1 = valueToY(mn[i]);
                    if (y1 - y0 < 1) y1 = y0 + 1;
                    p.drawLine(QPointF(x, y0), QPointF(x, y1));
                }
            }
        } else {
            p.setRenderHint(QPainter::Antialiasing, true);
            const double spp = m_model->viewLength() / r.width();
            for (int t = 0; t < d.traces; ++t) {
                const auto& v = d.v[static_cast<std::size_t>(t)];
                QPainterPath path;
                for (std::size_t i = 0; i < v.size(); ++i) {
                    const QPointF pt(sampleToX(static_cast<double>(d.first + i)), valueToY(v[i]));
                    if (i == 0) path.moveTo(pt);
                    else path.lineTo(pt);
                }
                p.setPen(QPen(colors[t], 1.3));
                p.setBrush(Qt::NoBrush);
                p.drawPath(path);
                if (spp < 0.2) {
                    p.setBrush(colors[t]);
                    for (std::size_t i = 0; i < v.size(); ++i) {
                        p.drawEllipse(QPointF(sampleToX(static_cast<double>(d.first + i)), valueToY(v[i])), 2.2, 2.2);
                    }
                }
            }
        }
    }
    if (m_model->hasCursor()) {
        p.setPen(QPen(c.cursor, 1.0, Qt::DashLine));
        const double x = sampleToX(m_model->cursorSample());
        p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
    }
    p.restore();
    // Legend
    if (m_data) {
        QString legend;
        switch (m_data->mode) {
        case TimeMode::IQ: legend = tr("I (blue) / Q (orange)"); break;
        case TimeMode::Magnitude: legend = tr("Magnitude"); break;
        case TimeMode::Phase: legend = tr("Phase (rad)"); break;
        case TimeMode::Frequency: legend = tr("Instantaneous frequency"); break;
        }
        p.setPen(c.axisText);
        p.drawText(QRectF(r.left() + 6, r.top() + 2, r.width() - 12, fm.height()), Qt::AlignRight | Qt::AlignTop, legend);
    }
    p.setPen(c.grid);
    p.setBrush(Qt::NoBrush);
    p.drawRect(r.adjusted(0, 0, -1, -1));
}

void TimeView::mousePressEvent(QMouseEvent* e) {
    m_pressPos = e->position();
    m_pressSample = std::clamp(xToSample(e->position().x()), 0.0, static_cast<double>(m_model->sampleCount()));
    m_pressViewStart = m_model->viewStart();
    m_moved = false;
    if (e->button() == Qt::LeftButton) m_drag = m_model->handTool() ? Drag::Pan : Drag::Time;
    else if (e->button() == Qt::MiddleButton) m_drag = Drag::Pan;
    if (m_drag == Drag::Pan) setCursor(Qt::ClosedHandCursor);
    else if (e->button() == Qt::RightButton) emit contextMenuRequested(e->globalPosition().toPoint());
}

void TimeView::mouseMoveEvent(QMouseEvent* e) {
    const double s = std::clamp(xToSample(e->position().x()), 0.0, static_cast<double>(m_model->sampleCount()));
    if ((e->position() - m_pressPos).manhattanLength() > 3) m_moved = true;
    if (m_drag == Drag::Time && m_moved) {
        m_model->setSelection(static_cast<SamplePos>(std::min(s, m_pressSample)), static_cast<SamplePos>(std::max(s, m_pressSample)));
    } else if (m_drag == Drag::Pan) {
        const double dt = (e->position().x() - m_pressPos.x()) / plotRect().width() * m_model->viewLength();
        m_model->setView(m_pressViewStart - dt, m_model->viewLength());
    }
    if (plotRect().contains(e->position().toPoint())) {
        m_model->setCursor(s, 0.0, false);
        QString text = QStringLiteral("t = %1   sample %2")
                           .arg(QString::fromStdString(formatTime(s / m_model->sampleRate(), 6)))
                           .arg(static_cast<qulonglong>(s));
        if (m_data) {
            const QRect r = plotRect();
            const double v = m_data->lo + (r.bottom() + 1 - e->position().y()) / r.height() * (m_data->hi - m_data->lo);
            text += QStringLiteral("   y = %1").arg(v, 0, 'g', 4);
        }
        emit hoverText(text);
    }
}

void TimeView::mouseReleaseEvent(QMouseEvent*) {
    m_drag = Drag::None;
    if (m_model->handTool()) setCursor(Qt::OpenHandCursor);
    else unsetCursor();
}

void TimeView::mouseDoubleClickEvent(QMouseEvent*) {
    if (m_model->handTool()) return;
    m_model->clearSelection();
}

void TimeView::wheelEvent(QWheelEvent* e) {
    const double steps = e->angleDelta().y() / 120.0;
    if (steps == 0) return;
    if (e->modifiers() & Qt::ShiftModifier) {
        m_model->panTime(-steps * 0.1 * m_model->viewLength());
    } else {
        m_model->zoomTime(std::pow(0.8, steps), xToSample(e->position().x()));
    }
    e->accept();
}

void TimeView::leaveEvent(QEvent*) {
    m_model->clearCursor();
}

} // namespace sd

namespace sd {

void TimeView::renderDone() {
    m_inFlight = false;
    if (m_dirty) {
        m_dirty = false;
        scheduleRender();
    } else if (m_prefetchWanted) {
        m_prefetchWanted = false;
        prefetch(m_prefetchStart);
    }
}

} // namespace sd

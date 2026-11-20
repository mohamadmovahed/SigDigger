// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/SpectrumView.h"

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
} // namespace

SpectrumView::SpectrumView(SignalModel* model, QWidget* parent)
    : QWidget(parent), m_model(model), m_worker(std::make_unique<BackgroundWorker>()) {
    setMouseTracking(true);
    setMinimumHeight(90);
    connect(model, &SignalModel::viewChanged, this, [this] {
        if (!m_model->hasSelection()) scheduleRender();
    });
    connect(model, &SignalModel::selectionChanged, this, [this] {
        scheduleRender();
        update();
    });
    connect(model, &SignalModel::displayChanged, this, &SpectrumView::scheduleRender);
    connect(model, &SignalModel::infoChanged, this, &SpectrumView::scheduleRender);
    connect(model, &SignalModel::freqViewChanged, this, qOverload<>(&QWidget::update));
    connect(model, &SignalModel::cursorChanged, this, qOverload<>(&QWidget::update));
}

SpectrumView::~SpectrumView() {
    m_worker.reset();
}

void SpectrumView::setShowMaxHold(bool on) {
    m_maxHold = on;
    update();
}

QRect SpectrumView::plotRect() const {
    return QRect(kPlotLeftMargin, kTop, std::max(1, width() - kPlotLeftMargin - kPlotRightMargin),
                 std::max(1, height() - kTop - kBottom));
}

double SpectrumView::xToFreq(double x) const {
    const QRect r = plotRect();
    return m_model->freqLow() + (x - r.left()) / r.width() * (m_model->freqHigh() - m_model->freqLow());
}

double SpectrumView::freqToX(double f) const {
    const QRect r = plotRect();
    return r.left() + (f - m_model->freqLow()) / std::max(m_model->freqHigh() - m_model->freqLow(), 1e-30) * r.width();
}

double SpectrumView::dbToY(double db) const {
    const QRect r = plotRect();
    return r.bottom() + 1 - (db - m_yLo) / std::max(m_yHi - m_yLo, 1e-3f) * r.height();
}

void SpectrumView::scheduleRender() {
    if (m_pending) return;
    m_pending = true;
    QTimer::singleShot(0, this, &SpectrumView::startRender); // one render at a time already merges fast changes
}

void SpectrumView::resizeEvent(QResizeEvent*) {
    update();
}

void SpectrumView::showEvent(QShowEvent*) {
    scheduleRender();
}

void SpectrumView::startRender() {
    m_pending = false;
    if (!m_model->source() || !isVisible()) return;
    if (m_inFlight) {
        m_dirty = true;
        return;
    }
    m_inFlight = true;
    auto src = m_model->source();
    SamplePos begin, end;
    if (m_model->hasSelection()) {
        begin = m_model->selectionStart();
        end = m_model->selectionEnd();
        m_source = tr("selection");
    } else {
        begin = static_cast<SamplePos>(m_model->viewStart());
        end = static_cast<SamplePos>(m_model->viewEnd());
        m_source = tr("visible range");
    }
    PsdOptions o;
    o.fftSize = m_model->fftSize();
    o.window = m_model->window();
    o.maxAverages = 512;
    const double fs = m_model->sampleRate();
    const int generation = ++m_generation;
    QPointer<SpectrumView> self(this);
    m_worker->request([=](const std::atomic<bool>&) {
        auto psd = std::make_shared<Psd>(computePsd(*src, begin, end, o));
        QMetaObject::invokeMethod(
            self.data(),
            [self, psd, generation, fs] {
                if (!self) return;
                self->renderDone();
                if (generation != self->m_generation) return;
                self->m_psd = psd;
                ++self->m_results;
                self->m_psdRate = fs;
                // Y range from the data.
                std::vector<float> v = psd->averageDb;
                std::sort(v.begin(), v.end());
                if (!v.empty()) {
                    const float lo = v[v.size() / 50] - 8.0f;
                    const float hi = *std::max_element(psd->maxDb.begin(), psd->maxDb.end()) + 5.0f;
                    self->m_yLo = std::floor(lo / 10.0f) * 10.0f;
                    self->m_yHi = std::max(std::ceil(hi / 10.0f) * 10.0f, self->m_yLo + 20.0f);
                }
                self->update();
            },
            Qt::QueuedConnection);
    });
}

void SpectrumView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const PlotColors c = plotColors();
    p.fillRect(rect(), palette().window());
    const QRect r = plotRect();
    p.fillRect(r, c.background);
    QFont f = font();
    f.setPointSizeF(f.pointSizeF() * 0.85);
    p.setFont(f);
    const QFontMetrics fm(f);
    // Grid and axes
    const double fc = m_model->info().centerFrequency;
    const auto ft = niceTicks(m_model->freqLow() + fc, m_model->freqHigh() + fc, std::max(2, r.width() / 110));
    const double fstep = ft.size() > 1 ? ft[1] - ft[0] : 1.0;
    for (double fv : ft) {
        const double x = freqToX(fv - fc);
        p.setPen(c.grid);
        p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
        p.setPen(c.axisText);
        p.drawText(QRectF(x - 60, r.bottom() + 4, 120, kBottom - 4), Qt::AlignHCenter | Qt::AlignTop, frequencyLabel(fv, fstep));
    }
    for (double db : niceTicks(m_yLo, m_yHi, std::max(3, r.height() / 22))) {
        const double y = dbToY(db);
        p.setPen(c.grid);
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
        p.setPen(c.axisText);
        p.drawText(QRectF(0, y - fm.height() / 2.0, r.left() - 6, fm.height()), Qt::AlignRight | Qt::AlignVCenter,
                   QStringLiteral("%1 dB").arg(db, 0, 'f', 0));
    }
    p.save();
    p.setClipRect(r);
    // Band
    if (m_model->hasBand()) {
        const double x0 = freqToX(m_model->bandLow()), x1 = freqToX(m_model->bandHigh());
        p.fillRect(QRectF(QPointF(x0, r.top()), QPointF(x1, r.bottom())), c.selection);
        p.setPen(QPen(c.selectionEdge, 1.0));
        p.drawLine(QPointF(x0, r.top()), QPointF(x0, r.bottom()));
        p.drawLine(QPointF(x1, r.top()), QPointF(x1, r.bottom()));
    }
    // Traces
    if (m_psd && m_psd->size() > 1) {
        const Psd& psd = *m_psd;
        const std::size_t n = psd.size();
        auto trace = [&](const std::vector<float>& v, const QColor& col, double width) {
            QPainterPath path;
            bool started = false;
            // One point per pixel column (max of the bins in it) when bins are denser than pixels.
            const double binsPerPx = static_cast<double>(n) * (m_model->freqHigh() - m_model->freqLow()) / m_psdRate / r.width();
            if (binsPerPx > 1.5) {
                for (int x = r.left(); x <= r.right(); ++x) {
                    const double fa = xToFreq(x), fb = xToFreq(x + 1);
                    long a = static_cast<long>(std::floor(fa / m_psdRate * static_cast<double>(n) + static_cast<double>(n / 2)));
                    long b = static_cast<long>(std::floor(fb / m_psdRate * static_cast<double>(n) + static_cast<double>(n / 2)));
                    a = std::clamp(a, 0L, static_cast<long>(n) - 1);
                    b = std::clamp(b, a, static_cast<long>(n) - 1);
                    float m = -1e30f;
                    for (long i = a; i <= b; ++i) m = std::max(m, v[static_cast<std::size_t>(i)]);
                    const QPointF pt(x, dbToY(m));
                    if (!started) {
                        path.moveTo(pt);
                        started = true;
                    } else {
                        path.lineTo(pt);
                    }
                }
            } else {
                for (std::size_t i = 0; i < n; ++i) {
                    const double fr = psd.binFrequency(i, m_psdRate);
                    if (fr < m_model->freqLow() - m_psdRate / static_cast<double>(n) || fr > m_model->freqHigh() + m_psdRate / static_cast<double>(n)) continue;
                    const QPointF pt(freqToX(fr), dbToY(v[i]));
                    if (!started) {
                        path.moveTo(pt);
                        started = true;
                    } else {
                        path.lineTo(pt);
                    }
                }
            }
            p.setPen(QPen(col, width));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
        };
        p.setRenderHint(QPainter::Antialiasing, true);
        if (m_maxHold) trace(psd.maxDb, c.traceFaint, 1.0);
        trace(psd.averageDb, c.trace, 1.4);
        // Peak marker of the average (within the band if one is selected, else within the visible range)
        const double lo = m_model->hasBand() ? m_model->bandLow() : m_model->freqLow();
        const double hi = m_model->hasBand() ? m_model->bandHigh() : m_model->freqHigh();
        std::size_t best = n;
        for (std::size_t i = 0; i < n; ++i) {
            const double fr = psd.binFrequency(i, m_psdRate);
            if (fr < lo || fr > hi) continue;
            if (best == n || psd.averageDb[i] > psd.averageDb[best]) best = i;
        }
        if (best < n) {
            const double fr = psd.binFrequency(best, m_psdRate);
            const QPointF pt(freqToX(fr), dbToY(psd.averageDb[best]));
            p.setPen(QPen(c.marker, 1.5));
            p.setBrush(c.marker);
            p.drawPolygon(QPolygonF({pt + QPointF(-4, -9), pt + QPointF(4, -9), pt + QPointF(0, -2)}));
            const QString label = QStringLiteral("%1  %2 dB")
                                      .arg(QString::fromStdString(formatFrequency(fr + fc, 6)))
                                      .arg(static_cast<double>(psd.averageDb[best]), 0, 'f', 1);
            p.setPen(c.marker);
            const double tx = std::clamp(pt.x() + 6, static_cast<double>(r.left() + 2), static_cast<double>(r.right() - fm.horizontalAdvance(label) - 4));
            p.drawText(QPointF(tx, std::max(pt.y() - 10, static_cast<double>(r.top() + fm.ascent()))), label);
        }
    }
    // Cursor
    if (m_model->hasCursor() && m_model->cursorHasFrequency()) {
        p.setPen(QPen(c.cursor, 1.0, Qt::DashLine));
        const double x = freqToX(m_model->cursorFrequency());
        p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
    }
    p.restore();
    // Caption
    p.setPen(c.axisText);
    QString cap = tr("Spectrum of the %1").arg(m_source);
    if (m_psd) cap += tr(", %1 averages").arg(m_psd->averages);
    p.drawText(QRectF(r.left() + 6, r.top() + 2, r.width() - 12, fm.height()), Qt::AlignRight | Qt::AlignTop, cap);
    p.setPen(c.grid);
    p.setBrush(Qt::NoBrush);
    p.drawRect(r.adjusted(0, 0, -1, -1));
}

void SpectrumView::mousePressEvent(QMouseEvent* e) {
    m_pressPos = e->position();
    m_pressFreq = std::clamp(xToFreq(e->position().x()), m_model->nyquistLow(), m_model->nyquistHigh());
    m_pressFreqLow = m_model->freqLow();
    if (e->button() == Qt::LeftButton) m_drag = Drag::Band;
    else if (e->button() == Qt::MiddleButton) m_drag = Drag::Pan;
    else if (e->button() == Qt::RightButton) emit contextMenuRequested(e->globalPosition().toPoint());
}

void SpectrumView::mouseMoveEvent(QMouseEvent* e) {
    const double f = std::clamp(xToFreq(e->position().x()), m_model->nyquistLow(), m_model->nyquistHigh());
    if (m_drag == Drag::Band && std::abs(e->position().x() - m_pressPos.x()) > 3) {
        m_model->setBand(std::min(f, m_pressFreq), std::max(f, m_pressFreq));
    } else if (m_drag == Drag::Pan) {
        const double df = (e->position().x() - m_pressPos.x()) / plotRect().width() * (m_model->freqHigh() - m_model->freqLow());
        const double span = m_model->freqHigh() - m_model->freqLow();
        m_model->setFreqView(m_pressFreqLow - df, m_pressFreqLow - df + span);
    }
    if (plotRect().contains(e->position().toPoint())) {
        m_model->setCursor(m_model->hasCursor() ? m_model->cursorSample() : m_model->viewStart(), f, true);
        QString text = QStringLiteral("f = %1").arg(QString::fromStdString(formatFrequency(f + m_model->info().centerFrequency, 6)));
        if (m_psd && m_psd->size() > 0) {
            const auto n = static_cast<long>(m_psd->size());
            const long i = std::clamp(static_cast<long>(std::lround(f / m_psdRate * static_cast<double>(n) + static_cast<double>(n / 2))), 0L, n - 1);
            text += QStringLiteral("   %1 dBFS/bin").arg(static_cast<double>(m_psd->averageDb[static_cast<std::size_t>(i)]), 0, 'f', 1);
        }
        emit hoverText(text);
    }
}

void SpectrumView::mouseReleaseEvent(QMouseEvent*) {
    m_drag = Drag::None;
}

void SpectrumView::mouseDoubleClickEvent(QMouseEvent*) {
    m_model->clearBand();
}

void SpectrumView::wheelEvent(QWheelEvent* e) {
    const double steps = e->angleDelta().y() / 120.0;
    if (steps == 0) return;
    m_model->zoomFreq(std::pow(0.8, steps), xToFreq(e->position().x()));
    e->accept();
}

} // namespace sd

namespace sd {

void SpectrumView::renderDone() {
    m_inFlight = false;
    if (m_dirty) {
        m_dirty = false;
        scheduleRender();
    }
}

} // namespace sd

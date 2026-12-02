// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/SpectrumView.h"

#include "core/Units.h"
#include "gui/PlotUtil.h"
#include "gui/SpectrogramView.h"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>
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
    connect(model, &SignalModel::infoChanged, this, [this] {
        resetHolds();
        scheduleRender();
    });
    m_settingsButton = new QToolButton(this);
    m_settingsButton->setObjectName("spectrumSettings");
    m_settingsButton->setText(QStringLiteral("\u2699"));
    m_settingsButton->setAutoRaise(true);
    m_settingsButton->setCursor(Qt::ArrowCursor);
    m_settingsButton->setToolTip(tr("Spectrum settings: average, max / min hold, averaging, vertical axis"));
    connect(m_settingsButton, &QToolButton::clicked, this, &SpectrumView::showSettingsPopup);
    connect(model, &SignalModel::freqViewChanged, this, qOverload<>(&QWidget::update));
    connect(model, &SignalModel::cursorChanged, this, qOverload<>(&QWidget::update));
    connect(model, &SignalModel::handToolChanged, this, [this](bool on) {
        if (on) setCursor(Qt::OpenHandCursor);
        else unsetCursor();
    });
}

SpectrumView::~SpectrumView() {
    m_worker.reset();
}

void SpectrumView::setSettings(const SpectrumSettings& st) {
    if (st == m_settings) return;
    const bool holdChanged = st.persistentHold != m_settings.persistentHold || st.averaging != m_settings.averaging;
    m_settings = st;
    if (holdChanged) {
        resetHolds();
        if (m_psd) takePsd(*m_psd);
    }
    if (m_settings.autoRange) {
        autoRange();
    } else {
        m_yLo = static_cast<float>(m_settings.rangeLow);
        m_yHi = static_cast<float>(std::max(m_settings.rangeHigh, m_settings.rangeLow + 1.0));
    }
    update();
}

void SpectrumView::changeSettings(const SpectrumSettings& st) {
    setSettings(st);
    emit settingsChanged(m_settings);
}

void SpectrumView::resetHolds() {
    m_avg.clear();
    m_max.clear();
    m_min.clear();
}

/// Combines a new PSD with what is shown: exponential averaging (linear power for the average, dB for the holds)
/// and, with persistent hold, the running extremes.
void SpectrumView::takePsd(const Psd& psd) {
    const std::size_t n = psd.size();
    if (m_avg.size() != n) resetHolds();
    const double a = std::clamp(m_settings.averaging, 0.0, 0.99);
    if (m_avg.empty()) {
        m_avg = psd.averageDb;
        m_max = psd.maxDb;
        m_min = psd.minDb;
        return;
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (a > 0) {
            const double prev = std::pow(10.0, m_avg[i] / 10.0), cur = std::pow(10.0, psd.averageDb[i] / 10.0);
            m_avg[i] = toDb(static_cast<float>(a * prev + (1.0 - a) * cur));
        } else {
            m_avg[i] = psd.averageDb[i];
        }
        if (m_settings.persistentHold) {
            m_max[i] = std::max(m_max[i], psd.maxDb[i]);
            m_min[i] = std::min(m_min[i], psd.minDb[i]);
        } else if (a > 0) {
            m_max[i] = static_cast<float>(a * m_max[i] + (1.0 - a) * psd.maxDb[i]);
            m_min[i] = static_cast<float>(a * m_min[i] + (1.0 - a) * psd.minDb[i]);
        } else {
            m_max[i] = psd.maxDb[i];
            m_min[i] = psd.minDb[i];
        }
    }
}

void SpectrumView::autoRange() {
    if (!m_settings.autoRange || m_avg.empty()) return;
    std::vector<float> v = m_settings.minHold ? m_min : m_avg;
    std::sort(v.begin(), v.end());
    const float lo = v[v.size() / 50] - 8.0f;
    const std::vector<float>& top = m_settings.maxHold ? m_max : m_avg;
    const float hi = *std::max_element(top.begin(), top.end()) + 5.0f;
    m_yLo = std::floor(lo / 10.0f) * 10.0f;
    m_yHi = std::max(std::ceil(hi / 10.0f) * 10.0f, m_yLo + 20.0f);
}

void SpectrumView::showSettingsPopup() {
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    auto* panel = new QWidget(menu);
    panel->setObjectName("spectrumSettingsPanel");
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(10, 8, 10, 8);
    auto check = [&](const QString& text, bool on, const QString& tip) {
        auto* c = new QCheckBox(text, panel);
        c->setChecked(on);
        c->setToolTip(tip);
        layout->addWidget(c);
        return c;
    };
    auto* title = new QLabel(tr("<b>Traces</b>"), panel);
    layout->addWidget(title);
    QCheckBox* avg = check(tr("Average"), m_settings.average, tr("Welch average of the shown range"));
    QCheckBox* mx = check(tr("Max hold"), m_settings.maxHold, tr("Largest value of each frequency over the range"));
    QCheckBox* mn = check(tr("Min hold"), m_settings.minHold, tr("Smallest value of each frequency over the range"));
    QCheckBox* keep = check(tr("Keep max / min while playing"), m_settings.persistentHold,
                            tr("Max and min hold keep their extremes as the window moves, until reset"));
    auto* reset = new QPushButton(tr("Reset Hold"), panel);
    reset->setToolTip(tr("Forget the held extremes and the averaging history"));
    layout->addWidget(reset);
    auto* form = new QFormLayout;
    auto* ratio = new QDoubleSpinBox(panel);
    ratio->setObjectName("spectrumAveraging");
    ratio->setRange(0.0, 0.99);
    ratio->setSingleStep(0.05);
    ratio->setDecimals(2);
    ratio->setValue(m_settings.averaging);
    ratio->setToolTip(tr("Share of the previous spectrum kept at each update while the window moves:\n"
                         "0 = off (each update shows only the current range), 0.9 = strong smoothing"));
    form->addRow(tr("Averaging ratio:"), ratio);
    layout->addLayout(form);
    layout->addWidget(new QLabel(tr("<b>Vertical axis</b>"), panel));
    QCheckBox* autoY = check(tr("Automatic"), m_settings.autoRange, tr("Range from the data"));
    auto* yForm = new QFormLayout;
    auto spin = [&](double v) {
        auto* b = new QDoubleSpinBox(panel);
        b->setRange(-300.0, 100.0);
        b->setSingleStep(5.0);
        b->setDecimals(0);
        b->setSuffix(tr(" dB"));
        b->setValue(v);
        return b;
    };
    QDoubleSpinBox* top = spin(m_yHi);
    QDoubleSpinBox* bottom = spin(m_yLo);
    top->setObjectName("spectrumTop");
    bottom->setObjectName("spectrumBottom");
    yForm->addRow(tr("Top:"), top);
    yForm->addRow(tr("Bottom:"), bottom);
    layout->addLayout(yForm);
    layout->addWidget(new QLabel(tr("<small>Or drag / wheel over the dB axis; double click it for automatic.</small>"), panel));

    auto apply = [this, avg, mx, mn, keep, ratio, autoY, top, bottom] {
        SpectrumSettings st = m_settings;
        st.average = avg->isChecked();
        st.maxHold = mx->isChecked();
        st.minHold = mn->isChecked();
        st.persistentHold = keep->isChecked();
        st.averaging = ratio->value();
        st.autoRange = autoY->isChecked();
        if (!st.autoRange) {
            st.rangeLow = std::min(bottom->value(), top->value() - 1.0);
            st.rangeHigh = top->value();
        }
        changeSettings(st);
        if (st.autoRange) { // show the automatic range
            const QSignalBlocker b1(top), b2(bottom);
            top->setValue(m_yHi);
            bottom->setValue(m_yLo);
        }
    };
    for (QCheckBox* c : {avg, mx, mn, keep, autoY}) connect(c, &QCheckBox::toggled, panel, apply);
    connect(ratio, &QDoubleSpinBox::valueChanged, panel, apply);
    auto manual = [autoY, apply] {
        const QSignalBlocker b(autoY);
        autoY->setChecked(false);
        apply();
    };
    connect(top, &QDoubleSpinBox::valueChanged, panel, manual);
    connect(bottom, &QDoubleSpinBox::valueChanged, panel, manual);
    connect(reset, &QPushButton::clicked, panel, [this] {
        resetHolds();
        if (m_psd) takePsd(*m_psd);
        autoRange();
        update();
    });
    auto* action = new QWidgetAction(menu);
    action->setDefaultWidget(panel);
    menu->addAction(action);
    menu->popup(m_settingsButton->mapToGlobal(QPoint(0, m_settingsButton->height())));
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

double SpectrumView::yToDb(double y) const {
    const QRect r = plotRect();
    return m_yLo + (r.bottom() + 1 - y) / r.height() * (m_yHi - m_yLo);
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
    const QRect r = plotRect();
    m_settingsButton->move(r.left() + 2, r.top() + 2);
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
                if (psd->size() > 0) {
                    self->takePsd(*psd);
                    self->autoRange();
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
    if (m_psd && m_psd->size() > 1 && m_avg.size() == m_psd->size()) {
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
        if (m_settings.maxHold) trace(m_max, c.traceFaint, 1.0);
        if (m_settings.minHold) trace(m_min, c.trace2, 1.0);
        if (m_settings.average) trace(m_avg, c.trace, 1.4);
        const std::vector<float>& marked = m_settings.average ? m_avg : m_settings.maxHold ? m_max : m_min;
        // Peak marker of the average (within the band if one is selected, else within the visible range)
        const double lo = m_model->hasBand() ? m_model->bandLow() : m_model->freqLow();
        const double hi = m_model->hasBand() ? m_model->bandHigh() : m_model->freqHigh();
        std::size_t best = n;
        for (std::size_t i = 0; i < n; ++i) {
            const double fr = psd.binFrequency(i, m_psdRate);
            if (fr < lo || fr > hi) continue;
            if (best == n || marked[i] > marked[best]) best = i;
        }
        if (best < n && (m_settings.average || m_settings.maxHold || m_settings.minHold)) {
            const double fr = psd.binFrequency(best, m_psdRate);
            const QPointF pt(freqToX(fr), dbToY(marked[best]));
            p.setPen(QPen(c.marker, 1.5));
            p.setBrush(c.marker);
            p.drawPolygon(QPolygonF({pt + QPointF(-4, -9), pt + QPointF(4, -9), pt + QPointF(0, -2)}));
            const QString label = QStringLiteral("%1  %2 dB")
                                      .arg(QString::fromStdString(formatFrequency(fr + fc, 6)))
                                      .arg(static_cast<double>(marked[best]), 0, 'f', 1);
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
    if (m_settings.averaging > 0) cap += tr(", averaging %1").arg(m_settings.averaging, 0, 'f', 2);
    if (m_settings.persistentHold && (m_settings.maxHold || m_settings.minHold)) cap += tr(", hold kept");
    if (!m_settings.autoRange) cap += tr(", fixed scale");
    p.drawText(QRectF(r.left() + 6, r.top() + 2, r.width() - 12, fm.height()), Qt::AlignRight | Qt::AlignTop, cap);
    p.setPen(c.grid);
    p.setBrush(Qt::NoBrush);
    p.drawRect(r.adjusted(0, 0, -1, -1));
}

void SpectrumView::mousePressEvent(QMouseEvent* e) {
    m_pressPos = e->position();
    m_pressFreq = std::clamp(xToFreq(e->position().x()), m_model->nyquistLow(), m_model->nyquistHigh());
    m_pressFreqLow = m_model->freqLow();
    m_pressYLo = m_yLo;
    m_pressYHi = m_yHi;
    if (e->button() == Qt::LeftButton && e->position().x() < plotRect().left()) {
        m_drag = Drag::Axis; // drag the dB axis
        setCursor(Qt::SizeVerCursor);
        return;
    }
    if (e->button() == Qt::LeftButton) m_drag = m_model->handTool() ? Drag::Pan : Drag::Band;
    else if (e->button() == Qt::MiddleButton) m_drag = Drag::Pan;
    if (m_drag == Drag::Pan) setCursor(Qt::ClosedHandCursor);
    else if (e->button() == Qt::RightButton) emit contextMenuRequested(e->globalPosition().toPoint());
}

void SpectrumView::mouseMoveEvent(QMouseEvent* e) {
    const double f = std::clamp(xToFreq(e->position().x()), m_model->nyquistLow(), m_model->nyquistHigh());
    if (m_drag == Drag::Axis) {
        const double dDb = (e->position().y() - m_pressPos.y()) / plotRect().height() * (m_pressYHi - m_pressYLo);
        SpectrumSettings st = m_settings;
        st.autoRange = false;
        st.rangeLow = std::round(m_pressYLo + dDb);
        st.rangeHigh = std::round(m_pressYHi + dDb);
        changeSettings(st);
        return;
    }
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
            if (m_avg.size() == m_psd->size())
                text += QStringLiteral("   %1 dBFS/bin").arg(static_cast<double>(m_avg[static_cast<std::size_t>(i)]), 0, 'f', 1);
        }
        emit hoverText(text);
    }
}

void SpectrumView::mouseReleaseEvent(QMouseEvent*) {
    m_drag = Drag::None;
    if (m_model->handTool()) setCursor(Qt::OpenHandCursor);
    else unsetCursor();
}

void SpectrumView::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->position().x() < plotRect().left()) { // the dB axis: back to automatic
        SpectrumSettings st = m_settings;
        st.autoRange = true;
        changeSettings(st);
        return;
    }
    if (m_model->handTool()) return;
    m_model->clearBand();
}

void SpectrumView::wheelEvent(QWheelEvent* e) {
    const double steps = e->angleDelta().y() / 120.0;
    if (steps == 0) return;
    if (e->position().x() < plotRect().left()) { // the dB axis: zoom it around the pointer
        const double anchor = yToDb(e->position().y());
        const double k = std::pow(0.8, steps);
        SpectrumSettings st = m_settings;
        st.autoRange = false;
        st.rangeLow = std::round(anchor - (anchor - m_yLo) * k);
        st.rangeHigh = std::max(std::round(anchor + (m_yHi - anchor) * k), st.rangeLow + 2.0);
        changeSettings(st);
        e->accept();
        return;
    }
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

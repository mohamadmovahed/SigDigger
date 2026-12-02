// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/SpectrogramView.h"

#include "core/Units.h"
#include "dsp/Spectrum.h"
#include "gui/PlotUtil.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <thread>

namespace sd {

namespace {
constexpr int kTopMargin = 6;
constexpr int kTimeAxisSize = 22;  // horizontal: bottom axis
constexpr int kFreqAxisSize = 22;  // vertical: top axis
} // namespace

SpectrogramView::SpectrogramView(SignalModel* model, QWidget* parent)
    : QWidget(parent), m_model(model), m_worker(std::make_unique<BackgroundWorker>()) {
    setMouseTracking(true);
    setMinimumHeight(120);
    setFocusPolicy(Qt::ClickFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    connect(model, &SignalModel::viewChanged, this, &SpectrogramView::scheduleRender);
    connect(model, &SignalModel::freqViewChanged, this, &SpectrogramView::scheduleRender);
    connect(model, &SignalModel::infoChanged, this, &SpectrogramView::scheduleRender);
    connect(model, &SignalModel::displayChanged, this, [this] {
        // FFT size / window change needs a new render; levels and colors only a recolor.
        if (m_rendered) recolor();
        scheduleRender();
    });
    connect(model, &SignalModel::selectionChanged, this, qOverload<>(&QWidget::update));
    connect(model, &SignalModel::cursorChanged, this, qOverload<>(&QWidget::update));
    connect(model, &SignalModel::handToolChanged, this, [this](bool on) {
        if (on) setCursor(Qt::OpenHandCursor);
        else unsetCursor();
    });
    connect(model, &SignalModel::annotationsChanged, this, qOverload<>(&QWidget::update));
}

SpectrogramView::~SpectrogramView() {
    m_worker.reset(); // join before members go away
}

void SpectrogramView::setOrientation(Qt::Orientation o) {
    if (o == m_orientation) return;
    m_orientation = o;
    ++m_generation; // a render in flight has the old orientation's size
    m_image = QImage();
    m_rendered.reset();
    scheduleRender();
    update();
}

QRect SpectrogramView::plotRect() const {
    if (horizontal()) {
        return QRect(kPlotLeftMargin, kTopMargin, std::max(1, width() - kPlotLeftMargin - kPlotRightMargin),
                     std::max(1, height() - kTopMargin - kTimeAxisSize));
    }
    return QRect(kPlotLeftMargin, kFreqAxisSize, std::max(1, width() - kPlotLeftMargin - kPlotRightMargin),
                 std::max(1, height() - kFreqAxisSize - 2));
}

int SpectrogramView::timeLength() const {
    return horizontal() ? plotRect().width() : plotRect().height();
}

int SpectrogramView::freqLength() const {
    return horizontal() ? plotRect().height() : plotRect().width();
}

QPointF SpectrogramView::toWidget(double sample, double freq) const {
    const QRect r = plotRect();
    const double t = (sample - m_model->viewStart()) / m_model->viewLength();
    const double f = (freq - m_model->freqLow()) / std::max(m_model->freqHigh() - m_model->freqLow(), 1e-30);
    if (horizontal()) return {r.left() + t * r.width(), r.bottom() + 1 - f * r.height()};
    return {r.left() + f * r.width(), r.top() + t * r.height()};
}

double SpectrogramView::sampleAt(const QPointF& p) const {
    const QRect r = plotRect();
    const double t = horizontal() ? (p.x() - r.left()) / r.width() : (p.y() - r.top()) / r.height();
    return m_model->viewStart() + t * m_model->viewLength();
}

double SpectrogramView::freqAt(const QPointF& p) const {
    const QRect r = plotRect();
    const double f = horizontal() ? (r.bottom() + 1 - p.y()) / r.height() : (p.x() - r.left()) / r.width();
    return m_model->freqLow() + f * (m_model->freqHigh() - m_model->freqLow());
}

bool SpectrogramView::inFreqAxis(const QPointF& p) const {
    const QRect r = plotRect();
    return horizontal() ? p.x() < r.left() : p.y() < r.top();
}

void SpectrogramView::scheduleRender() {
    if (usePrefetched()) return;
    if (m_pending) return;
    m_pending = true;
    QTimer::singleShot(0, this, &SpectrogramView::startRender);
}

void SpectrogramView::startRender() {
    m_pending = false;
    if (!m_model->source() || !isVisible()) {
        return;
    }
    if (m_inFlight) {
        m_dirty = true;
        return;
    }
    launch(m_model->viewStart(), false);
}

void SpectrogramView::prefetch(double viewStart) {
    if (!m_model->source() || !isVisible()) return;
    if (m_inFlight) {
        m_prefetchWanted = true;
        m_prefetchStart = viewStart;
        return;
    }
    launch(viewStart, true);
}

bool SpectrogramView::usePrefetched() {
    if (!m_prefetched) return false;
    const Rendered& r = *m_prefetched;
    const bool match = r.source == m_model->source().get() && r.orientation == m_orientation && r.nTime == std::clamp(timeLength(), 1, 4096) &&
                       r.nFreq == std::clamp(freqLength(), 1, 4096) && r.fftSize == m_model->fftSize() && r.window == m_model->window() &&
                       r.sampleRate == m_model->sampleRate() && r.viewLength == m_model->viewLength() && r.freqLow == m_model->freqLow() &&
                       r.freqHigh == m_model->freqHigh() &&
                       std::abs(r.viewStart - m_model->viewStart()) < 1e-3 * r.viewLength / std::max(1, r.nTime);
    if (!match) return false;
    std::shared_ptr<Rendered> ready = std::move(m_prefetched);
    m_prefetched.reset();
    ready->prefetch = false;
    onRendered(ready); // shown at once, no undrawn part
    return true;
}

void SpectrogramView::launch(double viewStartIn, bool prefetch) {
    m_inFlight = true;
    const int nTime = std::clamp(timeLength(), 1, 4096);
    const int nFreq = std::clamp(freqLength(), 1, 4096);
    auto src = m_model->source();
    const double fs = m_model->sampleRate();
    const double viewStart = viewStartIn;
    const double viewLength = m_model->viewLength();
    const double fLow = m_model->freqLow();
    const double fHigh = m_model->freqHigh();
    const std::size_t fft = m_model->fftSize();
    const WindowType window = m_model->window();
    const int generation = ++m_generation;
    QPointer<SpectrogramView> self(this);
    const std::shared_ptr<const Rendered> prev = m_rendered;
    const Qt::Orientation orientation = m_orientation;
    m_worker->request([=](const std::atomic<bool>& cancelled) {
        auto out = std::make_shared<Rendered>();
        out->fftSize = fft;
        out->window = window;
        out->prefetch = prefetch;
        out->orientation = orientation;
        out->sampleRate = fs;
        out->source = src.get();
        out->nTime = nTime;
        out->nFreq = nFreq;
        out->viewStart = viewStart;
        out->viewLength = viewLength;
        out->freqLow = fLow;
        out->freqHigh = fHigh;
        out->db.assign(static_cast<std::size_t>(nTime) * static_cast<std::size_t>(nFreq), -200.0f);
        const std::uint64_t count = src->sampleCount();
        const double spc = viewLength / nTime; // samples per column
        const int K = static_cast<int>(std::clamp(std::floor(spc / static_cast<double>(fft)), 1.0, 8.0));
        // When the view only moved by whole columns (playback, scrolling), copy the columns already computed.
        long shift = 0;
        bool reuse = prev && prev->source == src.get() && prev->nTime == nTime && prev->nFreq == nFreq && prev->fftSize == fft &&
                     prev->window == window && prev->sampleRate == fs && prev->viewLength == viewLength &&
                     prev->freqLow == fLow && prev->freqHigh == fHigh;
        if (reuse) {
            const double s = (viewStart - prev->viewStart) / spc;
            shift = std::lround(s);
            reuse = std::abs(s - static_cast<double>(shift)) < 1e-3 && std::abs(shift) < nTime;
        }
        const double binHz = fs / static_cast<double>(fft);
        // Bin range per output row: precompute.
        std::vector<int> b0(static_cast<std::size_t>(nFreq)), b1(static_cast<std::size_t>(nFreq));
        std::vector<double> bc(static_cast<std::size_t>(nFreq));
        for (int r = 0; r < nFreq; ++r) {
            const double f0 = fLow + (fHigh - fLow) * r / nFreq;
            const double f1 = fLow + (fHigh - fLow) * (r + 1) / nFreq;
            // bin i covers frequency (i - fft/2) * binHz
            b0[static_cast<std::size_t>(r)] = static_cast<int>(std::ceil(f0 / binHz - 0.5 + static_cast<double>(fft / 2)));
            b1[static_cast<std::size_t>(r)] = static_cast<int>(std::floor(f1 / binHz - 0.5 + static_cast<double>(fft / 2)));
            bc[static_cast<std::size_t>(r)] = ((f0 + f1) / 2.0) / binHz + static_cast<double>(fft / 2);
        }
        // Columns are independent: split them over the cores (each thread has its own FFT and buffers).
        auto columns = [&](int t0, int t1, int& reused) {
            SpectrumFrame frame(fft, window);
            std::vector<cf> buf(fft);
            std::vector<float> acc(fft);
            for (int t = t0; t < t1; ++t) {
                if (cancelled) break; // only when the view goes away
                if (reuse && t + shift >= 0 && t + shift < nTime) {
                    const auto from = static_cast<std::size_t>(t + shift) * static_cast<std::size_t>(nFreq);
                    std::copy(prev->db.begin() + static_cast<std::ptrdiff_t>(from),
                              prev->db.begin() + static_cast<std::ptrdiff_t>(from + static_cast<std::size_t>(nFreq)),
                              out->db.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(t) * static_cast<std::size_t>(nFreq)));
                    ++reused;
                    continue;
                }
                std::fill(acc.begin(), acc.end(), 0.0f);
                const double colStart = viewStart + t * spc;
                for (int k = 0; k < K; ++k) {
                    const double center = colStart + (k + 0.5) * spc / K;
                    double pos = center - static_cast<double>(fft) / 2.0;
                    // Frames near the ends are moved inside the signal (zero padding would smear a wideband edge).
                    pos = std::clamp(pos, 0.0, std::max(0.0, static_cast<double>(count) - static_cast<double>(fft)));
                    const std::size_t got = src->read(static_cast<SamplePos>(pos), buf.data(), fft);
                    frame.accumulatePower(buf.data(), got, acc.data());
                }
                float* col = out->db.data() + static_cast<std::size_t>(t) * static_cast<std::size_t>(nFreq);
                const float inv = 1.0f / static_cast<float>(K);
                for (int r = 0; r < nFreq; ++r) {
                    const int a = std::max(b0[static_cast<std::size_t>(r)], 0);
                    const int b = std::min(b1[static_cast<std::size_t>(r)], static_cast<int>(fft) - 1);
                    float v;
                    if (a <= b) {
                        float m = 0.0f;
                        for (int i = a; i <= b; ++i) m = std::max(m, acc[static_cast<std::size_t>(i)]);
                        v = m;
                    } else {
                        // Zoomed in beyond the FFT resolution: linear interpolation between bins.
                        const double x = std::clamp(bc[static_cast<std::size_t>(r)] - 0.5, 0.0, static_cast<double>(fft - 1));
                        const auto i0 = static_cast<std::size_t>(std::floor(x));
                        const std::size_t i1 = std::min(i0 + 1, fft - 1);
                        const auto u = static_cast<float>(x - static_cast<double>(i0));
                        v = acc[i0] * (1 - u) + acc[i1] * u;
                    }
                    col[r] = toDb(v * inv);
                }
            }
        };
        const int threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 8);
        const int toCompute = reuse ? std::min(nTime, static_cast<int>(std::abs(shift))) : nTime;
        const int workers = toCompute >= 64 ? threads : 1;
        std::vector<int> reusedBy(static_cast<std::size_t>(workers), 0);
        std::vector<std::thread> pool;
        for (int i = 1; i < workers; ++i) {
            pool.emplace_back(columns, nTime * i / workers, nTime * (i + 1) / workers, std::ref(reusedBy[static_cast<std::size_t>(i)]));
        }
        columns(0, nTime / workers, reusedBy[0]);
        for (std::thread& th : pool) th.join();
        for (int r : reusedBy) out->reused += r;
        // Levels: noise near the 10th percentile, top at the strongest pixel.
        std::vector<float> sample;
        const std::size_t stride = std::max<std::size_t>(1, out->db.size() / 20000);
        for (std::size_t i = 0; i < out->db.size(); i += stride) sample.push_back(out->db[i]);
        if (!sample.empty()) {
            std::sort(sample.begin(), sample.end());
            out->lo = sample[sample.size() / 10] - 6.0f;
            out->hi = std::max(sample.back() + 3.0f, out->lo + 20.0f);
        }
        QMetaObject::invokeMethod(
            self.data(),
            [self, out, generation] {
                if (!self) return;
                if (generation == self->m_generation) {
                    if (out->prefetch) self->m_prefetched = out;
                    else self->onRendered(out);
                }
                self->renderDone();
            },
            Qt::QueuedConnection);
    });
}

void SpectrogramView::onRendered(std::shared_ptr<Rendered> r) {
    m_rendered = std::move(r);
    if (m_model->autoLevels()) {
        m_model->suggestLevels(m_rendered->lo, m_rendered->hi);
    }
    recolor();
}

void SpectrogramView::recolor() {
    if (!m_rendered) return;
    const Rendered& r = *m_rendered;
    const float lo = m_model->dbMin();
    const float span = std::max(m_model->dbMax() - lo, 1e-3f);
    const ColorMap& cm = m_model->colorMap();
    if (horizontal()) {
        m_image = QImage(r.nTime, r.nFreq, QImage::Format_RGB32);
        for (int y = 0; y < r.nFreq; ++y) {
            auto* line = reinterpret_cast<QRgb*>(m_image.scanLine(y));
            const int f = r.nFreq - 1 - y;
            for (int t = 0; t < r.nTime; ++t) {
                line[t] = cm.color((r.db[static_cast<std::size_t>(t) * static_cast<std::size_t>(r.nFreq) + static_cast<std::size_t>(f)] - lo) / span);
            }
        }
    } else {
        m_image = QImage(r.nFreq, r.nTime, QImage::Format_RGB32);
        for (int t = 0; t < r.nTime; ++t) {
            auto* line = reinterpret_cast<QRgb*>(m_image.scanLine(t));
            const float* col = r.db.data() + static_cast<std::size_t>(t) * static_cast<std::size_t>(r.nFreq);
            for (int f = 0; f < r.nFreq; ++f) line[f] = cm.color((col[f] - lo) / span);
        }
    }
    update();
}

void SpectrogramView::resizeEvent(QResizeEvent*) {
    scheduleRender();
}

void SpectrogramView::showEvent(QShowEvent*) {
    scheduleRender();
}

void SpectrogramView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const PlotColors c = plotColors();
    p.fillRect(rect(), palette().window());
    const QRect r = plotRect();
    p.fillRect(r, c.background);
    if (!m_image.isNull() && m_rendered) {
        // Draw the last image where its view lands in the current view (smooth zoom / pan while rendering).
        const Rendered& rd = *m_rendered;
        const QPointF a = toWidget(rd.viewStart, rd.freqHigh);
        const QPointF b = toWidget(rd.viewStart + rd.viewLength, rd.freqLow);
        QRectF target = horizontal() ? QRectF(QPointF(a.x(), a.y()), QPointF(b.x(), b.y()))
                                     : QRectF(QPointF(toWidget(rd.viewStart, rd.freqLow).x(), toWidget(rd.viewStart, rd.freqLow).y()),
                                              QPointF(toWidget(rd.viewStart + rd.viewLength, rd.freqHigh).x(),
                                                      toWidget(rd.viewStart + rd.viewLength, rd.freqHigh).y()));
        p.save();
        p.setClipRect(r);
        p.setRenderHint(QPainter::SmoothPixmapTransform, false);
        p.drawImage(target.normalized(), m_image);
        p.restore();
    }
    drawOverlays(p);
    drawAxes(p);
}

void SpectrogramView::drawAxes(QPainter& p) {
    const PlotColors c = plotColors();
    const QRect r = plotRect();
    QFont f = font();
    f.setPointSizeF(f.pointSizeF() * 0.85);
    p.setFont(f);
    const QFontMetrics fm(f);
    p.setPen(c.axisText);
    const double fs = m_model->sampleRate();
    const double fc = m_model->info().centerFrequency;
    // Time axis
    const double t0 = m_model->viewStart() / fs;
    const double t1 = m_model->viewEnd() / fs;
    const int timeTicks = std::max(2, timeLength() / (horizontal() ? 110 : 60));
    const auto tt = niceTicks(t0, t1, timeTicks);
    const double tstep = tt.size() > 1 ? tt[1] - tt[0] : (t1 - t0);
    for (double t : tt) {
        const QPointF w = toWidget(t * fs, m_model->freqLow());
        const QString label = timeLabel(t, tstep);
        if (horizontal()) {
            p.setPen(c.grid);
            p.drawLine(QPointF(w.x(), r.bottom() + 1), QPointF(w.x(), r.bottom() + 4));
            p.setPen(c.axisText);
            p.drawText(QRectF(w.x() - 60, r.bottom() + 4, 120, kTimeAxisSize - 4), Qt::AlignHCenter | Qt::AlignTop, label);
        } else {
            p.setPen(c.grid);
            p.drawLine(QPointF(r.left() - 4, w.y()), QPointF(r.left(), w.y()));
            p.setPen(c.axisText);
            p.drawText(QRectF(0, w.y() - fm.height() / 2.0, r.left() - 6, fm.height()), Qt::AlignRight | Qt::AlignVCenter, label);
        }
    }
    // Frequency axis (absolute RF when the center frequency is known)
    const double fl = m_model->freqLow() + fc;
    const double fh = m_model->freqHigh() + fc;
    const int freqTicks = std::max(2, freqLength() / (horizontal() ? 40 : 110));
    const auto ft = niceTicks(fl, fh, freqTicks);
    const double fstep = ft.size() > 1 ? ft[1] - ft[0] : (fh - fl);
    for (double fv : ft) {
        const QPointF w = toWidget(m_model->viewStart(), fv - fc);
        const QString label = frequencyLabel(fv, fstep);
        if (horizontal()) {
            p.setPen(c.grid);
            p.drawLine(QPointF(r.left() - 4, w.y()), QPointF(r.left(), w.y()));
            p.setPen(c.axisText);
            p.drawText(QRectF(0, w.y() - fm.height() / 2.0, r.left() - 6, fm.height()), Qt::AlignRight | Qt::AlignVCenter, label);
        } else {
            p.setPen(c.grid);
            p.drawLine(QPointF(w.x(), r.top() - 4), QPointF(w.x(), r.top()));
            p.setPen(c.axisText);
            p.drawText(QRectF(w.x() - 60, 0, 120, r.top() - 4), Qt::AlignHCenter | Qt::AlignBottom, label);
        }
    }
    p.setPen(c.grid);
    p.setBrush(Qt::NoBrush);
    p.drawRect(r.adjusted(0, 0, -1, -1));
}

void SpectrogramView::drawOverlays(QPainter& p) {
    const PlotColors c = plotColors();
    const QRect r = plotRect();
    p.save();
    p.setClipRect(r);
    const bool sel = m_model->hasSelection();
    const bool band = m_model->hasBand();
    const double s0 = sel ? static_cast<double>(m_model->selectionStart()) : m_model->viewStart();
    const double s1 = sel ? static_cast<double>(m_model->selectionEnd()) : m_model->viewEnd();
    const double f0 = band ? m_model->bandLow() : m_model->freqLow();
    const double f1 = band ? m_model->bandHigh() : m_model->freqHigh();
    // Annotations
    const auto& anns = m_model->annotations();
    QFont small = font();
    small.setPointSizeF(small.pointSizeF() * 0.8);
    p.setFont(small);
    for (std::size_t i = 0; i < anns.size(); ++i) {
        const Annotation& a = anns[i];
        if (static_cast<double>(a.start + a.length) < m_model->viewStart() || static_cast<double>(a.start) > m_model->viewEnd()) continue;
        const double lo = a.hasBand() ? a.freqLow : m_model->freqLow();
        const double hi = a.hasBand() ? a.freqHigh : m_model->freqHigh();
        const QRectF box = QRectF(toWidget(static_cast<double>(a.start), lo), toWidget(static_cast<double>(a.start + a.length), hi)).normalized();
        const bool hl = static_cast<int>(i) == m_model->highlightedAnnotation();
        QColor edge = c.annotation;
        p.setPen(QPen(edge, hl ? 2.0 : 1.0, hl ? Qt::SolidLine : Qt::DashLine));
        QColor fill = edge;
        fill.setAlpha(hl ? 40 : 18);
        p.setBrush(fill);
        p.drawRect(box);
        if (!a.label.empty() && box.width() > 20) {
            p.setPen(edge);
            p.drawText(box.adjusted(3, 1, -2, 0), Qt::AlignLeft | Qt::AlignTop, QString::fromStdString(a.label));
        }
    }
    // Selection
    if (sel || band) {
        const QRectF box = QRectF(toWidget(s0, f0), toWidget(s1, f1)).normalized();
        p.setPen(QPen(c.selectionEdge, 1.2));
        QColor fill = c.selection;
        fill.setAlpha(sel && band ? 50 : 40);
        p.setBrush(fill);
        p.drawRect(box);
        // Period cursors
        if (sel && m_model->periods() > 1) {
            p.setPen(QPen(c.selectionEdge, 1.0, Qt::DotLine));
            const int n = m_model->periods();
            for (int k = 1; k < n; ++k) {
                const double s = s0 + (s1 - s0) * k / n;
                const QPointF a = toWidget(s, f0), b = toWidget(s, f1);
                p.drawLine(a, b);
            }
        }
    }
    // Cursor (time line, shared with the other views)
    if (m_model->hasCursor()) {
        p.setPen(QPen(c.cursor, 1.0, Qt::DashLine));
        const QPointF a = toWidget(m_model->cursorSample(), m_model->freqLow());
        const QPointF b = toWidget(m_model->cursorSample(), m_model->freqHigh());
        p.drawLine(a, b);
        if (m_model->cursorHasFrequency()) {
            const QPointF d = toWidget(m_model->viewStart(), m_model->cursorFrequency());
            const QPointF e = toWidget(m_model->viewEnd(), m_model->cursorFrequency());
            p.drawLine(d, e);
        }
    }
    p.restore();
}

// ---- mouse ----------------------------------------------------------------------------------------

void SpectrogramView::mousePressEvent(QMouseEvent* e) {
    m_pressPos = e->position();
    m_pressSample = std::clamp(sampleAt(e->position()), 0.0, static_cast<double>(m_model->sampleCount()));
    m_pressFreq = std::clamp(freqAt(e->position()), m_model->nyquistLow(), m_model->nyquistHigh());
    m_pressViewStart = m_model->viewStart();
    m_pressFreqLow = m_model->freqLow();
    m_moved = false;
    if (e->button() == Qt::MiddleButton) {
        m_drag = Drag::Pan;
        setCursor(Qt::ClosedHandCursor);
    } else if (e->button() == Qt::LeftButton && m_model->handTool()) {
        m_drag = Drag::Pan;
        setCursor(Qt::ClosedHandCursor);
    } else if (e->button() == Qt::LeftButton) {
        if (e->modifiers() & Qt::ShiftModifier) m_drag = Drag::Box;
        else if ((e->modifiers() & Qt::ControlModifier) || inFreqAxis(e->position())) m_drag = Drag::Band;
        else m_drag = Drag::Time;
    } else if (e->button() == Qt::RightButton) {
        emit contextMenuRequested(e->globalPosition().toPoint());
    }
}

void SpectrogramView::mouseMoveEvent(QMouseEvent* e) {
    const QPointF pos = e->position();
    const double s = std::clamp(sampleAt(pos), 0.0, static_cast<double>(m_model->sampleCount()));
    const double f = std::clamp(freqAt(pos), m_model->nyquistLow(), m_model->nyquistHigh());
    if ((pos - m_pressPos).manhattanLength() > 3) m_moved = true;
    switch (m_drag) {
    case Drag::Pan: {
        const QRect r = plotRect();
        const QPointF d = pos - m_pressPos;
        const double dt = (horizontal() ? d.x() / r.width() : d.y() / r.height()) * m_model->viewLength();
        const double df = (horizontal() ? -d.y() / r.height() : d.x() / r.width()) * (m_model->freqHigh() - m_model->freqLow());
        m_model->setView(m_pressViewStart - dt, m_model->viewLength());
        const double span = m_model->freqHigh() - m_model->freqLow();
        m_model->setFreqView(m_pressFreqLow - df, m_pressFreqLow - df + span);
        break;
    }
    case Drag::Time:
        if (m_moved) {
            m_model->setSelection(static_cast<SamplePos>(std::min(s, m_pressSample)), static_cast<SamplePos>(std::max(s, m_pressSample)));
        }
        break;
    case Drag::Box:
        if (m_moved) {
            m_model->setSelection(static_cast<SamplePos>(std::min(s, m_pressSample)), static_cast<SamplePos>(std::max(s, m_pressSample)));
            m_model->setBand(std::min(f, m_pressFreq), std::max(f, m_pressFreq));
        }
        break;
    case Drag::Band:
        if (m_moved) m_model->setBand(std::min(f, m_pressFreq), std::max(f, m_pressFreq));
        break;
    case Drag::None: break;
    }
    if (plotRect().contains(pos.toPoint())) {
        m_model->setCursor(s, f, true);
        QString text = QStringLiteral("t = %1   f = %2")
                           .arg(QString::fromStdString(formatTime(s / m_model->sampleRate(), 6)),
                                QString::fromStdString(formatFrequency(f + m_model->info().centerFrequency, 6)));
        if (m_rendered) {
            const Rendered& rd = *m_rendered;
            const double tt = (s - rd.viewStart) / rd.viewLength;
            const double ff = (f - rd.freqLow) / (rd.freqHigh - rd.freqLow);
            if (tt >= 0 && tt < 1 && ff >= 0 && ff < 1) {
                const auto ti = static_cast<std::size_t>(tt * rd.nTime);
                const auto fi = static_cast<std::size_t>(ff * rd.nFreq);
                text += QStringLiteral("   %1 dBFS").arg(static_cast<double>(rd.db[ti * static_cast<std::size_t>(rd.nFreq) + fi]), 0, 'f', 1);
            }
        }
        emit hoverText(text);
    }
}

void SpectrogramView::mouseReleaseEvent(QMouseEvent* e) {
    if (m_drag == Drag::Time && !m_moved && e->button() == Qt::LeftButton) {
        // A click selects the annotation under the mouse, if any.
        const double s = sampleAt(e->position());
        const double f = freqAt(e->position());
        const auto& anns = m_model->annotations();
        int hit = -1;
        for (std::size_t i = 0; i < anns.size(); ++i) {
            const Annotation& a = anns[i];
            if (s >= static_cast<double>(a.start) && s <= static_cast<double>(a.start + a.length) &&
                (!a.hasBand() || (f >= a.freqLow && f <= a.freqHigh))) {
                hit = static_cast<int>(i);
            }
        }
        m_model->setHighlightedAnnotation(hit);
    }
    m_drag = Drag::None;
    if (m_model->handTool()) setCursor(Qt::OpenHandCursor);
    else unsetCursor();
}

void SpectrogramView::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    const int hit = m_model->highlightedAnnotation();
    if (hit >= 0 && static_cast<std::size_t>(hit) < m_model->annotations().size()) {
        // Double click on an annotation selects it.
        const Annotation& a = m_model->annotations()[static_cast<std::size_t>(hit)];
        m_model->setSelection(a.start, a.start + a.length);
        if (a.hasBand()) m_model->setBand(a.freqLow, a.freqHigh);
        else m_model->clearBand();
        return;
    }
    m_model->clearSelection();
    m_model->clearBand();
}

void SpectrogramView::wheelEvent(QWheelEvent* e) {
    const double steps = e->angleDelta().y() / 120.0;
    if (steps == 0) return;
    const double factor = std::pow(0.8, steps);
    if (e->modifiers() & Qt::ControlModifier) {
        m_model->zoomFreq(factor, freqAt(e->position()));
    } else if (e->modifiers() & Qt::ShiftModifier) {
        m_model->panTime(-steps * 0.1 * m_model->viewLength());
    } else {
        m_model->zoomTime(factor, sampleAt(e->position()));
    }
    e->accept();
}

void SpectrogramView::leaveEvent(QEvent*) {
    m_model->clearCursor();
}

} // namespace sd

namespace sd {

void SpectrogramView::renderDone() {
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

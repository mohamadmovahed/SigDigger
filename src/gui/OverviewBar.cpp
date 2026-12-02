// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/OverviewBar.h"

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
constexpr int kColumns = 1024;          ///< envelope resolution (drawn scaled to the width)
constexpr std::size_t kProbe = 4096;    ///< samples read per column (a column of a long file is sampled)
constexpr int kHeight = 46;
constexpr int kAxis = 12;               ///< time labels under the bar
} // namespace

OverviewBar::OverviewBar(SignalModel* model, QWidget* parent)
    : QWidget(parent), m_model(model), m_worker(std::make_unique<BackgroundWorker>()), m_refresh(new QTimer(this)) {
    setMouseTracking(true);
    setMinimumHeight(kHeight);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(tr("The whole signal: the highlighted part is shown in the views.\n"
                  "Drag it to move through the signal, click elsewhere to jump there, wheel to step, "
                  "double click to show everything."));
    auto redraw = qOverload<>(&QWidget::update);
    connect(model, &SignalModel::viewChanged, this, redraw);
    connect(model, &SignalModel::selectionChanged, this, redraw);
    connect(model, &SignalModel::annotationsChanged, this, redraw);
    connect(model, &SignalModel::cursorChanged, this, redraw);
    connect(model, &SignalModel::infoChanged, this, redraw);
    // Live tabs grow: refresh the envelope now and then while they do.
    m_refresh->setInterval(1000);
    connect(m_refresh, &QTimer::timeout, this, [this] {
        if (m_model->sampleCount() != m_envelopeCount && !m_worker->busy()) computeEnvelope();
    });
    m_refresh->start();
    computeEnvelope();
}

OverviewBar::~OverviewBar() {
    m_worker.reset();
}

QSize OverviewBar::sizeHint() const {
    return QSize(400, kHeight);
}

QRect OverviewBar::barRect() const {
    return QRect(kPlotLeftMargin, 2, std::max(1, width() - kPlotLeftMargin - kPlotRightMargin), std::max(1, height() - kAxis - 3));
}

double OverviewBar::xToSample(double x) const {
    const QRect r = barRect();
    return (x - r.left()) / r.width() * static_cast<double>(std::max<std::uint64_t>(m_model->sampleCount(), 1));
}

double OverviewBar::sampleToX(double s) const {
    const QRect r = barRect();
    return r.left() + s / static_cast<double>(std::max<std::uint64_t>(m_model->sampleCount(), 1)) * r.width();
}

QRectF OverviewBar::windowRect() const {
    const QRect r = barRect();
    double x0 = sampleToX(m_model->viewStart());
    double x1 = sampleToX(m_model->viewEnd());
    if (x1 - x0 < 3) { // always visible, even for a tiny window in a huge file
        const double c = (x0 + x1) / 2;
        x0 = c - 1.5;
        x1 = c + 1.5;
    }
    return QRectF(QPointF(x0, r.top()), QPointF(x1, r.bottom() + 1));
}

void OverviewBar::computeEnvelope() {
    auto src = m_model->source();
    if (!src) return;
    const std::uint64_t count = src->sampleCount();
    m_envelopeCount = count;
    if (count == 0) return;
    QPointer<OverviewBar> self(this);
    m_worker->request([src, count, self](const std::atomic<bool>& cancelled) {
        std::vector<float> power(kColumns, -200.0f), peak(kColumns, -200.0f);
        std::vector<cf> buf(kProbe);
        const double per = static_cast<double>(count) / kColumns;
        for (int c = 0; c < kColumns; ++c) {
            if (cancelled) return;
            const auto a = static_cast<SamplePos>(per * c);
            const auto b = static_cast<SamplePos>(per * (c + 1));
            if (b <= a) {
                if (c > 0) {
                    power[static_cast<std::size_t>(c)] = power[static_cast<std::size_t>(c - 1)];
                    peak[static_cast<std::size_t>(c)] = peak[static_cast<std::size_t>(c - 1)];
                }
                continue;
            }
            // A long column: probe its middle (and so stay fast on files of any size).
            const std::uint64_t len = b - a;
            const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(len, kProbe));
            const SamplePos at = a + (len - n) / 2;
            const std::size_t got = src->read(at, buf.data(), n);
            double sum = 0, mx = 0;
            for (std::size_t i = 0; i < got; ++i) {
                const double p = std::norm(buf[i]);
                sum += p;
                mx = std::max(mx, p);
            }
            if (got > 0) {
                power[static_cast<std::size_t>(c)] = static_cast<float>(10.0 * std::log10(std::max(sum / static_cast<double>(got), 1e-20)));
                peak[static_cast<std::size_t>(c)] = static_cast<float>(10.0 * std::log10(std::max(mx, 1e-20)));
            }
        }
        QMetaObject::invokeMethod(
            self.data(),
            [self, power = std::move(power), peak = std::move(peak)]() mutable {
                if (!self) return;
                self->m_power = std::move(power);
                self->m_peak = std::move(peak);
                self->update();
            },
            Qt::QueuedConnection);
    });
}

void OverviewBar::resizeEvent(QResizeEvent*) {
    update();
}

void OverviewBar::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const PlotColors c = plotColors();
    p.fillRect(rect(), palette().window());
    const QRect r = barRect();
    p.fillRect(r, c.background);
    const double count = static_cast<double>(std::max<std::uint64_t>(m_model->sampleCount(), 1));
    const double fs = m_model->sampleRate();

    // Power envelope: mean power per column as a filled area, scaled from the quietest to the loudest column
    // (bursts and gaps stand out), and the peaks as a faint line.
    if (!m_power.empty()) {
        std::vector<float> sorted = m_power;
        std::sort(sorted.begin(), sorted.end());
        const float lo = sorted[sorted.size() / 50] - 1.0f;
        const float hi = std::max(sorted.back(), lo + 6.0f) + 1.0f;
        auto y = [&](float db) { return r.bottom() + 1 - std::clamp((db - lo) / (hi - lo), 0.0f, 1.0f) * (r.height() - 4); };
        // Columns cover the signal as it was when computed (a live tab may have grown since).
        const double w = r.width() * static_cast<double>(m_envelopeCount) / count;
        auto xAt = [&](std::size_t i, std::size_t n) { return r.left() + (static_cast<double>(i) + 0.5) / static_cast<double>(n) * w; };
        QPainterPath area;
        area.moveTo(r.left(), r.bottom() + 1);
        for (std::size_t i = 0; i < m_power.size(); ++i) area.lineTo(xAt(i, m_power.size()), y(m_power[i]));
        area.lineTo(r.left() + w, r.bottom() + 1);
        area.closeSubpath();
        QColor fill = c.trace;
        fill.setAlpha(110);
        p.fillPath(area, fill);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(c.trace, 1.0));
        QPainterPath line;
        for (std::size_t i = 0; i < m_power.size(); ++i) {
            const QPointF pt(xAt(i, m_power.size()), y(m_power[i]));
            if (i == 0) line.moveTo(pt);
            else line.lineTo(pt);
        }
        p.drawPath(line);
        p.setRenderHint(QPainter::Antialiasing, false);
    }

    // Annotations: ticks along the top.
    p.setPen(Qt::NoPen);
    QColor ann = c.annotation;
    ann.setAlpha(200);
    for (const Annotation& a : m_model->annotations()) {
        const double x0 = sampleToX(static_cast<double>(a.start));
        const double x1 = std::max(x0 + 1.5, sampleToX(static_cast<double>(a.start + a.length)));
        p.fillRect(QRectF(QPointF(x0, r.top()), QPointF(x1, r.top() + 3)), ann);
    }
    // Selection.
    if (m_model->hasSelection()) {
        const double x0 = sampleToX(static_cast<double>(m_model->selectionStart()));
        const double x1 = std::max(x0 + 1.0, sampleToX(static_cast<double>(m_model->selectionEnd())));
        p.fillRect(QRectF(QPointF(x0, r.top()), QPointF(x1, r.bottom() + 1)), c.selection);
    }
    // The visible window: everything else is dimmed.
    const QRectF w = windowRect();
    QColor dim = c.background;
    dim.setAlpha(150);
    p.fillRect(QRectF(QPointF(r.left(), r.top()), QPointF(w.left(), r.bottom() + 1)), dim);
    p.fillRect(QRectF(QPointF(w.right(), r.top()), QPointF(r.right() + 1, r.bottom() + 1)), dim);
    p.setPen(QPen(c.selectionEdge, 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawRect(w.adjusted(0.5, 0.5, -0.5, -0.5));
    // Cursor.
    if (m_model->hasCursor()) {
        p.setPen(QPen(c.cursor, 1.0, Qt::DashLine));
        const double x = sampleToX(m_model->cursorSample());
        p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
    }
    p.setPen(c.grid);
    p.drawRect(r.adjusted(0, 0, -1, -1));

    // Time axis: the signal's start and end, and the window's start.
    QFont f = font();
    f.setPointSizeF(f.pointSizeF() * 0.8);
    p.setFont(f);
    p.setPen(c.axisText);
    const QFontMetrics fm(f);
    const QRectF labels(r.left(), r.bottom() + 1, r.width(), kAxis + 1);
    const QString end = QString::fromStdString(formatTime(count / fs, 4));
    p.drawText(labels, Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("0 s"));
    p.drawText(labels, Qt::AlignRight | Qt::AlignVCenter, end);
    const QString at = QString::fromStdString(formatTime(m_model->viewStart() / fs, 4));
    const double tw = fm.horizontalAdvance(at);
    // The window's start, where it is (when it does not run into the labels at the ends).
    const double tx = w.left();
    if (tx > labels.left() + fm.horizontalAdvance(QStringLiteral("0 s")) + 8 && tx + tw < labels.right() - fm.horizontalAdvance(end) - 8)
        p.drawText(QRectF(tx, labels.top(), tw + 2, labels.height()), Qt::AlignLeft | Qt::AlignVCenter, at);
}

void OverviewBar::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    const double s = xToSample(e->position().x());
    const QRectF w = windowRect();
    const double len = m_model->viewLength();
    if (e->position().x() >= w.left() - 2 && e->position().x() <= w.right() + 2) {
        m_grabOffset = s - m_model->viewStart();
    } else {
        // Jump: center the window on the click, then keep dragging from there.
        m_grabOffset = len / 2;
        m_model->setView(s - m_grabOffset, len);
    }
    m_dragging = true;
    setCursor(Qt::ClosedHandCursor);
}

void OverviewBar::mouseMoveEvent(QMouseEvent* e) {
    const double s = xToSample(e->position().x());
    if (m_dragging) {
        m_model->setView(s - m_grabOffset, m_model->viewLength());
        return;
    }
    const QRectF w = windowRect();
    setCursor(e->position().x() >= w.left() - 2 && e->position().x() <= w.right() + 2 ? Qt::OpenHandCursor : Qt::PointingHandCursor);
}

void OverviewBar::mouseReleaseEvent(QMouseEvent*) {
    m_dragging = false;
    setCursor(Qt::OpenHandCursor);
}

void OverviewBar::mouseDoubleClickEvent(QMouseEvent*) {
    m_model->fitTime();
}

void OverviewBar::wheelEvent(QWheelEvent* e) {
    const double steps = e->angleDelta().y() / 120.0;
    if (steps == 0) return;
    // One notch moves half a window (back for wheel up, like scrolling a page).
    m_model->panTime(-steps * m_model->viewLength() / 2);
    e->accept();
}

} // namespace sd

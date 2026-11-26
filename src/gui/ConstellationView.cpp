// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/ConstellationView.h"

#include "gui/PlotUtil.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace sd {

namespace {
constexpr std::size_t kMaxPoints = 20000;

} // namespace

ConstellationView::ConstellationView(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    auto* row = new QHBoxLayout;
    m_step = new QSpinBox(this);
    m_step->setRange(1, 100000);
    m_step->setToolTip(tr("Show every N-th sample (set it to the samples per symbol)"));
    m_offset = new QSpinBox(this);
    m_offset->setRange(0, 99999);
    m_offset->setToolTip(tr("First sample shown (moves the sampling instant within the symbol)"));
    row->addWidget(new QLabel(tr("Every"), this));
    row->addWidget(m_step);
    row->addWidget(new QLabel(tr("from"), this));
    row->addWidget(m_offset);
    row->addStretch();
    layout->addLayout(row);
    m_info = new QLabel(this);
    m_info->setWordWrap(true);
    layout->addWidget(m_info);
    layout->addStretch(1);
    setMinimumSize(200, 240);
    m_viewTimer = new QTimer(this);
    m_viewTimer->setSingleShot(true);
    m_viewTimer->setInterval(50);
    connect(m_viewTimer, &QTimer::timeout, this, &ConstellationView::refresh);
    connect(m_step, &QSpinBox::valueChanged, this, &ConstellationView::refresh);
    connect(m_offset, &QSpinBox::valueChanged, this, &ConstellationView::refresh);
}

void ConstellationView::setModel(SignalModel* model) {
    if (m_model) disconnect(m_model, nullptr, this, nullptr);
    m_model = model;
    if (model) {
        auto* timer = new QTimer(this);
        timer->setSingleShot(true);
        timer->setInterval(80);
        connect(timer, &QTimer::timeout, this, &ConstellationView::refresh);
        connect(model, &SignalModel::selectionChanged, timer, qOverload<>(&QTimer::start));
        connect(model, &SignalModel::constellationChanged, this, &ConstellationView::refresh);
        connect(model, &SignalModel::viewChanged, this, [this] {
            if (m_model && !m_model->hasSelection()) scheduleRefresh(); // a selection does not move with the view
        });
        connect(model, &SignalModel::destroyed, timer, &QObject::deleteLater);
    }
    refresh();
}

void ConstellationView::scheduleRefresh() {
    if (!isVisible()) {
        m_dirty = true;
        return;
    }
    if (!m_viewTimer->isActive()) m_viewTimer->start(); // throttle, not debounce: playback changes the view constantly
}

void ConstellationView::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (m_dirty) refresh();
}

void ConstellationView::refresh() {
    m_dirty = false;
    m_points.clear();
    m_fromTool = false;
    if (!m_model || !m_model->source()) {
        m_info->setText(tr("No signal."));
        update();
        return;
    }
    if (!m_model->constellation().empty() && !m_model->hasSelection()) {
        m_points = m_model->constellation();
        m_fromTool = true;
        m_info->setText(tr("%1 recovered symbols (from the last tool). Select a time range to see samples instead.")
                            .arg(m_points.size()));
    } else {
        SamplePos a = 0, b = m_model->sampleCount();
        const bool selection = m_model->hasSelection();
        if (selection) {
            a = m_model->selectionStart();
            b = m_model->selectionEnd();
        } else {
            a = static_cast<SamplePos>(std::max(0.0, m_model->viewStart()));
            b = static_cast<SamplePos>(std::min(m_model->viewEnd(), static_cast<double>(m_model->sampleCount())));
        }
        const auto step = static_cast<SamplePos>(m_step->value());
        SamplePos first = a + static_cast<SamplePos>(m_offset->value());
        const std::uint64_t available = first < b ? (b - first + step - 1) / step : 0;
        const std::uint64_t n = std::min<std::uint64_t>(available, kMaxPoints);
        // The selection shows its start; the moving window its newest part (the end), keeping the symbol phase.
        if (!selection && available > n) first += (available - n) * step;
        // Read in blocks and keep every step-th sample (one read per point would be slow during playback).
        const std::uint64_t span = n == 0 ? 0 : (n - 1) * step + 1;
        std::vector<cf> block(static_cast<std::size_t>(std::min<std::uint64_t>(span, 1 << 18)));
        m_points.reserve(static_cast<std::size_t>(n));
        for (std::uint64_t done = 0; done < span && m_points.size() < n;) {
            const auto len = static_cast<std::size_t>(std::min<std::uint64_t>(block.size(), span - done));
            const std::size_t got = m_model->source()->read(first + done, block.data(), len);
            if (got == 0) break;
            // Points are at offsets 0, step, 2 step, ... from `first`.
            std::uint64_t k = (done + step - 1) / step * step;
            for (; k < done + got && m_points.size() < n; k += step) m_points.push_back(block[static_cast<std::size_t>(k - done)]);
            done += got;
        }
        m_info->setText(tr("%1 samples of the %2%3")
                            .arg(m_points.size())
                            .arg(selection ? tr("selection") : tr("visible range"))
                            .arg(available > n ? (selection ? tr(" (first %1)") : tr(" (newest %1)")).arg(n) : QString()));
    }
    update();
}

void ConstellationView::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const PlotColors c = plotColors();
    const int top = m_info->geometry().bottom() + 6;
    const int side = std::max(10, std::min(width() - 8, height() - top - 4));
    const QRectF r((width() - side) / 2.0, top, side, side);
    p.fillRect(r, c.background);
    p.setPen(c.grid);
    p.drawRect(r);
    p.drawLine(QPointF(r.center().x(), r.top()), QPointF(r.center().x(), r.bottom()));
    p.drawLine(QPointF(r.left(), r.center().y()), QPointF(r.right(), r.center().y()));
    if (m_points.empty()) return;
    // Scale: 1.3 x the 99th percentile of the magnitude.
    std::vector<float> mags;
    mags.reserve(m_points.size());
    for (cf v : m_points) mags.push_back(std::abs(v));
    std::nth_element(mags.begin(), mags.begin() + static_cast<std::ptrdiff_t>(mags.size() * 99 / 100), mags.end());
    const float scale = std::max(mags[mags.size() * 99 / 100] * 1.3f, 1e-12f);
    QColor dot = c.trace;
    dot.setAlpha(m_points.size() > 5000 ? 70 : m_points.size() > 1000 ? 120 : 200);
    p.setPen(Qt::NoPen);
    p.setBrush(dot);
    p.setRenderHint(QPainter::Antialiasing, true);
    const double rad = m_points.size() > 5000 ? 1.2 : 1.8;
    for (cf v : m_points) {
        const double x = r.center().x() + v.real() / scale * side / 2;
        const double y = r.center().y() - v.imag() / scale * side / 2;
        if (x < r.left() || x > r.right() || y < r.top() || y > r.bottom()) continue;
        p.drawEllipse(QPointF(x, y), rad, rad);
    }
}

} // namespace sd

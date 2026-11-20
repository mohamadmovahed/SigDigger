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
        connect(model, &SignalModel::destroyed, timer, &QObject::deleteLater);
    }
    refresh();
}

void ConstellationView::refresh() {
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
        if (m_model->hasSelection()) {
            a = m_model->selectionStart();
            b = m_model->selectionEnd();
        } else {
            a = static_cast<SamplePos>(m_model->viewStart());
            b = static_cast<SamplePos>(m_model->viewEnd());
        }
        const auto step = static_cast<SamplePos>(m_step->value());
        const SamplePos first = a + static_cast<SamplePos>(m_offset->value());
        const std::uint64_t available = first < b ? (b - first + step - 1) / step : 0;
        const std::uint64_t n = std::min<std::uint64_t>(available, kMaxPoints);
        std::vector<cf> buf;
        if (step == 1) {
            buf = m_model->source()->readVector(first, static_cast<std::size_t>(n));
            m_points = std::move(buf);
        } else {
            for (std::uint64_t i = 0; i < n; ++i) {
                cf v;
                if (m_model->source()->read(first + i * step, &v, 1) == 1) m_points.push_back(v);
            }
        }
        m_info->setText(tr("%1 samples of the %2%3")
                            .arg(m_points.size())
                            .arg(m_model->hasSelection() ? tr("selection") : tr("visible range"))
                            .arg(available > n ? tr(" (first %1)").arg(n) : QString()));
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

// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/SignalView.h"

#include "gui/SpectrogramView.h"
#include "gui/SpectrumView.h"
#include "gui/TimeView.h"

#include <QGridLayout>
#include <QScrollBar>
#include <QSplitter>

#include <algorithm>
#include <cmath>

namespace sd {

namespace {
constexpr int kScrollRange = 100000;
}

SignalView::SignalView(SignalModel* model, QWidget* parent) : QWidget(parent), m_model(model) {
    m_splitter = new QSplitter(Qt::Vertical, this);
    m_spectrum = new SpectrumView(model, m_splitter);
    m_spectrogram = new SpectrogramView(model, m_splitter);
    m_time = new TimeView(model, m_splitter);
    m_splitter->addWidget(m_spectrum);
    m_splitter->addWidget(m_spectrogram);
    m_splitter->addWidget(m_time);
    m_splitter->setStretchFactor(0, 2);
    m_splitter->setStretchFactor(1, 5);
    m_splitter->setStretchFactor(2, 2);
    m_splitter->setChildrenCollapsible(false);
    m_splitter->setHandleWidth(3);
    m_hScroll = new QScrollBar(Qt::Horizontal, this);
    m_vScroll = new QScrollBar(Qt::Vertical, this);
    for (QScrollBar* s : {m_hScroll, m_vScroll}) {
        s->setRange(0, kScrollRange);
        connect(s, &QScrollBar::valueChanged, this, &SignalView::onScroll);
    }
    auto* grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(0);
    grid->addWidget(m_splitter, 0, 0);
    grid->addWidget(m_vScroll, 0, 1);
    grid->addWidget(m_hScroll, 1, 0);
    m_vScroll->hide();

    for (QWidget* w : std::initializer_list<QWidget*>{m_spectrum, m_spectrogram, m_time}) {
        connect(w, SIGNAL(contextMenuRequested(QPoint)), this, SIGNAL(contextMenuRequested(QPoint)));
        connect(w, SIGNAL(hoverText(QString)), this, SIGNAL(hoverText(QString)));
    }
    connect(model, &SignalModel::viewChanged, this, &SignalView::syncScrollBars);
    syncScrollBars();
}

void SignalView::setLayoutMode(Layout l) {
    m_layout = l;
    m_spectrogram->setOrientation(l == Layout::Waterfall ? Qt::Vertical : Qt::Horizontal);
    m_hScroll->setVisible(l == Layout::Spectrogram);
    m_vScroll->setVisible(l == Layout::Waterfall);
    syncScrollBars();
}

void SignalView::setSpectrumVisible(bool on) {
    m_spectrum->setVisible(on);
}

void SignalView::setTimeVisible(bool on) {
    m_time->setVisible(on);
}

QByteArray SignalView::splitterState() const {
    return m_splitter->saveState();
}

void SignalView::restoreSplitterState(const QByteArray& s) {
    if (!s.isEmpty()) m_splitter->restoreState(s);
}

void SignalView::syncScrollBars() {
    m_syncing = true;
    const double count = static_cast<double>(std::max<std::uint64_t>(m_model->sampleCount(), 1));
    const double len = m_model->viewLength();
    const double room = std::max(count - len, 0.0);
    const int page = static_cast<int>(std::clamp(len / count * kScrollRange, 1.0, static_cast<double>(kScrollRange)));
    const int value = room > 0 ? static_cast<int>(std::lround(m_model->viewStart() / room * (kScrollRange - page))) : 0;
    for (QScrollBar* s : {m_hScroll, m_vScroll}) {
        s->setRange(0, kScrollRange - page);
        s->setPageStep(page);
        s->setSingleStep(std::max(1, page / 10));
        s->setValue(value);
    }
    m_syncing = false;
}

void SignalView::onScroll(int value) {
    if (m_syncing) return;
    const double count = static_cast<double>(m_model->sampleCount());
    const double len = m_model->viewLength();
    const auto* s = qobject_cast<QScrollBar*>(sender());
    const int max = s ? s->maximum() : kScrollRange;
    const double room = std::max(count - len, 0.0);
    m_model->setView(max > 0 ? room * value / max : 0.0, len);
}

} // namespace sd

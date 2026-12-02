// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/SignalView.h"

#include "gui/OverviewBar.h"
#include "gui/SpectrogramView.h"
#include "gui/SpectrumView.h"
#include "gui/TimeView.h"

#include <QSplitter>
#include <QVBoxLayout>

namespace sd {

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
    m_overview = new OverviewBar(model, this);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_splitter, 1);
    layout->addWidget(m_overview);

    for (QWidget* w : std::initializer_list<QWidget*>{m_spectrum, m_spectrogram, m_time}) {
        connect(w, SIGNAL(contextMenuRequested(QPoint)), this, SIGNAL(contextMenuRequested(QPoint)));
        connect(w, SIGNAL(hoverText(QString)), this, SIGNAL(hoverText(QString)));
    }
}

void SignalView::setLayoutMode(Layout l) {
    m_layout = l;
    m_spectrogram->setOrientation(l == Layout::Waterfall ? Qt::Vertical : Qt::Horizontal);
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

} // namespace sd

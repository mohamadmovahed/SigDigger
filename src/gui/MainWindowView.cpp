// SPDX-License-Identifier: GPL-3.0-or-later
// Main window: edit and view commands.
#include "gui/MainWindow.h"

#include "core/Paths.h"
#include "core/Units.h"
#include "gui/ConstellationView.h"
#include "gui/OpenRawDialog.h"
#include "gui/Playback.h"
#ifdef SIGDIGGER_HAVE_DVBS2
#include "gui/Dvbs2Monitor.h"
#include "gui/Dvbs2Panel.h"
#endif
#include "gui/Panels.h"
#include "gui/Recipe.h"
#include "gui/SpectrogramView.h"
#include "gui/SpectrumView.h"
#include "gui/Theme.h"
#include "gui/TimeView.h"
#include "gui/ToolDialog.h"
#include "gui/ToolRegistry.h"

#include <QDockWidget>
#include <QInputDialog>
#include <QLineEdit>
#include <QStatusBar>

#include <cmath>

#include "gui/MainWindowUtil.h"

namespace sd {

using namespace mainwindow;

void MainWindow::selectAll() {
    if (auto* m = currentModel()) m->setSelection(0, m->sampleCount());
}

void MainWindow::selectVisible() {
    if (auto* m = currentModel()) m->setSelection(static_cast<SamplePos>(m->viewStart()), static_cast<SamplePos>(m->viewEnd()));
}

void MainWindow::clearSelection() {
    if (auto* m = currentModel()) {
        m->clearSelection();
        m->clearBand();
    }
}

void MainWindow::addAnnotation() {
    if (!currentModel() || !currentModel()->hasSelection()) {
        statusBar()->showMessage(tr("Select a time range first."), 3000);
        return;
    }
    m_annotationDock->show();
    m_annotationDock->raise();
    QMetaObject::invokeMethod(m_annotations, "addFromSelection", Qt::DirectConnection);
}

void MainWindow::goToTime() {
    SignalModel* m = currentModel();
    if (!m) return;
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("Go to Time"), tr("Time (e.g. 1.5, 250m, 12.5u seconds):"), QLineEdit::Normal,
                                               QString(), &ok);
    double t = 0;
    if (!ok || !parseSI(text.toStdString(), t)) return;
    m->setView(t * m->sampleRate() - m->viewLength() / 2, m->viewLength());
}

void MainWindow::zoomToSelection() {
    SignalModel* m = currentModel();
    if (!m) return;
    if (m->hasSelection()) {
        const double len = static_cast<double>(m->selectionEnd() - m->selectionStart());
        m->setView(static_cast<double>(m->selectionStart()) - 0.05 * len, len * 1.1);
    }
    if (m->hasBand()) {
        const double w = m->bandHigh() - m->bandLow();
        m->setFreqView(m->bandLow() - 0.15 * w, m->bandHigh() + 0.15 * w);
    }
}

void MainWindow::setLayoutMode(SignalView::Layout l) {
    m_layout = l;
    for (auto& d : m_docs) d->view->setLayoutMode(l);
    (l == SignalView::Layout::Waterfall ? m_act["layoutWaterfall"] : m_act["layoutSpectrogram"])->setChecked(true);
}

} // namespace sd

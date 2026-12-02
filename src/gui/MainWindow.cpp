// SPDX-License-Identifier: GPL-3.0-or-later
// Main window: construction, documents (tabs), status.
#include "gui/MainWindow.h"

#include "core/Paths.h"
#include "core/Units.h"
#include "gui/ConstellationView.h"
#include "agent/AgentServer.h"
#include "gui/LivePanel.h"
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
#include "sdr/LiveCapture.h"
#include "gui/ToolDialog.h"
#include "gui/ToolRegistry.h"

#include <QActionGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QStackedWidget>
#include <QTabBar>
#include <QVBoxLayout>

#include <cmath>

#include "gui/MainWindowUtil.h"

namespace sd {

using namespace mainwindow;

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent), m_tools(std::make_unique<ToolRegistry>()) {
    setWindowIcon(appIcon());
    setAcceptDrops(true);
    resize(1280, 860);

    auto* central = new QWidget(this);
    auto* layout = new QVBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    m_tabs = new QTabBar(central);
    m_tabs->setTabsClosable(true);
    m_tabs->setExpanding(false);
    m_tabs->setDocumentMode(true);
    m_tabs->setElideMode(Qt::ElideMiddle);
    layout->addWidget(m_tabs);
    m_stack = new QStackedWidget(central);
    layout->addWidget(m_stack, 1);
    m_welcome = new QLabel(tr("<div style='text-align:center'><h2>SigDigger</h2>"
                              "<p>Open an IQ recording (raw samples, SigMF or WAV) with <b>File &gt; Open</b> or drop it here.</p>"
                              "<p style='color:gray'>Drag in a view to select a time range, Shift+drag to select time and "
                              "frequency, Ctrl+drag for a frequency band.<br>Wheel zooms time, Ctrl+wheel zooms frequency, "
                              "middle drag pans. Tools run on the whole signal or the selection and open their output in a new tab.</p></div>"),
                           m_stack);
    static_cast<QLabel*>(m_welcome)->setAlignment(Qt::AlignCenter);
    static_cast<QLabel*>(m_welcome)->setWordWrap(true);
    m_stack->addWidget(m_welcome);
    setCentralWidget(central);
    connect(m_tabs, &QTabBar::currentChanged, this, &MainWindow::onTabChanged);
    connect(m_tabs, &QTabBar::tabCloseRequested, this, &MainWindow::closeDocument);

    // Plugins
    QStringList folders = ToolRegistry::defaultPluginFolders();
    m_tools->loadPlugins(folders);

    m_playback = new PlaybackController(this);
    m_playback->setQuantum([this] {
        SignalView* v = currentView();
        return v ? v->spectrogram()->columnSamples() : 0.0;
    });
    m_playback->setPrefetch([this](double start) {
        if (SignalView* v = currentView()) {
            v->spectrogram()->prefetch(start);
            v->timeView()->prefetch(start);
        }
    });
#ifdef SIGDIGGER_HAVE_DVBS2
    m_dvbs2 = new Dvbs2Monitor(this);
#endif
    m_playback->setBusyCheck([this] {
        SignalView* v = currentView();
        if (v && (v->spectrogram()->renderBusy() || v->spectrum()->renderBusy() || v->timeView()->renderBusy())) return true;
#ifdef SIGDIGGER_HAVE_DVBS2
        if (m_dvbs2->waitForDecoder() && m_dvbs2->busy()) return true; // playback waits for the DVB-S2 decoder
#endif
        return false;
    });
    createActions();
    createMenus();
    createToolBar();
    createPlaybackBar();
    createDocks();
    setupPython();
    createAgentPanel();
    createStatusBar();
    loadSettings();
    updateActions();
    updateTitle();
}

MainWindow::~MainWindow() {
    m_agentServer.reset(); // stop agent calls before the tabs go away
    if (m_task) m_task->control->cancel();
    if (m_jobThread.joinable()) m_jobThread.join();
    m_playback->setModel(nullptr);
#ifdef SIGDIGGER_HAVE_DVBS2
    m_dvbs2->setModel(nullptr);
#endif
    // Views first (their render threads), then models.
    for (auto& d : m_docs) {
        delete d->view;
        delete d->model;
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    saveSettings();
    for (auto& d : m_docs) saveProject(*d);
    if (m_task) {
        m_task->control->cancel();
        if (m_jobThread.joinable()) m_jobThread.join();
    }
    event->accept();
}

MainWindow::Document* MainWindow::current() const {
    return m_current >= 0 && m_current < static_cast<int>(m_docs.size()) ? m_docs[static_cast<std::size_t>(m_current)].get() : nullptr;
}

SignalView* MainWindow::currentView() const {
    const Document* d = current();
    return d ? d->view : nullptr;
}

SignalModel* MainWindow::currentModel() const {
    const Document* d = current();
    return d ? d->model : nullptr;
}

QString MainWindow::reportText() const {
    return m_report->text();
}

std::shared_ptr<const BitBuffer> MainWindow::currentBits() const {
    const Document* d = current();
    return d ? d->bits : nullptr;
}

std::map<std::string, double> MainWindow::currentMeasurements() const {
    const Document* d = current();
    return d ? d->measurements : std::map<std::string, double>{};
}

QJsonArray MainWindow::currentRecipe() const {
    const Document* d = current();
    return d ? d->recipe : QJsonArray{};
}

void MainWindow::setCurrentDocument(int index) {
    m_tabs->setCurrentIndex(index);
}

void MainWindow::applyDisplaySettings(SignalModel* model) {
    model->setFftSize(m_fftSize);
    model->setWindow(static_cast<WindowType>(m_windowType));
    model->setColorMap(static_cast<ColorMapType>(m_colorMap));
}

int MainWindow::addDocument(std::unique_ptr<Document> doc) {
    doc->agentId = m_nextAgentId++;
    applyDisplaySettings(doc->model);
    doc->view = new SignalView(doc->model, m_stack);
    doc->view->setLayoutMode(m_layout);
    doc->view->setSpectrumVisible(m_showSpectrum);
    doc->view->setTimeVisible(m_showTime);
    doc->view->spectrum()->setSettings(m_spectrumSettings);
    doc->model->setHandTool(m_handTool);
    connect(doc->view->spectrum(), &SpectrumView::settingsChanged, this, &MainWindow::setSpectrumSettings);
    connect(doc->view, &SignalView::contextMenuRequested, this, &MainWindow::showContextMenu);
    connect(doc->view, &SignalView::hoverText, m_statusHover, &QLabel::setText);
    connect(doc->model, &SignalModel::displayChanged, this, [this, model = doc->model] {
        if (model == currentModel()) syncToolbar();
    });
    connect(doc->model, &SignalModel::viewChanged, this, [this, model = doc->model] {
        if (model != currentModel()) return;
        syncPlaybackBar();
        updateViewSpan();
    });
    connect(doc->model, &SignalModel::selectionChanged, this, [this, model = doc->model] {
        // Keep the period-cursor rate available to tools.
        for (auto& d : m_docs) {
            if (d->model != model) continue;
            const double r = model->cursorRate();
            if (r > 0) d->measurements["cursor_rate"] = r;
            else d->measurements.erase("cursor_rate");
        }
    });
    m_stack->addWidget(doc->view);
    const int index = static_cast<int>(m_docs.size());
    const QString title = doc->title;
    const QString tip = doc->filePath.isEmpty() ? doc->origin : QDir::toNativeSeparators(doc->filePath) + QLatin1Char('\n') + doc->origin;
    m_docs.push_back(std::move(doc));
    {
        const QSignalBlocker block(m_tabs);
        m_tabs->addTab(title);
        m_tabs->setTabToolTip(index, tip);
        m_tabs->setCurrentIndex(index);
    }
    onTabChanged(index);
    return index;
}

bool MainWindow::openFile(const QString& path, bool ask) {
    SignalFile f;
    std::string err;
    if (!probeSignalFile(path.toStdString(), f, &err)) {
        QMessageBox::warning(this, tr("Open"), tr("Cannot open %1:\n%2").arg(QDir::toNativeSeparators(path), qs(err)));
        return false;
    }
    std::vector<Annotation> savedAnnotations;
    QJsonObject view;
    const bool hasProject = loadProject(path, f, savedAnnotations, view);
    // A raw file's extension (.dat, .data, .raw, .bin ...) says nothing for sure about its samples: always ask,
    // starting from the settings last used for this file, else from the guess.
    if (f.container == Container::Raw && ask) {
        OpenRawDialog dialog(f, static_cast<std::uint64_t>(QFileInfo(path).size()), this);
        if (dialog.exec() != QDialog::Accepted) return false;
        f = dialog.result();
    }
    if (!openSignal(f)) return false;
    Document* d = current();
    if (hasProject && !savedAnnotations.empty()) d->model->setAnnotations(savedAnnotations);
    if (f.container != Container::Raw && f.remembered) {
        d->infoEdited = true;
        updateSignalPanel();
    }
    if (f.container == Container::Raw) saveProject(*d); // remember the format
    addRecentFile(path);
    return true;
}

bool MainWindow::openSignal(const SignalFile& f) {
    std::string err;
    auto src = openSignalFile(f, &err);
    if (!src) {
        QMessageBox::warning(this, tr("Open"), tr("Cannot open %1:\n%2").arg(qs(f.dataPath), qs(err)));
        return false;
    }
    auto doc = std::make_unique<Document>();
    doc->title = QFileInfo(qs(f.path)).fileName();
    if (f.container == Container::SigMF) doc->title = QFileInfo(qs(f.path)).completeBaseName(); // drop .sigmf-meta
    doc->filePath = qs(f.path);
    doc->file = f;
    doc->source = src;
    doc->model = new SignalModel(src, f.info);
    doc->model->setAnnotations(f.annotations);
    QString origin = tr("%1, %2").arg(qs(f.format.description()), qs(formatRate(f.info.sampleRate)));
    if (!f.description.empty()) origin += QLatin1Char('\n') + qs(f.description);
    doc->origin = origin;
    const int index = addDocument(std::move(doc));
    (void)index;
    return true;
}

int MainWindow::addDerivedDocument(std::shared_ptr<const SignalSource> samples, const SignalInfo& info, const QString& title,
                                   const QString& origin, const QJsonArray& recipe) {
    auto doc = std::make_unique<Document>();
    doc->title = title;
    doc->origin = origin;
    doc->source = std::move(samples);
    doc->model = new SignalModel(doc->source, info);
    doc->recipe = recipe;
    return addDocument(std::move(doc));
}

void MainWindow::closeDocument(int index) {
    if (index < 0 || index >= static_cast<int>(m_docs.size())) return;
    if (m_task) {
        QMessageBox::information(this, tr("Close"), tr("Wait for the running job to finish or cancel it first."));
        return;
    }
    std::unique_ptr<Document> doc = std::move(m_docs[static_cast<std::size_t>(index)]);
    m_docs.erase(m_docs.begin() + index);
    saveProject(*doc);
    m_playback->setModel(nullptr);
#ifdef SIGDIGGER_HAVE_DVBS2
    m_dvbs2->setModel(nullptr);
#endif
    m_constellation->setModel(nullptr);
    m_measurements->setModel(nullptr);
    m_annotations->setModel(nullptr);
    m_current = -1;
    m_stack->removeWidget(doc->view);
    {
        const QSignalBlocker block(m_tabs);
        m_tabs->removeTab(index);
    }
    delete doc->view;
    delete doc->model;
    onTabChanged(m_tabs->currentIndex());
}

void MainWindow::onTabChanged(int index) {
    m_current = index;
    Document* d = current();
    if (!d) {
        m_signalPanel->clear();
        m_playback->setModel(nullptr);
#ifdef SIGDIGGER_HAVE_DVBS2
        m_dvbs2->setModel(nullptr);
#endif
        syncPlaybackBar();
        m_stack->setCurrentWidget(m_welcome);
        m_constellation->setModel(nullptr);
        m_measurements->setModel(nullptr);
        m_annotations->setModel(nullptr);
        m_report->setText({});
        m_livePanel->setCapture(nullptr, true);
        updateActions();
        updateTitle();
        updateStatus();
        return;
    }
    m_stack->setCurrentWidget(d->view);
    m_playback->setModel(d->model);
    m_livePanel->setCapture(d->live.get(), d->follow);
#ifdef SIGDIGGER_HAVE_DVBS2
    m_dvbs2->setModel(d->model);
#endif
    updateSignalPanel();
    syncPlaybackBar();
    m_constellation->setModel(d->model);
    m_measurements->setModel(d->model);
    m_measurements->setMeasurements(d->measurements);
    m_annotations->setModel(d->model);
    m_report->setText(d->report);
    d->model->setFftSize(m_fftSize);
    d->model->setWindow(static_cast<WindowType>(m_windowType));
    syncToolbar();
    updateActions();
    updateTitle();
    updateStatus();
}

void MainWindow::syncToolbar() {
    SignalModel* m = currentModel();
    if (!m) return;
    m_restoring = true;
    {
        const QSignalBlocker b1(m_dbMin), b2(m_dbMax), b3(m_autoLevels), b4(m_timeModeCombo);
        m_dbMin->setValue(m->dbMin());
        m_dbMax->setValue(m->dbMax());
        m_autoLevels->setChecked(m->autoLevels());
        m_timeModeCombo->setCurrentIndex(static_cast<int>(m->timeMode()));
        m_timeModeGroup->actions()[static_cast<int>(m->timeMode())]->setChecked(true);
    }
    m_restoring = false;
}

void MainWindow::updateTitle() {
    const Document* d = current();
    setWindowTitle(d ? tr("%1 - SigDigger").arg(d->title) : tr("SigDigger"));
}

void MainWindow::updateStatus() {
    updateViewSpan();
    const Document* d = current();
    if (!d) {
        m_statusSignal->clear();
        return;
    }
    const SignalInfo& i = d->model->info();
    QString s = tr("%1  %L2 samples  %3").arg(qs(formatRate(i.sampleRate))).arg(d->model->sampleCount()).arg(qs(formatTime(static_cast<double>(d->model->sampleCount()) / i.sampleRate)));
    if (i.centerFrequency != 0) s += tr("  @ %1").arg(qs(formatFrequency(i.centerFrequency, 6)));
    if (!i.complex) s += tr("  real");
    if (d->bits) s += tr("  %L1 bits").arg(d->bits->size());
    m_statusSignal->setText(s);
}

void MainWindow::updateActions() {
    const Document* d = current();
    const bool has = d != nullptr;
    for (const char* k : {"export", "properties", "close", "selectAll", "selectVisible", "clearSel", "annotate", "goto", "zoomIn",
                          "zoomOut", "zoomFit", "zoomSel", "freqIn", "freqOut", "scrollLeft", "scrollRight", "saveRecipe", "play",
                          "rewind", "stepBack", "stepForward"}) {
        m_act[k]->setEnabled(has);
    }
    m_act["saveRecipe"]->setEnabled(has && !d->recipe.isEmpty());
    const bool bits = has && d->bits && !d->bits->empty();
    m_act["exportBits"]->setEnabled(bits);
    m_act["bitdigger"]->setEnabled(bits);
    m_toolsMenu->setEnabled(true);
}

} // namespace sd

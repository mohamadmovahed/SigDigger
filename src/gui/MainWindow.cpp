// SPDX-License-Identifier: GPL-3.0-or-later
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

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QDateTime>
#include <QSaveFile>
#include <QSettings>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>

namespace sd {

namespace {

QString qs(const std::string& s) {
    return QString::fromStdString(s);
}

constexpr int kMaxRecent = 12;

QString fileFilter() {
    return QObject::tr("Signal files (*.sigmf-meta *.sigmf-data *.wav *.cf32 *.cfile *.fc32 *.cs16 *.ci16 *.sc16 *.cs8 *.ci8 "
                       "*.sc8 *.cu8 *.u8 *.cf64 *.rf32 *.ri16 *.ri8 *.raw *.iq *.bin *.dat);;All files (*)");
}

QJsonArray annotationsToJson(const std::vector<Annotation>& anns) {
    QJsonArray a;
    for (const Annotation& x : anns) {
        a.append(QJsonObject{{"start", QString::number(x.start)},
                             {"length", QString::number(x.length)},
                             {"freqLow", x.freqLow},
                             {"freqHigh", x.freqHigh},
                             {"label", qs(x.label)},
                             {"comment", qs(x.comment)}});
    }
    return a;
}

std::vector<Annotation> annotationsFromJson(const QJsonArray& a) {
    std::vector<Annotation> out;
    for (const auto& v : a) {
        const QJsonObject o = v.toObject();
        Annotation x;
        x.start = o["start"].toString().toULongLong();
        x.length = o["length"].toString().toULongLong();
        x.freqLow = o["freqLow"].toDouble();
        x.freqHigh = o["freqHigh"].toDouble();
        x.label = o["label"].toString().toStdString();
        x.comment = o["comment"].toString().toStdString();
        out.push_back(x);
    }
    return out;
}

QString projectPathFor(const QString& dataPath, bool fallback) {
    if (!fallback) return dataPath + QStringLiteral(".sigdigger");
    const QByteArray hash = QCryptographicHash::hash(QFileInfo(dataPath).absoluteFilePath().toUtf8(), QCryptographicHash::Sha1).toHex();
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/projects/") +
           QFileInfo(dataPath).fileName() + QLatin1Char('-') + QString::fromLatin1(hash.left(12)) + QStringLiteral(".sigdigger");
}

} // namespace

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
    createStatusBar();
    loadSettings();
    updateActions();
    updateTitle();
}

MainWindow::~MainWindow() {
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

// ---- actions, menus, toolbar -----------------------------------------------------------------------

void MainWindow::createActions() {
    auto add = [this](const QString& key, const QString& text, const QKeySequence& shortcut = {}, const QString& icon = {}) {
        auto* a = new QAction(text, this);
        if (!shortcut.isEmpty()) a->setShortcut(shortcut);
        if (!icon.isEmpty()) a->setIcon(lineIcon(icon));
        m_act[key] = a;
        return a;
    };
    connect(add("open", tr("&Open..."), QKeySequence::Open, "open"), &QAction::triggered, this, [this] { openDialog(false); });
    connect(add("openRaw", tr("Open as &Raw Samples..."), QKeySequence(tr("Ctrl+Shift+O"))), &QAction::triggered, this,
            [this] { openDialog(true); });
    connect(add("export", tr("&Save Signal As..."), QKeySequence::Save, "save"), &QAction::triggered, this, &MainWindow::exportSignal);
    connect(add("exportBits", tr("Save &Bits As...")), &QAction::triggered, this, &MainWindow::exportBits);
    connect(add("bitdigger", tr("Open Bits in &BitDigger"), QKeySequence(tr("Ctrl+B")), "bitdigger"), &QAction::triggered, this,
            &MainWindow::openBitsInBitDigger);
    connect(add("properties", tr("Signal &Properties..."), QKeySequence(tr("Ctrl+P")), "info"), &QAction::triggered, this,
            &MainWindow::signalProperties);
    connect(add("close", tr("&Close Tab"), QKeySequence::Close, "close"), &QAction::triggered, this, [this] {
        if (m_current >= 0) closeDocument(m_current);
    });
    connect(add("quit", tr("&Quit"), QKeySequence::Quit), &QAction::triggered, this, &QWidget::close);

    connect(add("selectAll", tr("Select &All"), QKeySequence::SelectAll), &QAction::triggered, this, &MainWindow::selectAll);
    connect(add("selectVisible", tr("Select &Visible Range"), QKeySequence(tr("Ctrl+Shift+A"))), &QAction::triggered, this,
            &MainWindow::selectVisible);
    connect(add("clearSel", tr("&Clear Selection"), QKeySequence(Qt::Key_Escape)), &QAction::triggered, this, &MainWindow::clearSelection);
    connect(add("annotate", tr("&Annotate Selection..."), QKeySequence(tr("Ctrl+M")), "annotation"), &QAction::triggered, this,
            &MainWindow::addAnnotation);
    connect(add("goto", tr("&Go to Time..."), QKeySequence(tr("Ctrl+G")), "goto"), &QAction::triggered, this, &MainWindow::goToTime);

    connect(add("zoomIn", tr("Zoom &In"), QKeySequence::ZoomIn, "zoom-in"), &QAction::triggered, this, [this] {
        if (auto* m = currentModel()) m->zoomTime(0.5, m->viewStart() + m->viewLength() / 2);
    });
    connect(add("zoomOut", tr("Zoom &Out"), QKeySequence::ZoomOut, "zoom-out"), &QAction::triggered, this, [this] {
        if (auto* m = currentModel()) m->zoomTime(2.0, m->viewStart() + m->viewLength() / 2);
    });
    connect(add("zoomFit", tr("Show &Whole Signal"), QKeySequence(tr("Ctrl+0")), "zoom-fit"), &QAction::triggered, this, [this] {
        if (auto* m = currentModel()) {
            m->fitTime();
            m->fitFreq();
        }
    });
    connect(add("zoomSel", tr("Zoom to &Selection"), QKeySequence(tr("Ctrl+E"))), &QAction::triggered, this, &MainWindow::zoomToSelection);
    connect(add("freqIn", tr("Zoom Frequency In"), QKeySequence(tr("Ctrl+Shift+=")))
                , &QAction::triggered, this, [this] {
        if (auto* m = currentModel()) m->zoomFreq(0.5, (m->freqLow() + m->freqHigh()) / 2);
    });
    connect(add("freqOut", tr("Zoom Frequency Out"), QKeySequence(tr("Ctrl+Shift+-"))), &QAction::triggered, this, [this] {
        if (auto* m = currentModel()) m->zoomFreq(2.0, (m->freqLow() + m->freqHigh()) / 2);
    });
    connect(add("scrollLeft", tr("Scroll Back"), QKeySequence(Qt::ALT | Qt::Key_Left)), &QAction::triggered, this, [this] {
        if (auto* m = currentModel()) m->panTime(-0.25 * m->viewLength());
    });
    connect(add("scrollRight", tr("Scroll Forward"), QKeySequence(Qt::ALT | Qt::Key_Right)), &QAction::triggered, this, [this] {
        if (auto* m = currentModel()) m->panTime(0.25 * m->viewLength());
    });

    m_layoutGroup = new QActionGroup(this);
    auto* spec = add("layoutSpectrogram", tr("&Spectrogram (time to the right)"), QKeySequence(tr("Ctrl+1")), "spectrogram");
    auto* wf = add("layoutWaterfall", tr("&Waterfall (time downwards)"), QKeySequence(tr("Ctrl+2")), "waterfall");
    for (QAction* a : {spec, wf}) {
        a->setCheckable(true);
        m_layoutGroup->addAction(a);
    }
    spec->setChecked(true);
    connect(spec, &QAction::triggered, this, [this] { setLayoutMode(SignalView::Layout::Spectrogram); });
    connect(wf, &QAction::triggered, this, [this] { setLayoutMode(SignalView::Layout::Waterfall); });
    auto* showSpec = add("showSpectrum", tr("Show S&pectrum"), QKeySequence(tr("Ctrl+3")), "spectrum");
    showSpec->setCheckable(true);
    showSpec->setChecked(true);
    connect(showSpec, &QAction::toggled, this, [this](bool on) {
        m_showSpectrum = on;
        for (auto& d : m_docs) d->view->setSpectrumVisible(on);
    });
    auto* showTime = add("showTime", tr("Show &Time Plot"), QKeySequence(tr("Ctrl+4")), "time");
    showTime->setCheckable(true);
    showTime->setChecked(true);
    connect(showTime, &QAction::toggled, this, [this](bool on) {
        m_showTime = on;
        for (auto& d : m_docs) d->view->setTimeVisible(on);
    });
    auto* maxHold = add("maxHold", tr("Spectrum &Max Hold"));
    maxHold->setCheckable(true);
    maxHold->setChecked(true);
    connect(maxHold, &QAction::toggled, this, [this](bool on) {
        for (auto& d : m_docs) d->view->spectrum()->setShowMaxHold(on);
    });

    auto* play = add("play", tr("&Play / Pause"), QKeySequence(Qt::Key_Space), "play");
    play->setCheckable(true);
    play->setToolTip(tr("Play: move the visible window through the signal (Space)"));
    connect(play, &QAction::triggered, this, [this] { m_playback->toggle(); });
    connect(add("rewind", tr("Go to &Start"), QKeySequence(Qt::Key_Home), "rewind"), &QAction::triggered, this,
            [this] { m_playback->rewind(); });
    connect(add("stepBack", tr("Previous &Window"), QKeySequence(Qt::Key_PageUp), "step-back"), &QAction::triggered, this,
            [this] { m_playback->stepBack(); });
    connect(add("stepForward", tr("&Next Window"), QKeySequence(Qt::Key_PageDown), "step-forward"), &QAction::triggered, this,
            [this] { m_playback->stepForward(); });
    connect(m_playback, &PlaybackController::playingChanged, this, [this](bool on) {
        m_act["play"]->setChecked(on);
        m_act["play"]->setIcon(lineIcon(on ? "pause" : "play"));
    });
    connect(add("plugins", tr("&Plugins...")), &QAction::triggered, this, &MainWindow::showPlugins);
    connect(add("saveRecipe", tr("&Save Recipe of This Tab..."), {}, "recipe"), &QAction::triggered, this, &MainWindow::saveRecipeOfTab);
    connect(add("recipesFolder", tr("Open Recipes &Folder")), &QAction::triggered, this, [] {
        QDir().mkpath(recipesFolder());
        QDesktopServices::openUrl(QUrl::fromLocalFile(recipesFolder()));
    });
    connect(add("shortcuts", tr("&Mouse and Keyboard")), &QAction::triggered, this, &MainWindow::showShortcuts);
    connect(add("about", tr("&About SigDigger")), &QAction::triggered, this, &MainWindow::about);
}

void MainWindow::createMenus() {
    QMenu* file = menuBar()->addMenu(tr("&File"));
    file->addAction(m_act["open"]);
    file->addAction(m_act["openRaw"]);
    m_recentMenu = file->addMenu(tr("Open &Recent"));
    file->addSeparator();
    file->addAction(m_act["export"]);
    file->addAction(m_act["exportBits"]);
    file->addAction(m_act["bitdigger"]);
    file->addSeparator();
    file->addAction(m_act["properties"]);
    file->addAction(m_act["close"]);
    file->addSeparator();
    file->addAction(m_act["quit"]);

    QMenu* edit = menuBar()->addMenu(tr("&Edit"));
    edit->addAction(m_act["selectAll"]);
    edit->addAction(m_act["selectVisible"]);
    edit->addAction(m_act["clearSel"]);
    edit->addSeparator();
    edit->addAction(m_act["annotate"]);
    edit->addAction(m_act["goto"]);

    QMenu* view = menuBar()->addMenu(tr("&View"));
    view->addAction(m_act["layoutSpectrogram"]);
    view->addAction(m_act["layoutWaterfall"]);
    view->addAction(m_act["showSpectrum"]);
    view->addAction(m_act["showTime"]);
    view->addAction(m_act["maxHold"]);
    view->addSeparator();
    view->addAction(m_act["zoomIn"]);
    view->addAction(m_act["zoomOut"]);
    view->addAction(m_act["zoomSel"]);
    view->addAction(m_act["zoomFit"]);
    view->addAction(m_act["freqIn"]);
    view->addAction(m_act["freqOut"]);
    view->addAction(m_act["scrollLeft"]);
    view->addAction(m_act["scrollRight"]);
    view->addSeparator();
    QMenu* timeMode = view->addMenu(tr("Time &Plot Shows"));
    m_timeModeGroup = new QActionGroup(this);
    const QStringList modes{tr("I and Q"), tr("Magnitude"), tr("Phase"), tr("Instantaneous Frequency")};
    for (int i = 0; i < modes.size(); ++i) {
        QAction* a = timeMode->addAction(modes[i]);
        a->setCheckable(true);
        a->setData(i);
        m_timeModeGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, i] {
            m_timeModeCombo->setCurrentIndex(i);
        });
    }
    QMenu* colors = view->addMenu(tr("&Color Map"));
    m_colorGroup = new QActionGroup(this);
    const QStringList cm = ColorMap::names();
    for (int i = 0; i < cm.size(); ++i) {
        QAction* a = colors->addAction(cm[i]);
        a->setCheckable(true);
        m_colorGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, i] { m_colorCombo->setCurrentIndex(i); });
    }
    QMenu* theme = view->addMenu(tr("T&heme"));
    m_themeGroup = new QActionGroup(this);
    const QStringList themes{tr("System"), tr("Light"), tr("Dark")};
    for (int i = 0; i < 3; ++i) {
        QAction* a = theme->addAction(themes[i]);
        a->setCheckable(true);
        a->setChecked(static_cast<int>(currentThemeMode()) == i);
        m_themeGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, i] {
            applyTheme(static_cast<ThemeMode>(i));
            QSettings().setValue("view/theme", i);
            update();
            for (auto& d : m_docs) d->view->update();
        });
    }
    QMenu* playMenu = menuBar()->addMenu(tr("&Play"));
    playMenu->addAction(m_act["play"]);
    playMenu->addAction(m_act["rewind"]);
    playMenu->addAction(m_act["stepBack"]);
    playMenu->addAction(m_act["stepForward"]);
    m_toolsMenu = menuBar()->addMenu(tr("&Tools"));
    buildToolsMenu();
    QMenu* help = menuBar()->addMenu(tr("&Help"));
    help->addAction(m_act["shortcuts"]);
    help->addAction(m_act["about"]);
    updateRecentMenu();
}

void MainWindow::buildToolsMenu() {
    m_toolsMenu->clear();
    std::map<QString, QMenu*> categories;
    const QStringList order{tr("Edit"), tr("Filter"), tr("Resample"), tr("Analysis"), tr("Demodulation")};
    for (const QString& c : order) categories[c] = nullptr;
    auto menuFor = [&](const QString& name) {
        QMenu*& m = categories[name];
        if (!m) m = new QMenu(name, m_toolsMenu);
        return m;
    };
    for (const auto& t : m_tools->tools()) {
        const ToolInfo info = t->info();
        QMenu* m = menuFor(qs(info.category));
        QAction* a = m->addAction(qs(info.name) + QStringLiteral("..."));
        a->setToolTip(qs(info.description));
        a->setStatusTip(qs(info.description));
        const ITool* tool = t.get();
        connect(a, &QAction::triggered, this, [this, tool] { runTool(tool); });
    }
    for (const QString& c : order) {
        if (categories[c]) m_toolsMenu->addMenu(categories[c]);
    }
    for (auto& [name, m] : categories) {
        if (m && !order.contains(name)) m_toolsMenu->addMenu(m);
    }
    m_toolsMenu->addSeparator();
    m_recipesMenu = m_toolsMenu->addMenu(lineIcon("recipe"), tr("&Recipes"));
    connect(m_recipesMenu, &QMenu::aboutToShow, this, [this] { fillRecipesMenu(m_recipesMenu); });
    fillRecipesMenu(m_recipesMenu);
    m_toolsMenu->addAction(m_act["plugins"]);
}

void MainWindow::fillRecipesMenu(QMenu* menu) {
    menu->clear();
    menu->addAction(m_act["saveRecipe"]);
    menu->addSeparator();
    const auto recipes = listRecipes(recipesFolder());
    if (recipes.isEmpty()) {
        QAction* none = menu->addAction(tr("(no saved recipes)"));
        none->setEnabled(false);
    }
    for (const auto& [name, path] : recipes) {
        QAction* a = menu->addAction(tr("Run \"%1\"").arg(name));
        connect(a, &QAction::triggered, this, [this, path = path] { runSavedRecipe(path); });
    }
    menu->addSeparator();
    menu->addAction(m_act["recipesFolder"]);
}

void MainWindow::createToolBar() {
    QToolBar* tb = addToolBar(tr("Main"));
    tb->setObjectName("mainToolBar");
    tb->setMovable(false);
    tb->setIconSize(QSize(20, 20));
    tb->addAction(m_act["open"]);
    tb->addAction(m_act["export"]);
    tb->addSeparator();
    tb->addAction(m_act["zoomIn"]);
    tb->addAction(m_act["zoomOut"]);
    tb->addAction(m_act["zoomFit"]);
    tb->addSeparator();
    tb->addAction(m_act["layoutSpectrogram"]);
    tb->addAction(m_act["layoutWaterfall"]);
    tb->addAction(m_act["showSpectrum"]);
    tb->addAction(m_act["showTime"]);
    tb->addSeparator();

    auto labeled = [tb](const QString& text, QWidget* w) {
        auto* box = new QWidget(tb);
        auto* l = new QHBoxLayout(box);
        l->setContentsMargins(4, 0, 4, 0);
        l->setSpacing(4);
        l->addWidget(new QLabel(text, box));
        l->addWidget(w);
        tb->addWidget(box);
    };
    m_fftCombo = new QComboBox(tb);
    for (int n = 64; n <= 65536; n *= 2) m_fftCombo->addItem(QString::number(n), n);
    m_fftCombo->setToolTip(tr("FFT size: larger = finer frequency resolution, coarser time resolution"));
    labeled(tr("FFT"), m_fftCombo);
    m_windowCombo = new QComboBox(tb);
    for (const std::string& n : windowNames()) m_windowCombo->addItem(qs(n));
    m_windowCombo->setToolTip(tr("FFT window"));
    labeled(tr("Window"), m_windowCombo);
    m_colorCombo = new QComboBox(tb);
    m_colorCombo->addItems(ColorMap::names());
    labeled(tr("Colors"), m_colorCombo);
    m_dbMin = new QDoubleSpinBox(tb);
    m_dbMax = new QDoubleSpinBox(tb);
    for (QDoubleSpinBox* s : {m_dbMin, m_dbMax}) {
        s->setRange(-250, 100);
        s->setDecimals(0);
        s->setSuffix(tr(" dB"));
        s->setSingleStep(5);
    }
    m_dbMin->setToolTip(tr("Spectrogram color scale: level shown as the lowest color"));
    m_dbMax->setToolTip(tr("Spectrogram color scale: level shown as the highest color"));
    m_autoLevels = new QCheckBox(tr("Auto"), tb);
    m_autoLevels->setToolTip(tr("Set the color scale from what is visible"));
    auto* levels = new QWidget(tb);
    auto* ll = new QHBoxLayout(levels);
    ll->setContentsMargins(4, 0, 4, 0);
    ll->setSpacing(4);
    auto* icon = new QLabel(levels);
    icon->setPixmap(lineIcon("levels").pixmap(18, 18));
    ll->addWidget(icon);
    ll->addWidget(m_dbMin);
    ll->addWidget(m_dbMax);
    ll->addWidget(m_autoLevels);
    tb->addWidget(levels);
    m_timeModeCombo = new QComboBox(tb);
    m_timeModeCombo->addItems({tr("I/Q"), tr("Magnitude"), tr("Phase"), tr("Frequency")});
    labeled(tr("Time plot"), m_timeModeCombo);
    tb->addSeparator();
    auto* toolsButton = new QToolButton(tb);
    toolsButton->setIcon(lineIcon("tools"));
    toolsButton->setText(tr("Tools"));
    toolsButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toolsButton->setMenu(m_toolsMenu);
    toolsButton->setPopupMode(QToolButton::InstantPopup);
    tb->addWidget(toolsButton);
    tb->addAction(m_act["bitdigger"]);

    connect(m_fftCombo, &QComboBox::currentIndexChanged, this, [this] {
        m_fftSize = static_cast<std::size_t>(m_fftCombo->currentData().toInt());
        if (auto* m = currentModel()) m->setFftSize(m_fftSize);
    });
    connect(m_windowCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        m_windowType = i;
        if (auto* m = currentModel()) m->setWindow(static_cast<WindowType>(i));
    });
    connect(m_colorCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        m_colorMap = i;
        if (i >= 0 && i < m_colorGroup->actions().size()) m_colorGroup->actions()[i]->setChecked(true);
        for (auto& d : m_docs) d->model->setColorMap(static_cast<ColorMapType>(i));
    });
    connect(m_timeModeCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (i >= 0 && i < m_timeModeGroup->actions().size()) m_timeModeGroup->actions()[i]->setChecked(true);
        if (auto* m = currentModel()) m->setTimeMode(static_cast<TimeMode>(i));
    });
    auto levelsChanged = [this] {
        if (m_restoring) return;
        if (auto* m = currentModel()) {
            m->setAutoLevels(false);
            m->setLevels(static_cast<float>(m_dbMin->value()), static_cast<float>(m_dbMax->value()));
        }
        const QSignalBlocker b(m_autoLevels);
        m_autoLevels->setChecked(false);
    };
    connect(m_dbMin, &QDoubleSpinBox::valueChanged, this, levelsChanged);
    connect(m_dbMax, &QDoubleSpinBox::valueChanged, this, levelsChanged);
    connect(m_autoLevels, &QCheckBox::toggled, this, [this](bool on) {
        if (auto* m = currentModel()) m->setAutoLevels(on);
    });
}

void MainWindow::createPlaybackBar() {
    addToolBarBreak();
    QToolBar* tb = addToolBar(tr("Playback"));
    tb->setObjectName("playbackToolBar");
    tb->setMovable(false);
    tb->setIconSize(QSize(20, 20));
    tb->addAction(m_act["rewind"]);
    tb->addAction(m_act["stepBack"]);
    tb->addAction(m_act["play"]);
    tb->addAction(m_act["stepForward"]);
    tb->addSeparator();
    auto labeled = [tb](const QString& text, QWidget* w) {
        auto* box = new QWidget(tb);
        box->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        auto* l = new QHBoxLayout(box);
        l->setContentsMargins(4, 0, 4, 0);
        l->setSpacing(4);
        l->addWidget(new QLabel(text, box));
        l->addWidget(w);
        tb->addWidget(box);
    };
    m_windowEdit = new QLineEdit(tb);
    m_windowEdit->setFixedWidth(90);
    m_windowEdit->setToolTip(tr("Length of the visible time window in seconds (100m = 100 ms, 2u = 2 \u00b5s). "
                                "Playback moves this window through the signal."));
    labeled(tr("Window"), m_windowEdit);
    m_speedCombo = new QComboBox(tb);
    m_speedCombo->setEditable(true);
    m_speedCombo->setToolTip(tr("Playback speed as a multiple of real time (type any value, e.g. 0.02 or 250)"));
    for (const char* s : {"0.001", "0.01", "0.1", "0.25", "0.5", "1", "2", "5", "10", "100", "1000"}) {
        m_speedCombo->addItem(QStringLiteral("%1x").arg(QString::fromLatin1(s)));
    }
    m_speedCombo->setCurrentText(QStringLiteral("1x"));
    labeled(tr("Speed"), m_speedCombo);
    m_loopCheck = new QCheckBox(tr("Loop"), tb);
    tb->addWidget(m_loopCheck);
    tb->addSeparator();
    m_playPosition = new QLabel(tb);
    m_playPosition->setMinimumWidth(260);
    tb->addWidget(m_playPosition);

    connect(m_windowEdit, &QLineEdit::editingFinished, this, [this] {
        double s = 0;
        if (parseSI(m_windowEdit->text().toStdString(), s) && s > 0) m_playback->setWindowSeconds(s);
        syncPlaybackBar();
    });
    auto applySpeed = [this] {
        QString t = m_speedCombo->currentText().trimmed();
        if (t.endsWith(QLatin1Char('x'))) t.chop(1);
        double x = 0;
        if (parseSI(t.toStdString(), x) && x > 0) {
            m_playback->setSpeed(x);
            QSettings().setValue("play/speed", x);
        }
    };
    connect(m_speedCombo, &QComboBox::currentTextChanged, this, applySpeed);
    connect(m_loopCheck, &QCheckBox::toggled, this, [this](bool on) { m_playback->setLoop(on); });
    connect(m_playback, &PlaybackController::actualSpeedChanged, this, &MainWindow::syncPlaybackBar);
    const double speed = QSettings().value("play/speed", 1.0).toDouble();
    m_speedCombo->setCurrentText(QString::number(speed, 'g', 6) + QLatin1Char('x'));
    applySpeed();
}

void MainWindow::syncPlaybackBar() {
    SignalModel* m = currentModel();
    if (!m) {
        m_playPosition->clear();
        if (!m_windowEdit->hasFocus()) m_windowEdit->clear();
        return;
    }
    const double fs = m->sampleRate();
    if (!m_windowEdit->hasFocus()) {
        m_windowEdit->setText(QString::fromStdString(formatSI(m->viewLength() / fs, 4)).remove(QLatin1Char(' ')) + QLatin1Char('s'));
    }
    QString actual;
    if (m_playback->isPlaying() && m_playback->actualSpeed() > 0 && m_playback->actualSpeed() < 0.9 * m_playback->speed()) {
        actual = tr("   (playing at %1x: the views cannot draw faster)").arg(m_playback->actualSpeed(), 0, 'g', 2);
    }
    m_playPosition->setText(tr("%1 .. %2 of %3%4")
                                .arg(QString::fromStdString(formatTime(m->viewStart() / fs, 4)),
                                     QString::fromStdString(formatTime(m->viewEnd() / fs, 4)),
                                     QString::fromStdString(formatTime(static_cast<double>(m->sampleCount()) / fs, 4)), actual));
}

void MainWindow::createDocks() {
    auto dock = [this](const QString& title, const QString& name, QWidget* w, Qt::DockWidgetArea area) {
        auto* d = new QDockWidget(title, this);
        d->setObjectName(name);
        d->setWidget(w);
        addDockWidget(area, d);
        return d;
    };
    m_signalPanel = new SignalPanel(this);
    m_signalDock = dock(tr("Signal"), "signalDock", m_signalPanel, Qt::RightDockWidgetArea);
    connect(m_signalPanel, &SignalPanel::infoEdited, this, [this](const SignalInfo& info) { setCurrentSignalInfo(info); });
    connect(m_signalPanel, &SignalPanel::formatRequested, this, &MainWindow::signalProperties);
    m_measurements = new MeasurementPanel(this);
    m_measureDock = dock(tr("Measurements"), "measureDock", m_measurements, Qt::RightDockWidgetArea);
    m_constellation = new ConstellationView(this);
    m_constellationDock = dock(tr("Constellation"), "constellationDock", m_constellation, Qt::RightDockWidgetArea);
    m_annotations = new AnnotationPanel(this);
    m_annotationDock = dock(tr("Annotations"), "annotationDock", m_annotations, Qt::RightDockWidgetArea);
    m_report = new ReportPanel(this);
    m_reportDock = dock(tr("Report"), "reportDock", m_report, Qt::BottomDockWidgetArea);
#ifdef SIGDIGGER_HAVE_DVBS2
    m_dvbs2Panel = new Dvbs2Panel(m_dvbs2, this);
    m_dvbs2Panel->setMeasurementSource([this] { return currentMeasurements(); });
    m_dvbs2Dock = dock(tr("DVB-S2"), "dvbs2Dock", m_dvbs2Panel, Qt::RightDockWidgetArea);
    tabifyDockWidget(m_annotationDock, m_dvbs2Dock);
    m_constellationDock->raise();
#endif
    tabifyDockWidget(m_constellationDock, m_annotationDock);
    m_constellationDock->raise();
    m_reportDock->hide();
    connect(m_annotations, &AnnotationPanel::zoomTo, this, [this](SamplePos a, SamplePos b) {
        if (auto* m = currentModel()) {
            const double len = static_cast<double>(b - a);
            m->setView(static_cast<double>(a) - len * 0.25, len * 1.5);
        }
    });
    connect(m_measurements, &MeasurementPanel::periodsChanged, this, [this](int) {
        if (Document* d = current()) {
            const double r = d->model->cursorRate();
            if (r > 0) d->measurements["cursor_rate"] = r;
            else d->measurements.erase("cursor_rate");
        }
    });
    QMenu* view = nullptr;
    for (QAction* a : menuBar()->actions()) {
        if (a->text() == tr("&View")) view = a->menu();
    }
    if (view) {
        QMenu* panels = view->addMenu(tr("P&anels"));
        for (QDockWidget* d : {m_signalDock, m_measureDock, m_constellationDock, m_annotationDock, m_reportDock}) panels->addAction(d->toggleViewAction());
        m_signalDock->toggleViewAction()->setIcon(lineIcon("info"));
        m_measureDock->toggleViewAction()->setIcon(lineIcon("measure"));
        m_constellationDock->toggleViewAction()->setIcon(lineIcon("constellation"));
        m_annotationDock->toggleViewAction()->setIcon(lineIcon("annotation"));
        m_reportDock->toggleViewAction()->setIcon(lineIcon("report"));
        if (m_dvbs2Dock) {
            panels->addAction(m_dvbs2Dock->toggleViewAction());
            m_dvbs2Dock->toggleViewAction()->setIcon(lineIcon("constellation"));
        }
    }
}

void MainWindow::createStatusBar() {
    m_statusHover = new QLabel(this);
    m_statusSignal = new QLabel(this);
    m_jobProgress = new QProgressBar(this);
    m_jobProgress->setMaximumWidth(220);
    m_jobProgress->setRange(0, 1000);
    m_jobProgress->hide();
    m_jobCancel = new QToolButton(this);
    m_jobCancel->setIcon(lineIcon("close"));
    m_jobCancel->setToolTip(tr("Cancel"));
    m_jobCancel->hide();
    connect(m_jobCancel, &QToolButton::clicked, this, &MainWindow::cancelJob);
    statusBar()->addWidget(m_statusHover, 1);
    statusBar()->addPermanentWidget(m_jobProgress);
    statusBar()->addPermanentWidget(m_jobCancel);
    statusBar()->addPermanentWidget(m_statusSignal);
    m_jobTimer = new QTimer(this);
    m_jobTimer->setInterval(100);
    connect(m_jobTimer, &QTimer::timeout, this, &MainWindow::onJobTick);
}

void MainWindow::loadSettings() {
    QSettings s;
    m_restoring = true;
    restoreGeometry(s.value("window/geometry").toByteArray());
    restoreState(s.value("window/state").toByteArray());
    m_recentFiles = s.value("files/recent").toStringList();
    m_fftSize = static_cast<std::size_t>(s.value("view/fftSize", 1024).toInt());
    m_windowType = std::clamp(s.value("view/window", 4).toInt(), 0, 6);
    m_colorMap = std::clamp(s.value("view/colorMap", 0).toInt(), 0, 5);
    m_layout = s.value("view/layout", 0).toInt() == 1 ? SignalView::Layout::Waterfall : SignalView::Layout::Spectrogram;
    m_fftCombo->setCurrentIndex(std::max(0, m_fftCombo->findData(static_cast<int>(m_fftSize))));
    m_windowCombo->setCurrentIndex(m_windowType);
    m_colorCombo->setCurrentIndex(m_colorMap);
    if (m_colorMap < m_colorGroup->actions().size()) m_colorGroup->actions()[m_colorMap]->setChecked(true);
    m_timeModeGroup->actions()[0]->setChecked(true);
    (m_layout == SignalView::Layout::Waterfall ? m_act["layoutWaterfall"] : m_act["layoutSpectrogram"])->setChecked(true);
    m_act["showSpectrum"]->setChecked(s.value("view/showSpectrum", true).toBool());
    m_act["showTime"]->setChecked(s.value("view/showTime", true).toBool());
    m_restoring = false;
    updateRecentMenu();
}

void MainWindow::saveSettings() const {
    QSettings s;
    s.setValue("window/geometry", saveGeometry());
    s.setValue("window/state", saveState());
    s.setValue("files/recent", m_recentFiles);
    s.setValue("view/fftSize", static_cast<int>(m_fftSize));
    s.setValue("view/window", m_windowType);
    s.setValue("view/colorMap", m_colorMap);
    s.setValue("view/layout", m_layout == SignalView::Layout::Waterfall ? 1 : 0);
    s.setValue("view/showSpectrum", m_showSpectrum);
    s.setValue("view/showTime", m_showTime);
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

// ---- documents ------------------------------------------------------------------------------------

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
    applyDisplaySettings(doc->model);
    doc->view = new SignalView(doc->model, m_stack);
    doc->view->setLayoutMode(m_layout);
    doc->view->setSpectrumVisible(m_showSpectrum);
    doc->view->setTimeVisible(m_showTime);
    doc->view->spectrum()->setShowMaxHold(m_act["maxHold"]->isChecked());
    connect(doc->view, &SignalView::contextMenuRequested, this, &MainWindow::showContextMenu);
    connect(doc->view, &SignalView::hoverText, m_statusHover, &QLabel::setText);
    connect(doc->model, &SignalModel::displayChanged, this, [this, model = doc->model] {
        if (model == currentModel()) syncToolbar();
    });
    connect(doc->model, &SignalModel::viewChanged, this, [this, model = doc->model] {
        if (model == currentModel()) syncPlaybackBar();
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
        updateActions();
        updateTitle();
        updateStatus();
        return;
    }
    m_stack->setCurrentWidget(d->view);
    m_playback->setModel(d->model);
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

// ---- file ----------------------------------------------------------------------------------------------

void MainWindow::openDialog(bool forceRaw) {
    QSettings s;
    const QString dir = s.value("files/lastDir").toString();
    const QString path = QFileDialog::getOpenFileName(this, forceRaw ? tr("Open Raw Samples") : tr("Open Signal"), dir, fileFilter());
    if (path.isEmpty()) return;
    s.setValue("files/lastDir", QFileInfo(path).absolutePath());
    if (!forceRaw) {
        openFile(path);
        return;
    }
    SignalFile f;
    std::string err;
    if (!probeSignalFile(path.toStdString(), f, &err)) {
        // A WAV or SigMF file can still be read as raw samples.
        f = SignalFile{};
        f.path = f.dataPath = path.toStdString();
    }
    f.container = Container::Raw;
    f.dataBytes = ~std::uint64_t{0};
    OpenRawDialog dialog(f, static_cast<std::uint64_t>(QFileInfo(path).size()), this);
    if (dialog.exec() != QDialog::Accepted) return;
    if (openSignal(dialog.result())) {
        saveProject(*current());
        addRecentFile(path);
    }
}

void MainWindow::addRecentFile(const QString& path) {
    m_recentFiles.removeAll(path);
    m_recentFiles.prepend(path);
    while (m_recentFiles.size() > kMaxRecent) m_recentFiles.removeLast();
    updateRecentMenu();
}

void MainWindow::updateRecentMenu() {
    if (!m_recentMenu) return;
    m_recentMenu->clear();
    for (const QString& p : m_recentFiles) {
        QAction* a = m_recentMenu->addAction(QDir::toNativeSeparators(p));
        connect(a, &QAction::triggered, this, [this, p] { openFile(p); });
    }
    m_recentMenu->setEnabled(!m_recentFiles.isEmpty());
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* event) {
    for (const QUrl& url : event->mimeData()->urls()) {
        if (url.isLocalFile()) openFile(url.toLocalFile());
    }
}

bool MainWindow::loadProject(const QString& dataPath, SignalFile& file, std::vector<Annotation>& annotations, QJsonObject& view) {
    for (bool fallback : {false, true}) {
        QFile f(projectPathFor(dataPath, fallback));
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        if (root["app"].toString() != QStringLiteral("SigDigger")) continue;
        const QJsonObject fmt = root["format"].toObject();
        if (file.container == Container::Raw && !fmt.isEmpty()) {
            file.remembered = true;
            file.rateGuessed = false;
            file.frequencyGuessed = false;
            SampleFormat sf;
            if (SampleFormat::parse(fmt["name"].toString().toStdString(), sf)) {
                sf.swapIQ = fmt["swapIQ"].toBool();
                file.format = sf;
                file.info.complex = sf.complex;
            }
            file.info.sampleRate = fmt["sampleRate"].toDouble(file.info.sampleRate);
            file.info.centerFrequency = fmt["centerFrequency"].toDouble(file.info.centerFrequency);
            file.headerBytes = fmt["headerBytes"].toString().toULongLong();
        }
        const QJsonObject info = root["info"].toObject();
        if (file.container != Container::Raw && !info.isEmpty()) {
            file.info.sampleRate = info["sampleRate"].toDouble(file.info.sampleRate);
            file.info.centerFrequency = info["centerFrequency"].toDouble(file.info.centerFrequency);
            file.remembered = true;
        }
        annotations = annotationsFromJson(root["annotations"].toArray());
        view = root["view"].toObject();
        return true;
    }
    return false;
}

void MainWindow::saveProject(Document& doc) {
    if (doc.filePath.isEmpty()) return;
    const bool raw = doc.file.container == Container::Raw;
    if (!raw && doc.model->annotations().empty() && !doc.infoEdited) return; // nothing to remember
    QJsonObject root{{"app", "SigDigger"}, {"version", 1}};
    if (!raw && doc.infoEdited) {
        // SigMF / WAV: the header's rate and frequency, overridden by hand.
        root["info"] = QJsonObject{{"sampleRate", doc.model->info().sampleRate},
                                   {"centerFrequency", doc.model->info().centerFrequency}};
    }
    if (raw) {
        root["format"] = QJsonObject{{"name", qs(doc.file.format.name())},
                                     {"swapIQ", doc.file.format.swapIQ},
                                     {"sampleRate", doc.model->info().sampleRate},
                                     {"centerFrequency", doc.model->info().centerFrequency},
                                     {"headerBytes", QString::number(doc.file.headerBytes)}};
    }
    root["annotations"] = annotationsToJson(doc.model->annotations());
    const QByteArray bytes = QJsonDocument(root).toJson();
    for (bool fallback : {false, true}) {
        const QString path = projectPathFor(doc.filePath, fallback);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QSaveFile f(path);
        if (f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit()) return;
    }
}

void MainWindow::exportSignal() {
    Document* d = current();
    if (!d) return;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Save Signal As"));
    auto* form = new QFormLayout;
    auto* container = new QComboBox(&dialog);
    container->addItems({tr("SigMF (.sigmf-data + .sigmf-meta)"), tr("WAV (I/Q as stereo)"), tr("Raw samples")});
    auto* format = new QComboBox(&dialog);
    const auto formats = standardFormats();
    for (std::size_t i = 0; i < formats.size(); ++i) {
        if (formats[i].complex != d->model->info().complex) continue;
        format->addItem(qs(formats[i].description()), static_cast<int>(i));
    }
    auto* whole = new QRadioButton(tr("Whole signal"), &dialog);
    auto* sel = new QRadioButton(tr("Selection"), &dialog);
    sel->setEnabled(d->model->hasSelection());
    (d->model->hasSelection() ? sel : whole)->setChecked(true);
    auto* range = new QHBoxLayout;
    range->addWidget(whole);
    range->addWidget(sel);
    form->addRow(tr("Container:"), container);
    form->addRow(tr("Sample format:"), format);
    form->addRow(tr("Range:"), range);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto* layout = new QVBoxLayout(&dialog);
    layout->addLayout(form);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    const int c = container->currentIndex();
    const ExportContainer ec = c == 0 ? ExportContainer::SigMF : c == 1 ? ExportContainer::Wav : ExportContainer::Raw;
    const SampleFormat sf = formats[static_cast<std::size_t>(format->currentData().toInt())];
    const QString ext = c == 0 ? QStringLiteral(".sigmf-meta") : c == 1 ? QStringLiteral(".wav") : QLatin1Char('.') + qs(sf.name());
    QSettings s;
    QString suggested = s.value("files/lastDir").toString() + QLatin1Char('/') + QFileInfo(d->title).completeBaseName() + ext;
    const QString path = QFileDialog::getSaveFileName(this, tr("Save Signal As"), suggested);
    if (path.isEmpty()) return;
    const SamplePos a = sel->isChecked() ? d->model->selectionStart() : 0;
    const SamplePos b = sel->isChecked() ? d->model->selectionEnd() : d->model->sampleCount();
    auto task = std::make_shared<Task>();
    task->label = tr("Saving %1").arg(QFileInfo(path).fileName());
    auto src = d->source;
    const SignalInfo info = d->model->info();
    const auto anns = d->model->annotations();
    auto err = std::make_shared<std::string>();
    auto ok = std::make_shared<bool>(false);
    Task* t = task.get();
    task->work = [=] { *ok = sd::exportSignal(*src, a, b, info, anns, path.toStdString(), ec, sf, t->control.get(), err.get()); };
    task->done = [this, ok, err, path] {
        if (!*ok) QMessageBox::warning(this, tr("Save"), qs(*err));
        else statusBar()->showMessage(tr("Saved %1").arg(QDir::toNativeSeparators(path)), 5000);
    };
    startTask(task);
}

bool MainWindow::writeBits(const QString& path, int rowBits, QString* error) {
    const Document* d = current();
    if (!d || !d->bits || d->bits->empty()) {
        if (error) *error = tr("This tab has no demodulated bits.");
        return false;
    }
    std::string err;
    if (!sd::exportBits(*d->bits, path.toStdString(), &err)) {
        if (error) *error = qs(err);
        return false;
    }
    // A BitDigger view file, so the bits open with a useful row width.
    if (rowBits > 0) {
        const QJsonObject root{{"app", "BitDigger"}, {"version", 1}, {"bookmarks", QJsonArray{}}, {"fields", QJsonArray{}},
                               {"view", QJsonObject{{"rowBits", rowBits}}}};
        QSaveFile f(path + QStringLiteral(".bitdigger"));
        if (f.open(QIODevice::WriteOnly)) {
            f.write(QJsonDocument(root).toJson());
            f.commit();
        }
    }
    return true;
}

void MainWindow::exportBits() {
    Document* d = current();
    if (!d || !d->bits) return;
    QSettings s;
    const QString suggested = s.value("files/lastDir").toString() + QLatin1Char('/') + QFileInfo(d->title).completeBaseName() + QStringLiteral(".bits");
    const QString path = QFileDialog::getSaveFileName(this, tr("Save Bits As"), suggested, tr("Bit files (*.bits *.bin);;All files (*)"));
    if (path.isEmpty()) return;
    QString err;
    if (!writeBits(path, s.value("bitdigger/rowBits", 128).toInt(), &err)) QMessageBox::warning(this, tr("Save Bits"), err);
    else statusBar()->showMessage(tr("Saved %L1 bits to %2").arg(d->bits->size()).arg(QDir::toNativeSeparators(path)), 5000);
}

QString MainWindow::findBitDigger(bool ask) {
    QSettings s;
    const QString saved = s.value("bitdigger/path").toString();
    if (!saved.isEmpty() && QFileInfo(saved).isExecutable()) return saved;
    const QString appDir = QCoreApplication::applicationDirPath();
#ifdef Q_OS_WIN
    const QString exe = QStringLiteral("BitDigger.exe");
    const QStringList candidates{appDir + "/" + exe, appDir + "/../../BitDigger/bin/" + exe,
                                 qEnvironmentVariable("ProgramFiles") + "/BitDigger/bin/" + exe,
                                 qEnvironmentVariable("LOCALAPPDATA") + "/Programs/BitDigger/bin/" + exe};
#else
    const QString exe = QStringLiteral("BitDigger");
    const QStringList candidates{appDir + "/" + exe, appDir + "/../../../BitDigger/build/release/src/app/" + exe,
                                 "/usr/local/bin/" + exe, "/opt/BitDigger/bin/" + exe, QDir::homePath() + "/.local/bin/" + exe};
#endif
    for (const QString& c : candidates) {
        if (QFileInfo(c).isExecutable()) return QFileInfo(c).absoluteFilePath();
    }
    const QString onPath = QStandardPaths::findExecutable(QStringLiteral("BitDigger"));
    if (!onPath.isEmpty()) return onPath;
    if (!ask) return {};
    if (QMessageBox::question(this, tr("BitDigger"),
                              tr("BitDigger was not found. Locate its executable?\n\nBitDigger is the bit-level analyzer "
                                 "that pairs with SigDigger (github.com/mohamadmovahed/BitDigger).")) != QMessageBox::Yes) {
        return {};
    }
    const QString path = QFileDialog::getOpenFileName(this, tr("Locate BitDigger"), QString(), tr("BitDigger (%1)").arg(exe));
    if (!path.isEmpty()) s.setValue("bitdigger/path", path);
    return path;
}

void MainWindow::openBitsInBitDigger() {
    Document* d = current();
    if (!d || !d->bits || d->bits->empty()) return;
    QSettings s;
    bool ok = false;
    const int rowBits = QInputDialog::getInt(this, tr("Open Bits in BitDigger"),
                                             tr("%L1 demodulated bits. Row width in BitDigger (bits):").arg(d->bits->size()),
                                             s.value("bitdigger/rowBits", 128).toInt(), 1, 1 << 20, 1, &ok);
    if (!ok) return;
    s.setValue("bitdigger/rowBits", rowBits);
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/SigDigger");
    QDir().mkpath(dir);
    QString base = QFileInfo(d->title).completeBaseName();
    base.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]+")), QStringLiteral("_"));
    const QString path = dir + QLatin1Char('/') + base + QStringLiteral("-") +
                         QString::number(QDateTime::currentMSecsSinceEpoch()) + QStringLiteral(".bits");
    QString err;
    if (!writeBits(path, rowBits, &err)) {
        QMessageBox::warning(this, tr("BitDigger"), err);
        return;
    }
    const QString exe = findBitDigger(true);
    if (exe.isEmpty() || !QProcess::startDetached(exe, {path})) {
        QMessageBox::information(this, tr("BitDigger"),
                                 tr("The bits were saved to\n%1\nOpen that file in BitDigger.").arg(QDir::toNativeSeparators(path)));
        return;
    }
    statusBar()->showMessage(tr("Opened %L1 bits in BitDigger").arg(d->bits->size()), 5000);
}

void MainWindow::signalProperties() {
    Document* d = current();
    if (!d) return;
    if (!d->filePath.isEmpty() && d->file.container == Container::Raw) {
        SignalFile f = d->file;
        f.info = d->model->info();
        OpenRawDialog dialog(f, static_cast<std::uint64_t>(QFileInfo(d->filePath).size()), this);
        dialog.setWindowTitle(tr("Signal Properties"));
        if (dialog.exec() != QDialog::Accepted) return;
        const SignalFile nf = dialog.result();
        if (nf.format == d->file.format && nf.headerBytes == d->file.headerBytes) {
            const SignalInfo info = nf.info;
            d->file = nf;
            d->file.info = d->model->info();
            setSignalInfo(*d, info);
            return;
        } else {
            // The samples are read differently: reopen in place.
            std::string err;
            auto src = openSignalFile(nf, &err);
            if (!src) {
                QMessageBox::warning(this, tr("Signal Properties"), qs(err));
                return;
            }
            const auto anns = d->model->annotations();
            const int index = m_current;
            m_playback->setModel(nullptr);
#ifdef SIGDIGGER_HAVE_DVBS2
            m_dvbs2->setModel(nullptr);
#endif
            m_stack->removeWidget(d->view);
            m_constellation->setModel(nullptr);
            m_measurements->setModel(nullptr);
            m_annotations->setModel(nullptr);
            delete d->view;
            delete d->model;
            d->source = src;
            d->file = nf;
            d->model = new SignalModel(src, nf.info);
            d->model->setAnnotations(anns);
            applyDisplaySettings(d->model);
            d->view = new SignalView(d->model, m_stack);
            d->view->setLayoutMode(m_layout);
            d->view->setSpectrumVisible(m_showSpectrum);
            d->view->setTimeVisible(m_showTime);
            connect(d->view, &SignalView::contextMenuRequested, this, &MainWindow::showContextMenu);
            connect(d->view, &SignalView::hoverText, m_statusHover, &QLabel::setText);
            m_stack->addWidget(d->view);
            onTabChanged(index);
        }
        saveProject(*d);
        updateStatus();
        return;
    }
    // Derived signal or self-describing file: sample rate and center frequency only.
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Signal Properties"));
    auto* form = new QFormLayout;
    auto* rate = new QLineEdit(QString::fromStdString(formatSI(d->model->info().sampleRate, 9)).remove(QLatin1Char(' ')), &dialog);
    auto* center = new QLineEdit(QString::fromStdString(formatSI(d->model->info().centerFrequency, 9)).remove(QLatin1Char(' ')), &dialog);
    form->addRow(tr("Sample rate:"), rate);
    form->addRow(tr("Center frequency:"), center);
    form->addRow(tr("Origin:"), new QLabel(d->origin, &dialog));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    auto* layout = new QVBoxLayout(&dialog);
    layout->addLayout(form);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    SignalInfo info = d->model->info();
    double r = 0, c = 0;
    if (parseSI(rate->text().toStdString(), r) && r > 0) info.sampleRate = r;
    if (parseSI(center->text().toStdString(), c)) info.centerFrequency = c;
    setSignalInfo(*d, info);
}

void MainWindow::setCurrentSignalInfo(const SignalInfo& info) {
    if (Document* d = current()) setSignalInfo(*d, info);
}

void MainWindow::setSignalInfo(Document& d, const SignalInfo& info) {
    const SignalInfo old = d.model->info();
    if (info.sampleRate <= 0) return;
    const double ratio = info.sampleRate / old.sampleRate;
    if (ratio != 1.0) {
        // Everything measured in Hz on this signal scales with the sample rate (the samples stay the same).
        std::vector<Annotation> anns = d.model->annotations();
        for (Annotation& a : anns) {
            a.freqLow *= ratio;
            a.freqHigh *= ratio;
        }
        d.model->setAnnotations(anns);
        for (auto& [key, value] : d.measurements) {
            if (key == "symbol_rate" || key == "carrier" || key == "bandwidth" || key == "cursor_rate") value *= ratio;
        }
    }
    d.model->setInfo(info);
    d.file.info = info;
    if (!d.filePath.isEmpty()) {
        d.infoEdited = true;
        saveProject(d);
    }
    if (&d == current()) {
        m_measurements->setMeasurements(d.measurements);
        updateSignalPanel();
        syncPlaybackBar();
    }
    updateStatus();
    statusBar()->showMessage(tr("Sample rate %1, center frequency %2")
                                 .arg(qs(formatRate(info.sampleRate)), qs(formatFrequency(info.centerFrequency, 6))),
                             4000);
}

void MainWindow::updateSignalPanel() {
    const Document* d = current();
    if (!d) {
        m_signalPanel->clear();
        return;
    }
    QString kind;
    if (d->filePath.isEmpty()) {
        kind = tr("Tool output: %1").arg(d->origin.toHtmlEscaped());
    } else {
        switch (d->file.container) {
        case Container::SigMF: kind = tr("SigMF recording"); break;
        case Container::Wav: kind = tr("WAV file"); break;
        case Container::Raw: kind = tr("Raw samples"); break;
        }
        kind += QStringLiteral(", ") + qs(d->file.format.description()).toHtmlEscaped();
        if (d->infoEdited) kind += tr("<br><span style='color:gray'>Rate / frequency set by hand (remembered)</span>");
    }
    const SignalInfo& i = d->model->info();
    const QString details = tr("%1<br>%L2 samples, %3%4")
                                .arg(kind)
                                .arg(d->model->sampleCount())
                                .arg(qs(formatTime(static_cast<double>(d->model->sampleCount()) / i.sampleRate)))
                                .arg(i.complex ? QString() : tr(", real-valued"));
    m_signalPanel->setSignal(d->title, details, i, !d->filePath.isEmpty() && d->file.container == Container::Raw);
}

// ---- edit / view -------------------------------------------------------------------------------------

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

void MainWindow::showContextMenu(const QPoint& globalPos) {
    SignalModel* m = currentModel();
    if (!m) return;
    QMenu menu(this);
    menu.addAction(m_act["zoomSel"]);
    menu.addAction(m_act["zoomFit"]);
    menu.addAction(m_act["clearSel"]);
    menu.addAction(m_act["annotate"]);
    menu.addSeparator();
    auto addTool = [&](const char* id, const QString& text, bool enabled = true) {
        QAction* a = menu.addAction(text);
        a->setEnabled(enabled && m_tools->find(id));
        connect(a, &QAction::triggered, this, [this, id] { runToolById(QString::fromLatin1(id)); });
    };
    addTool("edit.crop", tr("Crop to Selection..."), m->hasSelection());
    addTool("filter.channel", tr("Extract Channel (Selected Band)..."), m->hasBand());
    addTool("filter.bandpass", tr("Band-Pass Filter..."), m->hasBand());
    addTool("edit.shift", tr("Move Band Center to 0 Hz..."), m->hasBand());
    menu.addSeparator();
    addTool("analysis.params", tr("Signal Parameters..."));
    addTool("analysis.symbolrate", tr("Estimate Symbol Rate..."));
    addTool("analysis.modulation", tr("Estimate Modulation..."));
    addTool("analysis.carrier", tr("Carrier Analysis..."));
    addTool("analysis.bursts", tr("Detect Bursts..."));
    menu.addSeparator();
    menu.addMenu(m_toolsMenu);
    menu.exec(globalPos);
}

void MainWindow::showShortcuts() {
    QMessageBox::information(
        this, tr("Mouse and Keyboard"),
        tr("<table cellspacing=4>"
           "<tr><td><b>Drag</b></td><td>select a time range</td></tr>"
           "<tr><td><b>Shift + drag</b></td><td>select a time range and a frequency band (box) in the spectrogram</td></tr>"
           "<tr><td><b>Ctrl + drag</b>, drag in the spectrum or on the frequency axis</td><td>select a frequency band</td></tr>"
           "<tr><td><b>Wheel</b></td><td>zoom time around the mouse</td></tr>"
           "<tr><td><b>Ctrl + wheel</b></td><td>zoom frequency</td></tr>"
           "<tr><td><b>Shift + wheel</b></td><td>scroll in time</td></tr>"
           "<tr><td><b>Middle drag</b></td><td>pan time and frequency</td></tr>"
           "<tr><td><b>Double click</b></td><td>clear the selection (on an annotation: select it)</td></tr>"
           "<tr><td><b>Right click</b></td><td>tools for the selection</td></tr>"
           "<tr><td><b>Ctrl+E</b></td><td>zoom to the selection</td></tr>"
           "<tr><td><b>Ctrl+0</b></td><td>show the whole signal</td></tr>"
           "<tr><td><b>Ctrl+1 / Ctrl+2</b></td><td>spectrogram / waterfall layout</td></tr>"
           "<tr><td><b>Alt+Left / Alt+Right</b></td><td>scroll back / forward</td></tr>"
           "<tr><td><b>Ctrl+B</b></td><td>open the demodulated bits in BitDigger</td></tr>"
           "</table><p>Period cursors (Measurements panel) divide the selection into N parts: line them up with "
           "symbol boundaries to read the symbol rate.</p>"));
}

void MainWindow::about() {
    QMessageBox::about(this, tr("About SigDigger"),
                       tr("<h3>SigDigger %1</h3><p>IQ signal analyzer: spectrum, waterfall, spectrogram and time views, "
                          "filtering, resampling, blind symbol rate and modulation estimation, demodulation to bits for "
                          "BitDigger.</p><p>GPL-3.0-or-later</p>")
                           .arg(QCoreApplication::applicationVersion()));
}

// ---- tools ---------------------------------------------------------------------------------------------

ToolInput MainWindow::makeInput(const Document& d) const {
    ToolInput in{*d.source, d.model->info(), 0, d.model->sampleCount(), d.model->hasBand(), d.model->bandLow(), d.model->bandHigh(),
                 d.measurements};
    const double r = d.model->cursorRate();
    if (r > 0) in.measurements["cursor_rate"] = r;
    else in.measurements.erase("cursor_rate");
    return in;
}

void MainWindow::runToolById(const QString& id) {
    if (const ITool* t = m_tools->find(id.toStdString())) runTool(t);
}

void MainWindow::runTool(const ITool* tool) {
    Document* d = current();
    if (!d) {
        QMessageBox::information(this, tr("Tools"), tr("Open a signal first."));
        return;
    }
    if (jobRunning()) {
        QMessageBox::information(this, tr("Tools"), tr("Another job is running."));
        return;
    }
    const ToolInput in = makeInput(*d);
    const auto viewStart = static_cast<SamplePos>(std::max(0.0, std::floor(d->model->viewStart())));
    const auto viewEnd = static_cast<SamplePos>(std::min(static_cast<double>(d->model->sampleCount()), std::ceil(d->model->viewEnd())));
    ToolDialog dialog(*tool, in, d->model->selectionStart(), d->model->selectionEnd(), this, viewStart, viewEnd);
    if (dialog.exec() != QDialog::Accepted) return;
    SamplePos begin = 0, end = 0;
    dialog.range(begin, end);
    if (begin == 0 && end == d->model->sampleCount()) end = 0; // whole signal
    runToolOnRange(*tool, dialog.values(), begin, end);
}

bool MainWindow::runToolWith(const ITool& tool, const ParamValues& values, bool selectionOnly) {
    Document* d = current();
    if (!d) return false;
    if (selectionOnly && d->model->hasSelection()) {
        return runToolOnRange(tool, values, d->model->selectionStart(), d->model->selectionEnd());
    }
    return runToolOnRange(tool, values, 0, 0);
}

bool MainWindow::runToolOnRange(const ITool& tool, const ParamValues& values, SamplePos begin, SamplePos end) {
    Document* d = current();
    if (!d || jobRunning()) return false;
    m_playback->pause();
    ToolInput in = makeInput(*d);
    const bool part = end > begin;
    if (part) {
        in.begin = std::min<SamplePos>(begin, d->model->sampleCount());
        in.end = std::min<SamplePos>(end, d->model->sampleCount());
    }
    const QJsonObject step = recipeStep(tool, values, in, part);
    auto task = std::make_shared<Task>();
    task->label = qs(tool.info().name);
    auto src = d->source;
    auto writer = std::make_shared<SignalWriter>();
    auto out = std::make_shared<ToolOutput>(ToolOutput{*writer, in.info, {}, {}, {}, 0, {}, {}, {}});
    auto samples = std::make_shared<std::shared_ptr<const SignalSource>>();
    const ITool* toolPtr = &tool;
    Task* t = task.get();
    // The input refers to the source by reference: keep it alive in the closure.
    task->work = [=]() {
        ToolInput input{*src, in.info, in.begin, in.end, in.hasBand, in.bandLow, in.bandHigh, in.measurements};
        toolPtr->run(input, values, *out, *t->control);
        if (!t->control->cancelled() && writer->sampleCount() > 0) *samples = writer->finish(toolPtr->info().name);
    };
    Document* source = d;
    task->done = [this, source, step, samples, out, name = qs(tool.info().name)] { toolFinished(source, name, step, *samples, *out); };
    return startTask(task);
}

void MainWindow::toolFinished(Document* source, const QString& toolName, const QJsonObject& step,
                              std::shared_ptr<const SignalSource> samples, const ToolOutput& out) {
    // The source tab may have been closed meanwhile (not possible while a job runs, but be safe).
    bool alive = false;
    for (auto& d : m_docs) alive = alive || d.get() == source;
    if (!alive) return;
    for (const auto& [k, v] : out.measurements) source->measurements[k] = v;
    if (!out.annotations.empty()) source->model->addAnnotations(out.annotations);
    QString heading = QStringLiteral("== %1 ==\n").arg(toolName);
    if (samples) {
        QJsonArray recipe = source->recipe;
        recipe.append(step);
        const QString title = out.outputName.empty() ? toolName : qs(out.outputName);
        const int index = addDerivedDocument(samples, out.info, title, tr("%1 of %2").arg(toolName, source->title), recipe);
        Document* d = m_docs[static_cast<std::size_t>(index)].get();
        if (!out.bits.empty()) {
            d->bits = std::make_shared<BitBuffer>(out.bits);
            d->bitsPerSymbol = out.bitsPerSymbol;
        }
        if (!out.constellation.empty()) d->model->setConstellation(out.constellation);
        if (out.measurements.count("symbol_rate")) d->measurements["symbol_rate"] = out.measurements.at("symbol_rate");
        if (!out.report.empty()) {
            d->report = heading + qs(out.report);
            source->report += heading + qs(out.report) + QLatin1Char('\n');
        }
        setCurrentDocument(index);
        onTabChanged(index); // refresh the panels with the new tab's report and measurements
        if (!out.report.empty()) {
            m_reportDock->show();
            m_reportDock->raise();
        }
    } else {
        // Analysis steps are part of the tab's flow too: replaying the recipe repeats them (and their reports).
        source->recipe.append(step);
        if (!out.constellation.empty()) source->model->setConstellation(out.constellation);
        if (!out.report.empty()) source->report += heading + qs(out.report) + QLatin1Char('\n');
        if (source == current()) {
            m_report->setText(source->report);
            m_measurements->setMeasurements(source->measurements);
        }
        if (!out.report.empty()) {
            m_reportDock->show();
            m_reportDock->raise();
        }
        if (!out.constellation.empty()) {
            m_constellationDock->show();
            m_constellationDock->raise();
        }
        if (out.report.empty() && out.annotations.empty()) {
            statusBar()->showMessage(tr("%1: no output").arg(toolName), 4000);
        }
    }
    updateActions();
    updateStatus();
}

void MainWindow::showPlugins() {
    QString text = m_tools->messages().isEmpty() ? tr("No plugin libraries were found.") : m_tools->messages().join(QLatin1Char('\n'));
    text += tr("\n\nPlugin folders:\n") + ToolRegistry::defaultPluginFolders().join(QLatin1Char('\n'));
    QMessageBox::information(this, tr("Plugins"), text);
}

void MainWindow::saveRecipeOfTab() {
    Document* d = current();
    if (!d || d->recipe.isEmpty()) {
        QMessageBox::information(this, tr("Save Recipe"), tr("This tab was not made by tools, so there is no recipe to save."));
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Save Recipe"),
                                               tr("Steps:\n%1\n\nRecipe name:").arg(describeRecipe(d->recipe).join(QLatin1Char('\n'))),
                                               QLineEdit::Normal, d->title, &ok);
    if (!ok || name.trimmed().isEmpty()) return;
    QString err;
    if (!saveRecipe(recipesFolder(), name.trimmed(), d->recipe, &err)) QMessageBox::warning(this, tr("Save Recipe"), err);
    else statusBar()->showMessage(tr("Recipe \"%1\" saved").arg(name.trimmed()), 4000);
}

void MainWindow::runSavedRecipe(const QString& path) {
    QString err;
    const QJsonArray steps = loadRecipe(path, &err);
    if (steps.isEmpty()) {
        QMessageBox::warning(this, tr("Run Recipe"), err.isEmpty() ? tr("The recipe is empty.") : err);
        return;
    }
    if (!current()) {
        QMessageBox::information(this, tr("Run Recipe"), tr("Open a signal first."));
        return;
    }
    if (QMessageBox::question(this, tr("Run Recipe"),
                              tr("Run these steps on \"%1\"?\n\n%2").arg(current()->title, describeRecipe(steps).join(QLatin1Char('\n')))) !=
        QMessageBox::Yes) {
        return;
    }
    runRecipeSteps(steps, QFileInfo(path).completeBaseName());
}

bool MainWindow::runRecipeSteps(const QJsonArray& steps, const QString& name) {
    Document* d = current();
    if (!d || jobRunning()) return false;
    const QString problem = checkRecipe(*m_tools, steps);
    if (!problem.isEmpty()) {
        QMessageBox::warning(this, tr("Run Recipe"), problem);
        return false;
    }
    auto task = std::make_shared<Task>();
    task->label = tr("Recipe %1").arg(name);
    auto src = d->source;
    const SignalInfo info = d->model->info();
    const auto meas = d->measurements;
    auto result = std::make_shared<RecipeResult>();
    Task* t = task.get();
    const ToolRegistry* tools = m_tools.get();
    task->work = [=] { *result = runRecipe(*tools, steps, src, info, meas, *t->control); };
    Document* source = d;
    task->done = [this, result, source, steps, name] {
        bool alive = false;
        for (auto& doc : m_docs) alive = alive || doc.get() == source;
        if (!alive) return;
        if (!result->error.empty()) {
            QMessageBox::warning(this, tr("Run Recipe"), qs(result->error));
            return;
        }
        if (result->samples) {
            QJsonArray recipe = source->recipe;
            for (const auto& s : steps) recipe.append(s);
            const int index = addDerivedDocument(result->samples, result->info, name, tr("Recipe %1 on %2").arg(name, source->title), recipe);
            Document* doc = m_docs[static_cast<std::size_t>(index)].get();
            doc->bits = result->bits;
            doc->bitsPerSymbol = result->bitsPerSymbol;
            doc->report = qs(result->report);
            doc->measurements = result->measurements;
            if (!result->constellation.empty()) doc->model->setConstellation(result->constellation);
            setCurrentDocument(index);
            onTabChanged(index);
        } else {
            source->report += qs(result->report);
            for (const auto& [k, v] : result->measurements) source->measurements[k] = v;
            if (source == current()) m_report->setText(source->report);
        }
        if (!result->report.empty()) {
            m_reportDock->show();
            m_reportDock->raise();
        }
        updateActions();
        updateStatus();
    };
    return startTask(task);
}

// ---- jobs ---------------------------------------------------------------------------------------------

bool MainWindow::jobRunning() const {
    return m_task != nullptr;
}

bool MainWindow::startTask(std::shared_ptr<Task> task) {
    if (m_task) return false;
    m_task = task;
    m_jobProgress->setValue(0);
    m_jobProgress->setFormat(task->label + QStringLiteral(" %p%"));
    m_jobProgress->show();
    m_jobCancel->show();
    Task* t = task.get();
    m_jobThread = std::thread([t] {
        try {
            t->work();
        } catch (const std::exception& e) {
            t->error = e.what();
        } catch (...) {
            t->error = "unknown error";
        }
        t->finished = true;
    });
    m_jobTimer->start();
    return true;
}

void MainWindow::onJobTick() {
    if (!m_task) {
        m_jobTimer->stop();
        return;
    }
    m_jobProgress->setValue(static_cast<int>(m_task->control->fraction() * 1000));
    if (!m_task->finished) return;
    m_jobTimer->stop();
    m_jobThread.join();
    std::shared_ptr<Task> task = std::move(m_task);
    m_task.reset();
    m_jobProgress->hide();
    m_jobCancel->hide();
    if (task->control->cancelled()) {
        statusBar()->showMessage(tr("%1 cancelled").arg(task->label), 4000);
        return;
    }
    if (!task->error.empty()) {
        QMessageBox::warning(this, task->label, tr("Failed: %1").arg(qs(task->error)));
        return;
    }
    if (task->done) task->done();
}

void MainWindow::cancelJob() {
    if (m_task) m_task->control->cancel();
}

bool MainWindow::waitForJob(int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (m_task && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        if (m_task && m_task->finished) onJobTick();
    }
    return !m_task;
}

} // namespace sd

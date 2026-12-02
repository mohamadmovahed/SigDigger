// SPDX-License-Identifier: GPL-3.0-or-later
// Main window: actions, menus, toolbars, docks, settings, help.
#include "gui/MainWindow.h"

#include "core/Paths.h"
#include "core/Units.h"
#include "gui/ConsolePanel.h"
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
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QProgressBar>
#include <QSettings>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>

#include <cmath>

#include "gui/MainWindowUtil.h"

namespace sd {

using namespace mainwindow;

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
    connect(add("live", tr("Open &Live SDR..."), QKeySequence(tr("Ctrl+L")), "antenna"), &QAction::triggered, this,
            &MainWindow::openLiveDialog);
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
        SpectrumSettings st = m_spectrumSettings;
        st.maxHold = on;
        setSpectrumSettings(st);
    });
    auto* minHold = add("minHold", tr("Spectrum Mi&n Hold"));
    minHold->setCheckable(true);
    connect(minHold, &QAction::toggled, this, [this](bool on) {
        SpectrumSettings st = m_spectrumSettings;
        st.minHold = on;
        setSpectrumSettings(st);
    });
    auto* average = add("average", tr("Spectrum &Average"));
    average->setCheckable(true);
    average->setChecked(true);
    connect(average, &QAction::toggled, this, [this](bool on) {
        SpectrumSettings st = m_spectrumSettings;
        st.average = on;
        setSpectrumSettings(st);
    });
    auto* autoScale = add("spectrumAuto", tr("Spectrum Automatic &Scale"));
    autoScale->setCheckable(true);
    autoScale->setChecked(true);
    autoScale->setToolTip(tr("Vertical axis of the spectrum from the data (off: drag / wheel over its dB axis, or set it "
                             "in the spectrum's settings button)"));
    connect(autoScale, &QAction::toggled, this, [this](bool on) {
        SpectrumSettings st = m_spectrumSettings;
        st.autoRange = on;
        if (!on) {
            if (SignalView* v = currentView()) {
                st.rangeLow = v->spectrum()->rangeLow();
                st.rangeHigh = v->spectrum()->rangeHigh();
            }
        }
        setSpectrumSettings(st);
    });
    connect(add("spectrumSettings", tr("Spectrum Se&ttings...")), &QAction::triggered, this, [this] {
        if (SignalView* v = currentView(); v && v->spectrum()->isVisible()) v->spectrum()->settingsButton()->click();
    });
    auto* hand = add("hand", tr("&Hand Tool"), QKeySequence(Qt::Key_H), "hand");
    hand->setCheckable(true);
    hand->setToolTip(tr("Hand tool (H): drag in the views to move through the signal, instead of selecting"));
    connect(hand, &QAction::toggled, this, &MainWindow::setHandTool);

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
    file->addAction(m_act["live"]);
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
    QMenu* spec = view->addMenu(tr("S&pectrum"));
    for (const char* k : {"average", "maxHold", "minHold", "spectrumAuto"}) spec->addAction(m_act[k]);
    spec->addSeparator();
    spec->addAction(m_act["spectrumSettings"]);
    view->addAction(m_act["hand"]);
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
    addPythonMenu();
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
    tb->addAction(m_act["live"]);
    tb->addAction(m_act["export"]);
    tb->addSeparator();
    tb->addAction(m_act["zoomIn"]);
    tb->addAction(m_act["zoomOut"]);
    tb->addAction(m_act["zoomFit"]);
    tb->addAction(m_act["hand"]);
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
    m_speedCombo->setToolTip(tr("Playback speed as a multiple of real time (type any value, e.g. 0.02 or 250).\n"
                                "Max: as fast as the views can draw, without skipping any part of the signal."));
    m_speedCombo->addItem(tr("Max"));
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
        if (t.compare(tr("Max"), Qt::CaseInsensitive) == 0 || t.compare(QLatin1String("max"), Qt::CaseInsensitive) == 0) {
            m_playback->setBestEffort(true);
            QSettings().setValue("play/speed", 0.0); // 0 = Max
            syncPlaybackBar();
            return;
        }
        if (t.endsWith(QLatin1Char('x'))) t.chop(1);
        double x = 0;
        if (parseSI(t.toStdString(), x) && x > 0) {
            m_playback->setBestEffort(false);
            m_playback->setSpeed(x);
            QSettings().setValue("play/speed", x);
        }
    };
    connect(m_speedCombo, &QComboBox::currentTextChanged, this, applySpeed);
    connect(m_loopCheck, &QCheckBox::toggled, this, [this](bool on) { m_playback->setLoop(on); });
    connect(m_playback, &PlaybackController::actualSpeedChanged, this, &MainWindow::syncPlaybackBar);
    const double speed = QSettings().value("play/speed", 1.0).toDouble();
    m_speedCombo->setCurrentText(speed > 0 ? QString::number(speed, 'g', 6) + QLatin1Char('x') : tr("Max"));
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
    if (m_playback->isPlaying() && m_playback->bestEffort()) {
        actual = m_playback->actualSpeed() > 0 ? tr("   (playing at %1x real time)").arg(m_playback->actualSpeed(), 0, 'g', 3)
                                               : QString();
    } else if (m_playback->isPlaying() && m_playback->actualSpeed() > 0 && m_playback->actualSpeed() < 0.9 * m_playback->speed()) {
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
    createLiveDock();
    m_console = new ConsolePanel(this);
    m_consoleDock = dock(tr("Python Console"), "consoleDock", m_console, Qt::BottomDockWidgetArea);
    tabifyDockWidget(m_reportDock, m_consoleDock);
    m_consoleDock->hide();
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
    m_statusView = new QLabel(this);
    m_statusView->setObjectName("statusView");
    m_statusView->setToolTip(tr("The time span shown in the views"));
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
    statusBar()->addPermanentWidget(m_statusView);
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
    SpectrumSettings st;
    st.average = s.value("spectrum/average", true).toBool();
    st.maxHold = s.value("spectrum/maxHold", true).toBool();
    st.minHold = s.value("spectrum/minHold", false).toBool();
    st.persistentHold = s.value("spectrum/persistentHold", false).toBool();
    st.averaging = std::clamp(s.value("spectrum/averaging", 0.0).toDouble(), 0.0, 0.99);
    st.autoRange = s.value("spectrum/autoRange", true).toBool();
    st.rangeLow = s.value("spectrum/rangeLow", -120.0).toDouble();
    st.rangeHigh = s.value("spectrum/rangeHigh", 0.0).toDouble();
    setSpectrumSettings(st);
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
    const SpectrumSettings& st = m_spectrumSettings;
    s.setValue("spectrum/average", st.average);
    s.setValue("spectrum/maxHold", st.maxHold);
    s.setValue("spectrum/minHold", st.minHold);
    s.setValue("spectrum/persistentHold", st.persistentHold);
    s.setValue("spectrum/averaging", st.averaging);
    s.setValue("spectrum/autoRange", st.autoRange);
    s.setValue("spectrum/rangeLow", st.rangeLow);
    s.setValue("spectrum/rangeHigh", st.rangeHigh);
}

void MainWindow::setSpectrumSettings(const SpectrumSettings& st) {
    m_spectrumSettings = st;
    for (auto& d : m_docs) d->view->spectrum()->setSettings(st);
    const std::pair<const char*, bool> checks[] = {
        {"average", st.average}, {"maxHold", st.maxHold}, {"minHold", st.minHold}, {"spectrumAuto", st.autoRange}};
    for (const auto& [k, on] : checks) {
        const QSignalBlocker b(m_act[k]);
        m_act[k]->setChecked(on);
    }
}

void MainWindow::setHandTool(bool on) {
    m_handTool = on;
    for (auto& d : m_docs) d->model->setHandTool(on);
    const QSignalBlocker b(m_act["hand"]);
    m_act["hand"]->setChecked(on);
    statusBar()->showMessage(on ? tr("Hand tool: drag in the views to move through the signal (H to switch off)") : QString(), 4000);
}

QString MainWindow::viewSpanText() const {
    const SignalModel* m = currentModel();
    if (!m) return {};
    const double fs = m->sampleRate();
    const double a = std::max(0.0, m->viewStart()), b = std::min(m->viewEnd(), static_cast<double>(m->sampleCount()));
    return tr("Showing %1 .. %2 (%3)")
        .arg(qs(formatTime(a / fs, 4)), qs(formatTime(b / fs, 4)), qs(formatTime(std::max(0.0, b - a) / fs, 4)));
}

void MainWindow::updateViewSpan() {
    if (m_statusView) m_statusView->setText(viewSpanText());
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

} // namespace sd

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "agent/AgentTools.h"
#include "core/Job.h"
#include "core/SignalFile.h"
#include "gui/SignalView.h"
#include "gui/SpectrumView.h"
#include "plugin_api/SigDiggerPlugin.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMainWindow>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <thread>

class QAction;
class QActionGroup;
class QCheckBox;
class QComboBox;
class QDockWidget;
class QLabel;
class QLineEdit;
class QMenu;
class QProgressBar;
class QDoubleSpinBox;
class QStackedWidget;
class QTabBar;
class QTimer;
class QToolButton;

namespace sd {

class ToolRegistry;
class PlaybackController;
class Dvbs2Monitor;
class Dvbs2Panel;
class ConstellationView;
class MeasurementPanel;
class SignalPanel;
class AnnotationPanel;
class ReportPanel;
class ConsolePanel;
class AgentPanel;
class ChatPanel;
namespace agent {
class AgentServer;
}
class LiveCapture;
class LivePanel;
class SdrBackend;
struct SdrSettings;

class MainWindow : public QMainWindow, public agent::Workspace {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    /// Opens a signal file. Raw files without a saved format ask for the format unless `ask` is false (then the
    /// guess from the extension and name is used).
    bool openFile(const QString& path, bool ask = true);
    bool openSignal(const SignalFile& file);
    /// Adds a tab for a signal made by a tool (or a test).
    int addDerivedDocument(std::shared_ptr<const SignalSource> samples, const SignalInfo& info, const QString& title,
                           const QString& origin, const QJsonArray& recipe = {});

    int documentCount() const { return static_cast<int>(m_docs.size()); }
    int currentIndex() const { return m_current; }
    void setCurrentDocument(int index);
    SignalView* currentView() const;
    SignalModel* currentModel() const;
    const ToolRegistry& tools() const { return *m_tools; }
    QString reportText() const;
    std::shared_ptr<const BitBuffer> currentBits() const;
    std::map<std::string, double> currentMeasurements() const;
    QJsonArray currentRecipe() const;

    /// Runs a tool without its dialog (scripts, tests, recipes) on the current tab. Returns false when busy.
    bool runToolWith(const ITool& tool, const ParamValues& values, bool selectionOnly);
    /// Runs a tool on [begin, end) of the current tab (begin == end: the whole signal).
    bool runToolOnRange(const ITool& tool, const ParamValues& values, SamplePos begin, SamplePos end);
    PlaybackController* playback() const { return m_playback; }
    /// The live DVB-S2 decoder and its panel (null when built without the DVB-S2 receiver).
    Dvbs2Monitor* dvbs2Monitor() const { return m_dvbs2; }
    Dvbs2Panel* dvbs2Panel() const { return m_dvbs2Panel; }
    /// Sets the current tab's sample rate and center frequency (as the Signal panel does).
    void setCurrentSignalInfo(const SignalInfo& info);
    /// Spectrum traces, averaging and vertical axis, for every tab (saved).
    void setSpectrumSettings(const SpectrumSettings& s);
    const SpectrumSettings& spectrumSettings() const { return m_spectrumSettings; }
    /// The hand tool: left drag in the views moves through the signal instead of selecting.
    void setHandTool(bool on);
    bool handTool() const { return m_handTool; }
    /// "Showing 1.2 s .. 1.25 s (50 ms)" in the status bar.
    QString viewSpanText() const;
    /// Runs a recipe on the current tab in the background.
    bool runRecipeSteps(const QJsonArray& steps, const QString& name);
    bool jobRunning() const;
    /// Processes events until the background job finished (tests). Returns false on timeout.
    bool waitForJob(int timeoutMs = 60000);
    /// Writes the current tab's bits to a file (and a .bitdigger view file with the row width).
    bool writeBits(const QString& path, int rowBits, QString* error = nullptr);
    /// Starts receiving from a device in a new live tab. Returns the tab index, or -1 with `error`.
    int openLive(SdrBackend& backend, const QString& args, const SdrSettings& settings, double historySeconds,
                 QString* error = nullptr);
    /// The backends that can open devices (simulated, SoapySDR, IIO).
    const std::vector<std::unique_ptr<SdrBackend>>& sdrBackends() const { return m_sdrBackends; }
    LivePanel* livePanel() const { return m_livePanel; }
    ConstellationView* constellationView() const { return m_constellation; }
    /// The current tab's capture (null when the current tab is not live).
    LiveCapture* currentCapture() const;
    /// Copies the selection (or the visible part) of the current tab into a new tab. Returns the index or -1.
    int snapshot();
    /// Starts recording the current live tab to `path` (SigMF), or stops when recording. Returns false on error.
    bool toggleRecording(const QString& path = {});
    /// Moves the view of the current live tab to the newest samples (normally done by a timer).
    void followLive();

    // ---- AI agents (MCP and the AI Chat): this window is their workspace ----
    std::vector<agent::TabSnapshot> tabs() const override;
    std::vector<const ITool*> analysisTools() const override;
    agent::DataPolicy policy() const override;
    std::variant<agent::CallResult, agent::ActionRequest> prepareAction(const QString& name, const QJsonObject& args) override;
    void requestApproval(int callId, const agent::ActionRequest& request, std::function<void(bool, QString)> answer) override;
    void withdrawApproval(int callId) override;
    agent::AgentServer* agentServer() const { return m_agentServer.get(); }
    AgentPanel* agentPanel() const { return m_agentPanel; }
    ChatPanel* chatPanel() const { return m_chatPanel; }
    /// Shows the tab with this agent id; false when it is gone.
    bool showAgentTab(int agentId);

    /// The Python console (works without Python: it then says why scripting is not available).
    ConsolePanel* console() const { return m_console; }
    /// Reloads the tools defined in Python scripts (scriptFolders()).
    void reloadPythonTools();
    /// Folders searched for tool scripts: "scripts" next to the executable, the user's scripts folder and
    /// SIGDIGGER_SCRIPT_PATH.
    static QStringList scriptFolders();

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    struct Document {
        QString title;
        QString filePath; ///< empty for tool output
        QString origin;   ///< how a tool output was made
        SignalFile file;  ///< how the file was read (opened files)
        std::shared_ptr<const SignalSource> source;
        SignalModel* model = nullptr;
        SignalView* view = nullptr;
        QJsonArray recipe;
        std::shared_ptr<BitBuffer> bits;
        unsigned bitsPerSymbol = 0;
        std::map<std::string, double> measurements;
        QString report;
        bool infoEdited = false; ///< sample rate / center frequency set by the user (saved for the file)
        int agentId = 0;         ///< stable tab id for AI agents
        std::shared_ptr<LiveCapture> live; ///< live tabs: the running (or stopped) capture
        bool follow = true;                ///< live: the view follows the newest samples
        double liveWindow = 0.0;           ///< live: wanted view length (samples)
        double liveSetLength = 0.0;        ///< live: the view length set last by followLive()
    };

    struct Task {
        QString label;
        std::shared_ptr<JobControl> control = std::make_shared<JobControl>();
        std::function<void()> work;  ///< worker thread
        std::function<void()> done;  ///< GUI thread, after work
        std::atomic<bool> finished{false};
        std::string error;
    };

    void createActions();
    void createMenus();
    void createToolBar();
    void createPlaybackBar();
    void syncPlaybackBar();
    void createDocks();
    void createStatusBar();
    void loadSettings();
    void saveSettings() const;
    void applyDisplaySettings(SignalModel* model);
    void syncToolbar();

    int addDocument(std::unique_ptr<Document> doc);
    void closeDocument(int index);
    Document* current() const;
    void onTabChanged(int index);
    void updateTitle();
    void updateStatus();
    void updateActions();

    // File
    void openDialog(bool forceRaw);
    void addRecentFile(const QString& path);
    void updateRecentMenu();
    void exportSignal();
    void exportBits();
    void openBitsInBitDigger();
    QString findBitDigger(bool ask);
    void signalProperties();
    /// Sets a tab's sample rate and center frequency: rescales values in Hz (annotation bands, measured symbol rate
    /// and carrier) to the new rate, updates the views and remembers the change for the file.
    void setSignalInfo(Document& doc, const SignalInfo& info);
    void updateSignalPanel();
    void saveProject(Document& doc);
    bool loadProject(const QString& dataPath, SignalFile& file, std::vector<Annotation>& annotations, QJsonObject& view);

    // Edit / View
    void selectAll();
    void selectVisible();
    void clearSelection();
    void addAnnotation();
    void goToTime();
    void zoomToSelection();
    void setLayoutMode(SignalView::Layout l);
    void showContextMenu(const QPoint& globalPos);
    void showShortcuts();
    void about();

    // Tools
    void buildToolsMenu();
    void runTool(const ITool* tool);
    void runToolById(const QString& id);
    ToolInput makeInput(const Document& doc) const;
    void toolFinished(Document* source, const QString& toolName, const QJsonObject& step, std::shared_ptr<const SignalSource> samples,
                      const ToolOutput& out);
    void showPlugins();
    void saveRecipeOfTab();
    void runSavedRecipe(const QString& path);
    void fillRecipesMenu(QMenu* menu);

    // Live SDR
    void openLiveDialog();
    void createLiveDock();
    void stopLive();

    // AI agents
    void createAgentPanel();

    // Python
    void setupPython();
    void runPythonScript();
    void addPythonMenu();

    // Jobs
    bool startTask(std::shared_ptr<Task> task);
    void onJobTick();
    void cancelJob();

    std::vector<std::unique_ptr<Document>> m_docs;
    int m_current = -1;
    QTabBar* m_tabs = nullptr;
    QStackedWidget* m_stack = nullptr;
    QWidget* m_welcome = nullptr;
    std::unique_ptr<ToolRegistry> m_tools;

    std::map<QString, QAction*> m_act;
    QMenu* m_toolsMenu = nullptr;
    QMenu* m_recentMenu = nullptr;
    QMenu* m_recipesMenu = nullptr;
    QStringList m_recentFiles;
    QActionGroup* m_layoutGroup = nullptr;
    QActionGroup* m_timeModeGroup = nullptr;
    QActionGroup* m_colorGroup = nullptr;
    QActionGroup* m_themeGroup = nullptr;

    QComboBox* m_fftCombo = nullptr;
    QComboBox* m_windowCombo = nullptr;
    QComboBox* m_colorCombo = nullptr;
    QComboBox* m_timeModeCombo = nullptr;
    QDoubleSpinBox* m_dbMin = nullptr;
    QDoubleSpinBox* m_dbMax = nullptr;
    QCheckBox* m_autoLevels = nullptr;
    PlaybackController* m_playback = nullptr;
    Dvbs2Monitor* m_dvbs2 = nullptr;
    Dvbs2Panel* m_dvbs2Panel = nullptr;
    QDockWidget* m_dvbs2Dock = nullptr;
    QComboBox* m_speedCombo = nullptr;
    QLineEdit* m_windowEdit = nullptr;
    QCheckBox* m_loopCheck = nullptr;
    QLabel* m_playPosition = nullptr;

    ConstellationView* m_constellation = nullptr;
    MeasurementPanel* m_measurements = nullptr;
    SignalPanel* m_signalPanel = nullptr;
    QDockWidget* m_signalDock = nullptr;
    AnnotationPanel* m_annotations = nullptr;
    ReportPanel* m_report = nullptr;
    QDockWidget* m_constellationDock = nullptr;
    QDockWidget* m_measureDock = nullptr;
    QDockWidget* m_annotationDock = nullptr;
    QDockWidget* m_reportDock = nullptr;
    ConsolePanel* m_console = nullptr;
    QDockWidget* m_consoleDock = nullptr;
    std::vector<std::string> m_pythonToolIds;
    std::unique_ptr<agent::AgentServer> m_agentServer;
    AgentPanel* m_agentPanel = nullptr;
    QDockWidget* m_agentDock = nullptr;
    ChatPanel* m_chatPanel = nullptr;
    QDockWidget* m_chatDock = nullptr;
    QLabel* m_agentStatus = nullptr;
    int m_nextAgentId = 1;
    std::vector<std::unique_ptr<SdrBackend>> m_sdrBackends;
    LivePanel* m_livePanel = nullptr;
    QDockWidget* m_liveDock = nullptr;
    QTimer* m_liveTimer = nullptr;
    unsigned m_liveTicks = 0;

    QLabel* m_statusHover = nullptr;
    QLabel* m_statusSignal = nullptr;
    QLabel* m_statusView = nullptr;
    void updateViewSpan();
    SpectrumSettings m_spectrumSettings;
    bool m_handTool = false;
    QProgressBar* m_jobProgress = nullptr;
    QToolButton* m_jobCancel = nullptr;
    QTimer* m_jobTimer = nullptr;
    std::shared_ptr<Task> m_task;
    std::thread m_jobThread;

    SignalView::Layout m_layout = SignalView::Layout::Spectrogram;
    bool m_showSpectrum = true;
    bool m_showTime = true;
    std::size_t m_fftSize = 1024;
    int m_windowType = 4;
    int m_colorMap = 0;
    bool m_restoring = false;
};

} // namespace sd

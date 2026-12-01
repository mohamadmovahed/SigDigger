// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The tools SigDigger offers to AI agents (through MCP and the AI Chat): analysis of the open signal tabs.
// Everything here is independent of the GUI; the application (or the headless bridge) supplies a Workspace with
// snapshots of its tabs.

#include "core/Job.h"
#include "core/SignalSource.h"
#include "core/Types.h"
#include "plugin_api/SigDiggerPlugin.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <any>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

namespace sd::agent {

/// What the user lets agents see. Enforced here, whatever the client or model does.
struct DataPolicy {
    enum class Level {
        StatisticsOnly, ///< power, spectra, estimates, positions, tool reports; no IQ samples, no demodulated bits
        Limited,        ///< raw samples (and bits) too, at most maxSamplesPerCall per call
        Full            ///< no limit
    };
    Level level = Level::Limited;
    std::uint64_t maxSamplesPerCall = 4096; ///< IQ samples; demodulated bits count 1 each
    bool selectionOnly = false;   ///< Limited: raw samples only from inside the current selection
    bool allowToolReports = true; ///< reports of analysis tools (they may quote decoded content)

    /// One line for agents and the activity log, e.g. "limited: up to 4096 raw samples per call".
    QString describe() const;
};

/// One open tab as the agent sees it, taken on the GUI thread. The source stays valid while the snapshot lives.
struct TabSnapshot {
    int id = 0;          ///< stable while the tab is open
    QString title;
    QString origin;      ///< how a derived tab was made
    QString filePath;
    std::shared_ptr<const SignalSource> source;
    SignalInfo info;
    bool current = false;
    bool live = false;   ///< a live SDR tab: it grows while receiving, old samples are dropped
    SamplePos firstKept = 0; ///< live: the oldest sample still readable
    double viewStart = 0.0, viewLength = 0.0; ///< the visible window (samples)
    bool hasSelection = false;
    SamplePos selectionStart = 0, selectionEnd = 0;
    bool hasBand = false;
    double bandLow = 0.0, bandHigh = 0.0; ///< baseband Hz
    std::map<std::string, double> measurements;
    std::vector<Annotation> annotations;
    std::shared_ptr<const BitBuffer> bits; ///< demodulated bits of the tab (tool output), if any
    unsigned bitsPerSymbol = 0;
};

struct CallResult {
    QString text;
    bool isError = false;
    QString summary; ///< one line for the activity log
};
/// The slow part of a call, run on a worker thread. It only uses what prepareCall captured.
using CallJob = std::function<CallResult(JobControl&)>;

/// What an action changes, for the user's permissions (View > AI Agents).
enum class ActionKind {
    View,   ///< the view: current tab, visible window, selection, band, annotations, playback
    Create, ///< new tabs (tool output, snapshots), signal properties
    Code    ///< Python tools: code that runs in SigDigger
};
const char* actionKindName(ActionKind kind);

/// An agent action: approved by the user (or their standing permission), optionally computed on a worker
/// thread, then applied on the GUI thread.
struct ActionRequest {
    ActionKind kind = ActionKind::View;
    QString title;   ///< what will happen, e.g. "Select 12.5 ms from 1.2 s in tab 1"
    QString details; ///< more to review before approving (e.g. the code of a Python tool)
    std::function<std::any(JobControl&)> compute;        ///< optional, worker thread, after approval
    std::function<CallResult(std::any& computed)> apply; ///< GUI thread
};

class Workspace {
public:
    virtual ~Workspace() = default;
    /// Called on the GUI thread.
    virtual std::vector<TabSnapshot> tabs() const = 0;
    virtual std::vector<const ITool*> analysisTools() const = 0;
    virtual DataPolicy policy() const = 0;

    /// Actions (tools that change something). A workspace that offers none refuses them.
    virtual std::variant<CallResult, ActionRequest> prepareAction(const QString& name, const QJsonObject& args) {
        (void)args;
        return CallResult{QStringLiteral("\"%1\" is not available here.").arg(name), true, QStringLiteral("not available")};
    }
    /// Asks the user (or applies their standing permission) and calls `answer` once, now or later.
    virtual void requestApproval(int callId, const ActionRequest& request, std::function<void(bool approved, QString reason)> answer) {
        (void)callId;
        (void)request;
        answer(false, QStringLiteral("Actions are not available."));
    }
    /// The client cancelled a call that waits for approval.
    virtual void withdrawApproval(int callId) { (void)callId; }

    /// Tools only this workspace offers (e.g. open_file in headless mode), listed after the standard ones.
    virtual QJsonArray extraToolDefinitions() const { return {}; }
    /// Handles an extra tool; nullopt for any other name.
    virtual std::optional<std::variant<CallResult, CallJob, ActionRequest>> prepareExtra(const QString& name, const QJsonObject& args) {
        (void)name;
        (void)args;
        return std::nullopt;
    }
};

/// MCP tool definitions (name, description, inputSchema) of every agent tool.
QJsonArray toolDefinitions();
/// Guidance for agents, sent as the server instructions when a client connects.
QString serverInstructions();

/// Checks the arguments and takes what the call needs from the workspace (on the GUI thread). Returns either
/// the result (quick calls and errors) or a job to run on a worker thread. Action tools go to
/// workspace.prepareAction().
std::variant<CallResult, CallJob, ActionRequest> prepareCall(const QString& name, const QJsonObject& args, Workspace& workspace);
/// True for the tools that change something (they need the user's permission).
bool isActionTool(const QString& name);

/// A time range of a tab, in samples.
struct SampleRange {
    SamplePos start = 0;
    std::uint64_t length = 0;
    SamplePos end() const { return start + length; }
};
/// The range the arguments name: "selection": true, "view": true, start/length (samples) or start_time/duration
/// (seconds); `fallback` when none is given.
enum class DefaultRange { Whole, View };
std::optional<SampleRange> rangeArg(const QJsonObject& args, const TabSnapshot& tab, DefaultRange fallback, QString* error);
/// "samples 100-199 (100 samples, 1.0 ms from 0.1 ms)"
QString rangeText(const SampleRange& r, double sampleRate);

/// What running an analysis tool gives (for opening its output as a tab).
struct ToolRun {
    std::shared_ptr<const SignalSource> samples; ///< nullptr: no output signal
    SignalInfo info;                             ///< of the output signal
    std::string report;
    std::string outputName;
    std::shared_ptr<BitBuffer> bits;             ///< demodulated bits (empty buffer: none)
    unsigned bitsPerSymbol = 0;
    std::vector<Annotation> annotations;         ///< for the input tab
    std::map<std::string, double> measurements;  ///< for the input tab
    std::vector<cf> constellation;
};
/// Validates and prepares an analysis tool call from agent arguments (tool, params, range, band) on a tab.
struct ToolCallSetup {
    const ITool* tool = nullptr;
    ParamValues values;
    SamplePos begin = 0, end = 0;
    bool hasBand = false;
    double bandLow = 0.0, bandHigh = 0.0;
};
std::optional<ToolCallSetup> toolCallSetup(const QJsonObject& args, const TabSnapshot& tab, const Workspace& ws, QString* error);
ToolInput toolInput(const ToolCallSetup& setup, const TabSnapshot& tab);
ToolRun runTool(const ToolCallSetup& setup, const TabSnapshot& tab, JobControl& control);
/// The tab an argument "tab" names, or the current one.
std::optional<TabSnapshot> findTab(const QJsonObject& args, const Workspace& ws, QString* error);

/// The parameters of an analysis tool from JSON: numbers (also "2.4M"), booleans, choice indexes or names,
/// texts. Settings with a fill from the views (band center, symbol rate, ...) default to the tab's values like in
/// the tool dialog.
ParamValues paramValuesFromJson(const std::vector<ParamDef>& defs, const QJsonObject& json, const TabSnapshot* tab,
                                const ToolCallSetup* band, QString* error);

} // namespace sd::agent

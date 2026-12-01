// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// sigdigger-mcp --headless: agents work without the SigDigger window. Files are opened by the agent (open_file,
// inside the allowed folder) or on the command line; tabs live in memory; the data policy and the allowed
// actions come from the command line, since there is nobody to ask.

#include "agent/AgentTools.h"
#include "gui/ToolRegistry.h"

#include <QDir>

#include <memory>
#include <set>

namespace sd::headless {

struct Options {
    agent::DataPolicy policy;
    std::set<agent::ActionKind> allowed{agent::ActionKind::View}; ///< actions done without asking
    QString root;                 ///< open_file only inside this folder
    QStringList files;            ///< opened at start
    QStringList pluginFolders;
};

/// Parses the command line (after --headless). Returns an error message, or empty.
QString parseOptions(const QStringList& args, Options& options);
QString usage();

class Workspace : public agent::Workspace {
public:
    explicit Workspace(Options options);

    std::vector<agent::TabSnapshot> tabs() const override;
    std::vector<const ITool*> analysisTools() const override;
    agent::DataPolicy policy() const override { return m_options.policy; }
    std::variant<agent::CallResult, agent::ActionRequest> prepareAction(const QString& name, const QJsonObject& args) override;
    void requestApproval(int callId, const agent::ActionRequest& request, std::function<void(bool, QString)> answer) override;
    QJsonArray extraToolDefinitions() const override;
    std::optional<std::variant<agent::CallResult, agent::CallJob, agent::ActionRequest>> prepareExtra(const QString& name,
                                                                                                    const QJsonObject& args) override;

    /// Opens a signal file as a new tab; returns its id, or 0 with an error. Raw files use the format, sample rate
    /// and center frequency given (or guessed from the extension and name; formatGuessed says so).
    struct OpenOptions {
        QString format;           ///< e.g. "cf32", "cs16", "cu8"; empty: from the header / extension / name
        double sampleRate = 0;    ///< 0: from the file
        double centerFrequency = 0;
        bool hasCenter = false;
    };
    int openFile(const QString& path, const OpenOptions& options, QString* error, QString* notes = nullptr);
    const QStringList& pluginMessages() const { return m_pluginMessages; }

private:
    struct Tab {
        int id = 0;
        QString title, origin, path;
        std::shared_ptr<const SignalSource> source;
        SignalInfo info;
        double viewStart = 0, viewLength = 0;
        bool hasSelection = false;
        SamplePos selStart = 0, selEnd = 0;
        bool hasBand = false;
        double bandLow = 0, bandHigh = 0;
        std::map<std::string, double> measurements;
        std::vector<Annotation> annotations;
        std::shared_ptr<const BitBuffer> bits;
        unsigned bitsPerSymbol = 0;
    };
    Tab* tab(int id);
    int addTab(Tab tab);

    Options m_options;
    ToolRegistry m_registry;
    QStringList m_pluginMessages;
    std::vector<Tab> m_tabs;
    int m_current = 0; ///< tab id
    int m_nextId = 1;
};

} // namespace sd::headless

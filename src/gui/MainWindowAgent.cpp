// SPDX-License-Identifier: GPL-3.0-or-later
// Main window: AI agent access (MCP and the AI Chat). The window is the agents' workspace: snapshots of the tabs,
// and the actions agents may take with the user's permission.
#include "gui/MainWindow.h"

#include "agent/AgentServer.h"
#include "core/Units.h"
#include "gui/AgentPanel.h"
#include "gui/ChatPanel.h"
#include "gui/MainWindowUtil.h"
#include "gui/Playback.h"
#include "gui/Recipe.h"
#include "gui/Theme.h"
#include "gui/ToolRegistry.h"
#include "python/PythonEngine.h"
#include "sdr/LiveCapture.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMenuBar>
#include <QPointer>
#include <QRegularExpression>
#include <QStatusBar>

#include <algorithm>
#include <cmath>

namespace sd {

using namespace mainwindow;

namespace {

agent::CallResult fail(const QString& text) {
    return {text, true, QStringLiteral("error: ") + text.section(QLatin1Char('\n'), 0, 0)};
}
agent::CallResult ok(const QString& text, const QString& summary) {
    return {text, false, summary};
}
std::optional<double> numValue(const QJsonObject& a, const char* key) {
    const QJsonValue v = a.value(QLatin1String(key));
    if (v.isDouble()) return v.toDouble();
    double x = 0;
    if (v.isString() && parseSI(v.toString().trimmed().toStdString(), x)) return x;
    return std::nullopt;
}
QString freq(double hz) {
    return qs(formatFrequency(hz));
}

} // namespace

// ---- workspace -------------------------------------------------------------------------------------

std::vector<agent::TabSnapshot> MainWindow::tabs() const {
    std::vector<agent::TabSnapshot> out;
    for (std::size_t i = 0; i < m_docs.size(); ++i) {
        const Document& d = *m_docs[i];
        const SignalModel& m = *d.model;
        agent::TabSnapshot t;
        t.id = d.agentId;
        t.title = d.title;
        t.origin = d.origin;
        t.filePath = d.filePath;
        t.source = d.source;
        t.info = m.info();
        t.current = static_cast<int>(i) == m_current;
        if (d.live) {
            t.live = d.live->running();
            t.firstKept = d.live->signal()->firstKept();
        }
        t.viewStart = m.viewStart();
        t.viewLength = m.viewLength();
        t.hasSelection = m.hasSelection();
        t.selectionStart = m.selectionStart();
        t.selectionEnd = m.selectionEnd();
        t.hasBand = m.hasBand();
        t.bandLow = m.bandLow();
        t.bandHigh = m.bandHigh();
        t.measurements = d.measurements;
        const double r = m.cursorRate();
        if (r > 0) t.measurements["cursor_rate"] = r;
        else t.measurements.erase("cursor_rate");
        t.annotations = m.annotations();
        t.bits = d.bits;
        t.bitsPerSymbol = d.bitsPerSymbol;
        out.push_back(std::move(t));
    }
    return out;
}

std::vector<const ITool*> MainWindow::analysisTools() const {
    std::vector<const ITool*> out;
    if (m_tools)
        for (const auto& t : m_tools->tools()) out.push_back(t.get());
    return out;
}

agent::DataPolicy MainWindow::policy() const {
    return m_agentPanel ? m_agentPanel->policy() : agent::DataPolicy{agent::DataPolicy::Level::StatisticsOnly};
}

void MainWindow::requestApproval(int callId, const agent::ActionRequest& request, std::function<void(bool, QString)> answer) {
    m_agentPanel->requestApproval(callId, request, std::move(answer));
}

void MainWindow::withdrawApproval(int callId) {
    m_agentPanel->withdrawApproval(callId);
}

bool MainWindow::showAgentTab(int agentId) {
    for (std::size_t i = 0; i < m_docs.size(); ++i) {
        if (m_docs[i]->agentId == agentId) {
            if (static_cast<int>(i) != m_current) setCurrentDocument(static_cast<int>(i));
            return static_cast<int>(i) == m_current;
        }
    }
    return false;
}

// ---- panels ----------------------------------------------------------------------------------------

void MainWindow::createAgentPanel() {
    m_agentServer = std::make_unique<agent::AgentServer>(*this);
    m_agentPanel = new AgentPanel(m_agentServer.get(), this);
    m_agentDock = new QDockWidget(tr("AI Agents"), this);
    m_agentDock->setObjectName("agentDock");
    m_agentDock->setWidget(m_agentPanel);
    addDockWidget(Qt::BottomDockWidgetArea, m_agentDock);
    tabifyDockWidget(m_reportDock, m_agentDock);
    m_agentDock->hide();
    m_agentDock->toggleViewAction()->setText(tr("AI Agents (MCP)"));

    m_agentStatus = new QLabel(this);
    m_agentStatus->setToolTip(tr("AI agents can read the open tabs (View > AI Agents)"));
    m_agentStatus->hide();
    statusBar()->addPermanentWidget(m_agentStatus);
    auto update = [this] {
        const bool on = m_agentServer->isListening();
        m_agentStatus->setVisible(on);
        if (!on) return;
        const int running = m_agentServer->runningCalls();
        m_agentStatus->setText(running ? tr("AI agent working...") : m_agentServer->clientCount() ? tr("AI agent connected") : tr("AI agents on"));
    };
    connect(m_agentPanel, &AgentPanel::accessChanged, this, update);
    connect(m_agentServer.get(), &agent::AgentServer::clientsChanged, this, update);
    connect(m_agentServer.get(), &agent::AgentServer::runningChanged, this, update);
    connect(m_agentPanel, &AgentPanel::approvalNeeded, this, [this](const QString& title) {
        if (title.isEmpty()) {
            statusBar()->clearMessage();
            return;
        }
        m_agentDock->show();
        m_agentDock->raise();
        QApplication::alert(this);
        statusBar()->showMessage(tr("An AI agent asks: %1").arg(title), 8000);
    });
    m_agentPanel->restore();

    // View > AI Chat: the same tools, policy and permissions, with a model the user picks.
    m_chatPanel = new ChatPanel(*m_agentServer, this);
    m_chatDock = new QDockWidget(tr("AI Chat"), this);
    m_chatDock->setObjectName("chatDock");
    m_chatDock->setWidget(m_chatPanel);
    addDockWidget(Qt::RightDockWidgetArea, m_chatDock);
    tabifyDockWidget(m_signalDock, m_chatDock); // full height on the right, a tab next to Signal
    m_signalDock->raise();
    m_chatDock->hide();
    connect(m_chatPanel, &ChatPanel::selectSamples, this, [this](quint64 start, quint64 length) {
        SignalModel* m = currentModel();
        if (!m || start >= m->sampleCount()) return;
        const auto end = std::min<std::uint64_t>(start + std::max<quint64>(length, 1), m->sampleCount());
        m->setSelection(start, end);
        const double len = static_cast<double>(end - start);
        if (static_cast<double>(start) < m->viewStart() || static_cast<double>(end) > m->viewEnd())
            m->setView(static_cast<double>(start) - len * 0.25, std::max(len * 1.5, m->viewLength() < len * 1.5 ? len * 1.5 : m->viewLength()));
    });

    for (QAction* a : menuBar()->actions()) {
        if (a->text() != tr("&View")) continue;
        a->menu()->addSeparator();
        m_agentDock->toggleViewAction()->setShortcut(QKeySequence(tr("Ctrl+Shift+M")));
        m_chatDock->toggleViewAction()->setShortcut(QKeySequence(tr("Ctrl+Shift+I")));
        m_chatDock->toggleViewAction()->setIcon(lineIcon("chat"));
        a->menu()->addAction(m_agentDock->toggleViewAction());
        a->menu()->addAction(m_chatDock->toggleViewAction());
    }
}

// ---- actions ---------------------------------------------------------------------------------------

std::variant<agent::CallResult, agent::ActionRequest> MainWindow::prepareAction(const QString& name, const QJsonObject& args) {
    using agent::ActionKind;
    using agent::ActionRequest;
    QString err;
    auto tabOpt = agent::findTab(args, *this, &err);
    if (!tabOpt && name != QLatin1String("add_python_tool")) return fail(err);
    const int tabId = tabOpt ? tabOpt->id : 0;
    const QString tabName = tabOpt ? tr("tab %1 \"%2\"").arg(tabId).arg(tabOpt->title) : QString();
    const double fs = tabOpt ? tabOpt->info.sampleRate : 1.0;
    QPointer<MainWindow> self(this);
    auto gone = [tabId] { return fail(tr("Tab %1 was closed.").arg(tabId)); };
    ActionRequest req;

    if (name == QLatin1String("switch_tab")) {
        req.kind = ActionKind::View;
        req.title = tr("Show %1").arg(tabName);
        req.apply = [self, tabId, gone](std::any&) {
            if (!self || !self->showAgentTab(tabId)) return gone();
            return ok(tr("Tab %1 is shown.").arg(tabId), tr("tab %1").arg(tabId));
        };
        return req;
    }

    if (name == QLatin1String("set_view")) {
        const bool timeGiven = args.contains("start") || args.contains("start_time") || args.contains("length") ||
                               args.contains("duration") || args.contains("selection");
        std::optional<agent::SampleRange> r;
        if (timeGiven) {
            r = agent::rangeArg(args, *tabOpt, agent::DefaultRange::View, &err);
            if (!r) return fail(err);
        }
        const auto lo = numValue(args, "freq_low"), hi = numValue(args, "freq_high");
        if ((lo || hi) && (!lo || !hi || *hi <= *lo)) return fail(tr("Give both freq_low and freq_high (low < high)."));
        if (!r && !lo) return fail(tr("Give a time range (start/length or start_time/duration) and/or freq_low/freq_high."));
        QStringList what;
        if (r) what << agent::rangeText(*r, fs);
        if (lo) what << tr("%1 .. %2").arg(freq(*lo), freq(*hi));
        req.kind = ActionKind::View;
        req.title = tr("Show %1 of %2").arg(what.join(tr(", ")), tabName);
        req.apply = [self, tabId, r, lo, hi, gone](std::any&) {
            if (!self || !self->showAgentTab(tabId)) return gone();
            SignalModel* m = self->currentModel();
            if (self->m_playback->isPlaying()) self->m_playback->pause();
            if (r) m->setView(static_cast<double>(r->start), static_cast<double>(r->length));
            if (lo) m->setFreqView(*lo, *hi);
            return ok(tr("Tab %1 shows samples %2-%3, %4 .. %5.")
                          .arg(tabId)
                          .arg(static_cast<qulonglong>(m->viewStart()))
                          .arg(static_cast<qulonglong>(m->viewEnd()))
                          .arg(freq(m->freqLow()), freq(m->freqHigh())),
                      tr("view of tab %1").arg(tabId));
        };
        return req;
    }

    if (name == QLatin1String("select")) {
        const bool clear = args.value("clear").toBool();
        const bool timeGiven = args.contains("start") || args.contains("start_time") || args.contains("length") ||
                               args.contains("duration") || args.contains("view");
        std::optional<agent::SampleRange> r;
        if (timeGiven) {
            r = agent::rangeArg(args, *tabOpt, agent::DefaultRange::Whole, &err);
            if (!r) return fail(err);
        }
        const auto lo = numValue(args, "band_low"), hi = numValue(args, "band_high");
        if ((lo || hi) && (!lo || !hi || *hi <= *lo)) return fail(tr("Give both band_low and band_high (low < high)."));
        if (!clear && !r && !lo) return fail(tr("Give a time range, a band (band_low/band_high) or clear."));
        QStringList what;
        if (r) what << agent::rangeText(*r, fs);
        if (lo) what << tr("the band %1 .. %2").arg(freq(*lo), freq(*hi));
        req.kind = ActionKind::View;
        req.title = clear ? tr("Clear the selection in %1").arg(tabName) : tr("Select %1 in %2").arg(what.join(tr(" and ")), tabName);
        req.apply = [self, tabId, clear, r, lo, hi, gone](std::any&) {
            if (!self || !self->showAgentTab(tabId)) return gone();
            SignalModel* m = self->currentModel();
            if (clear) {
                m->clearSelection();
                m->clearBand();
                return ok(tr("Nothing is selected in tab %1.").arg(tabId), tr("cleared"));
            }
            if (r) {
                m->setSelection(r->start, r->end());
                const double len = static_cast<double>(r->length);
                if (static_cast<double>(r->start) < m->viewStart() || static_cast<double>(r->end()) > m->viewEnd())
                    m->setView(static_cast<double>(r->start) - len * 0.25, len * 1.5);
            }
            if (lo) m->setBand(*lo, *hi);
            return ok(tr("Selected in tab %1; tools now use this %2.").arg(tabId).arg(lo && r ? tr("time range and band") : lo ? tr("band") : tr("time range")),
                      tr("selected in tab %1").arg(tabId));
        };
        return req;
    }

    if (name == QLatin1String("annotate")) {
        auto r = agent::rangeArg(args, *tabOpt, agent::DefaultRange::View, &err);
        if (!r) return fail(err);
        Annotation a;
        a.start = r->start;
        a.length = r->length;
        a.label = args.value("label").toString().trimmed().toStdString();
        if (a.label.empty()) a.label = "AI finding";
        a.comment = args.value("comment").toString().toStdString();
        const auto lo = numValue(args, "freq_low"), hi = numValue(args, "freq_high");
        if ((lo || hi) && (!lo || !hi || *hi <= *lo)) return fail(tr("Give both freq_low and freq_high (low < high), or neither."));
        if (lo) {
            a.freqLow = *lo;
            a.freqHigh = *hi;
        }
        req.kind = ActionKind::View;
        req.title = tr("Annotate \"%1\" at %2%3 in %4")
                        .arg(qs(a.label), agent::rangeText(*r, fs), lo ? tr(", %1 .. %2").arg(freq(*lo), freq(*hi)) : QString(), tabName);
        req.details = qs(a.comment);
        req.apply = [self, tabId, a, gone](std::any&) {
            if (!self || !self->showAgentTab(tabId)) return gone();
            self->currentModel()->addAnnotations({a});
            self->m_annotationDock->show();
            self->m_annotationDock->raise();
            return ok(tr("Annotation \"%1\" added to tab %2.").arg(qs(a.label)).arg(tabId), qs(a.label));
        };
        return req;
    }

    if (name == QLatin1String("playback")) {
        const QString command = args.value("command").toString().trimmed().toLower();
        if (command != QLatin1String("play") && command != QLatin1String("pause") && command != QLatin1String("rewind"))
            return fail(tr("command must be play, pause or rewind."));
        QString speed;
        if (args.contains("speed")) {
            const QJsonValue v = args.value("speed");
            if (v.isString() && v.toString().trimmed().compare(QLatin1String("max"), Qt::CaseInsensitive) == 0) {
                speed = tr("Max");
            } else {
                const auto x = numValue(args, "speed");
                if (!x || *x <= 0) return fail(tr("speed must be a positive multiple of real time, or \"max\"."));
                speed = QString::number(*x, 'g', 6) + QLatin1Char('x');
            }
        }
        const auto window = numValue(args, "window_seconds");
        if (window && *window <= 0) return fail(tr("window_seconds must be positive."));
        req.kind = ActionKind::View;
        req.title = tr("%1 %2%3%4").arg(command == QLatin1String("play") ? tr("Play") : command == QLatin1String("pause") ? tr("Pause") : tr("Rewind"),
                                       tabName, speed.isEmpty() ? QString() : tr(" at %1").arg(speed),
                                       window ? tr(" with a %1 window").arg(qs(formatTime(*window))) : QString());
        req.apply = [self, tabId, command, speed, window, gone](std::any&) {
            if (!self || !self->showAgentTab(tabId)) return gone();
            PlaybackController* p = self->m_playback;
            if (!speed.isEmpty()) self->m_speedCombo->setCurrentText(speed);
            if (window) p->setWindowSeconds(*window);
            if (command == QLatin1String("play")) p->play();
            else if (command == QLatin1String("pause")) p->pause();
            else p->rewind();
            const SignalModel* m = self->currentModel();
            return ok(tr("Tab %1 is %2 (window %3 from %4, speed %5).")
                          .arg(tabId)
                          .arg(p->isPlaying() ? tr("playing") : tr("paused"))
                          .arg(qs(formatTime(m->viewLength() / m->sampleRate())), qs(formatTime(m->viewStart() / m->sampleRate())),
                               p->bestEffort() ? tr("max") : QString::number(p->speed(), 'g', 4) + QLatin1Char('x')),
                      p->isPlaying() ? tr("playing") : tr("paused"));
        };
        return req;
    }

    if (name == QLatin1String("set_signal_info")) {
        const auto rate = numValue(args, "sample_rate");
        const auto center = numValue(args, "center_frequency");
        if (!rate && !center) return fail(tr("Give sample_rate and/or center_frequency."));
        if (rate && *rate <= 0) return fail(tr("sample_rate must be positive."));
        if (tabOpt->live) return fail(tr("Tab %1 is a live capture: tune it in the Live panel instead.").arg(tabId));
        SignalInfo info = tabOpt->info;
        if (rate) info.sampleRate = *rate;
        if (center) info.centerFrequency = *center;
        req.kind = ActionKind::Create;
        req.title = tr("Change %1 to %2, center %3 (remembered for the file)")
                        .arg(tabName, qs(formatRate(info.sampleRate)), freq(info.centerFrequency));
        req.apply = [self, tabId, info, gone](std::any&) {
            if (!self || !self->showAgentTab(tabId)) return gone();
            self->setCurrentSignalInfo(info);
            return ok(tr("Tab %1: %2, center %3.").arg(tabId).arg(qs(formatRate(info.sampleRate)), freq(info.centerFrequency)),
                      tr("signal info of tab %1").arg(tabId));
        };
        return req;
    }

    if (name == QLatin1String("open_tool_output")) {
        auto setup = agent::toolCallSetup(args, *tabOpt, *this, &err);
        if (!setup) return fail(err);
        auto tab = std::make_shared<agent::TabSnapshot>(std::move(*tabOpt));
        const ToolInfo info = setup->tool->info();
        const bool whole = setup->begin == 0 && setup->end == tab->source->sampleCount();
        req.kind = ActionKind::Create;
        req.title = tr("Run %1 on %2%3%4 and open its output as a new tab")
                        .arg(qs(info.name), tabName,
                             whole ? QString() : tr(" (%1)").arg(agent::rangeText({setup->begin, setup->end - setup->begin}, fs)),
                             setup->hasBand ? tr(", band %1 .. %2").arg(freq(setup->bandLow), freq(setup->bandHigh)) : QString());
        QStringList params;
        for (const ParamDef& d : setup->tool->params()) {
            QString value;
            switch (d.type) {
            case ParamDef::Type::Text:
            case ParamDef::Type::SaveFile: value = qs(setup->values.text(d.id)); break;
            case ParamDef::Type::Real: value = QString::number(setup->values.real(d.id), 'g', 10) + (d.unit.empty() ? QString() : QStringLiteral(" ") + qs(d.unit)); break;
            case ParamDef::Type::Choice: {
                const auto i = setup->values.integer(d.id);
                value = i >= 0 && i < static_cast<std::int64_t>(d.choices.size()) ? qs(d.choices[static_cast<std::size_t>(i)]) : QString::number(i);
                break;
            }
            case ParamDef::Type::Boolean: value = setup->values.integer(d.id) ? tr("yes") : tr("no"); break;
            default: value = QString::number(setup->values.integer(d.id));
            }
            params << QStringLiteral("%1 = %2").arg(qs(d.label), value);
        }
        req.details = params.join(QLatin1Char('\n'));
        const agent::ToolCallSetup st = *setup;
        req.compute = [st, tab](JobControl& control) -> std::any { return agent::runTool(st, *tab, control); };
        const bool reports = policy().allowToolReports;
        req.apply = [self, st, tab, whole, reports](std::any& computed) {
            if (!self) return fail(tr("SigDigger closed."));
            auto& run = std::any_cast<agent::ToolRun&>(computed);
            Document* source = nullptr;
            for (const auto& d : self->m_docs)
                if (d->agentId == tab->id) source = d.get();
            if (!source) return fail(tr("Tab %1 was closed.").arg(tab->id));
            const QString toolName = qs(st.tool->info().name);
            const QJsonObject step = recipeStep(*st.tool, st.values, agent::toolInput(st, *tab), !whole);
            SignalWriter unused;
            ToolOutput out{unused, run.info, run.report, run.outputName, run.bits ? *run.bits : BitBuffer{}, run.bitsPerSymbol,
                           run.annotations, run.measurements, run.constellation};
            const int before = self->documentCount();
            self->toolFinished(source, tr("%1 (AI agent)").arg(toolName), step, run.samples, out);
            QString report = qs(run.report);
            if (report.size() > 4000) report = report.left(4000) + tr("\n... (report cut)");
            if (self->documentCount() == before) {
                return ok(tr("%1 produced no output signal; its measurements, annotations and report were added to tab %2.%3")
                              .arg(toolName).arg(tab->id).arg(reports && !report.isEmpty() ? tr("\nReport:\n") + report : QString()),
                          tr("no output"));
            }
            const Document& d = *self->m_docs.back();
            QString text = tr("Opened tab %1 \"%2\": %3 samples at %4%5.")
                               .arg(d.agentId)
                               .arg(d.title)
                               .arg(d.source->sampleCount())
                               .arg(qs(formatRate(d.model->info().sampleRate)),
                                    d.bits && !d.bits->empty() ? tr(", %1 demodulated bits (read_bits)").arg(d.bits->size()) : QString());
            if (reports && !report.isEmpty()) text += tr("\nReport:\n") + report;
            return ok(text, tr("opened tab %1").arg(d.agentId));
        };
        return req;
    }

    if (name == QLatin1String("add_python_tool")) {
        const QString file = args.value("name").toString().trimmed();
        const QString code = args.value("code").toString();
        if (!QRegularExpression(QStringLiteral("^[A-Za-z0-9_]{1,64}$")).match(file).hasMatch())
            return fail(tr("name must be 1 to 64 letters, digits or _."));
        if (code.trimmed().isEmpty() || code.size() > 200000) return fail(tr("code must be 1 to 200000 characters."));
        if (!PythonEngine::instance().isAvailable()) return fail(tr("Python is not available in this SigDigger."));
        const QString dir = scriptFolders().value(1);
        const QString path = QDir(dir).filePath(QStringLiteral("agent_%1.py").arg(file));
        req.kind = ActionKind::Code;
        req.title = tr("Save this Python tool as %1 and load it. It runs inside SigDigger when you or an agent use it.%2")
                        .arg(QDir::toNativeSeparators(path), QFile::exists(path) ? tr(" (It replaces the file of that name.)") : QString());
        req.details = code;
        req.apply = [self, dir, path, code](std::any&) {
            if (!self) return fail(tr("SigDigger closed."));
            if (self->jobRunning()) return fail(tr("A task is running in SigDigger; try again when it is done."));
            QDir().mkpath(dir);
            QFile out(path);
            if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return fail(tr("Cannot write %1: %2").arg(path, out.errorString()));
            out.write(code.toUtf8());
            out.close();
            const std::vector<std::string> before = self->m_pythonToolIds;
            const qsizetype messagesBefore = self->m_tools->messages().size();
            self->reloadPythonTools();
            QStringList added;
            for (const std::string& id : self->m_pythonToolIds)
                if (std::find(before.begin(), before.end(), id) == before.end()) added << qs(id);
            QStringList notes;
            const QString fileName = QFileInfo(path).fileName();
            const QStringList& messages = self->m_tools->messages();
            for (qsizetype i = messagesBefore; i < messages.size(); ++i)
                if (messages[i].contains(fileName)) notes << messages[i];
            QString text = tr("Saved %1.").arg(QDir::toNativeSeparators(path));
            text += added.isEmpty() ? tr(" No new tool ids were loaded.") : tr(" New tools: %1.").arg(added.join(QStringLiteral(", ")));
            if (!notes.isEmpty()) text += tr("\nLoader messages:\n") + notes.join(QLatin1Char('\n'));
            const bool error = notes.join(QString()).contains(QStringLiteral("rror"));
            return agent::CallResult{text, error && added.isEmpty(), added.isEmpty() ? tr("no tools loaded") : added.join(QStringLiteral(", "))};
        };
        return req;
    }

    return fail(tr("Unknown action \"%1\".").arg(name));
}

} // namespace sd

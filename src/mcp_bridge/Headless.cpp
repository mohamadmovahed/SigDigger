// SPDX-License-Identifier: GPL-3.0-or-later
#include "mcp_bridge/Headless.h"

#include "core/SampleFormat.h"
#include "core/SignalFile.h"
#include "core/Units.h"

#include <QFileInfo>
#include <QJsonArray>

#include <algorithm>
#include <cmath>

namespace sd::headless {

using agent::ActionKind;
using agent::ActionRequest;
using agent::CallResult;

namespace {

CallResult fail(const QString& text) {
    return {text, true, QStringLiteral("error: ") + text.section(QLatin1Char('\n'), 0, 0)};
}
CallResult ok(const QString& text, const QString& summary) {
    return {text, false, summary};
}
std::optional<double> numValue(const QJsonObject& a, const char* key) {
    const QJsonValue v = a.value(QLatin1String(key));
    if (v.isDouble()) return v.toDouble();
    double x = 0;
    if (v.isString() && parseSI(v.toString().trimmed().toStdString(), x)) return x;
    return std::nullopt;
}
QString qs(const std::string& s) {
    return QString::fromStdString(s);
}

} // namespace

QString usage() {
    return QStringLiteral(
        "sigdigger-mcp --headless [options] [files...]\n"
        "  Serves the agent tools without the SigDigger window (MCP over stdio, or HTTP with --http).\n"
        "  --root DIR          open_file may open files only inside DIR (default: the current folder)\n"
        "  --policy P          what agents may see: stats | limited[:SAMPLES] (default limited:4096) | full\n"
        "  --no-reports        hide the reports of analysis tools\n"
        "  --allow KINDS       actions done without asking: none | view | view,create (default view)\n"
        "  --plugins DIR       also load plugins from DIR (repeatable)\n"
        "  --http PORT         serve MCP over HTTP on 127.0.0.1:PORT instead of stdio; the bearer token comes from\n"
        "                      SIGDIGGER_MCP_TOKEN or is printed at start\n"
        "  Files named on the command line are opened as found (raw files: format guessed from the extension and\n"
        "  name); agents can open others with open_file and give a raw file's format, sample rate and frequency.\n");
}

QString parseOptions(const QStringList& args, Options& o) {
    o.root = QDir::currentPath();
    for (qsizetype i = 0; i < args.size(); ++i) {
        const QString a = args[i];
        auto next = [&](QString* out) {
            if (i + 1 >= args.size()) return false;
            *out = args[++i];
            return true;
        };
        QString v;
        if (a == QLatin1String("--headless")) continue;
        if (a == QLatin1String("--root")) {
            if (!next(&v)) return QStringLiteral("--root needs a folder");
            if (!QFileInfo(v).isDir()) return QStringLiteral("--root: no folder %1").arg(v);
            o.root = QFileInfo(v).canonicalFilePath();
        } else if (a == QLatin1String("--policy")) {
            if (!next(&v)) return QStringLiteral("--policy needs stats, limited[:SAMPLES] or full");
            if (v == QLatin1String("stats")) {
                o.policy.level = agent::DataPolicy::Level::StatisticsOnly;
            } else if (v == QLatin1String("full")) {
                o.policy.level = agent::DataPolicy::Level::Full;
            } else if (v.startsWith(QLatin1String("limited"))) {
                o.policy.level = agent::DataPolicy::Level::Limited;
                if (v.contains(QLatin1Char(':'))) {
                    bool good = false;
                    const qulonglong n = v.section(QLatin1Char(':'), 1).toULongLong(&good);
                    if (!good || n == 0) return QStringLiteral("--policy limited:SAMPLES needs a number of samples");
                    o.policy.maxSamplesPerCall = n;
                }
            } else {
                return QStringLiteral("--policy: use stats, limited[:SAMPLES] or full");
            }
        } else if (a == QLatin1String("--no-reports")) {
            o.policy.allowToolReports = false;
        } else if (a == QLatin1String("--allow")) {
            if (!next(&v)) return QStringLiteral("--allow needs none, view or view,create");
            o.allowed.clear();
            for (const QString& k : v.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                if (k == QLatin1String("view")) o.allowed.insert(ActionKind::View);
                else if (k == QLatin1String("create")) o.allowed.insert(ActionKind::Create);
                else if (k != QLatin1String("none")) return QStringLiteral("--allow: unknown kind %1 (view, create or none)").arg(k);
            }
        } else if (a == QLatin1String("--plugins")) {
            if (!next(&v)) return QStringLiteral("--plugins needs a folder");
            o.pluginFolders << v;
        } else if (a == QLatin1String("--http")) {
            ++i; // handled by main
        } else if (a.startsWith(QLatin1String("--"))) {
            return QStringLiteral("Unknown option %1\n\n%2").arg(a, usage());
        } else {
            o.files << a;
        }
    }
    return {};
}

Workspace::Workspace(Options options) : m_options(std::move(options)) {
    m_pluginMessages = m_registry.loadPlugins(ToolRegistry::defaultPluginFolders() + m_options.pluginFolders);
}

Workspace::Tab* Workspace::tab(int id) {
    for (Tab& t : m_tabs)
        if (t.id == id) return &t;
    return nullptr;
}

int Workspace::addTab(Tab t) {
    t.id = m_nextId++;
    if (t.viewLength <= 0 && t.source) t.viewLength = static_cast<double>(t.source->sampleCount());
    m_current = t.id;
    m_tabs.push_back(std::move(t));
    return m_current;
}

int Workspace::openFile(const QString& path, const OpenOptions& o, QString* error, QString* notes) {
    const QString abs = QFileInfo(path).absoluteFilePath();
    std::string err;
    SignalFile f;
    if (!probeSignalFile(abs.toStdString(), f, &err)) {
        if (error) *error = qs(err);
        return 0;
    }
    QStringList guessed;
    if (!o.format.isEmpty()) {
        if (f.container != Container::Raw) {
            if (notes) *notes += QStringLiteral("format ignored: the file's header says how its samples are stored. ");
        } else if (!SampleFormat::parse(o.format.toStdString(), f.format)) {
            if (error) *error = QStringLiteral("Unknown format \"%1\" (e.g. cf32, cf64, cs16, cs8, cu8, rf32, rs16).").arg(o.format);
            return 0;
        }
    } else if (f.container == Container::Raw && !f.formatFromHeader) {
        guessed << QStringLiteral("format %1").arg(qs(f.format.name()));
    }
    if (o.sampleRate > 0) f.info.sampleRate = o.sampleRate;
    else if (f.container == Container::Raw && (f.rateGuessed || !f.formatFromHeader)) guessed << QStringLiteral("sample rate %1").arg(qs(formatRate(f.info.sampleRate)));
    if (o.hasCenter) f.info.centerFrequency = o.centerFrequency;
    f.info.complex = f.format.complex;
    auto src = openSignalFile(f, &err);
    if (!src) {
        if (error) *error = qs(err);
        return 0;
    }
    if (notes && !guessed.isEmpty())
        *notes += QStringLiteral("Raw file: %1 guessed from the extension and name; give format / sample_rate / "
                                 "center_frequency to open_file if they are wrong. ").arg(guessed.join(QStringLiteral(", ")));
    Tab t;
    t.title = QFileInfo(path).fileName();
    t.path = abs;
    t.source = std::move(src);
    t.info = f.info;
    t.annotations = f.annotations;
    return addTab(std::move(t));
}

std::vector<agent::TabSnapshot> Workspace::tabs() const {
    std::vector<agent::TabSnapshot> out;
    for (const Tab& t : m_tabs) {
        agent::TabSnapshot s;
        s.id = t.id;
        s.title = t.title;
        s.origin = t.origin;
        s.filePath = t.path;
        s.source = t.source;
        s.info = t.info;
        s.current = t.id == m_current;
        s.viewStart = t.viewStart;
        s.viewLength = t.viewLength;
        s.hasSelection = t.hasSelection;
        s.selectionStart = t.selStart;
        s.selectionEnd = t.selEnd;
        s.hasBand = t.hasBand;
        s.bandLow = t.bandLow;
        s.bandHigh = t.bandHigh;
        s.measurements = t.measurements;
        s.annotations = t.annotations;
        s.bits = t.bits;
        s.bitsPerSymbol = t.bitsPerSymbol;
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<const ITool*> Workspace::analysisTools() const {
    std::vector<const ITool*> out;
    for (const auto& t : m_registry.tools()) out.push_back(t.get());
    return out;
}

void Workspace::requestApproval(int, const ActionRequest& request, std::function<void(bool, QString)> answer) {
    if (m_options.allowed.count(request.kind)) {
        answer(true, {});
        return;
    }
    answer(false, QStringLiteral("headless mode does not allow agents to %1 (start sigdigger-mcp with --allow).")
                      .arg(QLatin1String(agent::actionKindName(request.kind))));
}

QJsonArray Workspace::extraToolDefinitions() const {
    auto def = [](const char* name, const char* title, const QString& description, QJsonObject props, QStringList required) {
        return QJsonObject{{"name", QLatin1String(name)},
                           {"title", QLatin1String(title)},
                           {"description", description},
                           {"inputSchema", QJsonObject{{"type", "object"}, {"properties", props}, {"required", QJsonArray::fromStringList(required)}}},
                           {"annotations", QJsonObject{{"readOnlyHint", true}, {"openWorldHint", false}}}};
    };
    auto str = [](const char* d) { return QJsonObject{{"type", "string"}, {"description", QLatin1String(d)}}; };
    auto numb = [](const char* d) { return QJsonObject{{"type", QJsonArray{"number", "string"}}, {"description", QLatin1String(d)}}; };
    return QJsonArray{
        def("open_file", "Open file",
            QStringLiteral("Opens a signal file (raw IQ, SigMF, WAV) as a new tab (headless mode). Paths are relative to %1; "
                           "files outside it cannot be opened. Raw files say nothing about their samples: give format, "
                           "sample_rate and center_frequency when known (otherwise they are guessed from the extension and "
                           "the name).").arg(QDir::toNativeSeparators(m_options.root)),
            {{"path", str("File path")},
             {"format", str("Raw files: sample format, e.g. cf32 (complex float), cs16 (complex int16), cs8, cu8 (RTL-SDR), rf32, rs16")},
             {"sample_rate", numb("Sample rate (S/s), e.g. 2.4M")},
             {"center_frequency", numb("RF center frequency (Hz)")}},
            {"path"}),
        def("close_tab", "Close tab", QStringLiteral("Closes a tab (headless mode)."),
            {{"tab", QJsonObject{{"type", "integer"}, {"description", "Tab id"}}}}, {"tab"}),
    };
}

std::optional<std::variant<CallResult, agent::CallJob, ActionRequest>> Workspace::prepareExtra(const QString& name, const QJsonObject& args) {
    if (name == QLatin1String("open_file")) {
        const QString asked = args.value("path").toString();
        if (asked.isEmpty()) return fail(QStringLiteral("Give a path."));
        const QFileInfo info(QDir(m_options.root).filePath(asked));
        const QString canonical = info.canonicalFilePath();
        const QString root = QFileInfo(m_options.root).canonicalFilePath();
        if (canonical.isEmpty() || !info.isFile()) return fail(QStringLiteral("No file %1.").arg(asked));
        if (!(canonical + QLatin1Char('/')).startsWith(root + QLatin1Char('/')) || canonical == root)
            return fail(QStringLiteral("%1 is outside the folder agents may open (%2).").arg(asked, QDir::toNativeSeparators(root)));
        OpenOptions o;
        o.format = args.value("format").toString().trimmed();
        o.sampleRate = numValue(args, "sample_rate").value_or(0.0);
        if (const auto c = numValue(args, "center_frequency")) {
            o.hasCenter = true;
            o.centerFrequency = *c;
        }
        QString error, notes;
        const int id = openFile(canonical, o, &error, &notes);
        if (!id) return fail(QStringLiteral("Cannot open %1: %2").arg(asked, error));
        const Tab* t = tab(id);
        const auto n = t->source->sampleCount();
        return ok(QStringLiteral("Opened tab %1 \"%2\": %3 samples (%4) at %5, %6, center %7.%8%9")
                      .arg(id).arg(t->title).arg(n)
                      .arg(qs(formatTime(static_cast<double>(n) / t->info.sampleRate)), qs(formatRate(t->info.sampleRate)),
                           t->info.complex ? QStringLiteral("complex") : QStringLiteral("real"),
                           t->info.centerFrequency != 0 ? qs(formatFrequency(t->info.centerFrequency)) : QStringLiteral("unknown"),
                           notes.isEmpty() ? QString() : QStringLiteral("\n") + notes.trimmed(),
                           t->annotations.empty() ? QString() : QStringLiteral("\n%1 annotations from the file.").arg(t->annotations.size())),
                  QStringLiteral("tab %1").arg(id));
    }
    if (name == QLatin1String("close_tab")) {
        const auto id = numValue(args, "tab");
        const auto it = std::find_if(m_tabs.begin(), m_tabs.end(), [&](const Tab& t) { return id && t.id == static_cast<int>(*id); });
        if (it == m_tabs.end()) return fail(QStringLiteral("There is no such tab."));
        const int closed = it->id;
        m_tabs.erase(it);
        if (m_current == closed) m_current = m_tabs.empty() ? 0 : m_tabs.back().id;
        return ok(QStringLiteral("Closed tab %1.").arg(closed), QStringLiteral("closed"));
    }
    return std::nullopt;
}

std::variant<CallResult, ActionRequest> Workspace::prepareAction(const QString& name, const QJsonObject& args) {
    if (name == QLatin1String("add_python_tool")) return fail(QStringLiteral("Python tools need the SigDigger window (not headless mode)."));
    if (name == QLatin1String("playback")) return fail(QStringLiteral("There is nothing to play in headless mode (no window)."));
    QString err;
    auto snap = agent::findTab(args, *this, &err);
    if (!snap) return fail(err);
    const int id = snap->id;
    const double fs = snap->info.sampleRate;
    ActionRequest req;
    req.kind = ActionKind::View;
    auto gone = [id] { return fail(QStringLiteral("Tab %1 was closed.").arg(id)); };

    if (name == QLatin1String("switch_tab")) {
        req.title = QStringLiteral("Switch to tab %1").arg(id);
        req.apply = [this, id, gone](std::any&) {
            if (!tab(id)) return gone();
            m_current = id;
            return ok(QStringLiteral("Tab %1 is current.").arg(id), QStringLiteral("tab %1").arg(id));
        };
        return req;
    }
    if (name == QLatin1String("set_view")) {
        auto r = agent::rangeArg(args, *snap, agent::DefaultRange::View, &err);
        if (!r) return fail(err);
        req.title = QStringLiteral("Show %1 of tab %2").arg(agent::rangeText(*r, fs)).arg(id);
        req.apply = [this, id, r = *r, gone](std::any&) {
            Tab* t = tab(id);
            if (!t) return gone();
            t->viewStart = static_cast<double>(r.start);
            t->viewLength = static_cast<double>(r.length);
            m_current = id;
            return ok(QStringLiteral("Tab %1 shows samples %2-%3 (the range \"view\" refers to).").arg(id).arg(r.start).arg(r.end() - 1),
                      QStringLiteral("view set"));
        };
        return req;
    }
    if (name == QLatin1String("select")) {
        const bool clear = args.value("clear").toBool();
        const bool hasTime = args.contains("start") || args.contains("start_time") || args.contains("length") || args.contains("duration");
        std::optional<agent::SampleRange> r;
        if (hasTime) {
            r = agent::rangeArg(args, *snap, agent::DefaultRange::Whole, &err);
            if (!r) return fail(err);
        }
        const auto lo = numValue(args, "band_low"), hi = numValue(args, "band_high");
        if ((lo || hi) && (!lo || !hi || *hi <= *lo)) return fail(QStringLiteral("Give both band_low and band_high (low < high)."));
        if (!clear && !r && !lo) return fail(QStringLiteral("Give a time range, a band (band_low/band_high) or clear."));
        req.title = clear ? QStringLiteral("Clear the selection of tab %1").arg(id) : QStringLiteral("Select in tab %1").arg(id);
        req.apply = [this, id, clear, r, lo, hi, gone](std::any&) {
            Tab* t = tab(id);
            if (!t) return gone();
            if (clear) {
                t->hasSelection = t->hasBand = false;
                return ok(QStringLiteral("Tab %1: nothing selected.").arg(id), QStringLiteral("cleared"));
            }
            if (r) {
                t->hasSelection = true;
                t->selStart = r->start;
                t->selEnd = r->end();
            }
            if (lo) {
                t->hasBand = true;
                t->bandLow = *lo;
                t->bandHigh = *hi;
            }
            return ok(QStringLiteral("Selected in tab %1 (\"selection\" and the band of later tool calls refer to it).").arg(id), QStringLiteral("selected"));
        };
        return req;
    }
    if (name == QLatin1String("annotate")) {
        auto r = agent::rangeArg(args, *snap, agent::DefaultRange::View, &err);
        if (!r) return fail(err);
        Annotation a;
        a.start = r->start;
        a.length = r->length;
        a.label = args.value("label").toString().toStdString();
        a.comment = args.value("comment").toString().toStdString();
        a.freqLow = numValue(args, "freq_low").value_or(0.0);
        a.freqHigh = numValue(args, "freq_high").value_or(0.0);
        req.title = QStringLiteral("Annotate %1 in tab %2").arg(qs(a.label)).arg(id);
        req.apply = [this, id, a, gone](std::any&) {
            Tab* t = tab(id);
            if (!t) return gone();
            t->annotations.push_back(a);
            return ok(QStringLiteral("Annotation \"%1\" added (tab %2 has %3).").arg(qs(a.label)).arg(id).arg(t->annotations.size()), qs(a.label));
        };
        return req;
    }
    if (name == QLatin1String("set_signal_info")) {
        const auto rate = numValue(args, "sample_rate");
        const auto center = numValue(args, "center_frequency");
        if (!rate && !center) return fail(QStringLiteral("Give sample_rate and/or center_frequency."));
        if (rate && *rate <= 0) return fail(QStringLiteral("sample_rate must be positive."));
        req.kind = ActionKind::Create;
        req.title = QStringLiteral("Change the signal info of tab %1").arg(id);
        req.apply = [this, id, rate, center, gone](std::any&) {
            Tab* t = tab(id);
            if (!t) return gone();
            if (rate) t->info.sampleRate = *rate;
            if (center) t->info.centerFrequency = *center;
            return ok(QStringLiteral("Tab %1: %2, center %3.").arg(id).arg(qs(formatRate(t->info.sampleRate)), qs(formatFrequency(t->info.centerFrequency))),
                      QStringLiteral("info set"));
        };
        return req;
    }
    if (name == QLatin1String("open_tool_output")) {
        auto setup = agent::toolCallSetup(args, *snap, *this, &err);
        if (!setup) return fail(err);
        auto shot = std::make_shared<agent::TabSnapshot>(std::move(*snap));
        const agent::ToolCallSetup st = *setup;
        req.kind = ActionKind::Create;
        req.title = QStringLiteral("Open the output of %1 as a tab").arg(qs(st.tool->info().name));
        req.compute = [st, shot](JobControl& control) -> std::any { return agent::runTool(st, *shot, control); };
        const bool reports = m_options.policy.allowToolReports;
        req.apply = [this, st, shot, reports](std::any& computed) {
            const auto& run = std::any_cast<const agent::ToolRun&>(computed);
            const QString toolName = qs(st.tool->info().name);
            const QString report = qs(run.report).left(4000);
            if (Tab* src = tab(shot->id)) {
                for (const auto& [k, v] : run.measurements) src->measurements[k] = v;
                src->annotations.insert(src->annotations.end(), run.annotations.begin(), run.annotations.end());
            }
            if (!run.samples) {
                return ok(QStringLiteral("%1 produced no output signal (its measurements and annotations were added to tab %2).%3")
                              .arg(toolName).arg(shot->id).arg(reports && !report.isEmpty() ? QStringLiteral("\nReport:\n") + report : QString()),
                          QStringLiteral("no output"));
            }
            Tab t;
            t.title = run.outputName.empty() ? toolName : qs(run.outputName);
            t.origin = QStringLiteral("%1 of %2 by an AI agent").arg(toolName, shot->title);
            t.source = run.samples;
            t.info = run.info;
            t.bits = run.bits;
            t.bitsPerSymbol = run.bitsPerSymbol;
            if (run.measurements.count("symbol_rate")) t.measurements["symbol_rate"] = run.measurements.at("symbol_rate");
            const int newId = addTab(std::move(t));
            QString text = QStringLiteral("Opened tab %1: %2 samples at %3%4.").arg(newId).arg(run.samples->sampleCount())
                               .arg(qs(formatRate(run.info.sampleRate)),
                                    run.bits && !run.bits->empty() ? QStringLiteral(", %1 bits").arg(run.bits->size()) : QString());
            if (reports && !report.isEmpty()) text += QStringLiteral("\nReport:\n") + report;
            return ok(text, QStringLiteral("opened tab %1").arg(newId));
        };
        return req;
    }
    return fail(QStringLiteral("Unknown action \"%1\".").arg(name));
}

} // namespace sd::headless

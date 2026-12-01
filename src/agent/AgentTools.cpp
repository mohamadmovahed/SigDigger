// SPDX-License-Identifier: GPL-3.0-or-later
#include "agent/AgentTools.h"

#include "core/Units.h"
#include "dsp/Analysis.h"
#include "dsp/Spectrum.h"

#include <QJsonDocument>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <complex>

namespace sd::agent {

namespace {

// ---- limits ------------------------------------------------------------------------------------------
constexpr std::uint64_t kMaxTextSamples = 1 << 16;             ///< raw samples in one reply, whatever the policy
constexpr std::uint64_t kMaxTextBits = 1 << 18;                ///< raw bits in one reply
constexpr std::uint64_t kStatsScan = std::uint64_t{1} << 26;   ///< signal_statistics reads at most 64 M samples
constexpr std::uint64_t kPreviewBits = 256;                    ///< run_analysis_tool bits preview

QString qs(const std::string& s) {
    return QString::fromStdString(s);
}
QString freqText(double hz) {
    return qs(formatFrequency(hz));
}
QString timeText(double seconds) {
    return qs(formatTime(seconds));
}
QString db(double v) {
    return std::isfinite(v) ? QString::number(v, 'f', 1) + QStringLiteral(" dB") : QStringLiteral("-inf dB");
}

CallResult error(const QString& text) {
    return {text, true, QStringLiteral("error: ") + text.section(QLatin1Char('\n'), 0, 0)};
}
CallResult cancelled() {
    return {QStringLiteral("Cancelled."), true, QStringLiteral("cancelled")};
}

// ---- JSON schema helpers -----------------------------------------------------------------------------

QJsonObject prop(const char* type, const QString& description) {
    return {{"type", QLatin1String(type)}, {"description", description}};
}
QJsonObject intProp(const QString& description, std::int64_t min = 0) {
    QJsonObject o = prop("integer", description);
    o["minimum"] = static_cast<qint64>(min);
    return o;
}
/// A number that may also be given as text with an SI suffix ("2.4M").
QJsonObject numProp(const QString& description) {
    return QJsonObject{{"type", QJsonArray{"number", "string"}}, {"description", description}};
}
QJsonObject tabProp() {
    return intProp(QStringLiteral("Tab id from list_tabs. Omit for the tab the user is looking at."), 0);
}
void addRange(QJsonObject& props) {
    props["start"] = intProp(QStringLiteral("First sample (0-based)."));
    props["length"] = intProp(QStringLiteral("Number of samples."), 1);
    props["start_time"] = numProp(QStringLiteral("Start in seconds (instead of start)."));
    props["duration"] = numProp(QStringLiteral("Duration in seconds (instead of length)."));
    props["selection"] = prop("boolean", QStringLiteral("Use the user's selected time range (overrides the others)."));
    props["view"] = prop("boolean", QStringLiteral("Use the visible window (what the user sees now)."));
}
QString rangeHelp(const QString& fallback) {
    return QStringLiteral(" Range: start/length (samples), start_time/duration (seconds), selection=true or view=true; "
                          "default: %1.").arg(fallback);
}

QJsonObject tool(const char* name, const char* title, const QString& description, QJsonObject props,
                 QStringList required = {}) {
    QJsonObject schema{{"type", "object"}, {"properties", props}};
    if (!required.isEmpty()) schema["required"] = QJsonArray::fromStringList(required);
    return QJsonObject{{"name", QLatin1String(name)},
                       {"title", QLatin1String(title)},
                       {"description", description},
                       {"inputSchema", schema},
                       {"annotations", QJsonObject{{"title", QLatin1String(title)},
                                                   {"readOnlyHint", true},
                                                   {"destructiveHint", false},
                                                   {"openWorldHint", false}}}};
}
/// A tool that changes something: shown to clients as not read-only.
QJsonObject action(const char* name, const char* title, const QString& description, QJsonObject props,
                   QStringList required = {}) {
    QJsonObject t = tool(name, title, description, std::move(props), std::move(required));
    t["annotations"] = QJsonObject{{"title", QLatin1String(title)},
                                   {"readOnlyHint", false},
                                   {"destructiveHint", false},
                                   {"openWorldHint", false}};
    return t;
}

// ---- argument access ---------------------------------------------------------------------------------

std::optional<double> numArg(const QJsonObject& a, const char* key) {
    const QJsonValue v = a.value(QLatin1String(key));
    if (v.isDouble()) return v.toDouble();
    if (v.isString()) {
        double x = 0;
        if (parseSI(v.toString().trimmed().toStdString(), x)) return x;
    }
    return std::nullopt;
}
std::optional<std::int64_t> intArg(const QJsonObject& a, const char* key) {
    if (const auto v = numArg(a, key)) return static_cast<std::int64_t>(std::llround(*v));
    return std::nullopt;
}
std::uint64_t uintArg(const QJsonObject& a, const char* key, std::uint64_t fallback) {
    const auto v = intArg(a, key);
    return v && *v >= 0 ? static_cast<std::uint64_t>(*v) : fallback;
}
bool boolArg(const QJsonObject& a, const char* key, bool fallback) {
    const QJsonValue v = a.value(QLatin1String(key));
    if (v.isBool()) return v.toBool();
    if (v.isDouble()) return v.toDouble() != 0;
    if (v.isString()) return v.toString() == QLatin1String("true") || v.toString() == QLatin1String("1");
    return fallback;
}

std::optional<TabSnapshot> findTabImpl(const QJsonObject& a, const Workspace& ws, QString* err) {
    auto tabs = ws.tabs();
    if (tabs.empty()) {
        *err = QStringLiteral("No signal is open in SigDigger. Ask the user to open a recording.");
        return std::nullopt;
    }
    if (const auto id = intArg(a, "tab")) {
        for (auto& t : tabs)
            if (t.id == *id) return std::move(t);
        *err = QStringLiteral("There is no tab %1. Call list_tabs for the open tabs.").arg(*id);
        return std::nullopt;
    }
    for (auto& t : tabs)
        if (t.current) return std::move(t);
    return std::move(tabs.front());
}

/// Empty when the policy lets the agent read `count` raw values (samples or bits) of `ranges`.
QString rawCheck(const TabSnapshot& t, const std::vector<SampleRange>& ranges, std::uint64_t count, const DataPolicy& p,
                 bool bits) {
    using L = DataPolicy::Level;
    const QString what = bits ? QStringLiteral("demodulated bits") : QStringLiteral("IQ samples");
    if (p.level == L::StatisticsOnly) {
        return QStringLiteral("The user's data policy allows statistics only: %1 cannot be read. Use tab_summary, "
                              "signal_statistics, spectrum, find_bursts or run_analysis_tool, or ask the user to allow "
                              "raw samples in SigDigger's AI Agents panel.").arg(what);
    }
    if (p.level == L::Limited && count > p.maxSamplesPerCall) {
        return QStringLiteral("The user's data policy allows at most %1 raw values per call; this asks for %2 %3. "
                              "Read fewer (or use step to decimate).").arg(p.maxSamplesPerCall).arg(count).arg(what);
    }
    const std::uint64_t cap = bits ? kMaxTextBits : kMaxTextSamples;
    if (count > cap) return QStringLiteral("At most %1 %2 can be returned in one call; this asks for %3.").arg(cap).arg(what).arg(count);
    if (p.level == L::Limited && p.selectionOnly && !bits) {
        if (!t.hasSelection) {
            return QStringLiteral("The user's data policy allows raw samples only from inside their selection, and "
                                  "nothing is selected in tab %1.").arg(t.id);
        }
        for (const SampleRange& r : ranges) {
            if (r.start < t.selectionStart || r.end() > t.selectionEnd) {
                return QStringLiteral("The user's data policy allows raw samples only from inside their selection "
                                      "(samples %1-%2).").arg(t.selectionStart).arg(t.selectionEnd - 1);
            }
        }
    }
    return {};
}

QString num(double v, int digits = 6) {
    return QString::number(v, 'g', digits);
}

QString infoText(const SignalInfo& i) {
    return QStringLiteral("%1, %2%3").arg(qs(formatRate(i.sampleRate)),
                                          i.complex ? QStringLiteral("complex") : QStringLiteral("real"),
                                          i.centerFrequency != 0.0 ? QStringLiteral(", center ") + freqText(i.centerFrequency)
                                                                   : QStringLiteral(", center frequency unknown (0)"));
}

QString tabLine(const TabSnapshot& t) {
    const auto n = t.source ? t.source->sampleCount() : 0;
    QString s = QStringLiteral("tab %1%2 \"%3\": %4 samples (%5), %6")
                    .arg(t.id)
                    .arg(t.current ? QStringLiteral(" (current)") : QString(), t.title)
                    .arg(n)
                    .arg(timeText(static_cast<double>(n) / t.info.sampleRate), infoText(t.info));
    if (t.live) s += QStringLiteral(", LIVE (growing; samples before %1 are gone)").arg(t.firstKept);
    if (t.hasSelection) s += QStringLiteral(", selection %1-%2").arg(t.selectionStart).arg(t.selectionEnd - 1);
    if (t.hasBand) s += QStringLiteral(", band %1 .. %2").arg(freqText(t.bandLow), freqText(t.bandHigh));
    if (t.bits && !t.bits->empty()) s += QStringLiteral(", %1 demodulated bits").arg(t.bits->size());
    return s;
}

QString typeName(ParamDef::Type t) {
    switch (t) {
    case ParamDef::Type::Integer: return QStringLiteral("integer");
    case ParamDef::Type::Real: return QStringLiteral("number");
    case ParamDef::Type::Boolean: return QStringLiteral("boolean");
    case ParamDef::Type::Choice: return QStringLiteral("choice");
    case ParamDef::Type::Text: return QStringLiteral("text");
    case ParamDef::Type::SaveFile: return QStringLiteral("file (not available to agents; always empty)");
    }
    return {};
}

const char* fillText(Fill f) {
    switch (f) {
    case Fill::BandCenter: return "center of the selected band";
    case Fill::BandWidth: return "width of the selected band";
    case Fill::BandLow: return "lower edge of the selected band";
    case Fill::BandHigh: return "upper edge of the selected band";
    case Fill::SymbolRate: return "measured symbol rate";
    case Fill::Carrier: return "measured carrier";
    case Fill::SampleRate: return "sample rate";
    case Fill::None: break;
    }
    return "";
}

QString paramText(const ParamDef& d) {
    QString s = QStringLiteral("  - %1 (%2): %3").arg(qs(d.id), typeName(d.type), qs(d.label));
    switch (d.type) {
    case ParamDef::Type::Integer:
        s += QStringLiteral(". Default %1, range %2..%3").arg(d.defaultValue).arg(d.min).arg(d.max);
        break;
    case ParamDef::Type::Real:
        s += QStringLiteral(". Default %1%2").arg(num(d.defaultReal), d.unit.empty() ? QString() : QStringLiteral(" ") + qs(d.unit));
        if (d.minReal > -1e299 || d.maxReal < 1e299) s += QStringLiteral(", range %1..%2").arg(num(d.minReal), num(d.maxReal));
        if (d.fill != Fill::None) s += QStringLiteral("; when omitted, the tab's %1 if there is one").arg(QLatin1String(fillText(d.fill)));
        break;
    case ParamDef::Type::Boolean:
        s += QStringLiteral(". Default %1").arg(d.defaultValue ? QStringLiteral("true") : QStringLiteral("false"));
        break;
    case ParamDef::Type::Choice: {
        QStringList c;
        for (std::size_t i = 0; i < d.choices.size(); ++i) c << QStringLiteral("%1=\"%2\"").arg(i).arg(qs(d.choices[i]));
        s += QStringLiteral(". Default %1. Index or name of: %2").arg(d.defaultValue).arg(c.join(QStringLiteral(", ")));
        break;
    }
    case ParamDef::Type::Text:
        if (!d.defaultText.empty()) s += QStringLiteral(". Default \"%1\"").arg(qs(d.defaultText));
        break;
    case ParamDef::Type::SaveFile: break;
    }
    if (!d.tooltip.empty()) s += QStringLiteral(". ") + qs(d.tooltip);
    return s;
}

QString toolDetails(const ITool& t) {
    const ToolInfo info = t.info();
    QString s = QStringLiteral("%1 — %2 [%3]\n%4\n").arg(qs(info.id), qs(info.name), qs(info.category), qs(info.description));
    const auto defs = t.params();
    if (defs.empty()) {
        s += QStringLiteral("Parameters: none\n");
    } else {
        s += QStringLiteral("Parameters:\n");
        for (const ParamDef& d : defs) s += paramText(d) + QLatin1Char('\n');
    }
    return s;
}

const ITool* findAnalysisTool(const Workspace& ws, const QString& id) {
    for (const ITool* t : ws.analysisTools())
        if (qs(t->info().id) == id) return t;
    return nullptr;
}

std::optional<double> fillValue(Fill fill, const TabSnapshot& tab, bool hasBand, double lo, double hi) {
    auto meas = [&](const char* k) -> std::optional<double> {
        const auto it = tab.measurements.find(k);
        return it != tab.measurements.end() && it->second > 0 ? std::optional<double>(it->second) : std::nullopt;
    };
    switch (fill) {
    case Fill::BandCenter: return hasBand ? std::optional<double>((lo + hi) / 2) : std::nullopt;
    case Fill::BandWidth: return hasBand ? std::optional<double>(hi - lo) : std::nullopt;
    case Fill::BandLow: return hasBand ? std::optional<double>(lo) : std::nullopt;
    case Fill::BandHigh: return hasBand ? std::optional<double>(hi) : std::nullopt;
    case Fill::SymbolRate:
        if (auto v = meas("cursor_rate")) return v;
        return meas("symbol_rate");
    case Fill::Carrier: {
        const auto it = tab.measurements.find("carrier");
        if (it != tab.measurements.end()) return it->second;
        return hasBand ? std::optional<double>((lo + hi) / 2) : std::nullopt;
    }
    case Fill::SampleRate: return tab.info.sampleRate;
    case Fill::None: break;
    }
    return std::nullopt;
}

QString bitsHex(const BitBuffer& b, std::uint64_t start, std::uint64_t n) {
    QString out;
    for (std::uint64_t i = 0; i < n; i += 4) {
        unsigned v = 0;
        const std::uint64_t k = std::min<std::uint64_t>(4, n - i);
        for (std::uint64_t j = 0; j < k; ++j) v = (v << 1) | (b.bit(start + i + j) ? 1u : 0u);
        v <<= (4 - k);
        out += QLatin1Char("0123456789abcdef"[v]);
        if ((i / 4) % 8 == 7) out += QLatin1Char(' ');
    }
    return out.trimmed();
}
QString bitsBinary(const BitBuffer& b, std::uint64_t start, std::uint64_t n) {
    QString out;
    for (std::uint64_t i = 0; i < n; ++i) {
        if (i && i % 8 == 0) out += QLatin1Char(' ');
        out += b.bit(start + i) ? QLatin1Char('1') : QLatin1Char('0');
    }
    return out;
}

/// Signals in a PSD: regions above noise + threshold, merged, strongest first.
struct SpectralSignal {
    double low = 0, high = 0, peakFreq = 0, peakDb = 0;
};
std::vector<SpectralSignal> findSignals(const Psd& psd, double fs, double noiseDb, double thresholdDb, std::size_t maxCount) {
    std::vector<SpectralSignal> out;
    const auto& p = psd.averageDb;
    const std::size_t n = p.size();
    // Smooth over 3 bins so noise does not split a signal.
    std::vector<float> s(n);
    for (std::size_t i = 0; i < n; ++i) {
        const float a = p[i > 0 ? i - 1 : i], b = p[i], c = p[i + 1 < n ? i + 1 : i];
        s[i] = (a + b + c) / 3.0f;
    }
    const double level = noiseDb + thresholdDb;
    for (std::size_t i = 0; i < n;) {
        if (s[i] < level) {
            ++i;
            continue;
        }
        std::size_t j = i;
        std::size_t peak = i;
        while (j < n && s[j] >= level - 3.0) { // keep going through small dips
            if (p[j] > p[peak]) peak = j;
            ++j;
        }
        SpectralSignal sig;
        sig.low = psd.binFrequency(i, fs);
        sig.high = psd.binFrequency(j - 1, fs) + fs / static_cast<double>(n);
        sig.peakFreq = psd.binFrequency(peak, fs);
        sig.peakDb = p[peak];
        out.push_back(sig);
        i = j;
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.peakDb > b.peakDb; });
    if (out.size() > maxCount) out.resize(maxCount);
    return out;
}

} // namespace

// ---- public helpers ----------------------------------------------------------------------------------

const char* actionKindName(ActionKind kind) {
    switch (kind) {
    case ActionKind::View: return "change the view";
    case ActionKind::Create: return "open tabs and change signal properties";
    case ActionKind::Code: return "add Python tools";
    }
    return "";
}

bool isActionTool(const QString& name) {
    static const QStringList names{"switch_tab", "set_view", "select", "annotate", "playback",
                                   "open_tool_output", "set_signal_info", "add_python_tool"};
    return names.contains(name);
}

std::optional<TabSnapshot> findTab(const QJsonObject& args, const Workspace& ws, QString* error) {
    QString e;
    auto t = findTabImpl(args, ws, &e);
    if (!t && error) *error = e;
    return t;
}

QString rangeText(const SampleRange& r, double fs) {
    return QStringLiteral("samples %1-%2 (%3 samples, %4 from %5)")
        .arg(r.start)
        .arg(r.end() - 1)
        .arg(r.length)
        .arg(timeText(static_cast<double>(r.length) / fs), timeText(static_cast<double>(r.start) / fs));
}

std::optional<SampleRange> rangeArg(const QJsonObject& a, const TabSnapshot& t, DefaultRange fallback, QString* err) {
    const std::uint64_t size = t.source ? t.source->sampleCount() : 0;
    if (size == 0) {
        *err = QStringLiteral("Tab %1 has no samples (yet).").arg(t.id);
        return std::nullopt;
    }
    const double fs = t.info.sampleRate;
    if (boolArg(a, "selection", false)) {
        if (!t.hasSelection) {
            *err = QStringLiteral("The user has no time range selected in tab %1.").arg(t.id);
            return std::nullopt;
        }
        return SampleRange{t.selectionStart, t.selectionEnd - t.selectionStart};
    }
    const bool view = boolArg(a, "view", false);
    const bool given = a.contains("start") || a.contains("length") || a.contains("start_time") || a.contains("duration");
    if (view || (!given && fallback == DefaultRange::View)) {
        const auto s = static_cast<SamplePos>(std::clamp(std::floor(t.viewStart), 0.0, static_cast<double>(size - 1)));
        const auto e = static_cast<SamplePos>(std::clamp(std::ceil(t.viewStart + t.viewLength), static_cast<double>(s + 1), static_cast<double>(size)));
        return SampleRange{s, e - s};
    }
    std::uint64_t start = uintArg(a, "start", 0);
    if (const auto st = numArg(a, "start_time")) start = static_cast<std::uint64_t>(std::max(0.0, std::llround(*st * fs) * 1.0));
    if (start >= size) {
        *err = QStringLiteral("The start (sample %1) is past the end of the signal (%2 samples, %3).")
                   .arg(start).arg(size).arg(timeText(static_cast<double>(size) / fs));
        return std::nullopt;
    }
    std::uint64_t length = uintArg(a, "length", size - start);
    if (const auto d = numArg(a, "duration")) length = static_cast<std::uint64_t>(std::max(1.0, std::round(*d * fs)));
    length = std::min(length, size - start);
    if (length == 0) {
        *err = QStringLiteral("The range is empty.");
        return std::nullopt;
    }
    return SampleRange{start, length};
}

ParamValues paramValuesFromJson(const std::vector<ParamDef>& defs, const QJsonObject& json, const TabSnapshot* tab,
                                const ToolCallSetup* band, QString* err) {
    ParamValues v;
    for (const ParamDef& d : defs) {
        switch (d.type) {
        case ParamDef::Type::Text: v.setText(d.id, d.defaultText); break;
        case ParamDef::Type::SaveFile: v.setText(d.id, {}); break;
        case ParamDef::Type::Real: {
            double x = d.defaultReal;
            if (tab && d.fill != Fill::SampleRate) {
                const bool hb = band ? band->hasBand : tab->hasBand;
                const double lo = band ? band->bandLow : tab->bandLow, hi = band ? band->bandHigh : tab->bandHigh;
                if (const auto f = fillValue(d.fill, *tab, hb, lo, hi)) x = *f;
            }
            v.setReal(d.id, x);
            break;
        }
        default: v.set(d.id, d.defaultValue);
        }
    }
    for (auto it = json.begin(); it != json.end(); ++it) {
        const std::string key = it.key().toStdString();
        const auto d = std::find_if(defs.begin(), defs.end(), [&](const ParamDef& p) { return p.id == key; });
        if (d == defs.end()) {
            QStringList ids;
            for (const ParamDef& p : defs) ids << qs(p.id);
            if (err) *err = QStringLiteral("Unknown parameter \"%1\". Parameters: %2").arg(it.key(), ids.join(QStringLiteral(", ")));
            return {};
        }
        const QJsonValue val = it.value();
        auto number = [&]() -> std::optional<double> {
            if (val.isDouble()) return val.toDouble();
            if (val.isBool()) return val.toBool() ? 1.0 : 0.0;
            double x = 0;
            if (val.isString() && parseSI(val.toString().trimmed().toStdString(), x)) return x;
            return std::nullopt;
        };
        switch (d->type) {
        case ParamDef::Type::Integer: {
            const auto n = number();
            if (!n) {
                if (err) *err = QStringLiteral("Parameter \"%1\" needs a number.").arg(it.key());
                return {};
            }
            const auto i = static_cast<std::int64_t>(std::llround(*n));
            if (i < d->min || i > d->max) {
                if (err) *err = QStringLiteral("Parameter \"%1\" must be between %2 and %3.").arg(it.key()).arg(d->min).arg(d->max);
                return {};
            }
            v.set(d->id, i);
            break;
        }
        case ParamDef::Type::Real: {
            const auto n = number();
            if (!n || !std::isfinite(*n)) {
                if (err) *err = QStringLiteral("Parameter \"%1\" needs a number (SI suffixes allowed: 2.4M, 12.5k).").arg(it.key());
                return {};
            }
            if (*n < d->minReal || *n > d->maxReal) {
                if (err) *err = QStringLiteral("Parameter \"%1\" must be between %2 and %3.").arg(it.key(), num(d->minReal), num(d->maxReal));
                return {};
            }
            v.setReal(d->id, *n);
            break;
        }
        case ParamDef::Type::Boolean: {
            const auto n = number();
            v.set(d->id, n && *n != 0 ? 1 : 0);
            break;
        }
        case ParamDef::Type::Choice: {
            std::optional<std::int64_t> index;
            if (val.isDouble()) {
                index = static_cast<std::int64_t>(val.toDouble());
            } else {
                const QString want = val.toString().trimmed();
                for (std::size_t i = 0; i < d->choices.size() && !index; ++i)
                    if (qs(d->choices[i]).compare(want, Qt::CaseInsensitive) == 0) index = static_cast<std::int64_t>(i);
                for (std::size_t i = 0; i < d->choices.size() && !index; ++i)
                    if (!want.isEmpty() && qs(d->choices[i]).startsWith(want, Qt::CaseInsensitive)) index = static_cast<std::int64_t>(i);
            }
            if (!index || *index < 0 || *index >= static_cast<std::int64_t>(d->choices.size())) {
                if (err) *err = QStringLiteral("Parameter \"%1\" must be one of:\n%2").arg(it.key(), paramText(*d));
                return {};
            }
            v.set(d->id, *index);
            break;
        }
        case ParamDef::Type::Text:
            v.setText(d->id, val.isString() ? val.toString().toStdString() : QString::number(val.toDouble(), 'g', 17).toStdString());
            break;
        case ParamDef::Type::SaveFile:
            if (!val.toString().isEmpty()) {
                if (err) *err = QStringLiteral("Agents cannot write files: leave \"%1\" out.").arg(it.key());
                return {};
            }
            break;
        }
    }
    return v;
}

std::optional<ToolCallSetup> toolCallSetup(const QJsonObject& args, const TabSnapshot& tab, const Workspace& ws, QString* err) {
    const QString id = args.value("tool").toString().trimmed();
    const ITool* t = findAnalysisTool(ws, id);
    if (!t) {
        *err = QStringLiteral("No tool \"%1\". Call list_analysis_tools for the ids.").arg(id);
        return std::nullopt;
    }
    auto r = rangeArg(args, tab, DefaultRange::Whole, err);
    if (!r) return std::nullopt;
    ToolCallSetup setup;
    setup.tool = t;
    setup.begin = r->start;
    setup.end = r->end();
    setup.hasBand = tab.hasBand && !boolArg(args, "no_band", false);
    setup.bandLow = tab.bandLow;
    setup.bandHigh = tab.bandHigh;
    const auto lo = numArg(args, "band_low"), hi = numArg(args, "band_high");
    if (lo || hi) {
        if (!lo || !hi || *hi <= *lo) {
            *err = QStringLiteral("Give both band_low and band_high (baseband Hz, low < high).");
            return std::nullopt;
        }
        setup.hasBand = true;
        setup.bandLow = *lo;
        setup.bandHigh = *hi;
    }
    QString perr;
    setup.values = paramValuesFromJson(t->params(), args.value("params").toObject(), &tab, &setup, &perr);
    if (!perr.isEmpty()) {
        *err = perr + QStringLiteral("\n\n") + toolDetails(*t);
        return std::nullopt;
    }
    if (const std::string v = t->validate(setup.values, toolInput(setup, tab)); !v.empty()) {
        *err = qs(v) + QStringLiteral("\n\n") + toolDetails(*t);
        return std::nullopt;
    }
    return setup;
}

ToolInput toolInput(const ToolCallSetup& s, const TabSnapshot& tab) {
    return ToolInput{*tab.source, tab.info, s.begin, s.end, s.hasBand, s.bandLow, s.bandHigh, tab.measurements};
}

ToolRun runTool(const ToolCallSetup& setup, const TabSnapshot& tab, JobControl& control) {
    SignalWriter writer;
    ToolOutput out{writer, tab.info, {}, {}, {}, 0, {}, {}, {}};
    control.setTotal(setup.end - setup.begin);
    setup.tool->run(toolInput(setup, tab), setup.values, out, control);
    ToolRun run;
    run.report = out.report;
    run.outputName = out.outputName;
    run.info = out.info;
    run.bitsPerSymbol = out.bitsPerSymbol;
    run.annotations = std::move(out.annotations);
    run.measurements = std::move(out.measurements);
    run.constellation = std::move(out.constellation);
    if (!out.bits.empty()) run.bits = std::make_shared<BitBuffer>(std::move(out.bits));
    if (!control.cancelled() && writer.sampleCount() > 0)
        run.samples = writer.finish(out.outputName.empty() ? setup.tool->info().name : out.outputName);
    return run;
}

// ---- policy ------------------------------------------------------------------------------------------

QString DataPolicy::describe() const {
    QString s;
    switch (level) {
    case Level::StatisticsOnly: s = QStringLiteral("statistics only (no raw IQ samples or demodulated bits)"); break;
    case Level::Limited:
        s = QStringLiteral("limited: up to %1 raw samples (or bits) per call%2")
                .arg(maxSamplesPerCall)
                .arg(selectionOnly ? QStringLiteral(", samples only from inside the user's selection") : QString());
        break;
    case Level::Full: s = QStringLiteral("full access to raw samples and bits"); break;
    }
    if (!allowToolReports) s += QStringLiteral("; analysis tool reports hidden");
    return s;
}

// ---- definitions -------------------------------------------------------------------------------------

QJsonArray toolDefinitions() {
    QJsonArray tools;
    tools.append(tool("list_tabs", "List tabs",
                      QStringLiteral("Lists the signal tabs open in SigDigger: id, title, length, sample rate, center "
                                     "frequency, live or not, the user's selection and band. Start here."),
                      {}));
    tools.append(tool("tab_summary", "Tab summary",
                      QStringLiteral("Overview of one tab: file, sample rate, center frequency, duration, visible window, "
                                     "selection, band, measurements (symbol rate, carrier, ...), annotations, demodulated "
                                     "bits, and the user's data policy."),
                      {{"tab", tabProp()}}));
    {
        QJsonObject p{{"tab", tabProp()}};
        addRange(p);
        p["step"] = intProp(QStringLiteral("Return every step-th sample (decimation, no filtering). Default 1."), 1);
        p["format"] = QJsonObject{{"type", "string"}, {"enum", QJsonArray{"iq", "polar"}},
                                  {"description", "iq (default): I and Q; polar: magnitude in dB and phase in degrees"}};
        tools.append(tool("read_samples", "Read samples",
                          QStringLiteral("Raw IQ samples of a range (one line per sample with its index). Limited by the "
                                         "user's data policy; prefer signal_statistics / spectrum for anything long.") +
                              rangeHelp(QStringLiteral("required")),
                          p));
    }
    {
        QJsonObject p{{"tab", tabProp()}};
        p["start"] = intProp(QStringLiteral("First bit (0-based). Default 0."));
        p["length"] = intProp(QStringLiteral("Number of bits. Default 1024."), 1);
        p["format"] = QJsonObject{{"type", "string"}, {"enum", QJsonArray{"hex", "binary"}}, {"description", "hex (default) or binary"}};
        tools.append(tool("read_bits", "Read bits",
                          QStringLiteral("Demodulated bits of a tab made by a demodulator (see list_tabs), as hex or binary "
                                         "lines with their bit offsets. Limited by the user's data policy."),
                          p));
    }
    {
        QJsonObject p{{"tab", tabProp()}};
        addRange(p);
        p["blocks"] = intProp(QStringLiteral("Parts of the power profile, 1..200. Default 20."), 1);
        tools.append(tool("signal_statistics", "Signal statistics",
                          QStringLiteral("Power statistics of a range: mean and peak power (dBFS), crest factor, DC offset, "
                                         "I/Q amplitude and phase imbalance, clipping, and a power profile over time (shows "
                                         "bursts, fading, gaps). Reads at most 64 M samples.") +
                              rangeHelp(QStringLiteral("the whole signal")),
                          p));
    }
    {
        QJsonObject p{{"tab", tabProp()}};
        addRange(p);
        p["fft_size"] = intProp(QStringLiteral("FFT size, 64..65536 (frequency resolution = sample rate / size). Default 4096."), 64);
        p["bins"] = intProp(QStringLiteral("Points of the coarse spectrum listed, 0..512 (max-hold per group). Default 64."));
        p["threshold_db"] = numProp(QStringLiteral("Signals are regions this far above the noise floor. Default 6."));
        p["max_signals"] = intProp(QStringLiteral("Signals to list, 1..100. Default 20."), 1);
        p["freq_low"] = numProp(QStringLiteral("Only list from this baseband frequency (Hz)."));
        p["freq_high"] = numProp(QStringLiteral("Only list up to this baseband frequency (Hz)."));
        tools.append(tool("spectrum", "Spectrum",
                          QStringLiteral("Welch power spectrum of a range: noise floor, strongest peak, occupied band, SNR, "
                                         "every signal standing out of the noise (edges, width, peak, level, RF frequency) "
                                         "and a coarse spectrum. Frequencies are baseband Hz (0 = center frequency). The "
                                         "first look at what is in a recording.") +
                              rangeHelp(QStringLiteral("the whole signal (sampled evenly)")),
                          p));
    }
    {
        QJsonObject p{{"tab", tabProp()}};
        addRange(p);
        p["threshold_db"] = numProp(QStringLiteral("Above the noise floor. Default 6."));
        p["min_duration"] = numProp(QStringLiteral("Seconds; shorter bursts are ignored. Default 0."));
        p["hold_time"] = numProp(QStringLiteral("Seconds; shorter gaps do not end a burst. Default 0."));
        p["list"] = intProp(QStringLiteral("Bursts to list, at most 500. Default 50."));
        tools.append(tool("find_bursts", "Find bursts",
                          QStringLiteral("Energy detector: where the signal is on (bursts / packets), with start, length, "
                                         "power and SNR of each, and the gaps between them. Use the user's band (selection "
                                         "of a channel) first with run_analysis_tool (filter / extract channel) when several "
                                         "signals share the band.") +
                              rangeHelp(QStringLiteral("the whole signal")),
                          p));
    }
    {
        QJsonObject p;
        p["query"] = prop("string", QStringLiteral("Only tools whose id, name, category or description contains this."));
        p["tool"] = prop("string", QStringLiteral("A tool id: show its description and every parameter."));
        tools.append(tool("list_analysis_tools", "List analysis tools",
                          QStringLiteral("SigDigger's tools: edit (crop, shift, gain), filters and channel extraction, "
                                         "resampling, blind analysis (signal parameters, symbol rate, carrier lines, "
                                         "modulation classifier, bursts), demodulators (AM, FM, PSK/QAM, FSK, ASK, DVB-S2) "
                                         "and plugins / Python tools. Run them with run_analysis_tool. Pass tool=<id> for "
                                         "its parameters."),
                          p));
    }
    {
        QJsonObject p{{"tab", tabProp()}};
        p["tool"] = prop("string", QStringLiteral("Tool id from list_analysis_tools."));
        p["params"] = QJsonObject{{"type", "object"},
                                  {"description", "Parameter values by id; missing ones take their defaults (or the tab's "
                                                  "band / measurements for settings filled from the views). Numbers may "
                                                  "use SI suffixes (\"2.4M\"); choices by index or name."}};
        addRange(p);
        p["band_low"] = numProp(QStringLiteral("Band to give the tool (baseband Hz), instead of the user's selected band."));
        p["band_high"] = numProp(QStringLiteral("Upper edge of that band (Hz)."));
        p["no_band"] = prop("boolean", QStringLiteral("Do not pass the user's selected band."));
        tools.append(tool("run_analysis_tool", "Run analysis tool",
                          QStringLiteral("Runs one of SigDigger's tools on a tab and returns its report, the values it "
                                         "measured (kept on the tab for later tools), annotations it found, and a summary "
                                         "of its output signal or bits. The output is not kept as a tab (open_tool_output "
                                         "does that).") +
                              rangeHelp(QStringLiteral("the whole signal; estimation tools analyze at most their "
                                                       "'limit' (16 M samples by default)")),
                          p, {"tool"}));
    }
    // ---- actions (with the user's permission) ----
    const QString needs = QStringLiteral(" Needs the user's permission (they may be asked).");
    tools.append(action("switch_tab", "Switch tab", QStringLiteral("Shows a tab in SigDigger.") + needs, {{"tab", tabProp()}}, {"tab"}));
    {
        QJsonObject p{{"tab", tabProp()}};
        addRange(p);
        p["freq_low"] = numProp(QStringLiteral("Lowest frequency shown (baseband Hz)."));
        p["freq_high"] = numProp(QStringLiteral("Highest frequency shown (baseband Hz)."));
        tools.append(action("set_view", "Set view",
                            QStringLiteral("Shows a time window (and optionally a frequency range) of a tab in the views, "
                                           "to show the user what you found.") + needs + rangeHelp(QStringLiteral("unchanged")),
                            p));
    }
    {
        QJsonObject p{{"tab", tabProp()}};
        addRange(p);
        p["band_low"] = numProp(QStringLiteral("Lower edge of a frequency band to select (baseband Hz)."));
        p["band_high"] = numProp(QStringLiteral("Upper edge of the band (Hz)."));
        p["clear"] = prop("boolean", QStringLiteral("Clear the selection and band instead."));
        tools.append(action("select", "Select",
                            QStringLiteral("Selects a time range and/or a frequency band in a tab (as the user does with the "
                                           "mouse); tools then use them. Shows the selection.") + needs,
                            p));
    }
    {
        QJsonObject p{{"tab", tabProp()}};
        addRange(p);
        p["label"] = prop("string", QStringLiteral("Short label"));
        p["comment"] = prop("string", QStringLiteral("What you found there"));
        p["freq_low"] = numProp(QStringLiteral("Lower edge of the annotated band (baseband Hz); omit for the whole band."));
        p["freq_high"] = numProp(QStringLiteral("Upper edge (Hz)."));
        tools.append(action("annotate", "Annotate",
                            QStringLiteral("Marks a finding in a tab with an annotation (a box in the spectrogram with a "
                                           "label and a comment; saved with the file like SigMF annotations).") + needs,
                            p, {"label"}));
    }
    {
        QJsonObject p{{"tab", tabProp()}};
        p["command"] = QJsonObject{{"type", "string"}, {"enum", QJsonArray{"play", "pause", "rewind"}}, {"description", "What to do"}};
        p["speed"] = QJsonObject{{"type", QJsonArray{"number", "string"}},
                                 {"description", "Multiple of real time, or \"max\" (as fast as the views draw, nothing skipped)."}};
        p["window_seconds"] = numProp(QStringLiteral("Length of the visible window in seconds."));
        tools.append(action("playback", "Playback",
                            QStringLiteral("Plays a tab (moves the visible window through the signal), pauses or rewinds.") + needs,
                            p, {"command"}));
    }
    {
        QJsonObject p{{"tab", tabProp()}};
        p["tool"] = prop("string", QStringLiteral("Tool id from list_analysis_tools."));
        p["params"] = QJsonObject{{"type", "object"}, {"description", "Parameter values by id (as for run_analysis_tool)."}};
        addRange(p);
        p["band_low"] = numProp(QStringLiteral("Band for the tool (baseband Hz)."));
        p["band_high"] = numProp(QStringLiteral("Upper edge of the band (Hz)."));
        p["no_band"] = prop("boolean", QStringLiteral("Do not pass the user's selected band."));
        tools.append(action("open_tool_output", "Open tool output",
                            QStringLiteral("Runs a tool and opens its output (filtered / extracted channel, resampled or "
                                           "demodulated signal, recovered symbols with their bits) as a new tab, recorded as "
                                           "a recipe step; reports, measurements and annotations go to the tab like when the "
                                           "user runs it. Returns the new tab's id.") + needs,
                            p, {"tool"}));
    }
    {
        QJsonObject p{{"tab", tabProp()}};
        p["sample_rate"] = numProp(QStringLiteral("Sample rate (S/s)."));
        p["center_frequency"] = numProp(QStringLiteral("RF center frequency (Hz)."));
        tools.append(action("set_signal_info", "Set signal info",
                            QStringLiteral("Corrects the sample rate and/or RF center frequency of a tab (remembered for the "
                                           "file), e.g. when the file name or metadata was wrong.") + needs,
                            p));
    }
    {
        QJsonObject p;
        p["name"] = prop("string", QStringLiteral("File name for the script (letters, digits, _), e.g. \"ais_decode\"."));
        p["code"] = prop("string", QStringLiteral("The Python source."));
        tools.append(action(
            "add_python_tool", "Add Python tool",
            QStringLiteral(
                "Saves a Python tool script in the user's scripts folder and loads it, so it appears in SigDigger's Tools "
                "menu and in list_analysis_tools (run it with run_analysis_tool or open_tool_output). The user always "
                "reviews the code first. API:\n"
                "import numpy as np\nimport sigdigger as sd\n"
                "@sd.tool(\"agent.my_tool\", \"My Tool\", \"Agent tools\", \"What it does.\", params=[sd.Real(\"f\", "
                "\"Shift\", 0, unit=\"Hz\", fill=\"band_center\"), sd.Int(\"n\", \"N\", 8, 1, 64)])\n"
                "def my_tool(x, params, ctx):  # x: NumPy complex64 array of the range; ctx.start, ctx.end, "
                "ctx.sample_rate, ctx.center_frequency, ctx.complex, ctx.band (None or (low, high)), ctx.measurements, "
                "ctx.progress(f), ctx.cancelled()\n"
                "    return x * 2  # array -> new tab; str -> report; (array, report); dict(samples=, sample_rate=, "
                "center_frequency=, name=, report=, bits=, measurements=, annotations=[dict(start, length, label, "
                "freq_low, freq_high, comment)])\n"
                "Settings: sd.Int(id,label,default,min,max), sd.Real(id,label,default,min,max,unit,fill), "
                "sd.Bool(id,label,default), sd.Choice(id,label,choices,default), sd.Text(id,label,default).") + needs,
            p, {"name", "code"}));
    }
    return tools;
}

QString serverInstructions() {
    return QStringLiteral(
        "SigDigger is an IQ signal analyzer. These tools read the signal tabs the user has open (recordings, tool "
        "outputs, live SDR captures), to help find out what is in them: which signals, where in time and frequency, "
        "their bandwidth, symbol rate, modulation, and what they carry.\n"
        "- Positions are 0-based sample indexes of a tab; times are seconds from its first sample; frequencies are "
        "baseband Hz relative to the tab's center frequency (RF = center + baseband).\n"
        "- Suggested path: list_tabs -> spectrum (what signals, where) -> find_bursts / signal_statistics (when they "
        "are on) -> run_analysis_tool with a band (band_low/band_high around one signal): analysis.params, "
        "analysis.symbolrate, analysis.carrier, analysis.modulation -> demodulate (open_tool_output) and read_bits.\n"
        "- Estimates are only as good as the input: isolate one signal (its band, a burst's time range) before "
        "estimating, and say how sure you are.\n"
        "- Back claims with tool results and quote sample positions and frequencies so the user can check them.\n"
        "- The user chooses how much raw data you may read; when a call is refused, use statistics instead.\n"
        "- Actions (switch_tab, set_view, select, annotate, playback, open_tool_output, set_signal_info, "
        "add_python_tool) change what the user sees and need their permission: use them to show your findings "
        "(select a burst, annotate a signal, open a demodulated tab) once you are fairly sure, and say why. A declined "
        "action is the user's choice: do not retry it.");
}

// ---- calls -------------------------------------------------------------------------------------------

std::variant<CallResult, CallJob, ActionRequest> prepareCall(const QString& name, const QJsonObject& args, Workspace& ws) {
    if (auto extra = ws.prepareExtra(name, args)) return std::move(*extra);
    if (isActionTool(name)) {
        auto a = ws.prepareAction(name, args);
        if (auto* r = std::get_if<CallResult>(&a)) return *r;
        return std::get<ActionRequest>(std::move(a));
    }
    const DataPolicy policy = ws.policy();
    QString err;

    if (name == QLatin1String("list_tabs")) {
        const auto tabs = ws.tabs();
        if (tabs.empty()) return CallResult{QStringLiteral("No signal is open in SigDigger."), false, QStringLiteral("no tabs")};
        QString s;
        for (const TabSnapshot& t : tabs) {
            s += tabLine(t) + QLatin1Char('\n');
            if (!t.origin.isEmpty()) s += QStringLiteral("    made by: ") + t.origin + QLatin1Char('\n');
        }
        s += QStringLiteral("Data policy: ") + policy.describe();
        return CallResult{s, false, QStringLiteral("%1 tabs").arg(tabs.size())};
    }

    if (name == QLatin1String("list_analysis_tools")) {
        const QString id = args.value("tool").toString().trimmed();
        if (!id.isEmpty()) {
            const ITool* t = findAnalysisTool(ws, id);
            if (!t) return error(QStringLiteral("No tool \"%1\". Call list_analysis_tools for the ids.").arg(id));
            return CallResult{toolDetails(*t), false, id};
        }
        const QString q = args.value("query").toString().trimmed();
        std::map<QString, QStringList> byCategory;
        int n = 0;
        for (const ITool* t : ws.analysisTools()) {
            const ToolInfo i = t->info();
            if (!q.isEmpty() && !(qs(i.id) + qs(i.name) + qs(i.category) + qs(i.description)).contains(q, Qt::CaseInsensitive)) continue;
            byCategory[qs(i.category)] << QStringLiteral("  %1 — %2: %3").arg(qs(i.id), qs(i.name), qs(i.description).section(QStringLiteral(". "), 0, 0));
            ++n;
        }
        QString s;
        for (const auto& [cat, lines] : byCategory) s += cat + QStringLiteral(":\n") + lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
        if (n == 0) s = QStringLiteral("No tool matches \"%1\".").arg(q);
        else s += QStringLiteral("Call list_analysis_tools with tool=<id> for a tool's parameters.");
        return CallResult{s, false, QStringLiteral("%1 tools").arg(n)};
    }

    // Everything else works on a tab.
    auto tabOpt = findTabImpl(args, ws, &err);
    if (!tabOpt) return error(err);
    auto tab = std::make_shared<TabSnapshot>(std::move(*tabOpt));
    if (!tab->source) return error(QStringLiteral("Tab %1 has no signal.").arg(tab->id));
    const double fs = tab->info.sampleRate;

    if (name == QLatin1String("tab_summary")) {
        const TabSnapshot& t = *tab;
        const auto n = t.source->sampleCount();
        QString out = QStringLiteral("Tab %1 \"%2\"%3\n").arg(t.id).arg(t.title, t.current ? QStringLiteral(" (current)") : QString());
        if (!t.filePath.isEmpty()) out += QStringLiteral("File: %1\n").arg(t.filePath);
        if (!t.origin.isEmpty()) out += QStringLiteral("Made by: %1\n").arg(t.origin);
        out += QStringLiteral("Signal: %1\n").arg(infoText(t.info));
        out += QStringLiteral("Length: %1 samples = %2\n").arg(n).arg(timeText(static_cast<double>(n) / fs));
        if (t.live) out += QStringLiteral("Live SDR tab: it grows while receiving; samples before %1 are no longer kept.\n").arg(t.firstKept);
        out += QStringLiteral("Visible window: samples %1-%2 (%3 from %4)\n")
                   .arg(static_cast<qulonglong>(t.viewStart))
                   .arg(static_cast<qulonglong>(t.viewStart + t.viewLength))
                   .arg(timeText(t.viewLength / fs), timeText(t.viewStart / fs));
        out += t.hasSelection ? QStringLiteral("Selection: %1\n").arg(rangeText({t.selectionStart, t.selectionEnd - t.selectionStart}, fs))
                              : QStringLiteral("Selection: none\n");
        out += t.hasBand ? QStringLiteral("Band: %1 .. %2 (center %3, width %4)\n")
                               .arg(freqText(t.bandLow), freqText(t.bandHigh), freqText((t.bandLow + t.bandHigh) / 2), freqText(t.bandHigh - t.bandLow))
                         : QStringLiteral("Band: none\n");
        if (!t.measurements.empty()) {
            QStringList m;
            for (const auto& [k, v] : t.measurements) m << QStringLiteral("%1 = %2").arg(qs(k), num(v, 8));
            out += QStringLiteral("Measurements: %1\n").arg(m.join(QStringLiteral(", ")));
        }
        if (!t.annotations.empty()) {
            out += QStringLiteral("Annotations (%1):\n").arg(t.annotations.size());
            for (std::size_t i = 0; i < std::min<std::size_t>(t.annotations.size(), 30); ++i) {
                const Annotation& a = t.annotations[i];
                out += QStringLiteral("  %1: samples %2-%3%4 %5\n").arg(i).arg(a.start).arg(a.start + a.length - 1)
                           .arg(a.hasBand() ? QStringLiteral(", %1 .. %2").arg(freqText(a.freqLow), freqText(a.freqHigh)) : QString(),
                                qs(a.label));
            }
        }
        if (t.bits && !t.bits->empty())
            out += QStringLiteral("Demodulated bits: %1 (%2 bits per symbol); read them with read_bits\n").arg(t.bits->size()).arg(t.bitsPerSymbol);
        out += QStringLiteral("Data policy: %1").arg(policy.describe());
        return CallResult{out, false, QStringLiteral("tab %1").arg(t.id)};
    }

    if (name == QLatin1String("read_samples")) {
        if (!args.contains("start") && !args.contains("start_time") && !boolArg(args, "selection", false) && !boolArg(args, "view", false))
            return error(QStringLiteral("Give the range to read: start/length, start_time/duration, selection or view."));
        auto r = rangeArg(args, *tab, DefaultRange::Whole, &err);
        if (!r) return error(err);
        const std::uint64_t step = std::max<std::uint64_t>(1, uintArg(args, "step", 1));
        const std::uint64_t count = (r->length + step - 1) / step;
        if (const QString e = rawCheck(*tab, {*r}, count, policy, false); !e.isEmpty()) return error(e);
        const bool polar = args.value("format").toString() == QLatin1String("polar");
        const SampleRange range = *r;
        return CallJob([tab, range, step, count, polar, fs](JobControl&) {
            QString out = QStringLiteral("Tab %1, %2%3, %4:\n")
                              .arg(tab->id)
                              .arg(rangeText(range, fs), step > 1 ? QStringLiteral(", every %1th sample").arg(step) : QString(),
                                   polar ? QStringLiteral("index: magnitude dBFS, phase degrees") : QStringLiteral("index: I Q"));
            std::vector<cf> block;
            for (std::uint64_t i = 0; i < count; ++i) {
                cf v;
                if (step == 1) {
                    if (block.empty() || i % 4096 == 0) block = tab->source->readVector(range.start + i, static_cast<std::size_t>(std::min<std::uint64_t>(4096, count - i)));
                    v = (i % 4096) < block.size() ? block[i % 4096] : cf{};
                } else {
                    tab->source->read(range.start + i * step, &v, 1);
                }
                const SamplePos pos = range.start + i * step;
                if (polar) {
                    out += QStringLiteral("%1: %2 %3\n").arg(pos).arg(10.0 * std::log10(std::max(1e-30, double(std::norm(v)))), 0, 'f', 2)
                               .arg(std::arg(v) * 180.0 / 3.14159265358979, 0, 'f', 1);
                } else {
                    out += QStringLiteral("%1: %2 %3\n").arg(pos).arg(num(v.real(), 6), num(v.imag(), 6));
                }
            }
            return CallResult{out, false, QStringLiteral("tab %1, %2 raw samples").arg(tab->id).arg(count)};
        });
    }

    if (name == QLatin1String("read_bits")) {
        if (!tab->bits || tab->bits->empty())
            return error(QStringLiteral("Tab %1 has no demodulated bits. Demodulate with open_tool_output (a Demodulation tool) first.").arg(tab->id));
        const std::uint64_t size = tab->bits->size();
        const std::uint64_t start = uintArg(args, "start", 0);
        if (start >= size) return error(QStringLiteral("start %1 is past the last bit (%2 bits).").arg(start).arg(size));
        const std::uint64_t n = std::min(uintArg(args, "length", 1024), size - start);
        if (const QString e = rawCheck(*tab, {}, n, policy, true); !e.isEmpty()) return error(e);
        const bool binary = args.value("format").toString() == QLatin1String("binary");
        const std::uint64_t perLine = binary ? 64 : 256;
        QString out = QStringLiteral("Tab %1, bits %2-%3 of %4, %5:\n").arg(tab->id).arg(start).arg(start + n - 1).arg(size)
                          .arg(binary ? QStringLiteral("binary") : QStringLiteral("hex"));
        for (std::uint64_t i = 0; i < n; i += perLine) {
            const std::uint64_t k = std::min(perLine, n - i);
            out += QStringLiteral("%1: %2\n").arg(start + i, 10).arg(binary ? bitsBinary(*tab->bits, start + i, k) : bitsHex(*tab->bits, start + i, k));
        }
        return CallResult{out, false, QStringLiteral("tab %1, %2 bits").arg(tab->id).arg(n)};
    }

    if (name == QLatin1String("signal_statistics")) {
        auto r = rangeArg(args, *tab, DefaultRange::Whole, &err);
        if (!r) return error(err);
        const std::size_t blocks = static_cast<std::size_t>(std::clamp<std::uint64_t>(uintArg(args, "blocks", 20), 1, 200));
        const SampleRange range = *r;
        return CallJob([tab, range, blocks, fs](JobControl& control) {
            const std::uint64_t blockLen = std::max<std::uint64_t>(1, range.length / blocks);
            const std::uint64_t chunk = std::min<std::uint64_t>(blockLen, kStatsScan / blocks);
            double sumP = 0, sumI = 0, sumQ = 0, sumII = 0, sumQQ = 0, sumIQ = 0, peak = 0;
            std::uint64_t n = 0, clipped = 0;
            std::vector<double> profile, peaks;
            std::vector<cf> buf;
            control.setTotal(chunk * blocks);
            for (std::size_t b = 0; b < blocks; ++b) {
                const SamplePos at = range.start + b * blockLen;
                if (at >= range.end()) break;
                const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(chunk, range.end() - at));
                double bp = 0, bpeak = 0;
                for (std::size_t done = 0; done < want;) {
                    if (control.cancelled()) return cancelled();
                    buf = tab->source->readVector(at + done, std::min<std::size_t>(1 << 18, want - done));
                    if (buf.empty()) break;
                    for (const cf& v : buf) {
                        const double p = std::norm(v);
                        bp += p;
                        bpeak = std::max(bpeak, p);
                        sumI += v.real();
                        sumQ += v.imag();
                        sumII += double(v.real()) * v.real();
                        sumQQ += double(v.imag()) * v.imag();
                        sumIQ += double(v.real()) * v.imag();
                        if (std::abs(v.real()) >= 0.999f || std::abs(v.imag()) >= 0.999f) ++clipped;
                    }
                    done += buf.size();
                    n += buf.size();
                    control.advance(buf.size());
                }
                sumP += bp; // bp: total power of this block's samples
                profile.push_back(bp / static_cast<double>(std::max<std::size_t>(want, 1)));
                peaks.push_back(bpeak);
                peak = std::max(peak, bpeak);
            }
            if (n == 0) return error(QStringLiteral("No samples could be read."));
            const double dn = static_cast<double>(n);
            const double mean = sumP / dn;
            const double mi = sumI / dn, mq = sumQ / dn;
            const double vi = sumII / dn - mi * mi, vq = sumQQ / dn - mq * mq, ciq = sumIQ / dn - mi * mq;
            auto dbf = [](double p) { return 10.0 * std::log10(std::max(p, 1e-30)); };
            QString out = QStringLiteral("Tab %1, %2%3\n").arg(tab->id).arg(rangeText(range, fs),
                n < range.length ? QStringLiteral(" (statistics of %1 samples spread over the range)").arg(n) : QString());
            out += QStringLiteral("Mean power: %1 FS (full scale: |I|, |Q| up to 1)\n").arg(db(dbf(mean)));
            out += QStringLiteral("Peak power: %1 FS, crest factor %2\n").arg(db(dbf(peak)), db(dbf(peak) - dbf(mean)));
            out += QStringLiteral("DC offset: I %1, Q %2 (%3 relative to the mean power)\n").arg(num(mi, 4), num(mq, 4), db(dbf((mi * mi + mq * mq) / std::max(mean, 1e-30))));
            if (tab->info.complex && vi > 0 && vq > 0) {
                out += QStringLiteral("I/Q imbalance: amplitude %1 (I/Q power ratio), phase %2 degrees\n")
                           .arg(db(10.0 * std::log10(vi / vq)))
                           .arg(std::asin(std::clamp(ciq / std::sqrt(vi * vq), -1.0, 1.0)) * 180.0 / 3.14159265358979, 0, 'f', 2);
            }
            out += QStringLiteral("Samples at full scale (|I| or |Q| >= 0.999, clipping for integer formats): %1 %\n")
                       .arg(100.0 * static_cast<double>(clipped) / dn, 0, 'f', 3);
            if (profile.size() > 1) {
                QStringList p;
                for (double v : profile) p << QString::number(dbf(v), 'f', 1);
                out += QStringLiteral("Power profile, mean dBFS of %1 equal parts of %2 each: %3\n")
                           .arg(profile.size()).arg(timeText(static_cast<double>(blockLen) / fs), p.join(QLatin1Char(' ')));
                const auto [mn, mx] = std::minmax_element(profile.begin(), profile.end());
                if (dbf(*mx) - dbf(*mn) > 6.0)
                    out += QStringLiteral("The power varies by %1 over time: bursts, gaps or fading (find_bursts lists them).\n").arg(db(dbf(*mx) - dbf(*mn)));
            }
            return CallResult{out, false, QStringLiteral("tab %1, mean %2 FS").arg(tab->id).arg(db(dbf(mean)))};
        });
    }

    if (name == QLatin1String("spectrum")) {
        auto r = rangeArg(args, *tab, DefaultRange::Whole, &err);
        if (!r) return error(err);
        std::size_t fft = static_cast<std::size_t>(std::clamp<std::uint64_t>(uintArg(args, "fft_size", 4096), 64, 65536));
        std::size_t p2 = 64;
        while (p2 < fft) p2 <<= 1;
        fft = p2;
        const std::size_t bins = static_cast<std::size_t>(std::min<std::uint64_t>(uintArg(args, "bins", 64), 512));
        const double threshold = numArg(args, "threshold_db").value_or(6.0);
        const std::size_t maxSignals = static_cast<std::size_t>(std::clamp<std::uint64_t>(uintArg(args, "max_signals", 20), 1, 100));
        const double fLow = numArg(args, "freq_low").value_or(-fs), fHigh = numArg(args, "freq_high").value_or(fs);
        const SampleRange range = *r;
        return CallJob([tab, range, fft, bins, threshold, maxSignals, fLow, fHigh, fs](JobControl& control) {
            PsdOptions o;
            o.fftSize = fft;
            o.maxAverages = 1024;
            const Psd psd = computePsd(*tab->source, range.start, range.end(), o, &control);
            if (control.cancelled() || psd.size() == 0) return cancelled();
            const SpectrumStats st = analyzeSpectrum(psd, fs);
            const double fc = tab->info.centerFrequency;
            auto rf = [&](double f) { return fc != 0.0 ? QStringLiteral(" (RF %1)").arg(qs(formatFrequency(fc + f, 6))) : QString(); };
            QString out = QStringLiteral("Tab %1, %2, FFT %3 (resolution %4), %5 averages.\n")
                              .arg(tab->id).arg(rangeText(range, fs)).arg(fft).arg(freqText(fs / static_cast<double>(fft))).arg(psd.averages);
            out += QStringLiteral("Levels are dBFS per bin (a full-scale tone reads 0 dB).\n");
            out += QStringLiteral("Noise floor: %1 per bin\n").arg(db(st.noiseFloorDb));
            const auto top = std::max_element(psd.averageDb.begin(), psd.averageDb.end());
            const double topFreq = psd.binFrequency(static_cast<std::size_t>(top - psd.averageDb.begin()), fs);
            out += QStringLiteral("Strongest bin: %1 at %2%3\n").arg(db(*top), freqText(topFreq), rf(topFreq));
            if (st.signalFound) {
                out += QStringLiteral("Occupied band (99 % of the power above noise): %1 .. %2, width %3, center %4%5, SNR %6\n")
                           .arg(freqText(st.occupiedLow), freqText(st.occupiedHigh), freqText(st.occupiedBandwidth),
                                freqText(st.centerFrequency), rf(st.centerFrequency), db(st.snrDb));
                out += QStringLiteral("Bandwidth of the strongest signal: %1 at -3 dB, %2 at -10 dB\n").arg(freqText(st.bandwidth3dB), freqText(st.bandwidth10dB));
            } else {
                out += QStringLiteral("Nothing stands 6 dB above the noise floor.\n");
            }
            auto found = findSignals(psd, fs, st.noiseFloorDb, threshold, 1000);
            found.erase(std::remove_if(found.begin(), found.end(), [&](const auto& s) { return s.high < fLow || s.low > fHigh; }), found.end());
            const std::size_t total = found.size();
            if (found.size() > maxSignals) found.resize(maxSignals);
            if (!found.empty()) {
                out += QStringLiteral("Signals more than %1 dB above the noise (strongest first%2):\n").arg(threshold)
                           .arg(total > found.size() ? QStringLiteral(", %1 of %2").arg(found.size()).arg(total) : QString());
                for (const auto& s : found) {
                    out += QStringLiteral("  %1 .. %2 (width %3, center %4%5): peak %6 at %7, %8 above noise\n")
                               .arg(freqText(s.low), freqText(s.high), freqText(s.high - s.low), freqText((s.low + s.high) / 2), rf((s.low + s.high) / 2))
                               .arg(db(s.peakDb), freqText(s.peakFreq), db(s.peakDb - st.noiseFloorDb));
                }
                out += QStringLiteral("(Narrow lines of one or two bins are tones or carriers; use band_low/band_high of a signal with "
                                      "run_analysis_tool to analyze it alone.)\n");
            }
            if (bins > 0) {
                const std::size_t n = psd.size();
                const std::size_t group = std::max<std::size_t>(1, n / bins);
                QStringList pts;
                for (std::size_t i = 0; i + group <= n; i += group) {
                    const double f = psd.binFrequency(i + group / 2, fs);
                    if (f < fLow || f > fHigh) continue;
                    float m = -400.0f;
                    for (std::size_t k = i; k < i + group; ++k) m = std::max(m, psd.averageDb[k]);
                    pts << QStringLiteral("%1:%2").arg(qs(formatSI(f, 3)).remove(QLatin1Char(' '))).arg(m, 0, 'f', 0);
                }
                out += QStringLiteral("Coarse spectrum (frequency Hz: max level dB, %1 bins each):\n%2\n").arg(group).arg(pts.join(QLatin1Char(' ')));
            }
            return CallResult{out, false, QStringLiteral("tab %1, %2 signals").arg(tab->id).arg(total)};
        });
    }

    if (name == QLatin1String("find_bursts")) {
        auto r = rangeArg(args, *tab, DefaultRange::Whole, &err);
        if (!r) return error(err);
        BurstOptions o;
        o.thresholdDb = numArg(args, "threshold_db").value_or(6.0);
        o.minDuration = numArg(args, "min_duration").value_or(0.0);
        o.holdTime = numArg(args, "hold_time").value_or(0.0);
        const std::size_t list = static_cast<std::size_t>(std::min<std::uint64_t>(uintArg(args, "list", 50), 500));
        const SampleRange range = *r;
        return CallJob([tab, range, o, list, fs](JobControl& control) {
            double noise = 0;
            const auto bursts = detectBursts(*tab->source, range.start, range.end(), fs, o, &noise, &control);
            if (control.cancelled()) return cancelled();
            QString out = QStringLiteral("Tab %1, %2, noise floor %3 FS, threshold +%4 dB: %5 bursts.\n")
                              .arg(tab->id).arg(rangeText(range, fs), db(noise)).arg(o.thresholdDb).arg(bursts.size());
            if (bursts.empty()) return CallResult{out, false, QStringLiteral("no bursts")};
            out += QStringLiteral("index: start sample (time), length (duration), mean power, SNR\n");
            for (std::size_t i = 0; i < std::min(list, bursts.size()); ++i) {
                const Burst& b = bursts[i];
                out += QStringLiteral("  %1: %2 (%3), %4 (%5), %6 FS, SNR %7\n")
                           .arg(i).arg(b.start).arg(timeText(static_cast<double>(b.start) / fs)).arg(b.length)
                           .arg(timeText(static_cast<double>(b.length) / fs), db(b.powerDb), db(b.snrDb));
            }
            if (bursts.size() > list) out += QStringLiteral("  ... %1 more\n").arg(bursts.size() - list);
            if (bursts.size() > 1) {
                std::vector<double> durations, periods;
                for (std::size_t i = 0; i < bursts.size(); ++i) {
                    durations.push_back(static_cast<double>(bursts[i].length) / fs);
                    if (i) periods.push_back(static_cast<double>(bursts[i].start - bursts[i - 1].start) / fs);
                }
                auto median = [](std::vector<double> v) {
                    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
                    return v[v.size() / 2];
                };
                const auto [dmin, dmax] = std::minmax_element(durations.begin(), durations.end());
                out += QStringLiteral("Durations: median %1 (%2 .. %3); start-to-start: median %4\n")
                           .arg(timeText(median(durations)), timeText(*dmin), timeText(*dmax), timeText(median(periods)));
            }
            return CallResult{out, false, QStringLiteral("%1 bursts").arg(bursts.size())};
        });
    }

    if (name == QLatin1String("run_analysis_tool")) {
        auto setup = toolCallSetup(args, *tab, ws, &err);
        if (!setup) return error(err);
        std::uint64_t previewBits = 0;
        if (policy.level == DataPolicy::Level::Full) previewBits = kPreviewBits;
        else if (policy.level == DataPolicy::Level::Limited) previewBits = std::min(kPreviewBits, policy.maxSamplesPerCall);
        const bool reports = policy.allowToolReports;
        return CallJob([tab, setup = *setup, previewBits, reports, fs](JobControl& control) {
            const ToolRun run = runTool(setup, *tab, control);
            if (control.cancelled()) return cancelled();
            const ToolInfo info = setup.tool->info();
            QString text = QStringLiteral("Tool %1 (%2) on tab %3, %4%5.\n")
                               .arg(qs(info.name), qs(info.id)).arg(tab->id)
                               .arg(rangeText({setup.begin, setup.end - setup.begin}, fs),
                                    setup.hasBand ? QStringLiteral(", band %1 .. %2").arg(freqText(setup.bandLow), freqText(setup.bandHigh)) : QString());
            if (!run.report.empty()) {
                QString report = qs(run.report);
                if (report.size() > 12000) report = report.left(12000) + QStringLiteral("\n... (report cut)");
                text += reports ? QStringLiteral("Report:\n%1\n").arg(report) : QStringLiteral("Report: hidden by the user's data policy.\n");
            }
            if (!run.measurements.empty()) {
                QStringList m;
                for (const auto& [k, v] : run.measurements) m << QStringLiteral("%1 = %2").arg(qs(k), num(v, 8));
                text += QStringLiteral("Measured: %1\n").arg(m.join(QStringLiteral(", ")));
            }
            if (!run.annotations.empty()) {
                text += QStringLiteral("Found %1 regions (start sample, length, label):\n").arg(run.annotations.size());
                for (std::size_t i = 0; i < std::min<std::size_t>(run.annotations.size(), 20); ++i) {
                    const Annotation& a = run.annotations[i];
                    text += QStringLiteral("  %1, %2, %3\n").arg(a.start).arg(a.length).arg(qs(a.label));
                }
            }
            if (run.samples) {
                const auto n = run.samples->sampleCount();
                text += QStringLiteral("Output signal: %1 samples (%2), %3 (not kept; open_tool_output opens it as a tab)\n")
                            .arg(n).arg(timeText(static_cast<double>(n) / run.info.sampleRate), infoText(run.info));
            }
            if (run.bits && !run.bits->empty()) {
                text += QStringLiteral("Bits: %1 (%2 bits per symbol)\n").arg(run.bits->size()).arg(run.bitsPerSymbol);
                if (previewBits) {
                    const std::uint64_t k = std::min<std::uint64_t>(previewBits, run.bits->size());
                    text += QStringLiteral("First %1 bits (hex): %2\n").arg(k).arg(bitsHex(*run.bits, 0, k));
                }
            }
            if (!run.constellation.empty()) text += QStringLiteral("Constellation: %1 points (shown in the panel when opened)\n").arg(run.constellation.size());
            if (!run.samples && (!run.bits || run.bits->empty()) && run.report.empty() && run.measurements.empty() && run.annotations.empty())
                text += QStringLiteral("The tool produced no output.\n");
            return CallResult{text, false, qs(info.id)};
        });
    }

    return error(QStringLiteral("Unknown tool \"%1\".").arg(name));
}

} // namespace sd::agent

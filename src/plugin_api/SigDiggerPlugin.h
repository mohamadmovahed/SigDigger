// SPDX-License-Identifier: GPL-3.0-or-later
//
// SigDigger tool / plugin interface.
//
// A tool reads samples from the current signal (whole signal or the selected time range, optionally with a
// selected frequency band) and writes a new signal, demodulated bits, annotations and/or a text report. It
// describes its settings with ParamDef entries; SigDigger builds the settings dialog from them, runs the tool in
// the background and opens the output as a new tab, on which more tools can run. The chain of tools that made a
// tab can be saved as a recipe and replayed on other recordings.
//
// External plugins are shared libraries placed in a "plugins" folder next to the SigDigger executable (or in
// a folder listed in the SIGDIGGER_PLUGIN_PATH environment variable). They export two C functions:
//
//     SD_PLUGIN_EXPORT int  sigdigger_plugin_api_version();          // return sd::kPluginApiVersion
//     SD_PLUGIN_EXPORT void sigdigger_register_tools(sd::ToolSink&); // add tools
//
// Plugins exchange C++ objects with the application, so they must be built with the same compiler and
// standard library as SigDigger, against the same version of these headers.
#pragma once

#include "core/Job.h"
#include "core/SignalSource.h"
#include "core/Types.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32)
#define SD_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define SD_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace sd {

/// Bump when ITool, ParamDef, ToolInput or ToolOutput change incompatibly.
inline constexpr int kPluginApiVersion = 1;

/// Where a Real parameter can take its value from, so a selection in the views fills the dialog.
enum class Fill {
    None,
    BandCenter, ///< center of the selected frequency band (baseband Hz)
    BandWidth,  ///< width of the selected band (Hz)
    BandLow,    ///< lower edge of the selected band
    BandHigh,   ///< upper edge
    SymbolRate, ///< rate measured with the period cursors, or the last symbol rate estimate
    Carrier,    ///< last carrier estimate (baseband Hz), else the band center
    SampleRate, ///< the signal's sample rate
};

/// One setting of a tool. The dialog shows `label` with an editor chosen by `type`.
struct ParamDef {
    enum class Type {
        Integer,  ///< spin box between min and max
        Real,     ///< number with SI suffixes ("2.4M", "12.5k"), between minReal and maxReal; `unit` is shown
        Boolean,  ///< check box
        Choice,   ///< combo box of `choices`; value = index
        Text,     ///< line edit
        SaveFile, ///< path of a file to write, with a Browse button; `choices[0]` is the file filter
    };

    std::string id;
    std::string label;
    Type type = Type::Integer;
    std::int64_t defaultValue = 0;
    std::int64_t min = 0;
    std::int64_t max = 1'000'000;
    std::vector<std::string> choices;
    std::string defaultText;
    std::string tooltip;
    // Real
    double defaultReal = 0.0;
    double minReal = -1e300;
    double maxReal = 1e300;
    std::string unit;      ///< "Hz", "Bd", "S/s", "dB", "s"
    Fill fill = Fill::None;

    static ParamDef integer(std::string id, std::string label, std::int64_t def, std::int64_t mn, std::int64_t mx,
                            std::string tip = {}) {
        ParamDef p;
        p.id = std::move(id);
        p.label = std::move(label);
        p.type = Type::Integer;
        p.defaultValue = def;
        p.min = mn;
        p.max = mx;
        p.tooltip = std::move(tip);
        return p;
    }
    static ParamDef real(std::string id, std::string label, double def, double mn, double mx, std::string unit = {},
                         Fill fill = Fill::None, std::string tip = {}) {
        ParamDef p;
        p.id = std::move(id);
        p.label = std::move(label);
        p.type = Type::Real;
        p.defaultReal = def;
        p.minReal = mn;
        p.maxReal = mx;
        p.unit = std::move(unit);
        p.fill = fill;
        p.tooltip = std::move(tip);
        return p;
    }
    static ParamDef boolean(std::string id, std::string label, bool def, std::string tip = {}) {
        ParamDef p;
        p.id = std::move(id);
        p.label = std::move(label);
        p.type = Type::Boolean;
        p.defaultValue = def ? 1 : 0;
        p.tooltip = std::move(tip);
        return p;
    }
    static ParamDef choice(std::string id, std::string label, std::vector<std::string> choices, int def = 0,
                           std::string tip = {}) {
        ParamDef p;
        p.id = std::move(id);
        p.label = std::move(label);
        p.type = Type::Choice;
        p.choices = std::move(choices);
        p.defaultValue = def;
        p.tooltip = std::move(tip);
        return p;
    }
    static ParamDef text(std::string id, std::string label, std::string def = {}, std::string tip = {}) {
        ParamDef p;
        p.id = std::move(id);
        p.label = std::move(label);
        p.type = Type::Text;
        p.defaultText = std::move(def);
        p.tooltip = std::move(tip);
        return p;
    }
};

/// Values chosen in the dialog, by ParamDef::id.
class ParamValues {
public:
    void set(const std::string& id, std::int64_t value) { m_numbers[id] = value; }
    void setReal(const std::string& id, double value) { m_reals[id] = value; }
    void setText(const std::string& id, std::string text) { m_texts[id] = std::move(text); }

    std::int64_t integer(const std::string& id, std::int64_t fallback = 0) const {
        const auto it = m_numbers.find(id);
        return it == m_numbers.end() ? fallback : it->second;
    }
    double real(const std::string& id, double fallback = 0.0) const {
        const auto it = m_reals.find(id);
        return it == m_reals.end() ? fallback : it->second;
    }
    bool flag(const std::string& id) const { return integer(id) != 0; }
    std::string text(const std::string& id) const {
        const auto it = m_texts.find(id);
        return it == m_texts.end() ? std::string() : it->second;
    }

private:
    std::map<std::string, std::int64_t> m_numbers;
    std::map<std::string, double> m_reals;
    std::map<std::string, std::string> m_texts;
};

struct ToolInput {
    const SignalSource& source;
    SignalInfo info;
    SamplePos begin = 0; ///< samples to process: [begin, end)
    SamplePos end = 0;
    bool hasBand = false; ///< a frequency band is selected (baseband Hz)
    double bandLow = 0.0;
    double bandHigh = 0.0;
    /// Values measured earlier on this signal: "symbol_rate" (Bd), "carrier" (Hz), "cursor_rate" (Bd, from the
    /// period cursors).
    std::map<std::string, double> measurements;

    double bandCenter() const { return hasBand ? (bandLow + bandHigh) / 2.0 : 0.0; }
    double bandWidth() const { return hasBand ? bandHigh - bandLow : 0.0; }
    std::uint64_t length() const { return end > begin ? end - begin : 0; }
};

struct ToolOutput {
    SignalWriter& samples;     ///< output signal; leave empty when the tool only reports
    SignalInfo info;           ///< of the output signal (starts as the input's: set the new rate / frequency)
    std::string report;        ///< optional text shown to the user (statistics, estimates)
    std::string outputName;    ///< optional title for the output tab
    BitBuffer bits;            ///< demodulated bits (opened with the output tab; can go to BitDigger)
    unsigned bitsPerSymbol = 0;
    /// Annotations to add to the input signal (sample positions of the input), e.g. detected bursts.
    std::vector<Annotation> annotations;
    /// Values to remember on the input signal and offer to later tools (see ToolInput::measurements).
    std::map<std::string, double> measurements;
    /// Up to a few thousand points to show in the constellation panel (e.g. recovered symbols).
    std::vector<cf> constellation;
};

struct ToolInfo {
    std::string id;          ///< unique, stable identifier, e.g. "filter.lowpass"
    std::string name;        ///< menu text, e.g. "Low-Pass Filter"
    std::string category;    ///< menu group, e.g. "Filter"
    std::string description; ///< one or two sentences shown in the dialog
};

class ITool {
public:
    virtual ~ITool() = default;
    virtual ToolInfo info() const = 0;
    virtual std::vector<ParamDef> params() const = 0;
    /// Returns an error message for invalid settings, or an empty string.
    virtual std::string validate(const ParamValues&, const ToolInput&) const { return {}; }
    /// Runs on a worker thread. Call control.setTotal()/advance() for progress; stop if control.cancelled().
    virtual void run(const ToolInput& input, const ParamValues& params, ToolOutput& output, JobControl& control) const = 0;
};

/// Receives the tools a plugin provides.
class ToolSink {
public:
    virtual ~ToolSink() = default;
    virtual void add(std::unique_ptr<ITool> tool) = 0;
};

} // namespace sd

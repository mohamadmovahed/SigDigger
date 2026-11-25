// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "plugin_api/SigDiggerPlugin.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace sd {

/// Embedded Python interpreter (optional), as in BitDigger.
///
/// The interpreter lives in a separate module (sigdigger_python.dll / .so next to the executable) that SigDigger
/// loads at runtime. Without Python installed the module does not load and scripting is reported as not
/// available; SigDigger itself still runs.
///
/// Scripts use the "sigdigger" module (imported as sd in the console):
///   sd.signal()                     the current tab's signal: .samples(start, count) -> NumPy complex64,
///                                   .sample_rate, .center_frequency, .complex, .name, len()
///   sd.selection(), sd.band(), sd.view(), sd.measurements()
///   sd.select(start, end), sd.set_band(low, high), sd.set_view(start, length), sd.annotate(...)
///   sd.open_samples(array, sample_rate, center_frequency, name)  opens an array as a new tab
///   @sd.tool(...)                   turns a function into a tool in the Tools menu (see scripts/examples.py)
///
/// Console commands run on the GUI thread; Python tools run on a worker thread (only one Python call runs at
/// a time because of Python's global interpreter lock).
class PythonEngine {
public:
    /// Callbacks into the application. Only called from the console (GUI thread), never from tools.
    struct Host {
        std::function<std::shared_ptr<const SignalSource>()> currentSignal;
        std::function<SignalInfo()> info;
        std::function<std::pair<SamplePos, SamplePos>()> selection; ///< (0, 0) = none
        std::function<std::pair<double, double>()> band;            ///< baseband Hz, (0, 0) = none
        std::function<std::pair<double, double>()> view;            ///< start and length in samples
        std::function<std::map<std::string, double>()> measurements;
        std::function<void(std::shared_ptr<const SignalSource>, const SignalInfo&, const std::string& name)> openSignal;
        std::function<void(SamplePos start, SamplePos end)> select;
        std::function<void(double low, double high)> setBand;
        std::function<void(double start, double length)> setView;
        std::function<void(const Annotation&)> annotate;
    };

    virtual ~PythonEngine() = default;

    /// The engine: loaded from the Python module on first use, or a stand-in that reports why it is missing.
    static PythonEngine& instance();
    /// Folder that holds the Python module (normally the executable's folder). Call before instance().
    static void setModuleDirectory(const std::string& utf8Path);
    /// True when this SigDigger was built with Python support.
    static bool isBuiltIn();

    /// Starts the interpreter. Returns false (with a reason) when Python is not available.
    virtual bool initialize(std::string* error = nullptr) = 0;
    virtual bool isAvailable() const = 0;
    virtual std::string version() const = 0;

    virtual void setHost(Host host) = 0;
    virtual const Host& host() const = 0;

    /// Runs console input: an expression prints its value, statements are executed. Returns printed output.
    virtual std::string execute(const std::string& code) = 0;
    /// Runs a script file in the console namespace.
    virtual std::string runFile(const std::string& path) = 0;

    /// Loads tool scripts (*.py) from `folders` and adds their tools to `sink`. Returns one message per file.
    virtual std::vector<std::string> loadToolScripts(const std::vector<std::string>& folders, ToolSink& sink) = 0;

    /// Most samples a Python tool receives at once (complex64: 1 GiB).
    static constexpr std::uint64_t kMaxToolSamples = std::uint64_t{1} << 27;
    /// Bump when this interface changes; the module is rejected when versions differ.
    static constexpr int kModuleVersion = 1;
};

/// The implementation inside the Python module (also linked directly by the Python tests).
PythonEngine& pythonEngineImpl();

} // namespace sd

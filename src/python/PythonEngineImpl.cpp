// SPDX-License-Identifier: GPL-3.0-or-later
// The embedded interpreter and the "sigdigger" Python module (adapted from BitDigger's).
#include "python/PythonEngine.h"

#include <pybind11/embed.h>
#include <pybind11/numpy.h>
#include <pybind11/stl.h>

#include <algorithm>
#include <complex>
#include <filesystem>
#include <stdexcept>

namespace py = pybind11;

namespace sd {

namespace {

class PythonEngineImpl final : public PythonEngine {
public:
    bool initialize(std::string* error) override;
    bool isAvailable() const override { return m_available; }
    std::string version() const override;
    void setHost(Host host) override { m_host = std::move(host); }
    const Host& host() const override { return m_host; }
    std::string execute(const std::string& code) override;
    std::string runFile(const std::string& path) override;
    std::vector<std::string> loadToolScripts(const std::vector<std::string>& folders, ToolSink& sink) override;

private:
    bool m_available = false;
    bool m_tried = false;
    std::string m_error;
    Host m_host;
    void* m_savedThread = nullptr; // PyThreadState* while the GUI thread does not hold the GIL
};

PythonEngineImpl& engineImpl() {
    static PythonEngineImpl engine;
    return engine;
}

std::filesystem::path pathFromUtf8(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}
std::string utf8FromPath(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

thread_local bool tInTool = false; // host callbacks are not available inside tools

const PythonEngine::Host& host() {
    if (tInTool) {
        throw std::runtime_error("This function is only available in the console, not inside tools");
    }
    return engineImpl().host();
}

using Complex64 = std::complex<float>;

/// Reads samples into a NumPy complex64 array (GIL released while copying).
py::array_t<Complex64> readSamples(const SignalSource& src, std::uint64_t start, std::int64_t count) {
    const std::uint64_t total = src.sampleCount();
    if (start > total) {
        throw py::index_error("start is beyond the end of the signal");
    }
    const std::uint64_t avail = total - start;
    const std::uint64_t n = count < 0 ? avail : std::min<std::uint64_t>(static_cast<std::uint64_t>(count), avail);
    if (n > PythonEngine::kMaxToolSamples) {
        throw py::value_error("At most 2^27 samples at a time; read the signal in parts");
    }
    py::array_t<Complex64> out(static_cast<py::ssize_t>(n));
    Complex64* p = out.mutable_data();
    {
        py::gil_scoped_release release;
        src.read(start, reinterpret_cast<cf*>(p), static_cast<std::size_t>(n));
    }
    return out;
}

/// A NumPy array (any numeric type, real or complex) as complex64, contiguous.
py::array_t<Complex64, py::array::c_style | py::array::forcecast> asComplex(const py::object& o) {
    return py::array_t<Complex64, py::array::c_style | py::array::forcecast>(py::module_::import("numpy").attr("asarray")(o));
}

/// Python view of a signal.
struct Signal {
    std::shared_ptr<const SignalSource> source;
    SignalInfo info;
};

std::shared_ptr<const SignalSource> sourceFrom(const py::object& samples, const std::string& name) {
    const auto arr = asComplex(samples);
    SignalWriter writer;
    const auto* p = reinterpret_cast<const cf*>(arr.data());
    const auto n = static_cast<std::size_t>(arr.size());
    {
        py::gil_scoped_release release;
        writer.write(p, n);
    }
    return writer.finish(name);
}

// Python helpers that are easier to write in Python: tool registration, console evaluation.
constexpr const char* kPrelude = R"PY(
import sys, io, traceback

_tools = []

def Int(id, label, default=0, min=0, max=1000000, tooltip=""):
    """Integer setting shown as a spin box."""
    return dict(type="int", id=id, label=label, default=int(default), min=int(min), max=int(max), tooltip=tooltip)

def Real(id, label, default=0.0, min=-1e300, max=1e300, unit="", fill="", tooltip=""):
    """Number setting (typed with SI suffixes: 2.4M, 12.5k). unit is shown next to it ("Hz", "Bd", "S/s").
    fill fills it from the views: "band_center", "band_width", "band_low", "band_high", "symbol_rate",
    "carrier" or "sample_rate"."""
    return dict(type="real", id=id, label=label, default=float(default), min=float(min), max=float(max),
                unit=str(unit), fill=str(fill), tooltip=tooltip)

def Bool(id, label, default=False, tooltip=""):
    """On/off setting shown as a check box."""
    return dict(type="bool", id=id, label=label, default=1 if default else 0, tooltip=tooltip)

def Choice(id, label, choices, default=0, tooltip=""):
    """One of several options; the tool receives the index."""
    return dict(type="choice", id=id, label=label, choices=list(choices), default=int(default), tooltip=tooltip)

def Text(id, label, default="", tooltip=""):
    """Free text."""
    return dict(type="text", id=id, label=label, default=str(default), tooltip=tooltip)

def SaveFile(id, label="File", filter="All files (*)", default="", tooltip=""):
    """Path of a file to write, with a Browse button."""
    return dict(type="savefile", id=id, label=label, filter=str(filter), default=str(default), tooltip=tooltip)

def tool(id, name, category="Python", description="", params=()):
    """Decorator: registers fn(samples, params, ctx) as a tool.

    samples  NumPy complex64 array (the input range)
    params   dict of setting values by id
    ctx      .start .end .sample_rate .center_frequency .complex .band (None or (low, high))
             .measurements (dict) .progress(fraction) .cancelled()
    Return an array (new tab at the same rate), a str (report), a tuple (array, report), a dict with any of
    samples, sample_rate, center_frequency, complex, name, report, bits (0/1 array), measurements (dict),
    annotations (list of dicts: start, length, label, freq_low, freq_high, comment), or None.
    """
    def register(fn):
        _tools.append(dict(id=id, name=name, category=category, description=description,
                           params=list(params), run=fn))
        return fn
    return register

def _console_run(code, ns):
    out = io.StringIO()
    saved = sys.stdout, sys.stderr
    sys.stdout = sys.stderr = out
    try:
        try:
            compiled = compile(code, "<console>", "single")
        except SyntaxError:
            compiled = compile(code, "<console>", "exec")
        exec(compiled, ns)
    except SystemExit:
        print("exit() is not available in the console")
    except BaseException:
        traceback.print_exc()
    finally:
        sys.stdout, sys.stderr = saved
    return out.getvalue()

def _exec_file(source, path, ns):
    out = io.StringIO()
    saved = sys.stdout, sys.stderr
    sys.stdout = sys.stderr = out
    try:
        ns["__file__"] = path
        exec(compile(source, path, "exec"), ns)
    except SystemExit:
        pass
    except BaseException:
        traceback.print_exc()
    finally:
        sys.stdout, sys.stderr = saved
    return out.getvalue()

def _load_script(path):
    before = len(_tools)
    ns = {"__file__": path, "__name__": "__sigdigger_script__"}
    with open(path, encoding="utf-8") as f:
        exec(compile(f.read(), path, "exec"), ns)
    return _tools[before:]
)PY";

/// Context object passed to Python tools.
struct ToolContext {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    double sampleRate = 0;
    double centerFrequency = 0;
    bool complex = true;
    py::object band = py::none();
    py::dict measurements;
    JobControl* control = nullptr;
};

Fill fillFrom(const std::string& s) {
    if (s == "band_center") return Fill::BandCenter;
    if (s == "band_width") return Fill::BandWidth;
    if (s == "band_low") return Fill::BandLow;
    if (s == "band_high") return Fill::BandHigh;
    if (s == "symbol_rate") return Fill::SymbolRate;
    if (s == "carrier") return Fill::Carrier;
    if (s == "sample_rate") return Fill::SampleRate;
    if (s.empty()) return Fill::None;
    throw std::runtime_error("Unknown fill \"" + s + "\"");
}

class PythonTool : public ITool {
public:
    explicit PythonTool(py::dict def) : m_def(std::move(def)) {
        m_info.id = py::str(m_def["id"]);
        m_info.name = py::str(m_def["name"]);
        m_info.category = py::str(m_def["category"]);
        m_info.description = py::str(m_def["description"]);
        for (const py::handle& h : py::list(m_def["params"])) {
            const py::dict p = py::reinterpret_borrow<py::dict>(h);
            ParamDef d;
            d.id = py::str(p["id"]);
            d.label = py::str(p["label"]);
            d.tooltip = p.contains("tooltip") ? std::string(py::str(p["tooltip"])) : std::string();
            const std::string type = py::str(p["type"]);
            if (type == "int") {
                d.type = ParamDef::Type::Integer;
                d.defaultValue = p["default"].cast<std::int64_t>();
                d.min = p["min"].cast<std::int64_t>();
                d.max = p["max"].cast<std::int64_t>();
            } else if (type == "real") {
                d.type = ParamDef::Type::Real;
                d.defaultReal = p["default"].cast<double>();
                d.minReal = p["min"].cast<double>();
                d.maxReal = p["max"].cast<double>();
                d.unit = py::str(p["unit"]);
                d.fill = fillFrom(py::str(p["fill"]));
            } else if (type == "bool") {
                d.type = ParamDef::Type::Boolean;
                d.defaultValue = p["default"].cast<std::int64_t>();
            } else if (type == "choice") {
                d.type = ParamDef::Type::Choice;
                d.choices = p["choices"].cast<std::vector<std::string>>();
                d.defaultValue = p["default"].cast<std::int64_t>();
            } else if (type == "text") {
                d.type = ParamDef::Type::Text;
                d.defaultText = py::str(p["default"]);
            } else if (type == "savefile") {
                d.type = ParamDef::Type::SaveFile;
                d.defaultText = py::str(p["default"]);
                d.choices = {py::str(p["filter"])};
            } else {
                throw std::runtime_error("Unknown setting type \"" + type + "\"");
            }
            m_params.push_back(std::move(d));
        }
    }

    ~PythonTool() override {
        py::gil_scoped_acquire gil;
        py::object release = std::move(m_def); // drop the Python objects while holding the GIL
    }

    ToolInfo info() const override { return m_info; }
    std::vector<ParamDef> params() const override { return m_params; }

    std::string validate(const ParamValues&, const ToolInput& input) const override {
        if (input.length() > PythonEngine::kMaxToolSamples) {
            return "Python tools take at most 2^27 samples (1 GiB); select a smaller range.";
        }
        return {};
    }

    void run(const ToolInput& in, const ParamValues& values, ToolOutput& out, JobControl& control) const override {
        py::gil_scoped_acquire gil;
        tInTool = true;
        struct Reset {
            ~Reset() { tInTool = false; }
        } reset;
        try {
            control.setTotal(in.length());
            py::array_t<Complex64> samples = readSamples(in.source, in.begin, static_cast<std::int64_t>(in.length()));
            py::dict params;
            for (const ParamDef& p : m_params) {
                switch (p.type) {
                case ParamDef::Type::Text:
                case ParamDef::Type::SaveFile: {
                    const std::string t = values.text(p.id);
                    params[py::str(p.id)] = t.empty() ? p.defaultText : t;
                    break;
                }
                case ParamDef::Type::Boolean: params[py::str(p.id)] = values.integer(p.id, p.defaultValue) != 0; break;
                case ParamDef::Type::Real: params[py::str(p.id)] = values.real(p.id, p.defaultReal); break;
                default: params[py::str(p.id)] = values.integer(p.id, p.defaultValue);
                }
            }
            auto ctx = std::make_shared<ToolContext>();
            ctx->start = in.begin;
            ctx->end = in.end;
            ctx->sampleRate = in.info.sampleRate;
            ctx->centerFrequency = in.info.centerFrequency;
            ctx->complex = in.info.complex;
            if (in.hasBand) ctx->band = py::make_tuple(in.bandLow, in.bandHigh);
            for (const auto& [k, v] : in.measurements) ctx->measurements[py::str(k)] = v;
            ctx->control = &control;

            const py::object result = m_def["run"](samples, params, py::cast(ctx));
            control.setDone(in.length());
            takeResult(result, out);
        } catch (py::error_already_set& e) {
            throw std::runtime_error(std::string("Python error in ") + m_info.name + ":\n" + e.what());
        }
    }

private:
    static void writeSamples(const py::object& o, ToolOutput& out) {
        const auto arr = asComplex(o);
        const auto* p = reinterpret_cast<const cf*>(arr.data());
        const auto n = static_cast<std::size_t>(arr.size());
        py::gil_scoped_release release;
        out.samples.write(p, n);
    }

    static void takeResult(const py::object& result, ToolOutput& out) {
        if (result.is_none()) return;
        if (py::isinstance<py::str>(result)) {
            out.report = py::str(result);
            return;
        }
        if (py::isinstance<py::tuple>(result)) {
            const py::tuple t = py::reinterpret_borrow<py::tuple>(result);
            if (t.size() > 0 && !t[0].is_none()) writeSamples(t[0], out);
            if (t.size() > 1 && !t[1].is_none()) out.report = py::str(t[1]);
            return;
        }
        if (!py::isinstance<py::dict>(result)) {
            writeSamples(result, out);
            return;
        }
        const py::dict d = py::reinterpret_borrow<py::dict>(result);
        if (d.contains("samples") && !d["samples"].is_none()) writeSamples(d["samples"], out);
        if (d.contains("sample_rate")) out.info.sampleRate = d["sample_rate"].cast<double>();
        if (d.contains("center_frequency")) out.info.centerFrequency = d["center_frequency"].cast<double>();
        if (d.contains("complex")) out.info.complex = d["complex"].cast<bool>();
        if (d.contains("name")) out.outputName = py::str(d["name"]);
        if (d.contains("report") && !d["report"].is_none()) out.report = py::str(d["report"]);
        if (d.contains("bits") && !d["bits"].is_none()) {
            const auto bits = py::array_t<std::uint8_t, py::array::c_style | py::array::forcecast>(
                py::module_::import("numpy").attr("asarray")(d["bits"]).attr("__ne__")(0));
            const std::uint8_t* p = bits.data();
            for (py::ssize_t i = 0; i < bits.size(); ++i) out.bits.push(p[i] != 0);
        }
        if (d.contains("measurements")) {
            for (const auto& [k, v] : py::reinterpret_borrow<py::dict>(d["measurements"])) {
                out.measurements[py::str(k)] = v.cast<double>();
            }
        }
        if (d.contains("annotations")) {
            for (const py::handle& h : py::list(d["annotations"])) {
                const py::dict a = py::reinterpret_borrow<py::dict>(h);
                Annotation an;
                an.start = a["start"].cast<std::uint64_t>();
                an.length = a["length"].cast<std::uint64_t>();
                if (a.contains("label")) an.label = py::str(a["label"]);
                if (a.contains("comment")) an.comment = py::str(a["comment"]);
                if (a.contains("freq_low")) an.freqLow = a["freq_low"].cast<double>();
                if (a.contains("freq_high")) an.freqHigh = a["freq_high"].cast<double>();
                out.annotations.push_back(an);
            }
        }
    }

    py::dict m_def;
    ToolInfo m_info;
    std::vector<ParamDef> m_params;
};

py::dict& consoleNamespace() {
    static py::dict* ns = nullptr;
    if (!ns) {
        ns = new py::dict(); // intentionally never destroyed (the interpreter is not finalized)
    }
    return *ns;
}

py::object pairOrNone(std::pair<double, double> p) {
    if (p.first == 0.0 && p.second == 0.0) return py::none();
    return py::make_tuple(p.first, p.second);
}

} // namespace

PYBIND11_EMBEDDED_MODULE(sigdigger, m) {
    m.doc() = "SigDigger scripting interface";

    py::class_<Signal>(m, "Signal", "Samples of a tab (complex; real signals have zero imaginary parts)")
        .def_property_readonly("name", [](const Signal& s) { return s.source->displayName(); })
        .def_property_readonly("sample_rate", [](const Signal& s) { return s.info.sampleRate; })
        .def_property_readonly("center_frequency", [](const Signal& s) { return s.info.centerFrequency; })
        .def_property_readonly("complex", [](const Signal& s) { return s.info.complex; })
        .def("__len__", [](const Signal& s) { return s.source->sampleCount(); })
        .def("samples", [](const Signal& s, std::uint64_t start, std::int64_t count) { return readSamples(*s.source, start, count); },
             py::arg("start") = 0, py::arg("count") = -1,
             "NumPy complex64 array of `count` samples from `start` (-1 = to the end; at most 2^27)")
        .def("__repr__", [](const Signal& s) {
            return "<sigdigger.Signal '" + s.source->displayName() + "', " + std::to_string(s.source->sampleCount()) +
                   " samples at " + std::to_string(s.info.sampleRate) + " S/s>";
        });

    py::class_<ToolContext, std::shared_ptr<ToolContext>>(m, "ToolContext")
        .def_readonly("start", &ToolContext::start)
        .def_readonly("end", &ToolContext::end)
        .def_readonly("sample_rate", &ToolContext::sampleRate)
        .def_readonly("center_frequency", &ToolContext::centerFrequency)
        .def_readonly("complex", &ToolContext::complex)
        .def_readonly("band", &ToolContext::band)
        .def_readonly("measurements", &ToolContext::measurements)
        .def("cancelled", [](const ToolContext& c) { return c.control && c.control->cancelled(); })
        .def("progress", [](ToolContext& c, double fraction) {
            if (c.control) c.control->setDone(static_cast<std::uint64_t>(std::clamp(fraction, 0.0, 1.0) * static_cast<double>(c.end - c.start)));
        });

    m.def("signal", [] {
        const auto& h = host();
        std::shared_ptr<const SignalSource> src = h.currentSignal ? h.currentSignal() : nullptr;
        if (!src) throw std::runtime_error("No signal is open");
        return Signal{src, h.info()};
    }, "The current tab's signal");
    m.def("selection", [] {
        const auto s = host().selection();
        return s.second > s.first ? py::object(py::make_tuple(s.first, s.second)) : py::object(py::none());
    }, "(start, end) of the selected time range in samples, or None");
    m.def("band", [] { return pairOrNone(host().band()); }, "(low, high) of the selected band in baseband Hz, or None");
    m.def("view", [] {
        const auto v = host().view();
        return py::make_tuple(v.first, v.second);
    }, "(start, length) of the visible window in samples");
    m.def("measurements", [] { return host().measurements(); }, "Values measured on this tab (symbol_rate, carrier, ...)");
    m.def("select", [](SamplePos start, SamplePos end) { host().select(start, end); }, py::arg("start"), py::arg("end"));
    m.def("set_band", [](double low, double high) { host().setBand(low, high); }, py::arg("low"), py::arg("high"));
    m.def("set_view", [](double start, double length) { host().setView(start, length); }, py::arg("start"), py::arg("length"));
    m.def("annotate", [](std::uint64_t start, std::uint64_t length, const std::string& label, double freqLow, double freqHigh,
                         const std::string& comment) {
        Annotation a;
        a.start = start;
        a.length = length;
        a.label = label;
        a.comment = comment;
        a.freqLow = freqLow;
        a.freqHigh = freqHigh;
        host().annotate(a);
    }, py::arg("start"), py::arg("length"), py::arg("label") = "", py::arg("freq_low") = 0.0, py::arg("freq_high") = 0.0,
       py::arg("comment") = "", "Adds an annotation (freq_low == freq_high: the whole band)");
    m.def("open_samples", [](const py::object& samples, py::object sampleRate, py::object centerFrequency, const std::string& name,
                             bool isComplex) {
        const auto& h = host();
        SignalInfo info;
        if (h.currentSignal && h.currentSignal()) info = h.info();
        if (!sampleRate.is_none()) info.sampleRate = sampleRate.cast<double>();
        if (!centerFrequency.is_none()) info.centerFrequency = centerFrequency.cast<double>();
        info.complex = isComplex;
        auto src = sourceFrom(samples, name);
        h.openSignal(src, info, name);
        return Signal{src, info};
    }, py::arg("samples"), py::arg("sample_rate") = py::none(), py::arg("center_frequency") = py::none(),
       py::arg("name") = "Python output", py::arg("complex") = true,
       "Opens an array as a new tab (sample rate / center frequency default to the current tab's)");

    py::exec(kPrelude, m.attr("__dict__"));
}

PythonEngine& pythonEngineImpl() {
    return engineImpl();
}

bool PythonEngineImpl::initialize(std::string* error) {
    if (m_tried) {
        if (error) *error = m_error;
        return m_available;
    }
    m_tried = true;
    try {
        py::initialize_interpreter(false); // do not install Python's Ctrl+C handler
        {
            py::module_ sdm = py::module_::import("sigdigger");
            py::dict& ns = consoleNamespace();
            ns["sd"] = sdm;
            ns["__name__"] = "__console__";
            try {
                ns["np"] = py::module_::import("numpy");
            } catch (py::error_already_set& e) {
                m_error = std::string("NumPy is not installed; samples() and Python tools need it (") + e.what() + ")";
            }
        }
        m_savedThread = PyEval_SaveThread(); // let worker threads take the GIL
        m_available = true;
    } catch (const std::exception& e) {
        m_error = e.what();
    }
    if (error) *error = m_error;
    return m_available;
}

std::string PythonEngineImpl::version() const {
    if (!m_available) return {};
    py::gil_scoped_acquire gil;
    return py::str(py::module_::import("sys").attr("version"));
}

std::string PythonEngineImpl::execute(const std::string& code) {
    if (!m_available) return "Python is not available: " + m_error + "\n";
    py::gil_scoped_acquire gil;
    try {
        return py::str(py::module_::import("sigdigger").attr("_console_run")(code, consoleNamespace()));
    } catch (const std::exception& e) {
        return std::string(e.what()) + "\n";
    }
}

std::string PythonEngineImpl::runFile(const std::string& path) {
    if (!m_available) return "Python is not available: " + m_error + "\n";
    py::gil_scoped_acquire gil;
    try {
        py::module_ sdm = py::module_::import("sigdigger");
        py::object source = py::module_::import("io").attr("open")(path, "r", py::arg("encoding") = "utf-8").attr("read")();
        return py::str(sdm.attr("_exec_file")(source, path, consoleNamespace()));
    } catch (const std::exception& e) {
        return std::string(e.what()) + "\n";
    }
}

std::vector<std::string> PythonEngineImpl::loadToolScripts(const std::vector<std::string>& folders, ToolSink& sink) {
    std::vector<std::string> messages;
    if (!m_available) return messages;
    py::gil_scoped_acquire gil;
    py::module_ sdm = py::module_::import("sigdigger");
    namespace fs = std::filesystem;
    for (const std::string& folder : folders) {
        std::error_code ec;
        if (!fs::is_directory(pathFromUtf8(folder), ec)) continue;
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(pathFromUtf8(folder), ec)) {
            if (entry.path().extension() == ".py") files.push_back(entry.path());
        }
        std::sort(files.begin(), files.end());
        for (const fs::path& file : files) {
            const std::string name = utf8FromPath(file.filename());
            try {
                const py::list defs = sdm.attr("_load_script")(utf8FromPath(file));
                for (const py::handle& h : defs) sink.add(std::make_unique<PythonTool>(py::reinterpret_borrow<py::dict>(h)));
                messages.push_back(name + ": " + std::to_string(defs.size()) + " Python tool(s) loaded");
            } catch (const std::exception& e) {
                messages.push_back(name + ": error: " + e.what());
            }
        }
    }
    return messages;
}

} // namespace sd

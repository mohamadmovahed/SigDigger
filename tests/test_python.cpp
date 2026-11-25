// SPDX-License-Identifier: GPL-3.0-or-later
#include "python/PythonEngine.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cmath>
#include <cstdio>
#include <map>
#include <numbers>

using namespace sd;

namespace {

PythonEngine& engine() {
    auto& e = pythonEngineImpl();
    std::string error;
    static const bool ok = e.initialize(&error);
    INFO(error);
    REQUIRE(ok);
    return e;
}

struct Sink : ToolSink {
    std::map<std::string, std::unique_ptr<ITool>> tools;
    void add(std::unique_ptr<ITool> t) override { tools[t->info().id] = std::move(t); }
};

std::vector<cf> tone(std::size_t n, double cyclesPerSample, float amplitude = 1.0f) {
    std::vector<cf> v(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double ph = 2.0 * std::numbers::pi * cyclesPerSample * static_cast<double>(i);
        v[i] = amplitude * cf(static_cast<float>(std::cos(ph)), static_cast<float>(std::sin(ph)));
    }
    return v;
}

} // namespace

TEST_CASE("Python console evaluates expressions and statements", "[python]") {
    auto& e = engine();
    CHECK_FALSE(e.version().empty());
    CHECK(e.execute("1 + 2") == "3\n");
    CHECK(e.execute("x = 21") == "");
    CHECK(e.execute("x * 2") == "42\n");
    CHECK(e.execute("for i in range(3): print(i)") == "0\n1\n2\n");
    CHECK(e.execute("1/0").find("ZeroDivisionError") != std::string::npos);
    CHECK(e.execute("np.arange(3).sum()").find("3") != std::string::npos);
    CHECK(e.execute("sd.Real('f', 'F', unit='Hz', fill='band_center')['fill']") == "'band_center'\n");
}

TEST_CASE("Python sees the current signal and drives the views", "[python]") {
    auto& e = engine();
    auto src = std::make_shared<MemorySignal>(tone(1000, 0.125), "tone");
    SignalInfo info{2e6, 100e6, true};
    std::shared_ptr<const SignalSource> opened;
    SignalInfo openedInfo;
    std::string openedName;
    std::pair<SamplePos, SamplePos> selected{0, 0};
    std::pair<double, double> band{0, 0}, view{0, 0};
    std::vector<Annotation> notes;
    PythonEngine::Host host;
    host.currentSignal = [&] { return std::shared_ptr<const SignalSource>(src); };
    host.info = [&] { return info; };
    host.selection = [] { return std::pair<SamplePos, SamplePos>{10, 20}; };
    host.band = [] { return std::pair<double, double>{0.0, 0.0}; };
    host.view = [] { return std::pair<double, double>{0.0, 1000.0}; };
    host.measurements = [] { return std::map<std::string, double>{{"symbol_rate", 250e3}}; };
    host.openSignal = [&](std::shared_ptr<const SignalSource> s, const SignalInfo& i, const std::string& n) {
        opened = std::move(s);
        openedInfo = i;
        openedName = n;
    };
    host.select = [&](SamplePos a, SamplePos b) { selected = {a, b}; };
    host.setBand = [&](double a, double b) { band = {a, b}; };
    host.setView = [&](double a, double b) { view = {a, b}; };
    host.annotate = [&](const Annotation& a) { notes.push_back(a); };
    e.setHost(host);

    CHECK(e.execute("s = sd.signal(); len(s), s.sample_rate, s.center_frequency, s.name") == "(1000, 2000000.0, 100000000.0, 'tone')\n");
    CHECK(e.execute("x = s.samples(); x.dtype, x.shape") == "(dtype('complex64'), (1000,))\n");
    CHECK(e.execute("round(float(np.angle(x[1] / x[0]) / (2 * np.pi)), 4)") == "0.125\n");
    CHECK(e.execute("len(s.samples(990))") == "10\n");
    CHECK(e.execute("s.samples(2000)").find("IndexError") != std::string::npos);
    CHECK(e.execute("sd.selection(), sd.band(), sd.view()") == "((10, 20), None, (0.0, 1000.0))\n");
    CHECK(e.execute("sd.measurements()") == "{'symbol_rate': 250000.0}\n");

    e.execute("sd.select(5, 50); sd.set_band(-1e3, 2e3); sd.set_view(100, 200)");
    CHECK(selected == std::pair<SamplePos, SamplePos>{5, 50});
    CHECK(band == std::pair<double, double>{-1e3, 2e3});
    CHECK(view == std::pair<double, double>{100.0, 200.0});
    e.execute("sd.annotate(1, 2, 'burst', freq_low=-5.0, freq_high=5.0)");
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].label == "burst");
    CHECK(notes[0].freqHigh == 5.0);

    CHECK(e.execute("sd.open_samples(x[::2], sample_rate=1e6, name='half')").find("half") != std::string::npos);
    REQUIRE(opened);
    CHECK(openedName == "half");
    CHECK(opened->sampleCount() == 500);
    CHECK(openedInfo.sampleRate == 1e6);
    CHECK(openedInfo.centerFrequency == 100e6);
    cf first[2];
    opened->read(0, first, 2);
    CHECK(std::abs(first[1] - cf(0.0f, 1.0f)) < 1e-5f); // every second sample of a fs/8 tone: +90 degrees
    e.execute("sd.open_samples(np.ones(4), name='real input')"); // real arrays are converted
    CHECK(opened->sampleCount() == 4);
}

TEST_CASE("Example Python tools load and run", "[python][tools]") {
    auto& e = engine();
    Sink sink;
    const auto messages = e.loadToolScripts({SIGDIGGER_SCRIPTS_DIR}, sink);
    REQUIRE(messages.size() == 1);
    INFO(messages.front());
    REQUIRE(sink.tools.size() == 4);

    MemorySignal src(tone(4096, 0.25, 2.0f));
    const SignalInfo info{1e6, 0.0, true};
    JobControl control;

    SECTION("report") {
        SignalWriter w;
        ToolOutput out{w, info, {}, {}, {}, 0, {}, {}, {}};
        sink.tools["python.power_report"]->run(ToolInput{src, info, 0, 4096, false, 0.0, 0.0, {}}, {}, out, control);
        CHECK(out.report.find("Mean power: 6.02 dB") != std::string::npos);
        CHECK(w.sampleCount() == 0);
    }
    SECTION("frequency shift with a filled real setting") {
        const auto params = sink.tools["python.mix"]->params();
        REQUIRE(params.size() == 1);
        CHECK(params[0].fill == Fill::BandCenter);
        CHECK(params[0].unit == "Hz");
        ParamValues v;
        v.setReal("shift", 250e3);
        SignalWriter w;
        ToolOutput out{w, info, {}, {}, {}, 0, {}, {}, {}};
        sink.tools["python.mix"]->run(ToolInput{src, info, 100, 200, false, 0.0, 0.0, {}}, v, out, control);
        auto y = w.finish("y");
        REQUIRE(y->sampleCount() == 100);
        cf s[100];
        y->read(0, s, 100);
        for (const cf& c : s) CHECK(std::abs(c - cf(2.0f, 0.0f)) < 1e-3f); // tone moved to 0 Hz
        CHECK(out.info.centerFrequency == 250e3);
    }
    SECTION("decimation changes the rate") {
        ParamValues v;
        v.set("factor", 8);
        SignalWriter w;
        ToolOutput out{w, info, {}, {}, {}, 0, {}, {}, {}};
        sink.tools["python.decimate"]->run(ToolInput{src, info, 0, 4096, false, 0.0, 0.0, {}}, v, out, control);
        CHECK(w.sampleCount() == 512);
        CHECK(out.info.sampleRate == 125e3);
        CHECK(out.outputName == "Decimated by 8");
    }
    SECTION("annotations") {
        std::vector<cf> x(10000, cf(0.01f, 0.0f));
        for (std::size_t i = 3000; i < 4000; ++i) x[i] = cf(1.0f, 0.0f);
        MemorySignal bursty(std::move(x));
        SignalWriter w;
        ToolOutput out{w, info, {}, {}, {}, 0, {}, {}, {}};
        ParamValues v; // defaults
        sink.tools["python.threshold_bursts"]->run(ToolInput{bursty, info, 1000, 10000, false, 0.0, 0.0, {}}, v, out, control);
        REQUIRE(out.annotations.size() == 1);
        CHECK(std::abs(static_cast<double>(out.annotations[0].start) - 3000.0) < 200.0);
        CHECK(std::abs(static_cast<double>(out.annotations[0].length) - 1000.0) < 300.0);
    }
}

TEST_CASE("Python tool errors are reported, console functions are not available in tools", "[python][tools]") {
    auto& e = engine();
    Sink sink;
    const std::string dir = SIGDIGGER_TEST_TMP_DIR;
    {
        std::FILE* f = std::fopen((dir + "/sd_test_tools.py").c_str(), "w");
        REQUIRE(f);
        std::fputs("import sigdigger as sd, numpy as np\n"
                   "@sd.tool('t.bad', 'Bad')\n"
                   "def bad(x, p, ctx):\n    return sd.signal()\n"
                   "@sd.tool('t.bits', 'Bits', params=[sd.Bool('neg', 'Negate', True)])\n"
                   "def bits(x, p, ctx):\n"
                   "    b = (x.real > 0).astype(np.uint8)\n"
                   "    return dict(bits=1 - b if p['neg'] else b, measurements={'symbol_rate': 9600})\n",
                   f);
        std::fclose(f);
    }
    e.loadToolScripts({dir}, sink);
    REQUIRE(sink.tools.count("t.bad") == 1);
    REQUIRE(sink.tools.count("t.bits") == 1);

    MemorySignal src({cf(1, 0), cf(-1, 0), cf(1, 0)});
    const SignalInfo info;
    JobControl control;
    SignalWriter w;
    ToolOutput out{w, info, {}, {}, {}, 0, {}, {}, {}};
    CHECK_THROWS_WITH(sink.tools["t.bad"]->run(ToolInput{src, info, 0, 3, false, 0.0, 0.0, {}}, {}, out, control),
                      Catch::Matchers::ContainsSubstring("only available in the console"));
    sink.tools["t.bits"]->run(ToolInput{src, info, 0, 3, false, 0.0, 0.0, {}}, {}, out, control);
    REQUIRE(out.bits.size() == 3);
    CHECK_FALSE(out.bits.bit(0));
    CHECK(out.bits.bit(1));
    CHECK(out.measurements.at("symbol_rate") == 9600.0);
    std::remove((dir + "/sd_test_tools.py").c_str());
}

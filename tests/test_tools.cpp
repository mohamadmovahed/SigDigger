// SPDX-License-Identifier: GPL-3.0-or-later
#include "SignalGen.h"

#include "dsp/Resampler.h"
#include "dsp/Spectrum.h"
#include "tools/BuiltinTools.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>

using namespace sd;
using Catch::Approx;

namespace {

struct Registry : ToolSink {
    std::vector<std::unique_ptr<ITool>> tools;
    void add(std::unique_ptr<ITool> t) override { tools.push_back(std::move(t)); }
    const ITool& get(const std::string& id) const {
        for (const auto& t : tools) {
            if (t->info().id == id) return *t;
        }
        throw std::runtime_error("no tool " + id);
    }
};

const Registry& registry() {
    static Registry r = [] {
        Registry x;
        registerBuiltinTools(x);
        return x;
    }();
    return r;
}

struct Result {
    std::shared_ptr<const SignalSource> samples;
    SignalInfo info;
    std::string report;
    BitBuffer bits;
    std::map<std::string, double> measurements;
    std::vector<Annotation> annotations;
};

/// Runs a tool with its defaults, overridden by `reals` / `ints`.
Result run(const std::string& id, const std::vector<cf>& x, SignalInfo info, std::map<std::string, double> reals = {},
           std::map<std::string, std::int64_t> ints = {}, bool hasBand = false, double lo = 0, double hi = 0) {
    const ITool& tool = registry().get(id);
    MemorySignal src(x);
    ToolInput in{src, info, 0, x.size(), false, 0.0, 0.0, {}};
    in.hasBand = hasBand;
    in.bandLow = lo;
    in.bandHigh = hi;
    ParamValues v;
    for (const ParamDef& p : tool.params()) {
        if (p.type == ParamDef::Type::Real) v.setReal(p.id, reals.count(p.id) ? reals[p.id] : p.defaultReal);
        else if (p.type == ParamDef::Type::Text || p.type == ParamDef::Type::SaveFile) v.setText(p.id, p.defaultText);
        else v.set(p.id, ints.count(p.id) ? ints[p.id] : p.defaultValue);
    }
    const std::string err = tool.validate(v, in);
    INFO(err);
    REQUIRE(err.empty());
    SignalWriter w;
    ToolOutput out{w, info, {}, {}, {}, 0, {}, {}, {}};
    JobControl control;
    tool.run(in, v, out, control);
    Result r;
    r.samples = w.finish("out");
    r.info = out.info;
    r.report = out.report;
    r.bits = out.bits;
    r.measurements = out.measurements;
    r.annotations = out.annotations;
    return r;
}

double peakFrequency(const std::vector<cf>& x, double fs) {
    PsdOptions o;
    o.fftSize = 1024;
    const Psd p = computePsd(x, o);
    const auto k = std::max_element(p.averageDb.begin(), p.averageDb.end()) - p.averageDb.begin();
    return p.binFrequency(static_cast<std::size_t>(k), fs);
}

/// Smallest bit error rate over alignments and inversion.
double bitErrorRate(const std::vector<unsigned>& sentBits, const BitBuffer& rx, std::size_t skip = 200) {
    double best = 1.0;
    for (int inv = 0; inv < 2; ++inv) {
        for (std::ptrdiff_t lag = -40; lag <= 40; ++lag) {
            std::size_t err = 0, n = 0;
            for (std::size_t i = skip; i < rx.size(); ++i) {
                const std::ptrdiff_t j = static_cast<std::ptrdiff_t>(i) + lag;
                if (j < 0 || j >= static_cast<std::ptrdiff_t>(sentBits.size())) continue;
                err += (rx.bit(i) ^ static_cast<bool>(inv)) != (sentBits[static_cast<std::size_t>(j)] != 0);
                ++n;
            }
            if (n > 100) best = std::min(best, static_cast<double>(err) / static_cast<double>(n));
        }
    }
    return best;
}

} // namespace

TEST_CASE("every tool has a unique id, a category and valid defaults") {
    std::set<std::string> ids;
    for (const auto& t : registry().tools) {
        const ToolInfo i = t->info();
        CHECK(ids.insert(i.id).second);
        CHECK_FALSE(i.category.empty());
        CHECK_FALSE(i.description.empty());
    }
    CHECK(ids.size() >= 25);
}

TEST_CASE("frequency shift and extract channel") {
    const double fs = 1e6;
    auto x = test::tone(200000, 0.1, 0.5); // +100 kHz
    SignalInfo info{fs, 100e6, true};
    const Result s = run("edit.shift", x, info, {{"freq", 100e3}});
    CHECK(peakFrequency(s.samples->readVector(0, 100000), fs) == Approx(0.0).margin(1000));
    CHECK(s.info.centerFrequency == Approx(100.1e6));

    const Result ch = run("filter.channel", x, info, {{"center", 100e3}, {"bw", 10e3}, {"oversample", 2.0}});
    CHECK(ch.info.sampleRate == Approx(20e3));
    CHECK(ch.info.centerFrequency == Approx(100.1e6));
    CHECK(static_cast<double>(ch.samples->sampleCount()) == Approx(4000).margin(2));
    const auto y = ch.samples->readVector(1000, 2000);
    double amp = 0;
    for (cf v : y) amp += std::abs(v);
    CHECK(amp / 2000 == Approx(0.5).margin(0.01));
    CHECK(std::abs(peakFrequency(y, 20e3)) < 50);
}

TEST_CASE("band-pass keeps one tone of two") {
    const double fs = 1e6;
    auto a = test::tone(100000, 0.1, 1.0);
    const auto b = test::tone(100000, -0.2, 1.0);
    for (std::size_t i = 0; i < a.size(); ++i) a[i] += b[i];
    const Result r = run("filter.bandpass", a, {fs, 0, true}, {{"low", -210e3}, {"high", -190e3}});
    CHECK(peakFrequency(r.samples->readVector(10000, 50000), fs) == Approx(-200e3).margin(1000));
    const auto y = r.samples->readVector(10000, 50000);
    double amp = 0;
    for (cf v : y) amp += std::abs(v);
    CHECK(amp / 50000 == Approx(1.0).margin(0.02));
}

TEST_CASE("resample tool") {
    auto x = test::tone(100000, 0.01);
    const Result r = run("resample.rate", x, {1e6, 0, true}, {{"rate", 250e3}});
    CHECK(r.info.sampleRate == Approx(250e3));
    CHECK(static_cast<double>(r.samples->sampleCount()) == Approx(25000).margin(2));
}

TEST_CASE("symbol rate and modulation tools report measurements") {
    auto x = test::linearModulation(makeConstellation(Modulation::QPSK), test::randomSymbols(20000, 4), 8, 0.35, 0.02);
    test::addNoise(x, 20.0);
    const Result r = run("analysis.symbolrate", x, {1e6, 0, true});
    REQUIRE(r.measurements.count("symbol_rate"));
    CHECK(r.measurements.at("symbol_rate") == Approx(125e3).epsilon(0.002));
    const Result m = run("analysis.modulation", x, {1e6, 0, true});
    CHECK(m.report.find("QPSK") != std::string::npos);
    CHECK(m.samples->sampleCount() > 1000);
    const Result p = run("analysis.params", x, {1e6, 0, true});
    CHECK(p.measurements.at("carrier") == Approx(20e3).margin(3e3));
    // With a band selection around the signal only.
    const Result rb = run("analysis.symbolrate", x, {1e6, 0, true}, {}, {}, true, -70e3, 110e3);
    CHECK(rb.measurements.at("symbol_rate") == Approx(125e3).epsilon(0.003));
}

TEST_CASE("PSK demodulator recovers BPSK bits") {
    const auto sym = test::randomSymbols(20000, 2);
    auto x = test::linearModulation(makeConstellation(Modulation::BPSK), sym, 10, 0.35, 0.001);
    test::addNoise(x, 15.0);
    const Result r = run("demod.psk", x, {1e6, 0, true}, {{"rate", 100e3}, {"carrier", 1e3}}, {{"mod", 0}});
    CHECK(r.bits.size() > 19000);
    CHECK(bitErrorRate(sym, r.bits) < 1e-3);
    CHECK(r.info.sampleRate == Approx(100e3));
}

TEST_CASE("PSK demodulator with differential QPSK at 2.5 samples per symbol") {
    // Differential QPSK: phase advances by k * 90 deg, k = gray-decoded dibit.
    const auto data = test::randomSymbols(20000, 4);
    std::vector<unsigned> sym(data.size());
    // QPSK constellation index order 0..3 is 45, 135, 225, 315 deg; labels {0,1,3,2}.
    unsigned phase = 0;
    std::vector<unsigned> bits;
    for (std::size_t i = 0; i < data.size(); ++i) {
        const unsigned d = data[i];      // dibit value
        unsigned k = d ^ (d >> 1);       // inverse Gray (2 bits): 0->0, 1->1, 3->2, 2->3
        if (d == 2) k = 3;
        if (d == 3) k = 2;
        phase = (phase + k) % 4;
        sym[i] = phase;
        bits.push_back((d >> 1) & 1);
        bits.push_back(d & 1);
    }
    auto x = test::linearModulation(makeConstellation(Modulation::QPSK), sym, 5, 0.35, 0.0);
    x = resampleVector(x, 1, 2); // 2.5 samples/symbol
    test::addNoise(x, 18.0);
    const Result r = run("demod.psk", x, {500e3, 0, true}, {{"rate", 200e3}}, {{"mod", 1}, {"diff", 1}});
    CHECK(bitErrorRate(bits, r.bits, 400) < 2e-3);
}

TEST_CASE("FSK demodulator") {
    const auto sym = test::randomSymbols(5000, 2);
    auto x = test::fsk(sym, 2, 20, 0.0125, 0.0); // 50 kBd, +-12.5 kHz (h = 0.5)
    test::addNoise(x, 15.0);
    const Result r = run("demod.fsk", x, {1e6, 0, true}, {{"rate", 50e3}});
    CHECK(bitErrorRate(sym, r.bits) < 2e-3);
    CHECK((r.report.find("h = 0.4") != std::string::npos || r.report.find("h = 0.5") != std::string::npos));

    const auto sym4 = test::randomSymbols(5000, 4);
    auto x4 = test::fsk(sym4, 4, 20, 0.01, 0.0);
    test::addNoise(x4, 25.0);
    const Result r4 = run("demod.fsk", x4, {1e6, 0, true}, {{"rate", 50e3}}, {{"levels", 1}});
    std::vector<unsigned> bits4;
    for (unsigned s : sym4) {
        const unsigned g = s ^ (s >> 1);
        bits4.push_back((g >> 1) & 1);
        bits4.push_back(g & 1);
    }
    CHECK(bitErrorRate(bits4, r4.bits) < 5e-3);
}

TEST_CASE("OOK demodulator") {
    const auto sym = test::randomSymbols(4000, 2);
    std::vector<cf> x;
    for (unsigned s : sym) {
        for (int k = 0; k < 25; ++k) x.push_back(cf(s ? 1.0f : 0.05f, 0.0f));
    }
    for (std::size_t i = 0; i < x.size(); ++i) x[i] *= cf(std::cos(0.3f * i), std::sin(0.3f * i));
    test::addNoise(x, 20.0);
    const Result r = run("demod.ask", x, {1e6, 0, true}, {{"rate", 40e3}});
    CHECK(bitErrorRate(sym, r.bits) < 2e-3);
}

TEST_CASE("burst detection adds annotations") {
    std::vector<cf> x(300000, cf(0, 0));
    std::mt19937 rng(9);
    std::normal_distribution<float> nd(0, 0.01f);
    for (cf& v : x) v = cf(nd(rng), nd(rng));
    for (std::size_t i = 50000; i < 80000; ++i) x[i] += cf(0.3f, 0);
    for (std::size_t i = 200000; i < 220000; ++i) x[i] += cf(0.3f, 0);
    const Result r = run("analysis.bursts", x, {1e6, 0, true}, {}, {{"extract", 1}});
    REQUIRE(r.annotations.size() == 2);
    CHECK(static_cast<double>(r.annotations[1].start) == Approx(200000).margin(100));
    CHECK(static_cast<double>(r.samples->sampleCount()) > 49000);
}

TEST_CASE("edit tools: gain, DC, conjugate, real/complex") {
    std::vector<cf> x(10000, cf(0.5f, 0.25f));
    const Result g = run("edit.gain", x, {1e6, 0, true}, {{"db", 0.0}}, {{"mode", 2}});
    CHECK(std::abs(g.samples->readVector(10, 1)[0]) == Approx(1.0).margin(1e-4));
    const Result d = run("edit.dc", x, {1e6, 0, true});
    CHECK(std::abs(d.samples->readVector(10, 1)[0]) < 1e-5);
    const Result c = run("edit.conjugate", x, {1e6, 0, true});
    CHECK(c.samples->readVector(10, 1)[0] == cf(0.5f, -0.25f));
    // A real tone at fs/8 becomes a single positive-frequency tone.
    std::vector<cf> r(20000);
    for (std::size_t i = 0; i < r.size(); ++i) r[i] = cf(std::cos(kTwoPi * 0.125 * i), 0.0f);
    const Result a = run("edit.analytic", r, {1e6, 0, false});
    CHECK(a.info.complex);
    CHECK(peakFrequency(a.samples->readVector(1000, 10000), 1e6) == Approx(125e3).margin(1000));
    const Result a2 = run("edit.analytic", r, {1e6, 0, false}, {}, {{"shift", 1}});
    CHECK(a2.info.sampleRate == Approx(500e3));
    CHECK(peakFrequency(a2.samples->readVector(1000, 5000), 500e3) == Approx(-125e3).margin(1000));
}

namespace {
/// Wraps a signal and records the largest single read, to check that tools stream block by block.
class CountingSignal final : public SignalSource {
public:
    explicit CountingSignal(std::vector<cf> x) : m_inner(std::move(x)) {}
    std::uint64_t sampleCount() const override { return m_inner.sampleCount(); }
    std::string displayName() const override { return "counting"; }
    std::size_t read(SamplePos pos, cf* dst, std::size_t count) const override {
        std::size_t prev = m_maxRead.load();
        while (count > prev && !m_maxRead.compare_exchange_weak(prev, count)) {
        }
        m_total += count;
        return m_inner.read(pos, dst, count);
    }
    std::size_t maxRead() const { return m_maxRead; }
    std::uint64_t total() const { return m_total; }

private:
    MemorySignal m_inner;
    mutable std::atomic<std::size_t> m_maxRead{0};
    mutable std::atomic<std::uint64_t> m_total{0};
};
} // namespace

TEST_CASE("processing tools read their input block by block") {
    auto x = test::linearModulation(makeConstellation(Modulation::QPSK), test::randomSymbols(40000, 4), 10, 0.35, 0.01);
    test::addNoise(x, 20.0);
    const std::size_t n = x.size(); // 400000 samples, several blocks
    CountingSignal src(x);
    int checked = 0;
    for (const auto& t : registry().tools) {
        const ToolInfo info = t->info();
        if (info.category == "Analysis") continue;
        ParamValues v;
        for (const ParamDef& p : t->params()) {
            if (p.type == ParamDef::Type::Real) v.setReal(p.id, p.defaultReal);
            else if (p.type == ParamDef::Type::Text || p.type == ParamDef::Type::SaveFile) v.setText(p.id, p.defaultText);
            else v.set(p.id, p.defaultValue);
        }
        ToolInput in{src, {1e6, 0, true}, 0, n, false, 0.0, 0.0, {}};
        if (!t->validate(v, in).empty()) continue;
        SignalWriter w;
        ToolOutput out{w, in.info, {}, {}, {}, 0, {}, {}, {}};
        JobControl control;
        t->run(in, v, out, control);
        ++checked;
        INFO(info.id);
        CHECK(src.maxRead() <= std::size_t{1} << 16);
    }
    CHECK(src.total() >= n * static_cast<std::uint64_t>(checked)); // every tool read the whole input
    CHECK(checked >= 20);
}

TEST_CASE("estimation tools stop at their size limit") {
    auto x = test::linearModulation(makeConstellation(Modulation::BPSK), test::randomSymbols(150000, 2), 10, 0.35, 0.0);
    CountingSignal src(x); // 1.5 M samples
    const ITool& tool = registry().get("analysis.symbolrate");
    ParamValues v;
    v.set("band", 0);
    v.set("limit", 1); // 1 M samples
    v.setReal("min", 0);
    v.setReal("max", 0);
    ToolInput in{src, {1e6, 0, true}, 0, x.size(), false, 0.0, 0.0, {}};
    SignalWriter w;
    ToolOutput out{w, in.info, {}, {}, {}, 0, {}, {}, {}};
    JobControl control;
    tool.run(in, v, out, control);
    CHECK(src.total() == 1'000'000u);
    CHECK(out.report.find("the first 1 M of the 1500000 samples") != std::string::npos);
    CHECK(out.measurements.at("symbol_rate") == Approx(100e3).epsilon(0.002));
}

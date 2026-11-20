// SPDX-License-Identifier: GPL-3.0-or-later
#include "SignalGen.h"

#include "dsp/Analysis.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace sd;
using Catch::Approx;

namespace {
std::string top(const ModulationAnalysis& a) {
    return a.guesses.empty() ? std::string("(none)") : a.guesses.front().name;
}
} // namespace

TEST_CASE("spectrum statistics of a band-limited signal") {
    const double fs = 1e6;
    const auto c = makeConstellation(Modulation::QPSK);
    auto x = test::linearModulation(c, test::randomSymbols(20000, 4), 8, 0.35, 0.1); // 125 kBd at +100 kHz
    test::addNoise(x, 20.0);
    PsdOptions o;
    o.fftSize = 2048;
    const SpectrumStats s = analyzeSpectrum(computePsd(x, o), fs);
    CHECK(s.signalFound);
    CHECK(s.centerFrequency == Approx(100e3).margin(5e3));
    // Occupied bandwidth of RRC 0.35 at 125 kBd: about 1.35 * 125 kHz = 169 kHz.
    CHECK(s.occupiedBandwidth == Approx(169e3).margin(25e3));
    CHECK(s.snrDb > 15.0);
}

TEST_CASE("symbol rate of PSK, QAM and FSK signals") {
    const double fs = 1e6;
    SECTION("QPSK RRC 0.35") {
        auto x = test::linearModulation(makeConstellation(Modulation::QPSK), test::randomSymbols(30000, 4), 8, 0.35, 0.02);
        test::addNoise(x, 15.0);
        const auto r = estimateSymbolRate(x, fs);
        REQUIRE(!r.candidates.empty());
        CHECK(r.best() == Approx(125e3).epsilon(0.002));
    }
    SECTION("BPSK at a non-integer rate") {
        // 5 samples/symbol, then estimate at fs = 1 MS/s -> 200 kBd
        auto x = test::linearModulation(makeConstellation(Modulation::BPSK), test::randomSymbols(40000, 2), 5, 0.5);
        test::addNoise(x, 12.0);
        CHECK(estimateSymbolRate(x, fs).best() == Approx(200e3).epsilon(0.002));
    }
    SECTION("2-FSK") {
        auto x = test::fsk(test::randomSymbols(20000, 2), 2, 20, 0.01); // 50 kBd, +-10 kHz
        test::addNoise(x, 15.0);
        CHECK(estimateSymbolRate(x, fs).best() == Approx(50e3).epsilon(0.003));
    }
}

TEST_CASE("M-th power lines show the PSK order and the carrier") {
    const double fs = 1e6;
    auto bpsk = test::linearModulation(makeConstellation(Modulation::BPSK), test::randomSymbols(20000, 2), 8, 0.35, 0.01);
    auto qpsk = test::linearModulation(makeConstellation(Modulation::QPSK), test::randomSymbols(20000, 4), 8, 0.35, 0.01);
    test::addNoise(bpsk, 15.0);
    test::addNoise(qpsk, 15.0);
    const auto lb = powerLines(bpsk, fs);
    const auto lq = powerLines(qpsk, fs);
    CHECK(lb[1].order == 2);
    CHECK(lb[1].scoreDb > 15.0);
    CHECK(lb[1].carrier == Approx(10e3).margin(100));
    CHECK(lq[1].scoreDb < 10.0); // QPSK: no x^2 line
    CHECK(lq[2].order == 4);
    CHECK(lq[2].scoreDb > 15.0);
    CHECK(lq[2].carrier == Approx(10e3).margin(100));
}

TEST_CASE("modulation classifier") {
    const double fs = 1e6;
    SECTION("BPSK") {
        auto x = test::linearModulation(makeConstellation(Modulation::BPSK), test::randomSymbols(20000, 2), 8, 0.35, 0.05);
        test::addNoise(x, 20.0);
        const auto a = classifyModulation(x, fs);
        INFO(a.report);
        CHECK(top(a) == "BPSK");
        CHECK(a.rate.best() == Approx(125e3).epsilon(0.003));
    }
    SECTION("QPSK") {
        auto x = test::linearModulation(makeConstellation(Modulation::QPSK), test::randomSymbols(20000, 4), 8, 0.35, -0.03);
        test::addNoise(x, 20.0);
        const auto a = classifyModulation(x, fs);
        INFO(a.report);
        CHECK(top(a) == "QPSK");
    }
    SECTION("8PSK") {
        auto x = test::linearModulation(makeConstellation(Modulation::PSK8), test::randomSymbols(30000, 8), 8, 0.35, 0.02);
        test::addNoise(x, 25.0);
        const auto a = classifyModulation(x, fs);
        INFO(a.report);
        CHECK(top(a) == "8PSK");
    }
    SECTION("16QAM") {
        auto x = test::linearModulation(makeConstellation(Modulation::QAM16), test::randomSymbols(30000, 16), 8, 0.35, 0.02);
        test::addNoise(x, 28.0);
        const auto a = classifyModulation(x, fs);
        INFO(a.report);
        CHECK(top(a) == "16QAM");
    }
    SECTION("2-FSK") {
        auto x = test::fsk(test::randomSymbols(20000, 2), 2, 20, 0.02, 0.05); // h = 0.8
        test::addNoise(x, 20.0);
        const auto a = classifyModulation(x, fs);
        INFO(a.report);
        CHECK(top(a) == "2-FSK");
    }
    SECTION("4-FSK") {
        auto x = test::fsk(test::randomSymbols(20000, 4), 4, 25, 0.01, 0.0);
        test::addNoise(x, 25.0);
        const auto a = classifyModulation(x, fs);
        INFO(a.report);
        CHECK(top(a) == "4-FSK");
    }
    SECTION("CW") {
        auto x = test::tone(1 << 16, 0.1);
        test::addNoise(x, 20.0);
        const auto a = classifyModulation(x, fs);
        INFO(a.report);
        CHECK(top(a) == "Unmodulated carrier (CW)");
    }
    SECTION("noise") {
        std::vector<cf> x(1 << 16, cf(0, 0));
        test::addNoise(x, 0.0); // power of zero signal -> use explicit noise
        std::mt19937 rng(3);
        std::normal_distribution<float> nd(0, 1);
        for (cf& v : x) v = cf(nd(rng), nd(rng));
        const auto a = classifyModulation(x, fs);
        INFO(a.report);
        CHECK((top(a) == "Noise only" || top(a) == "OFDM or noise-like signal"));
    }
}

TEST_CASE("burst detection") {
    const double fs = 1e6;
    std::vector<cf> x(400000, cf(0, 0));
    std::mt19937 rng(5);
    std::normal_distribution<float> nd(0, 0.01f);
    for (cf& v : x) v = cf(nd(rng), nd(rng));
    for (std::size_t i = 100000; i < 150000; ++i) x[i] += cf(0.5f, 0.0f);
    for (std::size_t i = 300000; i < 310000; ++i) x[i] += cf(0.0f, 0.3f);
    MemorySignal src(x);
    BurstOptions o;
    o.thresholdDb = 10;
    double noise = 0;
    const auto b = detectBursts(src, 0, x.size(), fs, o, &noise);
    REQUIRE(b.size() == 2);
    CHECK(static_cast<double>(b[0].start) == Approx(100000).margin(100));
    CHECK(static_cast<double>(b[0].length) == Approx(50000).margin(200));
    CHECK(static_cast<double>(b[1].start) == Approx(300000).margin(100));
    CHECK(b[0].snrDb > 30);
}

TEST_CASE("streaming analysis in small blocks with a band") {
    const double fs = 1e6;
    // QPSK at 125 kBd on +250 kHz plus a strong tone at -300 kHz outside the band.
    auto x = test::linearModulation(makeConstellation(Modulation::QPSK), test::randomSymbols(30000, 4), 8, 0.35, 0.25);
    const auto t = test::tone(x.size(), -0.3, 3.0);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] += t[i];
    test::addNoise(x, 25.0);
    MemorySignal src(x);
    StreamSpec spec;
    spec.source = &src;
    spec.begin = 0;
    spec.end = x.size();
    spec.sampleRate = fs;
    spec.band = true;
    spec.center = 250e3;
    spec.bandwidth = 200e3;
    spec.blockSize = 1000; // many small blocks: state must carry over between them

    BlockStream stream(spec);
    CHECK(stream.sampleRate() == Approx(800e3).epsilon(1e-6));
    std::uint64_t n = 0;
    std::vector<cf> block;
    while (stream.next(block)) n += block.size();
    CHECK(static_cast<double>(n) == Approx(static_cast<double>(stream.expectedLength())).margin(4));

    const SymbolRateEstimate r = estimateSymbolRate(spec);
    REQUIRE(!r.candidates.empty());
    CHECK(r.best() == Approx(125e3).epsilon(0.002));

    const auto lines = powerLines(spec);
    REQUIRE(lines.size() == 4);
    CHECK(lines[2].order == 4);
    CHECK(lines[2].scoreDb > 15.0);
    CHECK(std::abs(lines[2].carrier) < 500.0); // the band is at 0 Hz after the shift

    JobControl control;
    const ModulationAnalysis a = classifyModulation(spec, &control);
    INFO(a.report);
    REQUIRE(!a.guesses.empty());
    CHECK(a.guesses.front().name == "QPSK");
    CHECK(a.spectrum.centerFrequency == Approx(0.0).margin(5e3)); // relative to the band center
    CHECK(control.fraction() == Approx(1.0).margin(0.01));
}

TEST_CASE("Welch accumulators match the one-shot PSD") {
    const auto x = test::tone(50000, 0.1, 1.0);
    ComplexWelch w(1024, WindowType::BlackmanHarris);
    for (std::size_t i = 0; i < x.size(); i += 333) w.push(x.data() + i, std::min<std::size_t>(333, x.size() - i));
    const Psd p = w.result();
    PsdOptions o;
    o.fftSize = 1024;
    const Psd q = computePsd(x, o);
    const auto k = static_cast<std::size_t>(std::max_element(p.averageDb.begin(), p.averageDb.end()) - p.averageDb.begin());
    CHECK(p.binFrequency(k, 1.0) == Approx(0.1).margin(1.0 / 1024));
    CHECK(p.averageDb[k] == Approx(q.averageDb[k]).margin(0.2));
}

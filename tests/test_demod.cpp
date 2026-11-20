// SPDX-License-Identifier: GPL-3.0-or-later
#include "SignalGen.h"

#include "dsp/Demod.h"
#include "dsp/Resampler.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace sd;
using Catch::Approx;

namespace {

/// Symbol error rate after the best rotation (carrier phase ambiguity) and alignment.
double symbolErrorRate(const Constellation& c, const std::vector<unsigned>& sent, const std::vector<cf>& rx, std::size_t skip) {
    double best = 1.0;
    for (int rot = 0; rot < c.phaseSymmetry; ++rot) {
        const float a = static_cast<float>(kTwoPi * rot / c.phaseSymmetry);
        const cf r(std::cos(a), std::sin(a));
        for (std::ptrdiff_t lag = -20; lag <= 20; ++lag) {
            std::size_t errors = 0, count = 0;
            for (std::size_t i = skip; i < rx.size(); ++i) {
                const std::ptrdiff_t j = static_cast<std::ptrdiff_t>(i) + lag;
                if (j < 0 || j >= static_cast<std::ptrdiff_t>(sent.size())) continue;
                const std::size_t d = c.nearest(rx[i] * r);
                errors += d != sent[static_cast<std::size_t>(j)];
                ++count;
            }
            if (count > 100) best = std::min(best, static_cast<double>(errors) / static_cast<double>(count));
        }
    }
    return best;
}

std::vector<cf> recover(std::vector<cf> x, double sps, const Constellation& c, double carrierBw = 0.005) {
    x = filterVector(x, designRrc(0.35, sps, 10));
    Agc agc;
    agc.process(x.data(), x.size());
    SymbolSync sync(sps, 0.01);
    std::vector<cf> sym;
    sync.process(x.data(), x.size(), sym);
    CarrierSync cs(c, carrierBw);
    double p = 0;
    for (cf v : sym) p += std::norm(v);
    const float g = static_cast<float>(1.0 / std::sqrt(p / static_cast<double>(sym.size())));
    for (cf& v : sym) v = cs.process(v * g);
    return sym;
}

} // namespace

TEST_CASE("constellations have unit power and unique labels") {
    for (int m = 0; m < 9; ++m) {
        const Constellation c = makeConstellation(static_cast<Modulation>(m));
        double p = 0;
        for (cf v : c.points) p += std::norm(v);
        if (c.name != "OOK") CHECK(p / static_cast<double>(c.points.size()) == Approx(1.0).margin(1e-5));
        std::vector<std::uint32_t> l = c.labels;
        std::sort(l.begin(), l.end());
        CHECK(std::unique(l.begin(), l.end()) == l.end());
        CHECK(c.points.size() == (std::size_t{1} << c.bitsPerSymbol));
    }
}

TEST_CASE("QPSK demodulation with timing and carrier offsets") {
    const auto c = makeConstellation(Modulation::QPSK);
    const auto sent = test::randomSymbols(20000, 4);
    // 8 samples/symbol, then resample by 1001/1000 for a timing offset, carrier offset 0.0005 cycles/sample.
    auto x = test::linearModulation(c, sent, 8, 0.35, 0.0005);
    x = resampleVector(x, 1001, 1000);
    test::addNoise(x, 18.0);
    const auto sym = recover(x, 8.0 * 1001 / 1000, c, 0.01);
    REQUIRE(sym.size() > 19000);
    CHECK(symbolErrorRate(c, sent, sym, 2000) < 0.002);
}

TEST_CASE("16QAM demodulation at 4 samples per symbol") {
    const auto c = makeConstellation(Modulation::QAM16);
    const auto sent = test::randomSymbols(20000, 16);
    auto x = test::linearModulation(c, sent, 4, 0.35, 0.0002);
    test::addNoise(x, 26.0);
    const auto sym = recover(x, 4.0, c, 0.005);
    CHECK(symbolErrorRate(c, sent, sym, 3000) < 0.005);
}

TEST_CASE("cumulants of ideal symbols") {
    auto ideal = [](Modulation m, std::size_t n) {
        const auto c = makeConstellation(m);
        std::vector<cf> s;
        for (unsigned v : test::randomSymbols(n, static_cast<unsigned>(c.points.size()))) s.push_back(c.points[v]);
        return cumulants(s);
    };
    CHECK(ideal(Modulation::BPSK, 20000).c42 == Approx(-2.0).margin(0.05));
    CHECK(ideal(Modulation::QPSK, 20000).c42 == Approx(-1.0).margin(0.05));
    CHECK(ideal(Modulation::QPSK, 20000).c40 == Approx(1.0).margin(0.05));
    CHECK(ideal(Modulation::PSK8, 20000).c40 == Approx(0.0).margin(0.05));
    CHECK(ideal(Modulation::QAM16, 40000).c42 == Approx(-0.68).margin(0.05));
}

TEST_CASE("k-means finds FSK levels") {
    std::vector<float> v;
    for (int i = 0; i < 1000; ++i) v.push_back(i % 2 ? -1000.0f + (i % 7) : 1000.0f - (i % 5));
    const auto c = kMeans1d(v, 2);
    CHECK(c[0] == Approx(-997).margin(5));
    CHECK(c[1] == Approx(998).margin(5));
}

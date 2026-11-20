// SPDX-License-Identifier: GPL-3.0-or-later
#include "SignalGen.h"

#include "dsp/Fft.h"
#include "dsp/Fir.h"
#include "dsp/Nco.h"
#include "dsp/Resampler.h"
#include "dsp/Spectrum.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace sd;
using Catch::Approx;

namespace {
std::vector<cf> dft(const std::vector<cf>& x) {
    const std::size_t n = x.size();
    std::vector<cf> y(n);
    for (std::size_t k = 0; k < n; ++k) {
        cd s(0, 0);
        for (std::size_t i = 0; i < n; ++i) {
            const double a = -kTwoPi * static_cast<double>(k * i % n) / static_cast<double>(n);
            s += cd(x[i]) * cd(std::cos(a), std::sin(a));
        }
        y[k] = cf(static_cast<float>(s.real()), static_cast<float>(s.imag()));
    }
    return y;
}

double peakFrequency(const std::vector<cf>& x) {
    PsdOptions o;
    o.fftSize = 4096;
    const Psd p = computePsd(x, o);
    const auto k = std::max_element(p.averageDb.begin(), p.averageDb.end()) - p.averageDb.begin();
    return p.binFrequency(static_cast<std::size_t>(k), 1.0);
}
} // namespace

TEST_CASE("FFT matches the DFT for powers of two and other sizes") {
    for (std::size_t n : {1u, 2u, 8u, 64u, 12u, 100u, 127u, 1000u}) {
        std::vector<cf> x(n);
        for (std::size_t i = 0; i < n; ++i) x[i] = cf(std::sin(0.3f * i) + 0.1f * i, std::cos(0.7f * i));
        Fft fft(n);
        std::vector<cf> y(n);
        fft.forward(x.data(), y.data());
        const auto ref = dft(x);
        for (std::size_t k = 0; k < n; ++k) {
            INFO("n=" << n << " k=" << k);
            CHECK(std::abs(y[k] - ref[k]) < 1e-3f * (1.0f + std::abs(ref[k])));
        }
        std::vector<cf> back(n);
        fft.inverse(y.data(), back.data());
        for (std::size_t i = 0; i < n; ++i) CHECK(std::abs(back[i] / static_cast<float>(n) - x[i]) < 1e-3f);
    }
}

TEST_CASE("PSD finds a tone at the right level") {
    const auto x = test::tone(1 << 16, 0.125, 1.0);
    PsdOptions o;
    o.fftSize = 1024;
    const Psd p = computePsd(x, o);
    const auto k = static_cast<std::size_t>(std::max_element(p.averageDb.begin(), p.averageDb.end()) - p.averageDb.begin());
    CHECK(p.binFrequency(k, 1.0) == Approx(0.125).margin(1.0 / 1024));
    CHECK(p.averageDb[k] == Approx(0.0).margin(0.5));
}

TEST_CASE("low-pass and band-pass responses") {
    const auto lp = toComplex(designLowpassAuto(0.1, 0.02, 60));
    CHECK(responseDb(lp, 0.0) == Approx(0.0).margin(0.1));
    CHECK(responseDb(lp, 0.05) > -0.5);
    CHECK(responseDb(lp, 0.13) < -55.0);
    const auto bp = designBandpass(0.1, 0.2, 301);
    CHECK(responseDb(bp, 0.15) == Approx(0.0).margin(0.2));
    CHECK(responseDb(bp, -0.15) < -50.0);
    CHECK(responseDb(bp, 0.3) < -50.0);
    const auto bs = designBandstop(0.1, 0.2, 301);
    CHECK(responseDb(bs, 0.15) < -40.0);
    CHECK(responseDb(bs, -0.15) == Approx(0.0).margin(0.2));
}

TEST_CASE("FIR filter: direct and FFT forms agree, delay compensated, decimation") {
    std::vector<cf> x(5000);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = cf(std::sin(0.01f * i), std::cos(0.013f * i));
    for (std::size_t taps : {31u, 201u}) {
        const auto h = designLowpass(0.2, taps);
        // Reference: direct convolution, centered.
        std::vector<cf> ref(x.size());
        const std::size_t d = (taps - 1) / 2;
        for (std::size_t n = 0; n < x.size(); ++n) {
            cf s(0, 0);
            for (std::size_t k = 0; k < taps; ++k) {
                const std::ptrdiff_t i = static_cast<std::ptrdiff_t>(n + d) - static_cast<std::ptrdiff_t>(k);
                if (i >= 0 && i < static_cast<std::ptrdiff_t>(x.size())) s += x[static_cast<std::size_t>(i)] * h[k];
            }
            ref[n] = s;
        }
        // Streaming in odd-sized blocks.
        FirFilter f(h, 1, true);
        std::vector<cf> out;
        for (std::size_t i = 0; i < x.size(); i += 777) f.process(x.data() + i, std::min<std::size_t>(777, x.size() - i), out);
        f.flush(out);
        REQUIRE(out.size() == x.size());
        for (std::size_t n = 0; n < x.size(); ++n) CHECK(std::abs(out[n] - ref[n]) < 2e-4f);
        // Decimation by 3 picks every third output.
        FirFilter f3(h, 3, true);
        std::vector<cf> o3;
        f3.process(x.data(), x.size(), o3);
        f3.flush(o3);
        REQUIRE(o3.size() == (x.size() + 2) / 3);
        for (std::size_t n = 0; n < o3.size(); ++n) CHECK(std::abs(o3[n] - ref[3 * n]) < 2e-4f);
    }
}

TEST_CASE("NCO shifts a tone") {
    auto x = test::tone(1 << 14, 0.1);
    Nco nco(-0.05);
    nco.mix(x.data(), x.size());
    CHECK(peakFrequency(x) == Approx(0.05).margin(0.001));
}

TEST_CASE("rational approximation and resampler factors") {
    std::uint64_t p = 0, q = 0;
    rationalApproximation(3.14159265, 1000, p, q);
    CHECK(static_cast<double>(p) / q == Approx(3.14159265).margin(1e-6));
    Resampler::factors(2.4e6, 48e3, p, q);
    CHECK(p == 1);
    CHECK(q == 50);
    Resampler::factors(44100, 48000, p, q);
    CHECK(p == 160);
    CHECK(q == 147);
}

TEST_CASE("resampler keeps a tone's frequency and amplitude") {
    struct Case {
        std::uint64_t up, down;
    };
    for (Case c : {Case{3, 2}, Case{2, 3}, Case{1, 50}, Case{160, 147}, Case{7, 100}}) {
        // Tone at 0.1 of the lower Nyquist, in output cycles/sample.
        const double outF = 0.05;
        const double inF = outF * static_cast<double>(c.up) / static_cast<double>(c.down);
        const std::size_t n = 200000;
        const auto x = test::tone(n, inF, 0.5);
        Resampler r(c.up, c.down);
        std::vector<cf> y;
        for (std::size_t i = 0; i < n; i += 10007) r.process(x.data() + i, std::min<std::size_t>(10007, n - i), y);
        r.flush(y);
        INFO(c.up << "/" << c.down);
        CHECK(static_cast<double>(y.size()) == Approx(static_cast<double>(n) * c.up / c.down).margin(2));
        std::vector<cf> mid(y.begin() + static_cast<std::ptrdiff_t>(y.size() / 4), y.begin() + static_cast<std::ptrdiff_t>(3 * y.size() / 4));
        CHECK(peakFrequency(mid) == Approx(outF).margin(0.002));
        double amp = 0;
        for (cf v : mid) amp += std::abs(v);
        CHECK(amp / static_cast<double>(mid.size()) == Approx(0.5).margin(0.01));
        // Phase continuity: compare with an ideal tone at the output rate (delay compensated).
        const std::size_t k = y.size() / 2;
        const double expectPhase = kTwoPi * outF * static_cast<double>(k);
        const double err = std::remainder(std::arg(y[k]) - expectPhase, kTwoPi);
        CHECK(std::abs(err) < 0.1);
    }
}

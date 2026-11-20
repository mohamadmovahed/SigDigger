// SPDX-License-Identifier: GPL-3.0-or-later
// Building blocks for digital demodulation: constellations, symbol timing recovery (Gardner), carrier recovery
// (decision-directed PLL), AGC and slicing to bits.
#pragma once

#include "core/SignalSource.h"
#include "core/Types.h"

#include <string>
#include <vector>

namespace sd {

enum class Modulation { BPSK, QPSK, PSK8, QAM16, QAM32, QAM64, ASK2, ASK4, OOK };

/// Names in Modulation order (for menus).
std::vector<std::string> modulationNames();

/// Constellation points with their bit labels (Gray coded where usual), average power 1.
struct Constellation {
    std::string name;
    std::vector<cf> points;
    std::vector<std::uint32_t> labels;
    unsigned bitsPerSymbol = 1;
    int phaseSymmetry = 1; ///< rotations by 2 pi / phaseSymmetry map the constellation onto itself

    std::size_t nearest(cf s) const;
};

Constellation makeConstellation(Modulation m);

/// Cubic (Lagrange) interpolation of x at fractional index t (needs x[floor(t) - 1 .. floor(t) + 2]).
cf interpolateCubic(const cf* x, double t);

/// Gardner timing error detector with a cubic interpolator and a PI loop. Input: a signal with `sps` samples per
/// symbol (>= 2 works best), unit average power. Output: one sample per symbol.
class SymbolSync {
public:
    /// `loopBandwidth` is relative to the symbol rate (0.005 .. 0.05); `maxDeviation` limits the symbol rate
    /// correction (0.01 = 1 %).
    explicit SymbolSync(double sps, double loopBandwidth = 0.01, double damping = 0.707, double maxDeviation = 0.02);

    void process(const cf* in, std::size_t n, std::vector<cf>& out);
    /// Current symbol period estimate in input samples.
    double period() const { return m_sps + m_integrator; }
    /// Fractional input sample index of each symbol output so far (relative to the first input), if enabled.
    void recordTimes(std::vector<double>* times) { m_times = times; }

private:
    double m_sps;
    double m_kp;
    double m_ki;
    double m_maxDev;
    double m_integrator = 0.0;
    double m_t;                  // next symbol strobe, as index into m_buf
    std::uint64_t m_bufStart = 0; // input index of m_buf[0]
    std::vector<cf> m_buf;
    cf m_prev{0, 0};
    std::vector<double>* m_times = nullptr;
};

/// Decision-directed carrier phase / frequency recovery at one sample per symbol.
class CarrierSync {
public:
    CarrierSync(const Constellation& c, double loopBandwidth = 0.01, double damping = 0.707);
    /// Derotates one symbol and updates the loop.
    cf process(cf s);
    /// Residual frequency in radians per symbol.
    double frequency() const { return m_freq; }
    double phase() const { return m_phase; }

private:
    const Constellation& m_c;
    double m_kp;
    double m_ki;
    double m_phase = 0.0;
    double m_freq = 0.0;
};

/// Scales samples to a target average power with a slow running estimate.
class Agc {
public:
    explicit Agc(double target = 1.0, double rate = 1e-3) : m_target(target), m_rate(rate) {}
    void process(cf* x, std::size_t n);
    double gain() const { return m_gain; }

private:
    double m_target;
    double m_rate;
    double m_power = -1.0;
    double m_gain = 1.0;
};

/// Instantaneous frequency (Hz) of each sample: arg(x[n] conj(x[n-1])) * fs / 2 pi. `prev` carries the last
/// sample between blocks.
void instantaneousFrequency(const cf* x, std::size_t n, double sampleRate, cf& prev, std::vector<float>& out);

/// 1-D k-means: k cluster centers of the values (sorted ascending).
std::vector<double> kMeans1d(const std::vector<float>& values, int k, int iterations = 30);

/// Normalized fourth-order cumulants of unit-power symbols: |C40| and C42 (phase-insensitive), used for
/// modulation classification (BPSK: C40 = -2, C42 = -2; QPSK: |C40| = 1, C42 = -1; 8PSK: 0, -1;
/// 16QAM: 0.68, -0.68; 64QAM: 0.62, -0.62; Gaussian noise: 0, 0).
struct Cumulants {
    double c40 = 0.0; ///< |C40|
    double c42 = 0.0;
};
Cumulants cumulants(const std::vector<cf>& symbols);

} // namespace sd

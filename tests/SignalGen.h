// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic test signals.
#pragma once

#include "core/Types.h"
#include "dsp/Demod.h"
#include "dsp/Fir.h"

#include <cmath>
#include <random>
#include <vector>

namespace sd::test {

inline std::vector<cf> tone(std::size_t n, double f, double amplitude = 1.0, double phase = 0.0) {
    std::vector<cf> x(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double a = kTwoPi * f * static_cast<double>(i) + phase;
        x[i] = cf(static_cast<float>(amplitude * std::cos(a)), static_cast<float>(amplitude * std::sin(a)));
    }
    return x;
}

/// Adds complex white Gaussian noise for the given SNR (signal power measured from x).
inline void addNoise(std::vector<cf>& x, double snrDb, unsigned seed = 1) {
    double p = 0.0;
    for (cf v : x) p += std::norm(v);
    p /= static_cast<double>(x.size());
    const double np = p / std::pow(10.0, snrDb / 10.0);
    std::mt19937 rng(seed);
    std::normal_distribution<float> nd(0.0f, static_cast<float>(std::sqrt(np / 2.0)));
    for (cf& v : x) v += cf(nd(rng), nd(rng));
}

inline std::vector<unsigned> randomSymbols(std::size_t n, unsigned m, unsigned seed = 7) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<unsigned> d(0, m - 1);
    std::vector<unsigned> s(n);
    for (auto& v : s) v = d(rng);
    return s;
}

/// Linear modulation with an RRC pulse at an integer number of samples per symbol, carrier offset f (normalized).
inline std::vector<cf> linearModulation(const Constellation& c, const std::vector<unsigned>& symbols, int sps,
                                        double rolloff, double f = 0.0) {
    std::vector<cf> up(symbols.size() * static_cast<std::size_t>(sps), cf(0, 0));
    for (std::size_t i = 0; i < symbols.size(); ++i) up[i * static_cast<std::size_t>(sps)] = c.points[symbols[i]];
    std::vector<cf> x = filterVector(up, designRrc(rolloff, sps, 10));
    for (cf& v : x) v *= static_cast<float>(std::sqrt(static_cast<double>(sps)));
    if (f != 0.0) {
        for (std::size_t i = 0; i < x.size(); ++i) {
            const double a = kTwoPi * f * static_cast<double>(i);
            x[i] *= cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
        }
    }
    return x;
}

/// Continuous-phase FSK with rectangular frequency pulses: levels -(M-1)..(M-1) times deviation (normalized).
inline std::vector<cf> fsk(const std::vector<unsigned>& symbols, unsigned m, int sps, double deviation, double f = 0.0) {
    std::vector<cf> x;
    x.reserve(symbols.size() * static_cast<std::size_t>(sps));
    double phase = 0.0;
    for (unsigned s : symbols) {
        const double level = 2.0 * s - (m - 1.0);
        for (int k = 0; k < sps; ++k) {
            phase += kTwoPi * (f + level * deviation);
            x.emplace_back(static_cast<float>(std::cos(phase)), static_cast<float>(std::sin(phase)));
        }
    }
    return x;
}

} // namespace sd::test

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <complex>
#include <cstdint>
#include <string>

namespace sd {

/// One complex sample, as used everywhere inside SigDigger (files of other formats are converted on read).
using cf = std::complex<float>;
using cd = std::complex<double>;

/// Index of a sample inside a signal. 64 bits: a 100 GB cf32 file has 1.25e10 samples.
using SamplePos = std::uint64_t;

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kTwoPi = 2.0 * kPi;

/// What the samples mean: sample rate and the RF frequency that baseband 0 Hz corresponds to.
struct SignalInfo {
    double sampleRate = 1e6;      ///< samples per second (complex samples for complex signals)
    double centerFrequency = 0.0; ///< Hz; 0 when unknown, then frequencies are shown relative to baseband
    bool complex = true;          ///< false for real-valued signals (imaginary part is 0, spectrum is symmetric)

    bool operator==(const SignalInfo&) const = default;
};

/// A marked region of a signal: a time range, optionally limited to a frequency band. Comes from SigMF
/// annotations, burst detection or the user.
struct Annotation {
    SamplePos start = 0;
    std::uint64_t length = 0;
    double freqLow = 0.0;  ///< baseband Hz (relative to the center frequency); low == high means "whole band"
    double freqHigh = 0.0;
    std::string label;
    std::string comment;

    bool hasBand() const { return freqHigh > freqLow; }
};

} // namespace sd

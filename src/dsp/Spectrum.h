// SPDX-License-Identifier: GPL-3.0-or-later
// Power spectra: Welch PSD of a range of a signal, and single FFT frames for spectrograms.
#pragma once

#include "core/Job.h"
#include "core/SignalSource.h"
#include "dsp/Fft.h"
#include "dsp/Window.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace sd {

struct PsdOptions {
    std::size_t fftSize = 4096;
    WindowType window = WindowType::BlackmanHarris;
    double overlap = 0.5;              ///< 0..0.95
    std::size_t maxAverages = 4096;    ///< longer ranges are sampled evenly with this many FFTs
};

/// Power spectral density, FFT-shifted (index 0 = -fs/2, index N/2 = 0 Hz). Values in dBFS: a full-scale
/// complex tone reads 0 dB in its bin (the window's coherent gain is removed).
struct Psd {
    std::vector<float> averageDb;
    std::vector<float> maxDb;
    std::vector<float> minDb;
    std::size_t averages = 0;
    double enbwBins = 1.0; ///< noise bandwidth of the window, in bins

    std::size_t size() const { return averageDb.size(); }
    /// Baseband frequency (Hz) of bin i for a sample rate.
    double binFrequency(std::size_t i, double sampleRate) const {
        return (static_cast<double>(i) - static_cast<double>(size() / 2)) * sampleRate / static_cast<double>(size());
    }
};

Psd computePsd(const SignalSource& src, SamplePos begin, SamplePos end, const PsdOptions& options,
               JobControl* control = nullptr);
Psd computePsd(const std::vector<cf>& x, const PsdOptions& options);

/// Reusable FFT frame computer for spectrograms and waterfalls.
class SpectrumFrame {
public:
    SpectrumFrame(std::size_t fftSize, WindowType window);
    std::size_t size() const { return m_fft.size(); }
    /// Power in dBFS of the `size()` samples at `in` (fewer are zero padded), FFT-shifted, into `outDb`.
    void powerDb(const cf* in, std::size_t available, float* outDb);
    /// Linear power (not dB), FFT-shifted, accumulated (added) into `acc`.
    void accumulatePower(const cf* in, std::size_t available, float* acc);

private:
    Fft m_fft;
    std::vector<float> m_window;
    float m_norm;
    std::vector<cf> m_buf;
};

/// 10 log10(x) guarded against zero.
inline float toDb(float power) {
    return 10.0f * std::log10(std::max(power, 1e-20f));
}

} // namespace sd

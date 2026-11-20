// SPDX-License-Identifier: GPL-3.0-or-later
// FIR filter design and filtering (direct form for short filters, FFT overlap-save for long ones).
#pragma once

#include "core/Types.h"
#include "dsp/Fft.h"
#include "dsp/Window.h"

#include <memory>
#include <vector>

namespace sd {

// ---- design (frequencies are normalized to the sample rate: 0.5 = Nyquist) ------------------------

/// Number of taps for a Kaiser-window design with the given transition width and stopband attenuation.
std::size_t kaiserTaps(double transitionWidth, double attenuationDb = 70.0);
/// Kaiser beta for a stopband attenuation.
double kaiserBeta(double attenuationDb);

/// Windowed-sinc low-pass, unity gain at DC. `cutoff` is the -6 dB point.
std::vector<float> designLowpass(double cutoff, std::size_t taps, WindowType window = WindowType::Kaiser,
                                 double beta = 7.0);
/// Low-pass designed from a transition width (Kaiser window, taps chosen automatically, odd).
std::vector<float> designLowpassAuto(double cutoff, double transitionWidth, double attenuationDb = 70.0,
                                     std::size_t maxTaps = 1 << 20);
/// High-pass (spectral inversion of a low-pass; taps forced odd).
std::vector<float> designHighpass(double cutoff, std::size_t taps, WindowType window = WindowType::Kaiser, double beta = 7.0);
/// Complex band-pass for complex signals: passes [fLow, fHigh] (may be negative, need not be symmetric).
std::vector<cf> designBandpass(double fLow, double fHigh, std::size_t taps, WindowType window = WindowType::Kaiser,
                               double beta = 7.0);
/// Complex band-stop: removes [fLow, fHigh].
std::vector<cf> designBandstop(double fLow, double fHigh, std::size_t taps, WindowType window = WindowType::Kaiser,
                               double beta = 7.0);
/// Root-raised-cosine pulse, `sps` samples per symbol, `span` symbols long, energy normalized.
std::vector<float> designRrc(double rolloff, double sps, int span);
/// Raised-cosine pulse (peak 1 at the center).
std::vector<float> designRaisedCosine(double rolloff, double sps, int span);
/// Gaussian pulse (GMSK / GFSK), bandwidth-time product `bt`, unit DC gain.
std::vector<float> designGaussian(double bt, double sps, int span);

std::vector<cf> toComplex(const std::vector<float>& taps);

/// Frequency response |H(f)| in dB at normalized frequency f.
double responseDb(const std::vector<cf>& taps, double f);

// ---- filtering ------------------------------------------------------------------------------------

/// Streaming FIR filter with optional integer decimation. Filters longer than 64 taps use FFT overlap-save.
/// Output sample k corresponds to input sample k * decimation (the filter delay is compensated when
/// `compensateDelay` is set, by dropping the first (taps-1)/2 outputs and flushing at the end).
class FirFilter {
public:
    explicit FirFilter(std::vector<cf> taps, std::size_t decimation = 1, bool compensateDelay = true);
    explicit FirFilter(const std::vector<float>& taps, std::size_t decimation = 1, bool compensateDelay = true)
        : FirFilter(toComplex(taps), decimation, compensateDelay) {}
    ~FirFilter();

    /// Filters `n` input samples and appends the outputs to `out`.
    void process(const cf* in, std::size_t n, std::vector<cf>& out);
    /// At the end of the input: pushes zeros so the delayed tail comes out (only with compensateDelay).
    void flush(std::vector<cf>& out);

    std::size_t taps() const { return m_taps.size(); }
    std::size_t delay() const { return (m_taps.size() - 1) / 2; }

private:
    void pushOutput(cf y, std::vector<cf>& out);
    void processDirect(const cf* in, std::size_t n, std::vector<cf>& out);
    void processFft(const cf* in, std::size_t n, std::vector<cf>& out);

    std::vector<cf> m_taps;
    std::size_t m_decim;
    std::size_t m_phase = 0;   // input samples since the last output (decimation)
    std::size_t m_skip = 0;    // full-rate outputs still to drop for delay compensation
    bool m_compensate;
    // direct form
    std::vector<cf> m_history; // last taps-1 inputs followed by new block
    // overlap-save
    std::unique_ptr<Fft> m_fft;
    std::vector<cf> m_tapsFft;
    std::vector<cf> m_osBuffer; // pending input (overlap + new)
    std::vector<cf> m_work;
    std::size_t m_block = 0;    // new samples per FFT
};

/// Filters a whole vector at once (delay compensated, same length as the input).
std::vector<cf> filterVector(const std::vector<cf>& x, const std::vector<cf>& taps);
std::vector<cf> filterVector(const std::vector<cf>& x, const std::vector<float>& taps);

} // namespace sd

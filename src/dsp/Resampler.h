// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/Types.h"
#include "dsp/Fir.h"

#include <memory>
#include <vector>

namespace sd {

/// Best rational approximation p/q of `x` with q <= maxDenominator (continued fractions).
void rationalApproximation(double x, std::uint64_t maxDenominator, std::uint64_t& p, std::uint64_t& q);

/// Streaming rational resampler by interpolation / decimation (polyphase FIR). Large decimations are done in
/// two stages (FFT FIR decimation by an integer, then polyphase), so even 10 MS/s -> 8 kS/s is fast.
/// The output rate is inRate * interpolation / decimation.
class Resampler {
public:
    /// `passband` = fraction of the output Nyquist band kept flat (0.8 = 80 %); attenuation in dB.
    Resampler(std::uint64_t interpolation, std::uint64_t decimation, double passband = 0.8, double attenuationDb = 70.0);
    ~Resampler();

    void process(const cf* in, std::size_t n, std::vector<cf>& out);
    void flush(std::vector<cf>& out);

    std::uint64_t interpolation() const { return m_up; }
    std::uint64_t decimation() const { return m_down; }

    /// Chooses up/down factors for a rate change (exact when both rates are integers with small factors,
    /// otherwise the best approximation with up <= 4096).
    static void factors(double inRate, double outRate, std::uint64_t& up, std::uint64_t& down);

private:
    void polyphase(const cf* in, std::size_t n, std::vector<cf>& out);

    std::uint64_t m_up;
    std::uint64_t m_down;
    std::unique_ptr<FirFilter> m_pre; // integer pre-decimation stage (optional)
    std::uint64_t m_preDecim = 1;
    std::uint64_t m_down2 = 1;        // decimation left for the polyphase stage
    std::vector<std::vector<float>> m_phases; // m_up sub-filters, each m_tapsPerPhase taps
    std::size_t m_tapsPerPhase = 0;
    std::uint64_t m_upPoly = 1;       // interpolation of the polyphase stage
    std::vector<cf> m_preOut;
    std::vector<cf> m_hist;           // input history for the polyphase stage (K - 1 older samples first)
    std::uint64_t m_histStart = 0;    // polyphase input index of m_hist[K - 1]
    std::uint64_t m_t = 0;            // next output time in units of 1/m_upPoly input samples
    std::size_t m_delayOut = 0;       // outputs to drop for delay compensation
    std::uint64_t m_inCount = 0;      // inputs given to the polyphase stage
    std::uint64_t m_outCount = 0;     // outputs produced by the polyphase stage (before trimming)
    std::uint64_t m_totalIn = 0;      // inputs to the whole resampler
    std::uint64_t m_totalOut = 0;
};

/// Resamples a whole vector (delay compensated, length about n * up / down).
std::vector<cf> resampleVector(const std::vector<cf>& x, std::uint64_t up, std::uint64_t down);

} // namespace sd

namespace sd {

/// Shifts a channel to 0 Hz, filters it to its bandwidth and resamples it to `outRate` (any rate >= the
/// bandwidth). Wide decimations are done in stages (coarse FFT FIR decimation, channel filter with decimation,
/// rational resampler), so a 1 kHz channel can be cut from 20 MS/s quickly. Streaming; delay compensated.
class ChannelExtractor {
public:
    /// `center` and `bandwidth` in Hz (baseband), `transition` = filter transition width in Hz (0 = 10 % of the
    /// bandwidth), `attenuationDb` = stopband attenuation.
    ChannelExtractor(double sampleRate, double center, double bandwidth, double outRate, double transition = 0.0,
                     double attenuationDb = 60.0);
    ~ChannelExtractor();

    void process(const cf* in, std::size_t n, std::vector<cf>& out);
    void flush(std::vector<cf>& out);
    double outputRate() const { return m_outRate; }

private:
    void stage2(const cf* in, std::size_t n, std::vector<cf>& out);

    double m_fs;
    double m_outRate;
    double m_shift;
    double m_phase = 0.0;
    std::unique_ptr<FirFilter> m_coarse;
    std::unique_ptr<FirFilter> m_channel;
    std::unique_ptr<Resampler> m_resampler;
    std::vector<cf> m_tmp1, m_tmp2, m_shifted;
};

} // namespace sd

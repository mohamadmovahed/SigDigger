// SPDX-License-Identifier: GPL-3.0-or-later
// Blind signal analysis: bandwidth / SNR from the spectrum, symbol rate from cyclostationary spectral lines,
// carrier frequency from M-th power lines, and a modulation classifier built from these features.
#pragma once

#include "core/Job.h"
#include "core/Types.h"
#include "core/SignalSource.h"
#include "dsp/Demod.h"
#include "dsp/Spectrum.h"

#include <string>
#include <vector>

namespace sd {

/// Measurements on a power spectrum. Frequencies are baseband Hz.
struct SpectrumStats {
    double noiseFloorDb = 0.0;  ///< per bin
    double peakDb = 0.0;
    double peakFrequency = 0.0;
    double centerFrequency = 0.0; ///< middle of the occupied band
    double occupiedLow = 0.0;     ///< 99 % power band edges
    double occupiedHigh = 0.0;
    double occupiedBandwidth = 0.0;
    double bandwidth3dB = 0.0;    ///< contiguous band around the peak within 3 dB of it (smoothed)
    double bandwidth10dB = 0.0;
    double snrDb = 0.0;           ///< signal power over noise power in the occupied band
    bool signalFound = false;     ///< something stands at least 6 dB above the noise floor
};

/// Analyzes a PSD (from computePsd). The noise floor is a low percentile of the bins, so the signal should not
/// fill the whole band; select a wider band around it if needed.
SpectrumStats analyzeSpectrum(const Psd& psd, double sampleRate);

/// A spectral line found in a feature signal (envelope, instantaneous frequency ...).
struct SpectralLine {
    double frequency = 0.0; ///< Hz (interpolated)
    double scoreDb = 0.0;   ///< height above the local median of the spectrum
};

/// Finds the strongest lines of a power spectrum `specDb` (bins 0..N/2 of a real feature, bin spacing df) between
/// fMin and fMax, at most `maxLines`, at least `minScoreDb` above their surroundings.
std::vector<SpectralLine> findSpectralLines(const std::vector<float>& specDb, double df, double fMin, double fMax,
                                            std::size_t maxLines = 8, double minScoreDb = 6.0);

struct RateCandidate {
    double rate = 0.0;     ///< symbols per second
    double scoreDb = 0.0;  ///< line height above the surrounding spectrum
    std::string feature;   ///< which feature showed it ("|x|^2", "|x[n]-x[n-1]|^2", "FM^2" ...)
};

struct SymbolRateEstimate {
    std::vector<RateCandidate> candidates; ///< best first
    double best() const { return candidates.empty() ? 0.0 : candidates.front().rate; }
    std::string report;
};

/// Blind symbol rate estimation. Several features of the signal are cyclostationary at the symbol rate (they
/// carry a spectral line at Rs): the squared envelope (PSK / QAM with pulse shaping), the squared difference
/// (unfiltered PSK), the squared instantaneous frequency deviation (FSK) and the envelope (ASK). The lines are
/// found in the averaged spectrum of each feature and the subharmonic of a harmonic series is preferred.
/// Pass a signal shifted to baseband and filtered to its band for the best result.
SymbolRateEstimate estimateSymbolRate(const std::vector<cf>& x, double sampleRate, double minRate = 0.0,
                                      double maxRate = 0.0, JobControl* control = nullptr);

/// Spectral line of the M-th power of the signal: a carrier at fc gives a line at M * fc for M-PSK (M = 2:
/// BPSK, 4: QPSK / QAM, 8: 8PSK); M = 1 shows an unsuppressed carrier (AM, ASK, FM with carrier).
struct PowerLine {
    int order = 1;
    double lineFrequency = 0.0; ///< Hz in the spectrum of x^M
    double carrier = 0.0;       ///< lineFrequency / M (baseband Hz)
    double scoreDb = 0.0;       ///< height of the line above the median of that spectrum
    /// For MSK-like signals the squared signal has two lines (fc +- Rs/4 squared); the second one, if found.
    double secondLine = 0.0;
    double secondScoreDb = 0.0;
};

std::vector<PowerLine> powerLines(const std::vector<cf>& x, double sampleRate, const std::vector<int>& orders = {1, 2, 4, 8});

/// Shifts a signal by -center, low-pass filters it to `bandwidth` (plus margin) and decimates it so that the
/// new rate is about `oversample` times the bandwidth. Returns the new sample rate.
double conditionSignal(std::vector<cf>& x, double sampleRate, double center, double bandwidth, double oversample = 4.0);

struct ModulationGuess {
    std::string name;
    double score = 0.0; ///< 0..1, relative confidence
    std::string reason;
};

/// Everything the classifier measured, for the report.
struct ModulationAnalysis {
    SpectrumStats spectrum;
    double conditionedRate = 0.0;     ///< sample rate after conditioning
    double envelopeCv = 0.0;          ///< std / mean of |x| (0 = constant envelope)
    double freqDeviation = 0.0;       ///< std of instantaneous frequency, Hz
    int freqModes = 0;                ///< peaks of the instantaneous frequency histogram (FSK levels)
    std::vector<double> freqLevels;   ///< FSK tone offsets, Hz
    std::vector<PowerLine> lines;
    SymbolRateEstimate rate;
    std::size_t symbols = 0;          ///< symbols recovered for the constellation features
    double symbolCv = 0.0;            ///< std / mean of symbol amplitudes
    int amplitudeLevels = 0;          ///< rings in the constellation
    int phaseClusters = 0;            ///< phase states (after carrier removal)
    Cumulants cumulants;
    std::vector<cf> constellation;    ///< up to 4000 recovered symbols (carrier removed), for display
    std::vector<ModulationGuess> guesses; ///< best first
    std::string report;
};

/// Classifies the modulation of a signal (ideally containing one signal; select it in time and frequency).
/// `centerHint`/`bandwidthHint` (Hz, bandwidth 0 = measure) restrict the analysis to a band.
ModulationAnalysis classifyModulation(const std::vector<cf>& x, double sampleRate, double centerHint = 0.0,
                                      double bandwidthHint = 0.0, JobControl* control = nullptr);

/// Energy detector: bursts whose power stays above noise + threshold for at least `minDuration` seconds.
struct Burst {
    SamplePos start = 0;
    std::uint64_t length = 0;
    double powerDb = 0.0; ///< mean power over the burst, dBFS
    double snrDb = 0.0;
};
struct BurstOptions {
    double thresholdDb = 6.0;     ///< above the noise floor
    double minDuration = 0.0;     ///< seconds
    double holdTime = 0.0;        ///< gaps shorter than this do not end a burst (seconds)
    double smoothing = 0.0;       ///< power averaging window (seconds); 0 = automatic
    double noiseFloorDb = 0.0;    ///< used when manualNoise is set
    bool manualNoise = false;
};
std::vector<Burst> detectBursts(const SignalSource& src, SamplePos begin, SamplePos end, double sampleRate,
                                const BurstOptions& options, double* noiseFloorDb = nullptr,
                                JobControl* control = nullptr);

} // namespace sd

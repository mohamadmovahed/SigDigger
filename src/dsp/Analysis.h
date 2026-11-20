// SPDX-License-Identifier: GPL-3.0-or-later
// Blind signal analysis: bandwidth / SNR from the spectrum, symbol rate from cyclostationary spectral lines,
// carrier frequency from M-th power lines, and a modulation classifier built from these features.
#pragma once

#include "core/Job.h"
#include "core/Types.h"
#include "core/SignalSource.h"
#include "dsp/Demod.h"
#include "dsp/Spectrum.h"

#include <memory>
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
struct StreamSpec;
/// The same over a whole stream, block by block.
SymbolRateEstimate estimateSymbolRate(const StreamSpec& spec, double minRate = 0.0, double maxRate = 0.0,
                                      JobControl* control = nullptr);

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
/// The same over a whole stream, block by block.
std::vector<PowerLine> powerLines(const StreamSpec& spec, JobControl* control = nullptr);

/// Shifts a signal by -center, low-pass filters it to `bandwidth` (plus margin) and decimates it so that the
/// new rate is about `oversample` times the bandwidth. Returns the new sample rate.
double conditionSignal(std::vector<cf>& x, double sampleRate, double center, double bandwidth, double oversample = 4.0);

// ---- streaming -------------------------------------------------------------------------------------------

/// Which samples an analysis reads: [begin, end) of a signal, optionally moved to 0 Hz, filtered to a band
/// and resampled (to `oversample` times the bandwidth). Analyses read it block by block, so any length works.
struct StreamSpec {
    const SignalSource* source = nullptr;
    SamplePos begin = 0;
    SamplePos end = 0;
    double sampleRate = 1.0;
    bool band = false;
    double center = 0.0;    ///< band center, baseband Hz
    double bandwidth = 0.0; ///< band width, Hz
    double oversample = 4.0;
    std::size_t blockSize = std::size_t{1} << 16;

    std::uint64_t inputLength() const { return end > begin ? end - begin : 0; }
};

/// Reads a StreamSpec block by block (with the channel filter when a band is set).
class BlockStream {
public:
    explicit BlockStream(const StreamSpec& spec);
    ~BlockStream();
    BlockStream(const BlockStream&) = delete;
    BlockStream& operator=(const BlockStream&) = delete;

    /// Next block of output samples; false (and an empty block) at the end.
    bool next(std::vector<cf>& block);
    double sampleRate() const { return m_rate; }
    /// Expected number of output samples.
    std::uint64_t expectedLength() const;
    /// Input samples read so far (for progress).
    std::uint64_t consumed() const { return m_consumed; }

private:
    StreamSpec m_spec;
    double m_rate;
    SamplePos m_pos;
    std::uint64_t m_consumed = 0;
    bool m_flushed = false;
    std::unique_ptr<class ChannelExtractor> m_extractor;
    std::vector<cf> m_in;
};

/// Welch average of a real sequence (Hann window, 50 % overlap, mean removed per segment), pushed in pieces.
class RealWelch {
public:
    explicit RealWelch(std::size_t nfft);
    ~RealWelch();
    void push(const float* x, std::size_t n);
    /// Power spectrum in dB, bins 0..nfft/2 (a short input is zero padded).
    std::vector<float> spectrumDb() const;
    std::size_t fftSize() const { return m_nfft; }

private:
    void segment(const float* x, std::size_t n, std::vector<double>& acc) const;
    std::size_t m_nfft;
    std::unique_ptr<Fft> m_fft;
    std::vector<float> m_window;
    std::vector<float> m_pending;
    std::vector<double> m_acc;
    std::size_t m_segments = 0;
};

/// Welch PSD of a complex sequence pushed in pieces (Hann window, 50 % overlap).
class ComplexWelch {
public:
    ComplexWelch(std::size_t nfft, WindowType window = WindowType::Hann);
    ~ComplexWelch();
    void push(const cf* x, std::size_t n);
    Psd result() const;
    std::size_t averages() const { return m_segments; }

private:
    std::size_t m_nfft;
    std::unique_ptr<SpectrumFrame> m_frame;
    std::vector<cf> m_pending;
    std::vector<float> m_acc;
    std::vector<float> m_max;
    std::size_t m_segments = 0;
    double m_enbw = 1.0;
};

/// Symbol-rate features of a stream, accumulated block by block (see estimateSymbolRate).
class SymbolRateAccumulator {
public:
    SymbolRateAccumulator(double sampleRate, std::uint64_t expectedLength);
    ~SymbolRateAccumulator();
    void push(const cf* x, std::size_t n);
    SymbolRateEstimate finish(double minRate = 0.0, double maxRate = 0.0) const;
    std::uint64_t samples() const { return m_count; }

private:
    double m_fs;
    std::uint64_t m_count = 0;
    std::vector<std::unique_ptr<RealWelch>> m_features;
    std::vector<float> m_tmp[5];
    cf m_prev{0, 0};
    float m_fm1 = 0, m_fm2 = 0;     // previous instantaneous-frequency values
    float m_sm1 = 0, m_sm2 = 0;     // previous smoothed values
    double m_fmMean = 0.0;
    bool m_fmMeanSet = false;
};

/// M-th power spectra of a stream, accumulated block by block (see powerLines).
class PowerLineAccumulator {
public:
    PowerLineAccumulator(double sampleRate, std::uint64_t expectedLength, std::vector<int> orders = {1, 2, 4, 8});
    ~PowerLineAccumulator();
    void push(const cf* x, std::size_t n);
    std::vector<PowerLine> finish() const;

private:
    double m_fs;
    std::vector<int> m_orders;
    std::vector<std::unique_ptr<ComplexWelch>> m_welch;
    float m_scale = 0.0f;
    std::vector<cf> m_tmp;
};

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
/// The same over a whole stream: the spectrum is measured on the stream's band (or the whole signal), then the
/// signal is read twice more block by block (features and symbol rate; then symbols), so any length works.
ModulationAnalysis classifyModulation(const StreamSpec& spec, JobControl* control = nullptr);

/// Takes the part of a PSD between center - width/2 and center + width/2 as a PSD of its own (bin frequencies
/// then relative to `center`); `sliceRate` gets the equivalent sample rate.
Psd slicePsd(const Psd& psd, double sampleRate, double center, double width, double& sliceRate);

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

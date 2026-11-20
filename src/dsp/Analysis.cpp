// SPDX-License-Identifier: GPL-3.0-or-later
#include "dsp/Analysis.h"

#include "dsp/Fir.h"
#include "dsp/Nco.h"
#include "dsp/Resampler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <numeric>
#include <random>

namespace sd {

namespace {

float fromDb(float db) {
    return std::pow(10.0f, db / 10.0f);
}

double percentile(std::vector<float> v, double p) {
    if (v.empty()) return 0.0;
    const auto k = static_cast<std::size_t>(std::clamp(p, 0.0, 1.0) * static_cast<double>(v.size() - 1));
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
    return v[k];
}

std::string fmt(const char* f, double a) {
    char buf[128];
    std::snprintf(buf, sizeof buf, f, a);
    return buf;
}

std::string fmti(const char* f, long long v) {
    char buf[128];
    std::snprintf(buf, sizeof buf, f, v);
    return buf;
}

std::string hz(double v) {
    char buf[64];
    const double a = std::abs(v);
    if (a >= 1e6) std::snprintf(buf, sizeof buf, "%.6g MHz", v / 1e6);
    else if (a >= 1e3) std::snprintf(buf, sizeof buf, "%.6g kHz", v / 1e3);
    else std::snprintf(buf, sizeof buf, "%.4g Hz", v);
    return buf;
}

std::string baud(double v) {
    char buf[64];
    const double a = std::abs(v);
    if (a >= 1e6) std::snprintf(buf, sizeof buf, "%.6g MBd", v / 1e6);
    else if (a >= 1e3) std::snprintf(buf, sizeof buf, "%.6g kBd", v / 1e3);
    else std::snprintf(buf, sizeof buf, "%.5g Bd", v);
    return buf;
}

/// Parabolic peak interpolation on three dB values; returns the offset in bins (-0.5 .. 0.5).
double parabolic(float a, float b, float c) {
    const double d = static_cast<double>(a) - 2.0 * b + c;
    if (std::abs(d) < 1e-12) return 0.0;
    return std::clamp(0.5 * (static_cast<double>(a) - c) / d, -0.5, 0.5);
}

std::size_t featureFftSize(std::size_t len) {
    std::size_t n = Fft::nextPowerOfTwo(std::max<std::size_t>(len, 64));
    return std::min<std::size_t>(n, std::size_t{1} << 17);
}

/// Number of peaks in a histogram (smoothed); `circular` wraps around.
int countModes(const std::vector<double>& histIn, bool circular, std::vector<std::size_t>* peaks = nullptr) {
    const std::size_t n = histIn.size();
    if (n < 3) return 0;
    std::vector<double> h(n, 0.0);
    for (std::size_t i = 0; i < n; ++i) {
        double s = 0.0;
        double wsum = 0.0;
        for (int d = -2; d <= 2; ++d) {
            const double wgt = 3.0 - std::abs(d);
            std::ptrdiff_t j = static_cast<std::ptrdiff_t>(i) + d;
            if (circular) j = (j + static_cast<std::ptrdiff_t>(n)) % static_cast<std::ptrdiff_t>(n);
            if (j < 0 || j >= static_cast<std::ptrdiff_t>(n)) continue;
            s += wgt * histIn[static_cast<std::size_t>(j)];
            wsum += wgt;
        }
        h[i] = s / wsum;
    }
    const double mx = *std::max_element(h.begin(), h.end());
    if (mx <= 0) return 0;
    std::vector<std::size_t> cand;
    for (std::size_t i = 0; i < n; ++i) {
        const double l = (i > 0) ? h[i - 1] : (circular ? h[n - 1] : -1.0);
        const double r = (i + 1 < n) ? h[i + 1] : (circular ? h[0] : -1.0);
        if (h[i] >= 0.2 * mx && h[i] > l && h[i] >= r) cand.push_back(i);
    }
    // Merge peaks without a clear valley between them.
    std::vector<std::size_t> kept;
    for (std::size_t c : cand) {
        if (kept.empty()) {
            kept.push_back(c);
            continue;
        }
        const std::size_t p = kept.back();
        double valley = h[p];
        for (std::size_t i = p; i <= c; ++i) valley = std::min(valley, h[i]);
        if (valley > 0.75 * std::min(h[p], h[c])) {
            if (h[c] > h[p]) kept.back() = c;
        } else {
            kept.push_back(c);
        }
    }
    if (circular && kept.size() > 1) {
        const std::size_t a = kept.back();
        const std::size_t b = kept.front();
        double valley = std::min(h[a], h[b]);
        for (std::size_t i = a; i < n; ++i) valley = std::min(valley, h[i]);
        for (std::size_t i = 0; i <= b; ++i) valley = std::min(valley, h[i]);
        if (valley > 0.75 * std::min(h[a], h[b])) kept.pop_back();
    }
    if (peaks) *peaks = kept;
    return static_cast<int>(kept.size());
}

double closeness(double a, double b, double width) {
    const double d = (a - b) / width;
    return std::exp(-d * d);
}

double ramp(double v, double lo, double hi) {
    return std::clamp((v - lo) / (hi - lo), 0.0, 1.0);
}

} // namespace

// ---- spectrum statistics ----------------------------------------------------------------------------

SpectrumStats analyzeSpectrum(const Psd& psd, double fs) {
    SpectrumStats s;
    const std::size_t n = psd.size();
    if (n < 8) return s;
    const double df = fs / static_cast<double>(n);
    // Smooth in linear power.
    const std::size_t w = std::max<std::size_t>(1, n / 512);
    std::vector<float> lin(n);
    for (std::size_t i = 0; i < n; ++i) lin[i] = fromDb(psd.averageDb[i]);
    std::vector<float> sm(n);
    {
        double acc = 0.0;
        std::size_t cnt = 0;
        std::size_t lo = 0, hi = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t a = i >= w ? i - w : 0;
            const std::size_t b = std::min(n - 1, i + w);
            while (hi <= b) acc += lin[hi++], ++cnt;
            while (lo < a) acc -= lin[lo++], --cnt;
            sm[i] = toDb(static_cast<float>(acc / static_cast<double>(cnt)));
        }
    }
    // Noise: mean of the bins between the 5th and 30th percentile.
    {
        std::vector<float> sorted = sm;
        std::sort(sorted.begin(), sorted.end());
        const std::size_t a = n * 5 / 100;
        const std::size_t b = std::max(a + 1, n * 30 / 100);
        double acc = 0.0;
        for (std::size_t i = a; i < b; ++i) acc += fromDb(sorted[i]);
        s.noiseFloorDb = toDb(static_cast<float>(acc / static_cast<double>(b - a)));
    }
    const auto peakIt = std::max_element(sm.begin(), sm.end());
    const std::size_t peak = static_cast<std::size_t>(peakIt - sm.begin());
    s.peakDb = *peakIt;
    s.peakFrequency = (static_cast<double>(peak) - static_cast<double>(n / 2)) * df;
    s.signalFound = s.peakDb - s.noiseFloorDb > 6.0;

    // Region around the peak above noise + 3 dB (bridging short dips).
    const float thr = static_cast<float>(s.noiseFloorDb + 3.0);
    const std::size_t gap = std::max<std::size_t>(2, n / 100);
    std::size_t lo = peak, hi = peak;
    for (std::size_t miss = 0, i = peak; i-- > 0;) {
        if (sm[i] > thr) {
            lo = i;
            miss = 0;
        } else if (++miss > gap) {
            break;
        }
    }
    for (std::size_t miss = 0, i = peak + 1; i < n; ++i) {
        if (sm[i] > thr) {
            hi = i;
            miss = 0;
        } else if (++miss > gap) {
            break;
        }
    }
    const double noiseLin = fromDb(static_cast<float>(s.noiseFloorDb));
    double total = 0.0;
    std::vector<double> cum(hi - lo + 1);
    for (std::size_t i = lo; i <= hi; ++i) {
        total += std::max(0.0, static_cast<double>(lin[i]) - noiseLin);
        cum[i - lo] = total;
    }
    if (total > 0) {
        std::size_t a = lo, b = hi;
        for (std::size_t i = lo; i <= hi; ++i) {
            if (cum[i - lo] >= 0.005 * total) {
                a = i;
                break;
            }
        }
        for (std::size_t i = hi + 1; i-- > lo;) {
            if (cum[i - lo] <= 0.995 * total) {
                b = std::min(hi, i + 1);
                break;
            }
        }
        s.occupiedLow = (static_cast<double>(a) - static_cast<double>(n / 2) - 0.5) * df;
        s.occupiedHigh = (static_cast<double>(b) - static_cast<double>(n / 2) + 0.5) * df;
        s.occupiedBandwidth = s.occupiedHigh - s.occupiedLow;
        s.centerFrequency = (s.occupiedLow + s.occupiedHigh) / 2.0;
        const double noiseInBand = noiseLin * static_cast<double>(hi - lo + 1);
        s.snrDb = 10.0 * std::log10(std::max(total, 1e-30) / std::max(noiseInBand, 1e-30));
    } else {
        s.centerFrequency = s.peakFrequency;
    }
    // Widths on the unsmoothed spectrum around its own peak near the smoothed peak.
    const auto& raw = psd.averageDb;
    std::size_t rp = peak;
    for (std::size_t i = peak > w ? peak - w : 0; i <= std::min(n - 1, peak + w); ++i) {
        if (raw[i] > raw[rp]) rp = i;
    }
    auto widthAt = [&](double drop) {
        // For wide flat signals use the smoothed spectrum (noise ripple), for narrow ones the raw one.
        const bool wide = s.occupiedBandwidth > 32.0 * df;
        const std::vector<float>& v = wide ? sm : raw;
        const std::size_t c = wide ? peak : rp;
        const float top = v[c];
        std::size_t a = c, b = c;
        while (a > 0 && v[a - 1] > top - drop) --a;
        while (b + 1 < n && v[b + 1] > top - drop) ++b;
        return static_cast<double>(b - a + 1) * df;
    };
    s.bandwidth3dB = widthAt(3.0);
    s.bandwidth10dB = widthAt(10.0);
    return s;
}

// ---- spectral lines ---------------------------------------------------------------------------------

std::vector<SpectralLine> findSpectralLines(const std::vector<float>& db, double df, double fMin, double fMax,
                                            std::size_t maxLines, double minScore) {
    std::vector<SpectralLine> lines;
    const std::size_t n = db.size();
    if (n < 16) return lines;
    const auto kMin = static_cast<std::size_t>(std::max(3.0, std::ceil(fMin / df)));
    const auto kMax = static_cast<std::size_t>(std::min(static_cast<double>(n - 3), std::floor(fMax / df)));
    if (kMax <= kMin) return lines;
    const std::size_t W = 24;
    std::vector<float> score(n, 0.0f);
    std::vector<float> win;
    win.reserve(2 * W);
    for (std::size_t k = kMin; k <= kMax; ++k) {
        win.clear();
        for (std::size_t j = k > W ? k - W : 0; j <= std::min(n - 1, k + W); ++j) {
            if (j + 2 >= k && j <= k + 2) continue;
            win.push_back(db[j]);
        }
        if (win.empty()) continue;
        std::nth_element(win.begin(), win.begin() + static_cast<std::ptrdiff_t>(win.size() / 2), win.end());
        score[k] = db[k] - win[win.size() / 2];
    }
    std::vector<std::size_t> cand;
    for (std::size_t k = kMin; k <= kMax; ++k) {
        if (score[k] >= minScore && db[k] >= db[k - 1] && db[k] >= db[k + 1]) cand.push_back(k);
    }
    std::sort(cand.begin(), cand.end(), [&](std::size_t a, std::size_t b) { return score[a] > score[b]; });
    std::vector<std::size_t> taken;
    for (std::size_t k : cand) {
        bool near = false;
        for (std::size_t t : taken) {
            if ((k > t ? k - t : t - k) <= 3) near = true;
        }
        if (near) continue;
        taken.push_back(k);
        SpectralLine l;
        l.frequency = (static_cast<double>(k) + parabolic(db[k - 1], db[k], db[k + 1])) * df;
        l.scoreDb = score[k];
        lines.push_back(l);
        if (lines.size() >= maxLines) break;
    }
    return lines;
}

// ---- symbol rate --------------------------------------------------------------------------------------

// ---- streams and accumulators ---------------------------------------------------------------------------

BlockStream::BlockStream(const StreamSpec& spec) : m_spec(spec), m_rate(spec.sampleRate), m_pos(spec.begin) {
    m_spec.end = std::min<SamplePos>(m_spec.end, spec.source ? spec.source->sampleCount() : 0);
    if (spec.band && spec.bandwidth > 0) {
        const double rate = std::min(spec.sampleRate, std::max(spec.oversample, 1.0) * spec.bandwidth);
        m_extractor = std::make_unique<ChannelExtractor>(spec.sampleRate, spec.center, spec.bandwidth, rate);
        m_rate = m_extractor->outputRate();
    }
}

BlockStream::~BlockStream() = default;

std::uint64_t BlockStream::expectedLength() const {
    return static_cast<std::uint64_t>(static_cast<double>(m_spec.inputLength()) * m_rate / m_spec.sampleRate);
}

bool BlockStream::next(std::vector<cf>& block) {
    block.clear();
    while (block.empty()) {
        if (m_pos >= m_spec.end) {
            if (m_extractor && !m_flushed) {
                m_flushed = true;
                m_extractor->flush(block);
                return !block.empty();
            }
            return false;
        }
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(m_spec.blockSize, m_spec.end - m_pos));
        m_in.resize(n);
        const std::size_t got = m_spec.source->read(m_pos, m_in.data(), n);
        m_in.resize(got);
        if (got == 0) {
            m_pos = m_spec.end;
            continue;
        }
        m_pos += got;
        m_consumed += got;
        if (m_extractor) m_extractor->process(m_in.data(), m_in.size(), block);
        else block.swap(m_in);
    }
    return true;
}

RealWelch::RealWelch(std::size_t nfft)
    : m_nfft(nfft), m_fft(std::make_unique<Fft>(nfft)), m_window(makeWindow(WindowType::Hann, nfft, true)), m_acc(nfft / 2 + 1, 0.0) {
    m_pending.reserve(nfft);
}

RealWelch::~RealWelch() = default;

void RealWelch::segment(const float* x, std::size_t n, std::vector<double>& acc) const {
    double mean = 0.0;
    for (std::size_t i = 0; i < n; ++i) mean += x[i];
    mean /= static_cast<double>(std::max<std::size_t>(n, 1));
    std::vector<cf> buf(m_nfft, cf(0, 0));
    for (std::size_t i = 0; i < n; ++i) buf[i] = cf(static_cast<float>(x[i] - mean) * m_window[i], 0.0f);
    m_fft->forward(buf.data(), buf.data());
    for (std::size_t i = 0; i < acc.size(); ++i) acc[i] += std::norm(buf[i]);
}

void RealWelch::push(const float* x, std::size_t n) {
    const std::size_t hop = m_nfft / 2;
    for (std::size_t i = 0; i < n;) {
        const std::size_t take = std::min(n - i, m_nfft - m_pending.size());
        m_pending.insert(m_pending.end(), x + i, x + i + take);
        i += take;
        if (m_pending.size() == m_nfft) {
            segment(m_pending.data(), m_nfft, m_acc);
            ++m_segments;
            m_pending.erase(m_pending.begin(), m_pending.begin() + static_cast<std::ptrdiff_t>(hop));
        }
    }
}

std::vector<float> RealWelch::spectrumDb() const {
    std::vector<double> acc = m_acc;
    std::size_t segments = m_segments;
    if (segments == 0 && !m_pending.empty()) {
        segment(m_pending.data(), m_pending.size(), acc);
        segments = 1;
    }
    std::vector<float> db(acc.size());
    for (std::size_t i = 0; i < acc.size(); ++i) db[i] = toDb(static_cast<float>(acc[i] / static_cast<double>(std::max<std::size_t>(segments, 1))));
    return db;
}

ComplexWelch::ComplexWelch(std::size_t nfft, WindowType window)
    : m_nfft(nfft), m_frame(std::make_unique<SpectrumFrame>(nfft, window)), m_acc(nfft, 0.0f), m_max(nfft, 0.0f),
      m_enbw(windowEnbw(makeWindow(window, nfft, true))) {
    m_pending.reserve(nfft);
}

ComplexWelch::~ComplexWelch() = default;

void ComplexWelch::push(const cf* x, std::size_t n) {
    const std::size_t hop = m_nfft / 2;
    std::vector<float> one(m_nfft);
    for (std::size_t i = 0; i < n;) {
        const std::size_t take = std::min(n - i, m_nfft - m_pending.size());
        m_pending.insert(m_pending.end(), x + i, x + i + take);
        i += take;
        if (m_pending.size() == m_nfft) {
            std::fill(one.begin(), one.end(), 0.0f);
            m_frame->accumulatePower(m_pending.data(), m_nfft, one.data());
            for (std::size_t k = 0; k < m_nfft; ++k) {
                m_acc[k] += one[k];
                m_max[k] = std::max(m_max[k], one[k]);
            }
            ++m_segments;
            m_pending.erase(m_pending.begin(), m_pending.begin() + static_cast<std::ptrdiff_t>(hop));
        }
    }
}

Psd ComplexWelch::result() const {
    Psd p;
    std::vector<float> acc = m_acc;
    std::vector<float> mx = m_max;
    std::size_t segments = m_segments;
    if (segments == 0 && !m_pending.empty()) {
        m_frame->accumulatePower(m_pending.data(), m_pending.size(), acc.data());
        mx = acc;
        segments = 1;
    }
    p.averages = segments;
    p.enbwBins = m_enbw;
    p.averageDb.resize(m_nfft);
    p.maxDb.resize(m_nfft);
    p.minDb.assign(m_nfft, -200.0f);
    for (std::size_t k = 0; k < m_nfft; ++k) {
        p.averageDb[k] = toDb(acc[k] / static_cast<float>(std::max<std::size_t>(segments, 1)));
        p.maxDb[k] = toDb(mx[k]);
    }
    return p;
}

// ---- symbol rate --------------------------------------------------------------------------------------

namespace {
const char* const kFeatureNames[5] = {"|x|^2", "|x[n]-x[n-1]|^2", "FM^2", "|x|", "(dFM/dt)^2"};
}

SymbolRateAccumulator::SymbolRateAccumulator(double fs, std::uint64_t expectedLength) : m_fs(fs) {
    const std::size_t nfft = featureFftSize(static_cast<std::size_t>(std::min<std::uint64_t>(expectedLength, 1u << 30)));
    for (int i = 0; i < 5; ++i) m_features.push_back(std::make_unique<RealWelch>(nfft));
}

SymbolRateAccumulator::~SymbolRateAccumulator() = default;

void SymbolRateAccumulator::push(const cf* x, std::size_t n) {
    if (n == 0) return;
    for (auto& t : m_tmp) t.resize(n);
    if (m_count == 0) m_prev = x[0];
    // The FM^2 feature needs the mean frequency: estimated from the first block, then tracked slowly.
    double blockFm = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const cf v = x[i];
        const cf p = i ? x[i - 1] : m_prev;
        const float fm = (v * std::conj(p)).imag();
        blockFm += fm;
        m_tmp[0][i] = std::norm(v);
        m_tmp[3][i] = std::abs(v);
        m_tmp[1][i] = std::norm(v - p);
        // FSK transitions: squared difference of the lightly smoothed frequency.
        const float sm = (fm + m_fm1 + m_fm2) / 3.0f;
        const float d = sm - m_sm2;
        m_tmp[4][i] = d * d;
        m_sm2 = m_sm1;
        m_sm1 = sm;
        m_fm2 = m_fm1;
        m_fm1 = fm;
        m_tmp[2][i] = fm; // squared after the mean is known
    }
    blockFm /= static_cast<double>(n);
    if (!m_fmMeanSet) {
        m_fmMean = blockFm;
        m_fmMeanSet = true;
    } else {
        m_fmMean += 0.05 * (blockFm - m_fmMean);
    }
    for (std::size_t i = 0; i < n; ++i) {
        const double dd = m_tmp[2][i] - m_fmMean;
        m_tmp[2][i] = static_cast<float>(dd * dd);
    }
    if (m_count < 4) {
        // The first samples of the (dFM/dt)^2 feature have no history.
        for (std::size_t i = 0; i < std::min<std::size_t>(n, 4 - static_cast<std::size_t>(m_count)); ++i) m_tmp[4][i] = 0.0f;
    }
    m_prev = x[n - 1];
    for (int f = 0; f < 5; ++f) m_features[static_cast<std::size_t>(f)]->push(m_tmp[f].data(), n);
    m_count += n;
}

SymbolRateEstimate SymbolRateAccumulator::finish(double minRate, double maxRate) const {
    SymbolRateEstimate est;
    if (m_count < 256) {
        est.report = "Too few samples for a symbol rate estimate (need at least 256).\n";
        return est;
    }
    const double fs = m_fs;
    const std::size_t nfft = m_features.front()->fftSize();
    const double df = fs / static_cast<double>(nfft);
    if (maxRate <= 0) maxRate = fs * 0.5;
    maxRate = std::min(maxRate, fs * 0.5 - 2 * df);
    if (minRate <= 0) minRate = 8 * df;
    std::vector<RateCandidate> all;
    for (int f = 0; f < 5; ++f) {
        const std::vector<float> spec = m_features[static_cast<std::size_t>(f)]->spectrumDb();
        for (const SpectralLine& l : findSpectralLines(spec, df, minRate, maxRate, 6, 6.0)) {
            all.push_back({l.frequency, l.scoreDb, kFeatureNames[f]});
        }
    }
    if (all.empty()) {
        est.report = "No spectral line found: the signal shows no clear symbol rate (analog modulation, noise, or "
                     "too few symbols; select only the signal's band).\n";
        return est;
    }
    // Merge candidates from different features that agree.
    std::sort(all.begin(), all.end(), [](const RateCandidate& a, const RateCandidate& b) { return a.scoreDb > b.scoreDb; });
    std::vector<RateCandidate> merged;
    for (const RateCandidate& c : all) {
        bool done = false;
        for (RateCandidate& m : merged) {
            if (std::abs(m.rate - c.rate) <= std::max(2.0 * df, 0.003 * m.rate)) {
                if (m.feature.find(c.feature) == std::string::npos) {
                    m.feature += ", " + c.feature;
                    m.scoreDb += 1.0;
                }
                done = true;
                break;
            }
        }
        if (!done) merged.push_back(c);
    }
    std::sort(merged.begin(), merged.end(), [](const RateCandidate& a, const RateCandidate& b) { return a.scoreDb > b.scoreDb; });
    // Prefer the fundamental of a harmonic series.
    RateCandidate best = merged.front();
    for (int d : {2, 3, 4}) {
        for (const RateCandidate& c : merged) {
            const double target = best.rate / d;
            if (std::abs(c.rate - target) <= std::max(2.0 * df, 0.01 * target) && c.scoreDb >= std::max(8.0, best.scoreDb - 15.0)) {
                best = c;
            }
        }
    }
    std::vector<RateCandidate> ordered{best};
    for (const RateCandidate& c : merged) {
        if (std::abs(c.rate - best.rate) > 1e-9) ordered.push_back(c);
    }
    est.candidates = ordered;
    std::string r = "Symbol rate candidates (spectral lines of signal features, " +
                    fmti("%lld samples", static_cast<long long>(m_count)) + "):\n";
    for (std::size_t i = 0; i < ordered.size() && i < 8; ++i) {
        const RateCandidate& c = ordered[i];
        r += (i == 0 ? "  * " : "    ") + baud(c.rate) + "  (" + fmt("%.1f dB", c.scoreDb) + ", " + c.feature + ")";
        r += fmt("  = %.3f samples/symbol\n", fs / c.rate);
    }
    r += "Resolution: " + hz(df) + " (FFT of " + fmti("%lld", static_cast<long long>(nfft)) + " points, averaged over the whole input).\n";
    est.report = r;
    return est;
}

SymbolRateEstimate estimateSymbolRate(const std::vector<cf>& x, double fs, double minRate, double maxRate, JobControl* control) {
    if (control && control->cancelled()) return {};
    SymbolRateAccumulator acc(fs, x.size());
    acc.push(x.data(), x.size());
    return acc.finish(minRate, maxRate);
}

SymbolRateEstimate estimateSymbolRate(const StreamSpec& spec, double minRate, double maxRate, JobControl* control) {
    BlockStream stream(spec);
    if (maxRate <= 0 && spec.band && spec.bandwidth > 0) maxRate = spec.bandwidth * 1.05; // Rs <= bandwidth
    SymbolRateAccumulator acc(stream.sampleRate(), stream.expectedLength());
    if (control) control->setTotal(spec.inputLength());
    std::vector<cf> block;
    while (stream.next(block)) {
        if (control && control->cancelled()) return {};
        acc.push(block.data(), block.size());
        if (control) control->setDone(stream.consumed());
    }
    return acc.finish(minRate, maxRate);
}

// ---- M-th power lines ---------------------------------------------------------------------------------

namespace {
PowerLine scoreLine(const Psd& psd, double fs, int m) {
    const std::size_t n = psd.size();
    const auto& db = psd.averageDb;
    PowerLine l;
    l.order = m;
    if (n < 8) return l;
    // A line is a narrow peak above its neighbourhood: score = bin - median of the bins around it.
    auto localScore = [&](std::size_t k) {
        std::vector<float> win;
        const std::size_t W = 48;
        for (std::size_t j = k > W ? k - W : 0; j <= std::min(n - 1, k + W); ++j) {
            if (j + 3 >= k && j <= k + 3) continue;
            win.push_back(db[j]);
        }
        if (win.empty()) return 0.0f;
        std::nth_element(win.begin(), win.begin() + static_cast<std::ptrdiff_t>(win.size() / 2), win.end());
        return db[k] - win[win.size() / 2];
    };
    std::vector<std::size_t> peaks;
    for (std::size_t i = 1; i + 1 < n; ++i) {
        if (db[i] >= db[i - 1] && db[i] > db[i + 1]) peaks.push_back(i);
    }
    std::sort(peaks.begin(), peaks.end(), [&](std::size_t a, std::size_t b) { return db[a] > db[b]; });
    if (peaks.size() > 64) peaks.resize(64);
    std::vector<std::pair<float, std::size_t>> scored;
    for (std::size_t k : peaks) scored.emplace_back(localScore(k), k);
    std::sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    const double df = fs / static_cast<double>(n);
    if (!scored.empty()) {
        const std::size_t k = scored[0].second;
        const double off = parabolic(db[k - 1], db[k], db[k + 1]);
        l.lineFrequency = (static_cast<double>(k) + off - static_cast<double>(n / 2)) * df;
        l.carrier = l.lineFrequency / m;
        l.scoreDb = scored[0].first;
        for (std::size_t j = 1; j < scored.size(); ++j) {
            const std::size_t k2 = scored[j].second;
            if ((k2 > k ? k2 - k : k - k2) <= 4) continue;
            l.secondLine = (static_cast<double>(k2) + parabolic(db[k2 - 1], db[k2], db[k2 + 1]) - static_cast<double>(n / 2)) * df;
            l.secondScoreDb = scored[j].first;
            break;
        }
    }
    return l;
}
} // namespace

PowerLineAccumulator::PowerLineAccumulator(double fs, std::uint64_t expectedLength, std::vector<int> orders)
    : m_fs(fs), m_orders(std::move(orders)) {
    const std::size_t nfft = std::clamp<std::size_t>(
        Fft::nextPowerOfTwo(static_cast<std::size_t>(std::min<std::uint64_t>(expectedLength, 1u << 30))), 64, std::size_t{1} << 16);
    for (std::size_t i = 0; i < m_orders.size(); ++i) m_welch.push_back(std::make_unique<ComplexWelch>(nfft, WindowType::Hann));
}

PowerLineAccumulator::~PowerLineAccumulator() = default;

void PowerLineAccumulator::push(const cf* x, std::size_t n) {
    if (n == 0) return;
    if (m_scale == 0.0f) {
        // Normalize to unit power (from the first block) so x^8 neither overflows nor underflows.
        double p = 0.0;
        for (std::size_t i = 0; i < n; ++i) p += std::norm(x[i]);
        m_scale = static_cast<float>(1.0 / std::sqrt(std::max(p / static_cast<double>(n), 1e-30)));
    }
    m_tmp.resize(n);
    for (std::size_t o = 0; o < m_orders.size(); ++o) {
        const int m = m_orders[o];
        for (std::size_t i = 0; i < n; ++i) {
            const cf v = x[i] * m_scale;
            cf p(1, 0);
            for (int k = 0; k < m; ++k) p *= v;
            m_tmp[i] = p;
        }
        m_welch[o]->push(m_tmp.data(), n);
    }
}

std::vector<PowerLine> PowerLineAccumulator::finish() const {
    std::vector<PowerLine> out;
    for (std::size_t o = 0; o < m_orders.size(); ++o) out.push_back(scoreLine(m_welch[o]->result(), m_fs, m_orders[o]));
    return out;
}

std::vector<PowerLine> powerLines(const std::vector<cf>& x, double fs, const std::vector<int>& orders) {
    if (x.size() < 64) return {};
    PowerLineAccumulator acc(fs, x.size(), orders);
    acc.push(x.data(), x.size());
    return acc.finish();
}

std::vector<PowerLine> powerLines(const StreamSpec& spec, JobControl* control) {
    BlockStream stream(spec);
    PowerLineAccumulator acc(stream.sampleRate(), stream.expectedLength());
    if (control) control->setTotal(spec.inputLength());
    std::vector<cf> block;
    while (stream.next(block)) {
        if (control && control->cancelled()) return {};
        acc.push(block.data(), block.size());
        if (control) control->setDone(stream.consumed());
    }
    return acc.finish();
}

// ---- conditioning -----------------------------------------------------------------------------------

double conditionSignal(std::vector<cf>& x, double fs, double center, double bandwidth, double oversample) {
    if (x.empty()) return fs;
    if (center != 0.0) {
        Nco nco(-center / fs);
        nco.mix(x.data(), x.size());
    }
    bandwidth = std::max(bandwidth, fs / 2000.0);
    if (bandwidth >= 0.8 * fs) {
        return fs;
    }
    const double half = 0.5 * bandwidth / fs; // normalized
    const auto D = static_cast<std::size_t>(std::max(1.0, std::floor(fs / (oversample * bandwidth))));
    const double cutoff = std::min(0.45, half * 1.15);
    const double transition = std::max(std::min(half * 0.5, 0.5 / static_cast<double>(D) - cutoff), 2e-4);
    FirFilter filter(designLowpassAuto(cutoff, std::max(transition, 1e-4), 60.0, 1 << 16), D, true);
    std::vector<cf> out;
    out.reserve(x.size() / D + 16);
    filter.process(x.data(), x.size(), out);
    filter.flush(out);
    x.swap(out);
    return fs / static_cast<double>(D);
}

Psd slicePsd(const Psd& psd, double fs, double center, double width, double& sliceRate) {
    const std::size_t n = psd.size();
    const double binHz = fs / static_cast<double>(n);
    const long c = std::lround(center / binHz) + static_cast<long>(n / 2);
    const long half = std::max(4L, std::lround(width / 2.0 / binHz));
    Psd out;
    out.enbwBins = psd.enbwBins;
    out.averages = psd.averages;
    for (long i = c - half; i < c + half; ++i) {
        const long k = std::clamp(i, 0L, static_cast<long>(n) - 1);
        out.averageDb.push_back(psd.averageDb[static_cast<std::size_t>(k)]);
        out.maxDb.push_back(psd.maxDb[static_cast<std::size_t>(k)]);
        out.minDb.push_back(psd.minDb.empty() ? psd.averageDb[static_cast<std::size_t>(k)] : psd.minDb[static_cast<std::size_t>(k)]);
    }
    sliceRate = static_cast<double>(2 * half) * binHz;
    return out;
}

// ---- classification -----------------------------------------------------------------------------------

namespace {

/// Constellation statistics, accumulated per segment of symbols (the carrier is removed per segment, so slow
/// drifts over a long recording do not matter).
struct SymbolStats {
    int bestM = 0; ///< order of the M-th power line used for carrier removal (0 = per segment)
    std::uint64_t count = 0;
    double sumA = 0.0, sumA2 = 0.0;
    std::vector<double> ampHist = std::vector<double>(48, 0.0);
    std::vector<double> phaseHist = std::vector<double>(72, 0.0);
    cd m20{0, 0}, m40{0, 0};
    double m21 = 0.0, m42 = 0.0;
    std::deque<cf> recent;

    void segment(std::vector<cf> s) {
        if (s.size() < 64) return;
        int m = bestM;
        if (m > 0) {
            // Frequency offset from the M-th power line of this segment, then the phase.
            const std::size_t nfft = Fft::nextPowerOfTwo(s.size());
            std::vector<cf> z(nfft, cf(0, 0));
            for (std::size_t i = 0; i < s.size(); ++i) {
                cf p(1, 0);
                for (int k = 0; k < m; ++k) p *= s[i];
                z[i] = p;
            }
            Fft(nfft).forward(z.data(), z.data());
            std::size_t kb = 0;
            for (std::size_t k = 1; k < nfft; ++k) {
                if (std::norm(z[k]) > std::norm(z[kb])) kb = k;
            }
            const auto db = [&](std::size_t k) { return toDb(std::norm(z[k % nfft])); };
            double f = (static_cast<double>(kb) + parabolic(db(kb + nfft - 1), db(kb), db(kb + 1))) / static_cast<double>(nfft);
            if (f > 0.5) f -= 1.0;
            Nco nco(-f / m);
            nco.mix(s.data(), s.size());
            cd acc(0, 0);
            for (cf v : s) {
                cd p(1, 0);
                for (int k = 0; k < m; ++k) p *= cd(v);
                acc += p;
            }
            const double ph = std::arg(acc) / m + (m == 4 ? kPi / 4 : 0.0);
            const cf rot(static_cast<float>(std::cos(-ph)), static_cast<float>(std::sin(-ph)));
            for (cf& v : s) v *= rot;
            if (m == 4) {
                // Square constellations: x^4 removal leaves them at 45 deg; rotate them back to the axes.
                const cf r45(static_cast<float>(std::cos(kPi / 4)), static_cast<float>(std::sin(kPi / 4)));
                for (cf& v : s) v *= r45;
            }
        }
        double segMean = 0.0;
        for (cf v : s) segMean += std::abs(v);
        segMean /= static_cast<double>(s.size());
        for (cf v : s) {
            const double a = std::abs(v);
            sumA += a;
            sumA2 += a * a;
            const double t = a / (2.0 * segMean);
            if (t < 1.0) ampHist[static_cast<std::size_t>(t * 48)] += 1;
            if (a >= 0.5 * segMean) {
                const double u = (std::arg(v) + kPi) / kTwoPi;
                phaseHist[std::min<std::size_t>(71, static_cast<std::size_t>(u * 72))] += 1;
            }
            const cd x(v);
            const cd x2 = x * x;
            m20 += x2;
            m40 += x2 * x2;
            const double p2 = std::norm(x);
            m21 += p2;
            m42 += p2 * p2;
            recent.push_back(v);
            if (recent.size() > 4000) recent.pop_front();
        }
        count += s.size();
    }
};

} // namespace

ModulationAnalysis classifyModulation(const std::vector<cf>& input, double fs, double centerHint, double bandwidthHint,
                                      JobControl* control) {
    MemorySignal src(input);
    StreamSpec spec;
    spec.source = &src;
    spec.begin = 0;
    spec.end = input.size();
    spec.sampleRate = fs;
    if (bandwidthHint > 0) {
        spec.band = true;
        spec.center = centerHint;
        spec.bandwidth = bandwidthHint;
    }
    return classifyModulation(spec, control);
}

ModulationAnalysis classifyModulation(const StreamSpec& spec, JobControl* control) {
    ModulationAnalysis a;
    const double fs = spec.sampleRate;
    const std::uint64_t len = spec.inputLength();
    if (len < 1024 || !spec.source) {
        a.report = "Select at least 1024 samples of the signal.\n";
        return a;
    }
    if (control) control->setTotal(2 * len);
    // 1. Spectrum (evenly spread FFTs over the whole input), measured within the band if one is given.
    PsdOptions po;
    po.fftSize = std::clamp<std::size_t>(Fft::nextPowerOfTwo(static_cast<std::size_t>(std::min<std::uint64_t>(len / 16, 1u << 20))), 256, 8192);
    po.maxAverages = 8192;
    const Psd full = computePsd(*spec.source, spec.begin, spec.end, po);
    double base = 0.0;
    double specRate = fs;
    Psd psd = full;
    if (spec.band && spec.bandwidth > 0) {
        psd = slicePsd(full, fs, spec.center, spec.bandwidth, specRate);
        base = spec.center;
    }
    a.spectrum = analyzeSpectrum(psd, specRate);
    const double binHz = fs / static_cast<double>(full.size());
    double center = base + a.spectrum.centerFrequency;
    double bw = std::max(a.spectrum.occupiedBandwidth, 4.0 * binHz);
    const bool narrow = a.spectrum.signalFound && a.spectrum.bandwidth10dB <= 8.0 * binHz;
    if (control && control->cancelled()) return a;

    // 2. Pass over the conditioned signal (at 0 Hz, filtered, ~4x the bandwidth): envelope, lines, symbol rate.
    StreamSpec cond = spec;
    cond.band = true;
    cond.center = center;
    cond.bandwidth = std::min(bw * 1.1, fs);
    cond.oversample = 4.0;
    double fs2 = fs;
    double gain = 0.0;
    {
        BlockStream stream(cond);
        fs2 = stream.sampleRate();
        SymbolRateAccumulator rate(fs2, stream.expectedLength());
        PowerLineAccumulator lines(fs2, stream.expectedLength());
        double ma = 0.0, ma2 = 0.0;
        std::uint64_t n = 0;
        std::vector<cf> block;
        while (stream.next(block)) {
            if (control && control->cancelled()) return a;
            if (gain == 0.0) {
                double p = 0.0;
                for (cf v : block) p += std::norm(v);
                gain = 1.0 / std::sqrt(std::max(p / static_cast<double>(block.size()), 1e-30));
            }
            for (cf& v : block) {
                v *= static_cast<float>(gain);
                const double m = std::abs(v);
                ma += m;
                ma2 += m * m;
            }
            n += block.size();
            rate.push(block.data(), block.size());
            lines.push(block.data(), block.size());
            if (control) control->setDone(stream.consumed());
        }
        if (n == 0) return a;
        ma /= static_cast<double>(n);
        ma2 /= static_cast<double>(n);
        a.envelopeCv = std::sqrt(std::max(0.0, ma2 - ma * ma)) / std::max(ma, 1e-12);
        a.lines = lines.finish();
        // A symbol rate cannot exceed the occupied bandwidth (this also ignores the channel filter's edges).
        a.rate = rate.finish(0.0, bw * 1.05);
    }
    a.conditionedRate = fs2;
    const double rs = a.rate.best();
    const bool rateFound = rs > 0 && a.rate.candidates.front().scoreDb >= 10.0;

    // 3. Second pass: instantaneous frequency levels (a random sample of up to 1M values) and, with a symbol rate,
    //    the symbols (matched filter, timing recovery, carrier removal per segment).
    double freqConcentration = 0.0;
    {
        const std::size_t L = rateFound ? std::max<std::size_t>(1, static_cast<std::size_t>(fs2 / rs / 2.0)) : 1;
        std::vector<float> reservoir;
        constexpr std::size_t kReservoir = 1 << 20;
        std::mt19937_64 rng(12345);
        std::uint64_t seen = 0;
        double fm = 0.0, fm2 = 0.0;
        std::vector<float> ring(L, 0.0f);
        std::size_t ringPos = 0;
        double ringSum = 0.0;
        std::uint64_t idx = 0;
        cf prev(0, 0);
        bool havePrev = false;

        const bool symbols = rateFound && fs2 / rs >= 1.5;
        double sps = symbols ? fs2 / rs : 1.0;
        std::unique_ptr<Resampler> adapt;
        if (symbols && sps < 3.0) {
            std::uint64_t up = 0, down = 0;
            rationalApproximation(4.0 / sps, 64, up, down);
            adapt = std::make_unique<Resampler>(up, down);
            sps *= static_cast<double>(up) / static_cast<double>(down);
        }
        std::unique_ptr<FirFilter> mf;
        std::unique_ptr<SymbolSync> sync;
        Agc agc(1.0, 1e-3);
        if (symbols) {
            mf = std::make_unique<FirFilter>(designRrc(0.35, sps, 8));
            sync = std::make_unique<SymbolSync>(sps, 0.01);
        }
        SymbolStats stats;
        // Carrier removal uses the strongest M-th power line of the conditioned signal (lower orders preferred).
        {
            double bestScore = 10.0;
            for (const PowerLine& l : a.lines) {
                if (l.order == 1) continue;
                const double s = l.scoreDb - (l.order == 2 ? 0.0 : l.order == 4 ? 1.0 : 2.0);
                if (s > bestScore) {
                    bestScore = s;
                    stats.bestM = l.order;
                }
            }
        }
        std::vector<cf> pendingSyms, tmp, filtered, syms;
        std::uint64_t skipSyms = 100; // timing loop settling
        constexpr std::size_t kSegment = 8192;

        BlockStream stream(cond);
        std::vector<cf> block;
        auto handleSymbols = [&](std::vector<cf>& s) {
            for (cf v : s) {
                if (skipSyms > 0) {
                    --skipSyms;
                    continue;
                }
                pendingSyms.push_back(v);
                if (pendingSyms.size() == kSegment) {
                    stats.segment(pendingSyms);
                    pendingSyms.clear();
                }
            }
        };
        while (stream.next(block)) {
            if (control && control->cancelled()) return a;
            for (cf& v : block) v *= static_cast<float>(gain);
            // Frequency, smoothed over half a symbol, where the signal is present.
            for (cf v : block) {
                if (!havePrev) {
                    prev = v;
                    havePrev = true;
                }
                const auto f = static_cast<float>(std::arg(v * std::conj(prev)) * fs2 / kTwoPi);
                prev = v;
                ringSum += f - ring[ringPos];
                ring[ringPos] = f;
                ringPos = (ringPos + 1) % L;
                ++idx;
                if (idx < L || std::abs(v) <= 0.4f) continue;
                const auto value = static_cast<float>(ringSum / static_cast<double>(L));
                fm += value;
                fm2 += static_cast<double>(value) * value;
                ++seen;
                if (reservoir.size() < kReservoir) {
                    reservoir.push_back(value);
                } else {
                    const std::uint64_t j = rng() % seen;
                    if (j < kReservoir) reservoir[static_cast<std::size_t>(j)] = value;
                }
            }
            if (symbols) {
                if (adapt) {
                    tmp.clear();
                    adapt->process(block.data(), block.size(), tmp);
                    block.swap(tmp);
                }
                filtered.clear();
                mf->process(block.data(), block.size(), filtered);
                agc.process(filtered.data(), filtered.size());
                syms.clear();
                sync->process(filtered.data(), filtered.size(), syms);
                handleSymbols(syms);
            }
            if (control) control->setDone(len + stream.consumed());
        }
        if (pendingSyms.size() >= 300 || (stats.count == 0 && pendingSyms.size() >= 64)) stats.segment(pendingSyms);

        if (seen > 100) {
            const double m = fm / static_cast<double>(seen);
            a.freqDeviation = std::sqrt(std::max(0.0, fm2 / static_cast<double>(seen) - m * m));
            const double lo = percentile(reservoir, 0.005);
            const double hi = percentile(reservoir, 0.995);
            if (hi > lo) {
                std::vector<double> hist(80, 0.0);
                for (float v : reservoir) {
                    const double t = (v - lo) / (hi - lo);
                    if (t < 0 || t > 1) continue;
                    hist[std::min<std::size_t>(79, static_cast<std::size_t>(t * 80))] += 1;
                }
                a.freqModes = countModes(hist, false);
                if (a.freqModes >= 2 && a.freqModes <= 8) {
                    for (double c : kMeans1d(reservoir, a.freqModes)) a.freqLevels.push_back(c);
                    // Fraction of time spent near a level: high for FSK, low for analog FM with a sine.
                    const double sep = (a.freqLevels.back() - a.freqLevels.front()) / (a.freqModes - 1);
                    std::size_t near = 0;
                    for (float v : reservoir) {
                        double d = 1e300;
                        for (double c : a.freqLevels) d = std::min(d, std::abs(v - c));
                        near += d < 0.15 * sep;
                    }
                    freqConcentration = static_cast<double>(near) / static_cast<double>(reservoir.size());
                }
            }
        }
        if (stats.count > 0) {
            const double n = static_cast<double>(stats.count);
            const double sa = stats.sumA / n;
            a.symbols = stats.count;
            a.symbolCv = std::sqrt(std::max(0.0, stats.sumA2 / n - sa * sa)) / std::max(sa, 1e-12);
            a.amplitudeLevels = countModes(stats.ampHist, false);
            a.phaseClusters = countModes(stats.phaseHist, true);
            const cd m20 = stats.m20 / n, m40 = stats.m40 / n;
            const double m21 = stats.m21 / n, m42 = stats.m42 / n;
            const double p2 = m21 * m21;
            a.cumulants.c40 = p2 > 0 ? std::abs(m40 - 3.0 * m20 * m20) / p2 : 0.0;
            a.cumulants.c42 = p2 > 0 ? (m42 - std::norm(m20) - 2.0 * m21 * m21) / p2 : 0.0;
            a.constellation.assign(stats.recent.begin(), stats.recent.end());
        }
    }
    if (control && control->cancelled()) return a;
    auto lineDb = [&](int order) {
        for (const PowerLine& l : a.lines) {
            if (l.order == order) return l.scoreDb;
        }
        return 0.0;
    };

    // 7. Scoring
    const double constEnv = ramp(0.30 - a.envelopeCv, 0.0, 0.15);   // 1 when cv <= 0.15, 0 when >= 0.30
    const double l1 = ramp(lineDb(1), 10.0, 22.0);
    const double l2 = ramp(lineDb(2), 10.0, 22.0);
    const double l4 = ramp(lineDb(4), 10.0, 22.0);
    const double l8 = ramp(lineDb(8), 10.0, 22.0);
    const bool haveSymbols = a.symbols > 0;
    const int rings = a.amplitudeLevels;
    const double c42 = a.cumulants.c42;
    const double rateK = rateFound ? 1.0 : 0.25;
    std::vector<ModulationGuess> g;
    auto add = [&](const std::string& name, double score, const std::string& why) {
        if (score > 0.01) g.push_back({name, score, why});
    };
    const double oneRing = haveSymbols ? (rings <= 1 ? 1.0 : 0.3) : 0.6;
    const double multiRing = haveSymbols ? (rings >= 2 ? 1.0 : 0.25) : 0.4;

    if (narrow) {
        add("Unmodulated carrier (CW)", 1.5 * (0.2 + 0.8 * constEnv), "the signal is a single narrow spectral line");
    }
    // FSK family
    if (a.freqModes == 2 || a.freqModes == 4) {
        double h = 0.0;
        if (rateFound && a.freqLevels.size() >= 2) {
            h = (a.freqLevels.back() - a.freqLevels.front()) / (a.freqModes - 1) / rs;
        }
        const double base = (0.4 + 0.6 * constEnv) * (rateFound ? 1.0 : 0.6) * (1.0 - 0.5 * l2 * (1 - constEnv)) *
                            (0.1 + 0.9 * ramp(freqConcentration, 0.35, 0.6));
        std::string why = std::to_string(a.freqModes) + " frequency levels";
        if (!a.freqLevels.empty()) {
            why += " (";
            for (std::size_t i = 0; i < a.freqLevels.size(); ++i) why += (i ? ", " : "") + hz(a.freqLevels[i]);
            why += ")";
        }
        if (h > 0) why += fmt(", modulation index h = %.2f", h);
        if (constEnv > 0.5) why += ", constant envelope";
        why += fmt(", %.0f %% of the time near a level", freqConcentration * 100);
        if (a.freqModes == 2) {
            const bool mskLike = h > 0.4 && h < 0.6;
            if (mskLike) {
                add("MSK / GMSK", base * 1.1, why);
                add("2-FSK", base * 0.6, why);
            } else {
                add("2-FSK", base, why);
            }
        } else {
            add("4-FSK", base, why);
        }
    }
    for (const PowerLine& l : a.lines) {
        if (l.order == 2 && l.scoreDb > 12 && l.secondScoreDb > 12 && std::abs(l.scoreDb - l.secondScoreDb) < 6.0 &&
            rateFound && std::abs(std::abs(l.secondLine - l.lineFrequency) - rs) < 0.05 * rs) {
            add("MSK / GMSK", 0.9 * constEnv, "two equal lines in the squared signal, one symbol rate apart");
        }
    }
    // Analog
    add("Analog FM (or CPM)", constEnv * (rateFound ? 0.15 : 0.8) * (a.freqModes <= 1 ? 1.0 : 0.3) * (1.0 - l2) * (narrow ? 0.1 : 1.0),
        "constant envelope, continuous frequency deviation, no symbol rate");
    add("AM (with carrier)", (1.0 - constEnv) * l1 * (rateFound ? 0.3 : 1.0) * (narrow ? 0.2 : 1.0),
        "carrier line (x^1) and a varying envelope without a symbol rate");
    // On-off / amplitude keying
    if (haveSymbols || rateFound) {
        double ook = l1 * rateK * (1.0 - constEnv);
        if (haveSymbols) ook *= rings == 2 ? 1.0 : 0.4;
        add("OOK / 2-ASK", ook, "carrier line, symbol rate in the envelope, two amplitude levels");
    }
    // PSK / QAM
    add("BPSK", l2 * rateK * oneRing * (0.5 + 0.5 * closeness(c42, -2.0, 0.6)),
        "line in x^2 (doubled carrier), one amplitude ring" + std::string(haveSymbols ? fmt(", C42 = %.2f", c42) : ""));
    add("4-ASK / PAM4", l2 * rateK * multiRing * (haveSymbols ? closeness(c42, -1.36, 0.4) : 0.5),
        "line in x^2 with several amplitude levels");
    add("QPSK", l4 * (1.0 - l2) * rateK * oneRing * (0.5 + 0.5 * closeness(c42, -1.0, 0.35)),
        "line in x^4 but not in x^2, constant symbol amplitude" + std::string(haveSymbols ? fmt(", C42 = %.2f", c42) : ""));
    add("8PSK", l8 * (1.0 - l4) * rateK * oneRing * (haveSymbols ? 0.5 + 0.5 * closeness(a.cumulants.c40, 0.0, 0.3) : 0.6),
        "line only in x^8, constant symbol amplitude");
    add("16QAM", l4 * (1.0 - l2) * rateK * multiRing * (haveSymbols ? closeness(c42, -0.68, 0.15) : 0.4),
        "line in x^4, several amplitude rings" + std::string(haveSymbols ? fmt(", C42 = %.2f", c42) : ""));
    add("64QAM", l4 * (1.0 - l2) * rateK * multiRing * (haveSymbols ? closeness(c42, -0.62, 0.06) * (rings >= 3 ? 1.0 : 0.3) : 0.2),
        "weak line in x^4, many amplitude rings");
    // Noise-like
    const double gaussianEnv = closeness(a.envelopeCv, 0.523, 0.08);
    add("OFDM or noise-like signal", gaussianEnv * (1.0 - std::max({l1, l2, l4, l8})) * (rateFound ? 0.3 : 1.0) * (a.spectrum.signalFound ? 1.0 : 0.2),
        "Gaussian-like amplitude (Rayleigh envelope), no spectral lines");
    if (!a.spectrum.signalFound) {
        for (auto& m : g) m.score *= 0.2;
        add("Noise only", 1.0, "nothing stands 6 dB above the noise floor");
    }
    std::sort(g.begin(), g.end(), [](const ModulationGuess& x, const ModulationGuess& y) { return x.score > y.score; });
    // Keep only the best entry of each name.
    for (std::size_t i = 0; i < g.size(); ++i) {
        for (std::size_t j = i + 1; j < g.size();) {
            if (g[j].name == g[i].name) g.erase(g.begin() + static_cast<std::ptrdiff_t>(j));
            else ++j;
        }
    }
    double total = 0.0;
    for (const auto& m : g) total += m.score;
    for (auto& m : g) m.score = total > 0 ? m.score / total : 0.0;
    if (g.size() > 6) g.resize(6);
    a.guesses = g;

    // 8. Report
    std::string r;
    r += "Spectrum\n";
    r += "  Center " + hz(base + a.spectrum.centerFrequency) + ", occupied bandwidth (99 %) " + hz(a.spectrum.occupiedBandwidth) +
         ", -3 dB " + hz(a.spectrum.bandwidth3dB) + "\n";
    r += fmt("  SNR in band %.1f dB", a.spectrum.snrDb) + fmt(", noise floor %.1f dBFS/bin\n", a.spectrum.noiseFloorDb);
    r += "  Analyzed at " + hz(center) + " +- " + hz(bw / 2) + ", resampled to " + fmt("%.6g S/s", fs2) +
         fmti(", %lld input samples\n", static_cast<long long>(len));
    r += "Features\n";
    r += fmt("  Envelope variation (std/mean of |x|): %.3f", a.envelopeCv) +
         (a.envelopeCv < 0.15 ? "  (constant envelope)\n" : a.envelopeCv > 0.45 ? "  (strongly varying)\n" : "\n");
    r += "  Frequency deviation (std) " + hz(a.freqDeviation) + fmti(", %lld frequency level(s)\n", a.freqModes);
    for (const PowerLine& l : a.lines) {
        r += fmti("  x^%lld line: ", l.order) + fmt("%.1f dB", l.scoreDb) + " at " + hz(l.lineFrequency) + " -> carrier " +
             hz(l.carrier) + (l.scoreDb >= 12 ? "  (strong)" : "") + "\n";
    }
    r += "  Symbol rate: " + (rs > 0 ? baud(rs) + fmt(" (line %.1f dB)", a.rate.candidates.front().scoreDb) : std::string("not found")) + "\n";
    if (haveSymbols) {
        r += fmti("  Symbols recovered: %lld", static_cast<long long>(a.symbols)) + fmt(", amplitude std/mean %.3f", a.symbolCv) +
             fmti(", %lld amplitude ring(s)", rings) + fmti(", %lld phase cluster(s)\n", a.phaseClusters);
        r += fmt("  Cumulants: |C40| = %.2f", a.cumulants.c40) + fmt(", C42 = %.2f\n", a.cumulants.c42);
    }
    r += "Most likely modulation\n";
    for (const auto& m : g) {
        r += fmt("  %3.0f %%  ", m.score * 100) + m.name + "  - " + m.reason + "\n";
    }
    if (g.empty()) r += "  (no decision)\n";
    r += "\n" + a.rate.report;
    a.report = r;
    return a;
}

// ---- bursts ----------------------------------------------------------------------------------------

std::vector<Burst> detectBursts(const SignalSource& src, SamplePos begin, SamplePos end, double fs,
                                const BurstOptions& o, double* noiseOut, JobControl* control) {
    std::vector<Burst> bursts;
    end = std::min<SamplePos>(end, src.sampleCount());
    if (end <= begin) return bursts;
    const std::uint64_t len = end - begin;
    std::uint64_t W = o.smoothing > 0 ? static_cast<std::uint64_t>(std::llround(o.smoothing * fs))
                                      : static_cast<std::uint64_t>(std::clamp<double>(std::round(fs * 50e-6), 16, 65536));
    W = std::max<std::uint64_t>(W, 1);
    while (len / W > 20'000'000) W *= 2;
    const std::uint64_t windows = (len + W - 1) / W;
    std::vector<float> env(static_cast<std::size_t>(windows));
    std::vector<cf> buf;
    if (control) control->setTotal(len);
    for (std::uint64_t k = 0; k < windows; ++k) {
        if (control && control->cancelled()) return bursts;
        const SamplePos p = begin + k * W;
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(W, end - p));
        buf.resize(n);
        src.read(p, buf.data(), n);
        double acc = 0.0;
        for (cf v : buf) acc += std::norm(v);
        env[static_cast<std::size_t>(k)] = toDb(static_cast<float>(acc / std::max<std::size_t>(n, 1)));
        if (control) control->advance(n);
    }
    const double noise = o.manualNoise ? o.noiseFloorDb : percentile(env, 0.10);
    if (noiseOut) *noiseOut = noise;
    const double on = noise + o.thresholdDb;
    const double off = noise + std::max(1.0, o.thresholdDb - 3.0);
    const auto hold = static_cast<std::uint64_t>(std::ceil(o.holdTime * fs / static_cast<double>(W)));
    bool inBurst = false;
    std::uint64_t startW = 0, lastAbove = 0;
    auto finish = [&](std::uint64_t first, std::uint64_t last) {
        Burst b;
        b.start = begin + first * W;
        b.length = std::min<std::uint64_t>((last + 1) * W, len) - first * W;
        double acc = 0.0;
        for (std::uint64_t i = first; i <= last; ++i) acc += fromDb(env[static_cast<std::size_t>(i)]);
        b.powerDb = toDb(static_cast<float>(acc / static_cast<double>(last - first + 1)));
        b.snrDb = b.powerDb - noise;
        if (static_cast<double>(b.length) / fs >= o.minDuration) bursts.push_back(b);
    };
    for (std::uint64_t k = 0; k < windows; ++k) {
        const float e = env[static_cast<std::size_t>(k)];
        if (!inBurst) {
            if (e >= on) {
                inBurst = true;
                startW = k;
                lastAbove = k;
            }
        } else if (e >= off) {
            lastAbove = k;
        } else if (k - lastAbove > hold) {
            finish(startW, lastAbove);
            inBurst = false;
        }
    }
    if (inBurst) finish(startW, lastAbove);
    return bursts;
}

} // namespace sd

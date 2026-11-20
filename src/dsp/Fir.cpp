// SPDX-License-Identifier: GPL-3.0-or-later
#include "dsp/Fir.h"

#include <algorithm>
#include <cmath>

namespace sd {

namespace {
double sinc(double x) {
    return std::abs(x) < 1e-12 ? 1.0 : std::sin(kPi * x) / (kPi * x);
}
} // namespace

double kaiserBeta(double a) {
    if (a > 50.0) return 0.1102 * (a - 8.7);
    if (a >= 21.0) return 0.5842 * std::pow(a - 21.0, 0.4) + 0.07886 * (a - 21.0);
    return 0.0;
}

std::size_t kaiserTaps(double transitionWidth, double attenuationDb) {
    transitionWidth = std::max(transitionWidth, 1e-7);
    const double n = (attenuationDb - 7.95) / (14.36 * transitionWidth) + 1.0;
    std::size_t taps = static_cast<std::size_t>(std::ceil(std::max(n, 3.0)));
    return taps | 1u; // odd: integer delay
}

std::vector<float> designLowpass(double cutoff, std::size_t taps, WindowType window, double beta) {
    taps = std::max<std::size_t>(taps, 1);
    const std::vector<float> w = makeWindow(window, taps, false, beta);
    std::vector<float> h(taps);
    const double mid = (static_cast<double>(taps) - 1.0) / 2.0;
    double sum = 0.0;
    for (std::size_t i = 0; i < taps; ++i) {
        const double v = 2.0 * cutoff * sinc(2.0 * cutoff * (static_cast<double>(i) - mid)) * w[i];
        h[i] = static_cast<float>(v);
        sum += v;
    }
    if (sum != 0.0) {
        for (float& v : h) v = static_cast<float>(v / sum);
    }
    return h;
}

std::vector<float> designLowpassAuto(double cutoff, double transitionWidth, double attenuationDb, std::size_t maxTaps) {
    const std::size_t taps = std::min(kaiserTaps(transitionWidth, attenuationDb), maxTaps | 1u);
    return designLowpass(cutoff, taps, WindowType::Kaiser, kaiserBeta(attenuationDb));
}

std::vector<float> designHighpass(double cutoff, std::size_t taps, WindowType window, double beta) {
    taps |= 1u;
    std::vector<float> h = designLowpass(cutoff, taps, window, beta);
    for (float& v : h) v = -v;
    h[(taps - 1) / 2] += 1.0f;
    return h;
}

std::vector<cf> designBandpass(double fLow, double fHigh, std::size_t taps, WindowType window, double beta) {
    if (fHigh < fLow) std::swap(fLow, fHigh);
    const double center = (fLow + fHigh) / 2.0;
    const double half = (fHigh - fLow) / 2.0;
    const std::vector<float> lp = designLowpass(half, taps, window, beta);
    std::vector<cf> h(lp.size());
    const double mid = (static_cast<double>(lp.size()) - 1.0) / 2.0;
    for (std::size_t i = 0; i < lp.size(); ++i) {
        const double a = kTwoPi * center * (static_cast<double>(i) - mid);
        h[i] = cf(static_cast<float>(lp[i] * std::cos(a)), static_cast<float>(lp[i] * std::sin(a)));
    }
    return h;
}

std::vector<cf> designBandstop(double fLow, double fHigh, std::size_t taps, WindowType window, double beta) {
    taps |= 1u;
    std::vector<cf> h = designBandpass(fLow, fHigh, taps, window, beta);
    for (cf& v : h) v = -v;
    h[(taps - 1) / 2] += cf(1.0f, 0.0f);
    return h;
}

std::vector<float> designRrc(double beta, double sps, int span) {
    const int n = static_cast<int>(std::lround(span * sps)) | 1;
    std::vector<float> h(static_cast<std::size_t>(n));
    const double mid = (n - 1) / 2.0;
    double energy = 0.0;
    for (int i = 0; i < n; ++i) {
        const double t = (i - mid) / sps;
        double v;
        if (std::abs(t) < 1e-9) {
            v = 1.0 - beta + 4.0 * beta / kPi;
        } else if (beta > 0 && std::abs(std::abs(t) - 1.0 / (4.0 * beta)) < 1e-9) {
            v = beta / std::sqrt(2.0) *
                ((1 + 2 / kPi) * std::sin(kPi / (4 * beta)) + (1 - 2 / kPi) * std::cos(kPi / (4 * beta)));
        } else {
            v = (std::sin(kPi * t * (1 - beta)) + 4 * beta * t * std::cos(kPi * t * (1 + beta))) /
                (kPi * t * (1 - (4 * beta * t) * (4 * beta * t)));
        }
        h[static_cast<std::size_t>(i)] = static_cast<float>(v);
        energy += v * v;
    }
    const double s = 1.0 / std::sqrt(energy);
    for (float& v : h) v = static_cast<float>(v * s);
    return h;
}

std::vector<float> designRaisedCosine(double beta, double sps, int span) {
    const int n = static_cast<int>(std::lround(span * sps)) | 1;
    std::vector<float> h(static_cast<std::size_t>(n));
    const double mid = (n - 1) / 2.0;
    for (int i = 0; i < n; ++i) {
        const double t = (i - mid) / sps;
        const double d = 1.0 - (2.0 * beta * t) * (2.0 * beta * t);
        double v;
        if (beta > 0 && std::abs(d) < 1e-9) {
            v = kPi / 4.0 * sinc(1.0 / (2.0 * beta));
        } else {
            v = sinc(t) * std::cos(kPi * beta * t) / d;
        }
        h[static_cast<std::size_t>(i)] = static_cast<float>(v);
    }
    return h;
}

std::vector<float> designGaussian(double bt, double sps, int span) {
    const int n = static_cast<int>(std::lround(span * sps)) | 1;
    std::vector<float> h(static_cast<std::size_t>(n));
    const double mid = (n - 1) / 2.0;
    const double alpha = std::sqrt(std::log(2.0) / 2.0) / bt;
    double sum = 0.0;
    for (int i = 0; i < n; ++i) {
        const double t = (i - mid) / sps;
        const double v = std::sqrt(kPi) / alpha * std::exp(-(kPi * t / alpha) * (kPi * t / alpha));
        h[static_cast<std::size_t>(i)] = static_cast<float>(v);
        sum += v;
    }
    for (float& v : h) v = static_cast<float>(v / sum);
    return h;
}

std::vector<cf> toComplex(const std::vector<float>& taps) {
    std::vector<cf> c(taps.size());
    for (std::size_t i = 0; i < taps.size(); ++i) c[i] = cf(taps[i], 0.0f);
    return c;
}

double responseDb(const std::vector<cf>& taps, double f) {
    cd sum(0, 0);
    for (std::size_t i = 0; i < taps.size(); ++i) {
        const double a = -kTwoPi * f * static_cast<double>(i);
        sum += cd(taps[i]) * cd(std::cos(a), std::sin(a));
    }
    return 20.0 * std::log10(std::max(std::abs(sum), 1e-20));
}

// ---- FirFilter --------------------------------------------------------------------------------------

FirFilter::FirFilter(std::vector<cf> taps, std::size_t decimation, bool compensateDelay)
    : m_taps(std::move(taps)), m_decim(std::max<std::size_t>(decimation, 1)), m_compensate(compensateDelay) {
    if (m_taps.empty()) {
        m_taps.push_back(cf(1, 0));
    }
    m_skip = m_compensate ? delay() : 0;
    const std::size_t L = m_taps.size();
    if (L > 64) {
        std::size_t nfft = Fft::nextPowerOfTwo(std::max<std::size_t>(4 * L, 4096));
        m_fft = std::make_unique<Fft>(nfft);
        m_block = nfft - (L - 1);
        std::vector<cf> padded(nfft, cf(0, 0));
        std::copy(m_taps.begin(), m_taps.end(), padded.begin());
        m_tapsFft.resize(nfft);
        m_fft->forward(padded.data(), m_tapsFft.data());
        m_osBuffer.assign(L - 1, cf(0, 0));
        m_work.resize(nfft);
    } else {
        m_history.assign(L - 1, cf(0, 0));
    }
}

FirFilter::~FirFilter() = default;

inline void FirFilter::pushOutput(cf y, std::vector<cf>& out) {
    if (m_skip > 0) {
        --m_skip;
        return;
    }
    if (m_phase == 0) {
        out.push_back(y);
    }
    if (++m_phase == m_decim) {
        m_phase = 0;
    }
}

void FirFilter::processDirect(const cf* in, std::size_t n, std::vector<cf>& out) {
    const std::size_t L = m_taps.size();
    m_history.insert(m_history.end(), in, in + n);
    // h[0] multiplies the newest sample.
    for (std::size_t i = 0; i < n; ++i) {
        const cf* x = m_history.data() + i; // x[0..L-1], newest at x[L-1]
        if (m_skip == 0 && m_phase != 0) {
            // Output not needed (decimated away); keep the counters right.
            if (++m_phase == m_decim) m_phase = 0;
            continue;
        }
        float re = 0.0f;
        float im = 0.0f;
        for (std::size_t k = 0; k < L; ++k) {
            const cf a = x[L - 1 - k];
            const cf b = m_taps[k];
            re += a.real() * b.real() - a.imag() * b.imag();
            im += a.real() * b.imag() + a.imag() * b.real();
        }
        pushOutput(cf(re, im), out);
    }
    m_history.erase(m_history.begin(), m_history.begin() + static_cast<std::ptrdiff_t>(n));
}

void FirFilter::processFft(const cf* in, std::size_t n, std::vector<cf>& out) {
    const std::size_t L = m_taps.size();
    const std::size_t nfft = m_fft->size();
    m_osBuffer.insert(m_osBuffer.end(), in, in + n);
    std::size_t start = 0;
    const float scale = 1.0f / static_cast<float>(nfft);
    while (m_osBuffer.size() - start >= nfft) {
        m_fft->forward(m_osBuffer.data() + start, m_work.data());
        for (std::size_t k = 0; k < nfft; ++k) {
            const cf a = m_work[k];
            const cf b = m_tapsFft[k];
            m_work[k] = cf(a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real());
        }
        m_fft->inverse(m_work.data(), m_work.data());
        for (std::size_t k = L - 1; k < nfft; ++k) {
            pushOutput(m_work[k] * scale, out);
        }
        start += m_block;
    }
    m_osBuffer.erase(m_osBuffer.begin(), m_osBuffer.begin() + static_cast<std::ptrdiff_t>(start));
}

void FirFilter::process(const cf* in, std::size_t n, std::vector<cf>& out) {
    if (n == 0) return;
    if (m_fft) {
        processFft(in, n, out);
    } else {
        processDirect(in, n, out);
    }
}

void FirFilter::flush(std::vector<cf>& out) {
    // Push enough zeros for the delayed tail (and, for overlap-save, to complete the last block).
    std::size_t zeros = m_compensate ? delay() : 0;
    std::vector<cf> z;
    if (m_fft) {
        // Pending samples in the overlap-save buffer beyond the overlap have not been output yet.
        const std::size_t pending = m_osBuffer.size() - (m_taps.size() - 1);
        const std::size_t target = pending + zeros;
        // Run whole blocks until those outputs are produced, then trim extra outputs.
        const std::size_t before = out.size();
        const std::size_t expectedFull = target; // full-rate outputs wanted
        const std::size_t blocks = (target + m_block - 1) / m_block;
        const std::size_t total = blocks * m_block + (m_fft->size() - m_block) - m_osBuffer.size();
        z.assign(total, cf(0, 0));
        // Count full-rate outputs by temporarily tracking them: pushOutput() decimates, so compute how many decimated
        // outputs correspond to `expectedFull` full-rate outputs, given the phase and skip state.
        std::size_t skip = m_skip;
        std::size_t phase = m_phase;
        std::size_t wanted = 0;
        for (std::size_t i = 0; i < expectedFull; ++i) {
            if (skip > 0) {
                --skip;
                continue;
            }
            if (phase == 0) ++wanted;
            if (++phase == m_decim) phase = 0;
        }
        processFft(z.data(), z.size(), out);
        out.resize(std::min(out.size(), before + wanted));
        m_skip = skip;
        m_phase = phase;
        m_osBuffer.assign(m_taps.size() - 1, cf(0, 0));
        return;
    }
    z.assign(zeros, cf(0, 0));
    processDirect(z.data(), z.size(), out);
}

std::vector<cf> filterVector(const std::vector<cf>& x, const std::vector<cf>& taps) {
    FirFilter f(taps, 1, true);
    std::vector<cf> out;
    out.reserve(x.size());
    f.process(x.data(), x.size(), out);
    f.flush(out);
    out.resize(x.size());
    return out;
}

std::vector<cf> filterVector(const std::vector<cf>& x, const std::vector<float>& taps) {
    return filterVector(x, toComplex(taps));
}

} // namespace sd

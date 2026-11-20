// SPDX-License-Identifier: GPL-3.0-or-later
#include "dsp/Resampler.h"

#include "dsp/Nco.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace sd {

void rationalApproximation(double x, std::uint64_t maxDen, std::uint64_t& p, std::uint64_t& q) {
    // Continued fraction convergents with the best semiconvergent under maxDen.
    std::uint64_t p0 = 0, q0 = 1, p1 = 1, q1 = 0;
    double v = x;
    for (int iter = 0; iter < 64; ++iter) {
        const double a = std::floor(v);
        const auto ai = static_cast<std::uint64_t>(a);
        const std::uint64_t q2 = q0 + ai * q1;
        if (q2 > maxDen) {
            const std::uint64_t k = q1 ? (maxDen - q0) / q1 : 0;
            const std::uint64_t ps = p0 + k * p1;
            const std::uint64_t qs = q0 + k * q1;
            if (qs > 0 && std::abs(static_cast<double>(ps) / qs - x) < std::abs(static_cast<double>(p1) / q1 - x)) {
                p1 = ps;
                q1 = qs;
            }
            break;
        }
        const std::uint64_t p2 = p0 + ai * p1;
        p0 = p1;
        q0 = q1;
        p1 = p2;
        q1 = q2;
        const double frac = v - a;
        if (frac < 1e-12) break;
        v = 1.0 / frac;
    }
    p = std::max<std::uint64_t>(p1, 1);
    q = std::max<std::uint64_t>(q1, 1);
}

void Resampler::factors(double inRate, double outRate, std::uint64_t& up, std::uint64_t& down) {
    const double ri = std::round(inRate);
    const double ro = std::round(outRate);
    if (std::abs(ri - inRate) < 1e-6 && std::abs(ro - outRate) < 1e-6 && ri > 0 && ro > 0 && ri < 1e13 && ro < 1e13) {
        const auto a = static_cast<std::uint64_t>(ro);
        const auto b = static_cast<std::uint64_t>(ri);
        const std::uint64_t g = std::gcd(a, b);
        if (a / g <= 4096) {
            up = a / g;
            down = b / g;
            return;
        }
    }
    rationalApproximation(outRate / inRate, 4096, up, down);
}

Resampler::Resampler(std::uint64_t up, std::uint64_t down, double passband, double atten) {
    const std::uint64_t g = std::gcd(std::max<std::uint64_t>(up, 1), std::max<std::uint64_t>(down, 1));
    m_up = std::max<std::uint64_t>(up, 1) / g;
    m_down = std::max<std::uint64_t>(down, 1) / g;
    passband = std::clamp(passband, 0.1, 0.98);

    std::uint64_t up2 = m_up;
    std::uint64_t down2 = m_down;
    // Heavy decimation: an FFT FIR decimates by an integer first.
    if (m_down >= 8 * m_up) {
        const std::uint64_t D = std::max<std::uint64_t>(m_down / (4 * m_up), 2);
        const double outNyq = 0.5 * static_cast<double>(m_up) / static_cast<double>(m_down); // at input rate
        const double passEdge = passband * outNyq;
        const double stopEdge = 1.0 / static_cast<double>(D) - outNyq;
        m_pre = std::make_unique<FirFilter>(designLowpassAuto((passEdge + stopEdge) / 2.0, stopEdge - passEdge, atten),
                                            static_cast<std::size_t>(D), true);
        m_preDecim = D;
        up2 = m_up * D;
        down2 = m_down;
        const std::uint64_t g2 = std::gcd(up2, down2);
        up2 /= g2;
        down2 /= g2;
    }
    m_down2 = down2;
    // Polyphase prototype at rate in * up2.
    const double edge = 0.5 / static_cast<double>(std::max(up2, down2));
    const double passEdge = passband * edge;
    std::size_t taps = kaiserTaps(edge - passEdge, atten);
    taps = ((taps + up2 - 1) / up2) * up2;
    // Odd design length (integer delay), padded with a zero to a multiple of up2 when needed.
    const std::size_t designTaps = taps % 2 ? taps : taps - 1;
    std::vector<float> proto = designLowpass((passEdge + edge) / 2.0, designTaps, WindowType::Kaiser, kaiserBeta(atten));
    proto.resize(taps, 0.0f);
    m_tapsPerPhase = taps / up2;
    m_phases.assign(up2, std::vector<float>(m_tapsPerPhase));
    for (std::size_t i = 0; i < taps; ++i) {
        m_phases[i % up2][i / up2] = proto[i] * static_cast<float>(up2);
    }
    m_hist.assign(m_tapsPerPhase - 1, cf(0, 0));
    // Exact delay compensation: output n is taken at high-rate time n * down2 + (designTaps - 1) / 2, which lines
    // it up with input time n * down2 / up2.
    m_t = (designTaps - 1) / 2;
    m_delayOut = 0;
    m_upPoly = up2;
}

Resampler::~Resampler() = default;

void Resampler::polyphase(const cf* in, std::size_t n, std::vector<cf>& out) {
    const std::uint64_t up = m_upPoly;
    const std::size_t K = m_tapsPerPhase;
    m_hist.insert(m_hist.end(), in, in + n);
    m_inCount += n;
    // m_hist[j] holds input sample (m_histBase + j - (K - 1)); output time m_t is in 1/up units of input samples.
    while (true) {
        const std::uint64_t i = m_t / up; // newest input used
        if (i >= m_histStart + (m_hist.size() - (K - 1))) {
            break;
        }
        const std::size_t p = static_cast<std::size_t>(m_t % up);
        const std::vector<float>& h = m_phases[p];
        const cf* x = m_hist.data() + (i - m_histStart) + (K - 1); // x[0] = input i, x[-k] = input i - k
        float re = 0.0f;
        float im = 0.0f;
        for (std::size_t k = 0; k < K; ++k) {
            const cf v = *(x - k);
            re += v.real() * h[k];
            im += v.imag() * h[k];
        }
        if (m_delayOut > 0) {
            --m_delayOut;
        } else {
            out.emplace_back(re, im);
            ++m_outCount;
        }
        m_t += m_down2;
    }
    // Drop inputs no longer needed (keep K - 1 before the next one used).
    const std::uint64_t nextI = m_t / up;
    if (nextI > m_histStart) {
        const std::uint64_t drop = std::min<std::uint64_t>(nextI - m_histStart, m_hist.size() - (K - 1));
        m_hist.erase(m_hist.begin(), m_hist.begin() + static_cast<std::ptrdiff_t>(drop));
        m_histStart += drop;
    }
}

void Resampler::process(const cf* in, std::size_t n, std::vector<cf>& out) {
    m_totalIn += n;
    const std::size_t before = out.size();
    if (m_pre) {
        m_preOut.clear();
        m_pre->process(in, n, m_preOut);
        polyphase(m_preOut.data(), m_preOut.size(), out);
    } else {
        polyphase(in, n, out);
    }
    m_totalOut += out.size() - before;
}

void Resampler::flush(std::vector<cf>& out) {
    const std::size_t before = out.size();
    if (m_pre) {
        m_preOut.clear();
        m_pre->flush(m_preOut);
        polyphase(m_preOut.data(), m_preOut.size(), out);
    }
    std::vector<cf> zeros(m_tapsPerPhase * 2 + 4, cf(0, 0));
    polyphase(zeros.data(), zeros.size(), out);
    m_totalOut += out.size() - before;
    // Trim to the exact expected length.
    const auto expected = static_cast<std::uint64_t>(
        std::floor(static_cast<double>(m_totalIn) * static_cast<double>(m_up) / static_cast<double>(m_down) + 1e-9));
    if (m_totalOut > expected) {
        const std::uint64_t extra = std::min<std::uint64_t>(m_totalOut - expected, out.size() - before);
        out.resize(out.size() - static_cast<std::size_t>(extra));
        m_totalOut -= extra;
    }
}

std::vector<cf> resampleVector(const std::vector<cf>& x, std::uint64_t up, std::uint64_t down) {
    Resampler r(up, down);
    std::vector<cf> out;
    out.reserve(static_cast<std::size_t>(static_cast<double>(x.size()) * up / down + 16));
    r.process(x.data(), x.size(), out);
    r.flush(out);
    return out;
}

} // namespace sd

namespace sd {

ChannelExtractor::ChannelExtractor(double fs, double center, double bw, double outRate, double transition, double atten)
    : m_fs(fs), m_shift(-center / fs) {
    bw = std::clamp(bw, fs * 1e-6, fs);
    outRate = std::max(outRate, bw * 1.0);
    if (transition <= 0) transition = 0.1 * bw;
    double rate = fs;
    // Stage 1: coarse integer decimation down to about 16x the bandwidth (cheap, wide transition).
    const auto d1 = static_cast<std::size_t>(std::max(1.0, std::floor(fs / std::max(16.0 * bw, outRate * 2.0))));
    if (d1 >= 2) {
        const double pass = 0.5 * bw / fs;
        const double stop = 1.0 / static_cast<double>(d1) - pass;
        m_coarse = std::make_unique<FirFilter>(designLowpassAuto((pass + stop) / 2.0, stop - pass, atten), d1, true);
        rate /= static_cast<double>(d1);
    }
    // Stage 2: the channel filter, decimating to just above the output rate.
    const auto d2 = static_cast<std::size_t>(std::max(1.0, std::floor(rate / outRate)));
    if (bw < 0.98 * rate) {
        const double cutoff = (0.5 * bw + 0.5 * transition) / rate;
        const double tw = std::max(transition / rate, 1e-5);
        m_channel = std::make_unique<FirFilter>(designLowpassAuto(std::min(cutoff, 0.49), tw, atten, 1 << 18), d2, true);
    } else if (d2 >= 2) {
        m_channel = std::make_unique<FirFilter>(designLowpassAuto(0.45 / static_cast<double>(d2), 0.1 / static_cast<double>(d2), atten), d2, true);
    }
    rate /= static_cast<double>(m_channel ? d2 : 1);
    // Stage 3: exact rate.
    if (std::abs(rate - outRate) > 1e-9 * outRate) {
        std::uint64_t up = 1, down = 1;
        Resampler::factors(rate, outRate, up, down);
        m_resampler = std::make_unique<Resampler>(up, down, std::min(0.95, std::max(0.5, bw / outRate)), atten);
        rate = rate * static_cast<double>(up) / static_cast<double>(down);
    }
    m_outRate = rate;
}

ChannelExtractor::~ChannelExtractor() = default;

void ChannelExtractor::stage2(const cf* in, std::size_t n, std::vector<cf>& out) {
    if (m_channel) {
        m_tmp2.clear();
        m_channel->process(in, n, m_tmp2);
        in = m_tmp2.data();
        n = m_tmp2.size();
    }
    if (m_resampler) {
        m_resampler->process(in, n, out);
    } else {
        out.insert(out.end(), in, in + n);
    }
}

void ChannelExtractor::process(const cf* in, std::size_t n, std::vector<cf>& out) {
    m_shifted.assign(in, in + n);
    if (m_shift != 0.0) {
        Nco nco(m_shift, m_phase);
        nco.mix(m_shifted.data(), n);
        m_phase = nco.phase();
    }
    if (m_coarse) {
        m_tmp1.clear();
        m_coarse->process(m_shifted.data(), n, m_tmp1);
        stage2(m_tmp1.data(), m_tmp1.size(), out);
    } else {
        stage2(m_shifted.data(), n, out);
    }
}

void ChannelExtractor::flush(std::vector<cf>& out) {
    if (m_coarse) {
        m_tmp1.clear();
        m_coarse->flush(m_tmp1);
        stage2(m_tmp1.data(), m_tmp1.size(), out);
    }
    if (m_channel) {
        m_tmp2.clear();
        m_channel->flush(m_tmp2);
        if (m_resampler) m_resampler->process(m_tmp2.data(), m_tmp2.size(), out);
        else out.insert(out.end(), m_tmp2.begin(), m_tmp2.end());
    }
    if (m_resampler) m_resampler->flush(out);
}

} // namespace sd

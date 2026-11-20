// SPDX-License-Identifier: GPL-3.0-or-later
#include "dsp/Demod.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace sd {

std::vector<std::string> modulationNames() {
    return {"BPSK", "QPSK", "8PSK", "16QAM", "32QAM (cross)", "64QAM", "2-ASK (antipodal PAM)", "4-ASK (PAM4)", "OOK"};
}

std::size_t Constellation::nearest(cf s) const {
    std::size_t best = 0;
    float bestD = std::numeric_limits<float>::max();
    for (std::size_t i = 0; i < points.size(); ++i) {
        const cf d = s - points[i];
        const float dd = d.real() * d.real() + d.imag() * d.imag();
        if (dd < bestD) {
            bestD = dd;
            best = i;
        }
    }
    return best;
}

namespace {

std::uint32_t gray(std::uint32_t v) {
    return v ^ (v >> 1);
}

void normalize(Constellation& c) {
    double p = 0.0;
    for (cf v : c.points) p += std::norm(v);
    p /= static_cast<double>(c.points.size());
    const float s = static_cast<float>(1.0 / std::sqrt(p));
    for (cf& v : c.points) v *= s;
}

/// Square QAM with Gray coding on each axis.
Constellation squareQam(int bitsPerAxis, const char* name) {
    Constellation c;
    c.name = name;
    c.bitsPerSymbol = static_cast<unsigned>(2 * bitsPerAxis);
    c.phaseSymmetry = 4;
    const int m = 1 << bitsPerAxis;
    for (int i = 0; i < m; ++i) {
        for (int q = 0; q < m; ++q) {
            const float x = static_cast<float>(2 * i - (m - 1));
            const float y = static_cast<float>(2 * q - (m - 1));
            c.points.emplace_back(x, y);
            c.labels.push_back((gray(static_cast<std::uint32_t>(i)) << bitsPerAxis) | gray(static_cast<std::uint32_t>(q)));
        }
    }
    normalize(c);
    return c;
}

} // namespace

Constellation makeConstellation(Modulation m) {
    Constellation c;
    switch (m) {
    case Modulation::BPSK:
        c = {"BPSK", {cf(-1, 0), cf(1, 0)}, {0, 1}, 1, 2};
        break;
    case Modulation::QPSK: {
        // Gray: 00 at 45 deg, 01 at 135, 11 at 225, 10 at 315 (I bit = sign of Q? conventional mapping below)
        const float a = static_cast<float>(1.0 / std::sqrt(2.0));
        c = {"QPSK", {cf(a, a), cf(-a, a), cf(-a, -a), cf(a, -a)}, {0, 1, 3, 2}, 2, 4};
        break;
    }
    case Modulation::PSK8: {
        c.name = "8PSK";
        c.bitsPerSymbol = 3;
        c.phaseSymmetry = 8;
        for (std::uint32_t k = 0; k < 8; ++k) {
            const double a = kTwoPi * k / 8.0;
            c.points.emplace_back(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
            c.labels.push_back(gray(k));
        }
        break;
    }
    case Modulation::QAM16: c = squareQam(2, "16QAM"); break;
    case Modulation::QAM64: c = squareQam(3, "64QAM"); break;
    case Modulation::QAM32: {
        // Cross 32QAM: 6x6 grid without the corners, labels in raster order (not Gray).
        c.name = "32QAM";
        c.bitsPerSymbol = 5;
        c.phaseSymmetry = 4;
        std::uint32_t label = 0;
        for (int i = 0; i < 6; ++i) {
            for (int q = 0; q < 6; ++q) {
                const bool corner = (i == 0 || i == 5) && (q == 0 || q == 5);
                if (corner) continue;
                c.points.emplace_back(static_cast<float>(2 * i - 5), static_cast<float>(2 * q - 5));
                c.labels.push_back(label++);
            }
        }
        normalize(c);
        break;
    }
    case Modulation::ASK2:
        c = {"2-ASK", {cf(-1, 0), cf(1, 0)}, {0, 1}, 1, 2};
        break;
    case Modulation::ASK4:
        c = {"4-ASK", {cf(-3, 0), cf(-1, 0), cf(1, 0), cf(3, 0)}, {0, 1, 3, 2}, 2, 2};
        normalize(c);
        break;
    case Modulation::OOK:
        c = {"OOK", {cf(0, 0), cf(1, 0)}, {0, 1}, 1, 1};
        break;
    }
    return c;
}

cf interpolateCubic(const cf* x, double t) {
    const auto i = static_cast<std::ptrdiff_t>(std::floor(t));
    const float mu = static_cast<float>(t - static_cast<double>(i));
    const float cm1 = -mu * (mu - 1.0f) * (mu - 2.0f) / 6.0f;
    const float c0 = (mu + 1.0f) * (mu - 1.0f) * (mu - 2.0f) / 2.0f;
    const float c1 = -(mu + 1.0f) * mu * (mu - 2.0f) / 2.0f;
    const float c2 = (mu + 1.0f) * mu * (mu - 1.0f) / 6.0f;
    return x[i - 1] * cm1 + x[i] * c0 + x[i + 1] * c1 + x[i + 2] * c2;
}

// ---- SymbolSync -----------------------------------------------------------------------------------

namespace {
void loopGains(double bn, double zeta, double kd, double& kp, double& ki) {
    const double theta = bn / (zeta + 1.0 / (4.0 * zeta));
    const double d = 1.0 + 2.0 * zeta * theta + theta * theta;
    kp = 4.0 * zeta * theta / d / kd;
    ki = 4.0 * theta * theta / d / kd;
}
} // namespace

SymbolSync::SymbolSync(double sps, double bw, double zeta, double maxDev)
    : m_sps(std::max(sps, 1.0)), m_maxDev(maxDev * std::max(sps, 1.0)), m_t(2.0) {
    // Gardner TED gain for unit-power band-limited signals is roughly 2 per symbol of timing error;
    // the correction is applied in samples, so scale by sps.
    loopGains(bw, zeta, 2.0, m_kp, m_ki);
    m_kp *= m_sps;
    m_ki *= m_sps;
}

void SymbolSync::process(const cf* in, std::size_t n, std::vector<cf>& out) {
    m_buf.insert(m_buf.end(), in, in + n);
    const double half = 0.5;
    while (true) {
        const double period = m_sps + m_integrator;
        const double tSym = m_t;
        const double tMid = m_t - period * half;
        if (tMid < 1.0) {
            // Not enough history for the first mid sample: skip ahead by one symbol.
            m_t += period;
            continue;
        }
        if (static_cast<std::size_t>(std::floor(tSym)) + 2 >= m_buf.size()) {
            break;
        }
        const cf sym = interpolateCubic(m_buf.data(), tSym);
        const cf mid = interpolateCubic(m_buf.data(), tMid);
        const cf diff = m_prev - sym;
        const double e = std::clamp(static_cast<double>(mid.real() * diff.real() + mid.imag() * diff.imag()), -1.0, 1.0);
        m_integrator = std::clamp(m_integrator + m_ki * e, -m_maxDev, m_maxDev);
        const double adjust = std::clamp(m_kp * e, -0.25 * m_sps, 0.25 * m_sps);
        out.push_back(sym);
        if (m_times) m_times->push_back(static_cast<double>(m_bufStart) + tSym);
        m_prev = sym;
        m_t += m_sps + m_integrator + adjust;
    }
    // Keep a few samples before the next mid point.
    const double keepFrom = m_t - (m_sps + std::abs(m_integrator)) * half - 3.0;
    if (keepFrom > 8.0) {
        const auto drop = static_cast<std::size_t>(std::min<double>(std::floor(keepFrom), static_cast<double>(m_buf.size())));
        m_buf.erase(m_buf.begin(), m_buf.begin() + static_cast<std::ptrdiff_t>(drop));
        m_t -= static_cast<double>(drop);
        m_bufStart += drop;
    }
}

// ---- CarrierSync ----------------------------------------------------------------------------------

CarrierSync::CarrierSync(const Constellation& c, double bw, double zeta) : m_c(c) {
    loopGains(bw, zeta, 1.0, m_kp, m_ki);
}

cf CarrierSync::process(cf s) {
    const cf rot(static_cast<float>(std::cos(-m_phase)), static_cast<float>(std::sin(-m_phase)));
    const cf y = s * rot;
    const cf d = m_c.points[m_c.nearest(y)];
    double e = 0.0;
    if (std::norm(d) > 1e-6f) {
        e = std::arg(y * std::conj(d));
        // Weight by amplitude so noise-dominated small symbols count less.
        e *= std::min(1.0, static_cast<double>(std::abs(y)));
    }
    m_freq += m_ki * e;
    m_freq = std::clamp(m_freq, -0.5, 0.5);
    m_phase += m_freq + m_kp * e;
    m_phase = std::remainder(m_phase, kTwoPi);
    return y;
}

// ---- Agc ------------------------------------------------------------------------------------------

void Agc::process(cf* x, std::size_t n) {
    if (n == 0) return;
    if (m_power < 0) {
        double p = 0.0;
        const std::size_t m = std::min<std::size_t>(n, 4096);
        for (std::size_t i = 0; i < m; ++i) p += std::norm(x[i]);
        m_power = std::max(p / static_cast<double>(m), 1e-20);
    }
    for (std::size_t i = 0; i < n; ++i) {
        m_power += m_rate * (std::norm(x[i]) - m_power);
        m_gain = std::sqrt(m_target / std::max(m_power, 1e-20));
        x[i] *= static_cast<float>(m_gain);
    }
}

void instantaneousFrequency(const cf* x, std::size_t n, double fs, cf& prev, std::vector<float>& out) {
    const double k = fs / kTwoPi;
    for (std::size_t i = 0; i < n; ++i) {
        const cf p = x[i] * std::conj(prev);
        out.push_back(static_cast<float>(std::atan2(p.imag(), p.real()) * k));
        prev = x[i];
    }
}

std::vector<double> kMeans1d(const std::vector<float>& values, int k, int iterations) {
    std::vector<double> centers(static_cast<std::size_t>(k), 0.0);
    if (values.empty() || k <= 0) return centers;
    std::vector<float> sorted = values;
    std::sort(sorted.begin(), sorted.end());
    // Initialize at quantiles.
    for (int i = 0; i < k; ++i) {
        centers[static_cast<std::size_t>(i)] = sorted[std::min(sorted.size() - 1, static_cast<std::size_t>((i + 0.5) / k * sorted.size()))];
    }
    std::vector<double> sum(centers.size());
    std::vector<std::size_t> cnt(centers.size());
    for (int it = 0; it < iterations; ++it) {
        std::fill(sum.begin(), sum.end(), 0.0);
        std::fill(cnt.begin(), cnt.end(), 0);
        for (float v : values) {
            std::size_t best = 0;
            for (std::size_t c = 1; c < centers.size(); ++c) {
                if (std::abs(v - centers[c]) < std::abs(v - centers[best])) best = c;
            }
            sum[best] += v;
            ++cnt[best];
        }
        for (std::size_t c = 0; c < centers.size(); ++c) {
            if (cnt[c]) centers[c] = sum[c] / static_cast<double>(cnt[c]);
        }
    }
    std::sort(centers.begin(), centers.end());
    return centers;
}

Cumulants cumulants(const std::vector<cf>& s) {
    Cumulants c;
    if (s.empty()) return c;
    cd m20(0, 0), m40(0, 0);
    double m21 = 0.0, m42 = 0.0;
    for (cf v : s) {
        const cd x(v);
        const cd x2 = x * x;
        m20 += x2;
        m40 += x2 * x2;
        const double a2 = std::norm(x);
        m21 += a2;
        m42 += a2 * a2;
    }
    const double n = static_cast<double>(s.size());
    m20 /= n;
    m40 /= n;
    m21 /= n;
    m42 /= n;
    const cd c40 = m40 - 3.0 * m20 * m20;
    const double c42 = m42 - std::norm(m20) - 2.0 * m21 * m21;
    const double p2 = m21 * m21;
    c.c40 = p2 > 0 ? std::abs(c40) / p2 : 0.0;
    c.c42 = p2 > 0 ? c42 / p2 : 0.0;
    return c;
}

} // namespace sd

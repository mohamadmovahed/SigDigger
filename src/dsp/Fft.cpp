// SPDX-License-Identifier: GPL-3.0-or-later
#include "dsp/Fft.h"

#include <cmath>
#include <cstring>

namespace sd {

namespace {
inline cf mul(cf a, cf b) {
    // Plain complex multiply without the NaN/Inf handling of std::complex (much faster without -ffast-math).
    return cf(a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real());
}
} // namespace

std::size_t Fft::nextPowerOfTwo(std::size_t n) {
    std::size_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

Fft::Fft(std::size_t n) : m_n(n) {
    if (n == 0) {
        return;
    }
    if (isPowerOfTwo(n)) {
        m_twiddle.resize(n / 2);
        for (std::size_t k = 0; k < n / 2; ++k) {
            const double a = -kTwoPi * static_cast<double>(k) / static_cast<double>(n);
            m_twiddle[k] = cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
        }
        unsigned bits = 0;
        while ((std::size_t{1} << bits) < n) ++bits;
        m_bitrev.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            std::uint32_t r = 0;
            for (unsigned b = 0; b < bits; ++b) {
                if (i & (std::size_t{1} << b)) r |= 1u << (bits - 1 - b);
            }
            m_bitrev[i] = r;
        }
        return;
    }
    // Bluestein: x[n] e^{-j pi n^2/N} convolved with e^{+j pi n^2/N}.
    const std::size_t m = nextPowerOfTwo(2 * n - 1);
    m_inner = std::make_unique<Fft>(m);
    m_chirp.resize(n);
    for (std::size_t k = 0; k < n; ++k) {
        // n^2 mod 2N keeps the angle accurate for large n.
        const std::uint64_t k2 = (static_cast<std::uint64_t>(k) * k) % (2 * n);
        const double a = -kPi * static_cast<double>(k2) / static_cast<double>(n);
        m_chirp[k] = cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
    }
    std::vector<cf> b(m, cf(0, 0));
    b[0] = std::conj(m_chirp[0]);
    for (std::size_t k = 1; k < n; ++k) {
        b[k] = std::conj(m_chirp[k]);
        b[m - k] = std::conj(m_chirp[k]);
    }
    m_chirpFft.resize(m);
    m_inner->forward(b.data(), m_chirpFft.data());
}

Fft::~Fft() = default;

void Fft::radix2(cf* d, bool inverse) const {
    const std::size_t n = m_n;
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t j = m_bitrev[i];
        if (j > i) std::swap(d[i], d[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const std::size_t half = len / 2;
        const std::size_t step = n / len;
        for (std::size_t i = 0; i < n; i += len) {
            for (std::size_t k = 0; k < half; ++k) {
                cf w = m_twiddle[k * step];
                if (inverse) w = cf(w.real(), -w.imag());
                const cf t = mul(w, d[i + k + half]);
                const cf u = d[i + k];
                d[i + k] = cf(u.real() + t.real(), u.imag() + t.imag());
                d[i + k + half] = cf(u.real() - t.real(), u.imag() - t.imag());
            }
        }
    }
}

void Fft::bluestein(const cf* in, cf* out, bool inverse) const {
    const std::size_t n = m_n;
    const std::size_t m = m_inner->size();
    std::vector<cf> a(m, cf(0, 0));
    for (std::size_t k = 0; k < n; ++k) {
        cf x = in[k];
        if (inverse) x = std::conj(x);
        a[k] = mul(x, m_chirp[k]);
    }
    m_inner->forward(a.data(), a.data());
    for (std::size_t k = 0; k < m; ++k) {
        a[k] = mul(a[k], m_chirpFft[k]);
    }
    m_inner->inverse(a.data(), a.data());
    const float scale = 1.0f / static_cast<float>(m);
    for (std::size_t k = 0; k < n; ++k) {
        cf y = mul(a[k], m_chirp[k]) * scale;
        out[k] = inverse ? std::conj(y) : y;
    }
}

void Fft::forward(const cf* in, cf* out) const {
    if (m_n == 0) return;
    if (m_inner) {
        bluestein(in, out, false);
        return;
    }
    if (in != out) std::memcpy(out, in, m_n * sizeof(cf));
    radix2(out, false);
}

void Fft::inverse(const cf* in, cf* out) const {
    if (m_n == 0) return;
    if (m_inner) {
        bluestein(in, out, true);
        return;
    }
    if (in != out) std::memcpy(out, in, m_n * sizeof(cf));
    radix2(out, true);
}

} // namespace sd

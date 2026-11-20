// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/Types.h"

#include <cstddef>
#include <memory>
#include <vector>

namespace sd {

/// Complex FFT of any size: iterative radix-2 for powers of two, Bluestein (chirp-z through a power-of-two FFT)
/// otherwise. A plan is immutable after construction, so one Fft can be used from several threads at once.
class Fft {
public:
    explicit Fft(std::size_t n);
    ~Fft();
    Fft(const Fft&) = delete;
    Fft& operator=(const Fft&) = delete;

    std::size_t size() const { return m_n; }

    /// X[k] = sum x[n] e^{-j 2 pi k n / N}. `in` and `out` may be the same buffer.
    void forward(const cf* in, cf* out) const;
    /// x[n] = sum X[k] e^{+j 2 pi k n / N} (not divided by N).
    void inverse(const cf* in, cf* out) const;

    static bool isPowerOfTwo(std::size_t n) { return n && (n & (n - 1)) == 0; }
    static std::size_t nextPowerOfTwo(std::size_t n);

private:
    void radix2(cf* data, bool inverse) const;
    void bluestein(const cf* in, cf* out, bool inverse) const;

    std::size_t m_n;
    std::vector<cf> m_twiddle;           // e^{-j 2 pi k / N}, k < N/2 (radix-2 only)
    std::vector<std::uint32_t> m_bitrev; // radix-2 only
    // Bluestein
    std::unique_ptr<Fft> m_inner;
    std::vector<cf> m_chirp;     // e^{-j pi n^2 / N}
    std::vector<cf> m_chirpFft;  // FFT of the conjugate chirp, zero padded
};

/// Moves the zero-frequency bin to the middle: out[i] = in[(i + N/2) % N] (out != in).
template <typename T>
void fftShift(const T* in, T* out, std::size_t n) {
    const std::size_t h = n / 2;
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = in[(i + n - h) % n];
    }
}

} // namespace sd

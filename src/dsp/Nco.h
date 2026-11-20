// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/Types.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace sd {

/// Numerically controlled oscillator: multiplies samples by e^{j 2 pi f n} (f normalized to the sample rate).
/// The phase is kept in double precision so long signals do not drift.
class Nco {
public:
    explicit Nco(double frequency = 0.0, double phase = 0.0) : m_freq(frequency), m_phase(phase) {}

    void setFrequency(double f) { m_freq = f; }
    double frequency() const { return m_freq; }
    double phase() const { return m_phase; }

    /// Shifts `data` in place by the NCO frequency.
    void mix(cf* data, std::size_t n) {
        // Recompute the oscillator exactly every block of 1024 samples, rotate in between.
        std::size_t i = 0;
        while (i < n) {
            const std::size_t m = std::min<std::size_t>(1024, n - i);
            cd osc(std::cos(m_phase), std::sin(m_phase));
            const cd step(std::cos(kTwoPi * m_freq), std::sin(kTwoPi * m_freq));
            for (std::size_t k = 0; k < m; ++k) {
                const cd y = cd(data[i + k]) * osc;
                data[i + k] = cf(static_cast<float>(y.real()), static_cast<float>(y.imag()));
                osc *= step;
            }
            m_phase = std::fmod(m_phase + kTwoPi * m_freq * static_cast<double>(m), kTwoPi);
            i += m;
        }
    }

private:
    double m_freq;
    double m_phase;
};

} // namespace sd

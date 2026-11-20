// SPDX-License-Identifier: GPL-3.0-or-later
#include "dsp/Window.h"

#include "core/Types.h"

#include <algorithm>
#include <cmath>

namespace sd {

std::vector<std::string> windowNames() {
    return {"Rectangular", "Hann", "Hamming", "Blackman", "Blackman-Harris", "Flat top", "Kaiser"};
}

double besselI0(double x) {
    double sum = 1.0;
    double term = 1.0;
    const double q = x * x / 4.0;
    for (int k = 1; k < 200; ++k) {
        term *= q / (static_cast<double>(k) * k);
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

std::vector<float> makeWindow(WindowType type, std::size_t n, bool periodic, double beta) {
    std::vector<float> w(n, 1.0f);
    if (n <= 1) {
        return w;
    }
    const double m = periodic ? static_cast<double>(n) : static_cast<double>(n - 1);
    auto cosSum = [&](std::initializer_list<double> a) {
        for (std::size_t i = 0; i < n; ++i) {
            const double x = kTwoPi * static_cast<double>(i) / m;
            double v = 0.0;
            int k = 0;
            for (double c : a) {
                v += (k % 2 ? -c : c) * std::cos(k * x);
                ++k;
            }
            w[i] = static_cast<float>(v);
        }
    };
    switch (type) {
    case WindowType::Rectangular: break;
    case WindowType::Hann: cosSum({0.5, 0.5}); break;
    case WindowType::Hamming: cosSum({0.54, 0.46}); break;
    case WindowType::Blackman: cosSum({0.42, 0.5, 0.08}); break;
    case WindowType::BlackmanHarris: cosSum({0.35875, 0.48829, 0.14128, 0.01168}); break;
    case WindowType::FlatTop: cosSum({0.21557895, 0.41663158, 0.277263158, 0.083578947, 0.006947368}); break;
    case WindowType::Kaiser: {
        const double denom = besselI0(beta);
        for (std::size_t i = 0; i < n; ++i) {
            const double r = 2.0 * static_cast<double>(i) / m - 1.0;
            w[i] = static_cast<float>(besselI0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / denom);
        }
        break;
    }
    }
    return w;
}

double windowEnbw(const std::vector<float>& w) {
    double s1 = 0.0;
    double s2 = 0.0;
    for (float v : w) {
        s1 += v;
        s2 += static_cast<double>(v) * v;
    }
    return s1 > 0 ? static_cast<double>(w.size()) * s2 / (s1 * s1) : 1.0;
}

} // namespace sd

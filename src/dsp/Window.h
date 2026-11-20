// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace sd {

enum class WindowType { Rectangular, Hann, Hamming, Blackman, BlackmanHarris, FlatTop, Kaiser };

/// Window names in WindowType order (for menus).
std::vector<std::string> windowNames();

/// Symmetric window of `n` points (periodic = false) or periodic (for spectral analysis, periodic = true).
std::vector<float> makeWindow(WindowType type, std::size_t n, bool periodic = true, double kaiserBeta = 8.6);

/// Equivalent noise bandwidth of a window in bins.
double windowEnbw(const std::vector<float>& w);

/// Zeroth-order modified Bessel function of the first kind.
double besselI0(double x);

} // namespace sd

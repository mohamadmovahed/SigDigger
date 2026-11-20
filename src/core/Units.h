// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace sd {

/// "433.920 MHz", "12.5 kHz", "-3.2 Hz". `digits` = significant digits after the decimal point.
std::string formatFrequency(double hz, int digits = 3);
/// "2.4 MS/s", "48 kS/s"
std::string formatRate(double samplesPerSecond);
/// "1.250 s", "12.4 ms", "830 µs", "25 ns"
std::string formatTime(double seconds, int digits = 3);
/// "1.5 M", "250 k" (no unit)
std::string formatSI(double value, int digits = 3);

/// Parses a number with an optional SI suffix and unit: "2.4M", "2400000", "2.4e6", "433.92 MHz", "250k", "12 ms",
/// "1.5 us". The unit text (Hz, S/s, s, sps, Bd) is ignored except that "m" before "s" means milli, so "12ms" =
/// 0.012. Returns false when the text is not a number.
bool parseSI(const std::string& text, double& out);

} // namespace sd

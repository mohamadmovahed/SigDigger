// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Units.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace sd {

namespace {

struct Scaled {
    double value;
    const char* prefix;
};

Scaled scale(double v) {
    const double a = std::abs(v);
    if (a >= 1e9) return {v / 1e9, "G"};
    if (a >= 1e6) return {v / 1e6, "M"};
    if (a >= 1e3) return {v / 1e3, "k"};
    return {v, ""};
}

std::string trimZeros(std::string s) {
    const auto dot = s.find('.');
    if (dot == std::string::npos) {
        return s;
    }
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

std::string fixed(double v, int digits, bool trim) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", digits, v);
    return trim ? trimZeros(buf) : std::string(buf);
}

} // namespace

std::string formatFrequency(double hz, int digits) {
    const Scaled s = scale(hz);
    return fixed(s.value, s.prefix[0] ? digits : std::min(digits, 1), true) + " " + s.prefix + "Hz";
}

std::string formatRate(double sps) {
    const Scaled s = scale(sps);
    return fixed(s.value, 4, true) + " " + s.prefix + "S/s";
}

std::string formatSI(double value, int digits) {
    const Scaled s = scale(value);
    std::string out = fixed(s.value, digits, true);
    if (s.prefix[0]) {
        out += " ";
        out += s.prefix;
    }
    return out;
}

std::string formatTime(double seconds, int digits) {
    const double a = std::abs(seconds);
    if (a == 0.0) return "0 s";
    if (a >= 1.0) return fixed(seconds, digits, true) + " s";
    if (a >= 1e-3) return fixed(seconds * 1e3, digits, true) + " ms";
    if (a >= 1e-6) return fixed(seconds * 1e6, digits, true) + " \xC2\xB5s";
    return fixed(seconds * 1e9, digits, true) + " ns";
}

bool parseSI(const std::string& text, double& out) {
    std::size_t i = 0;
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
    const char* begin = text.c_str() + i;
    char* end = nullptr;
    double v = std::strtod(begin, &end);
    if (end == begin) {
        return false;
    }
    std::string rest(end);
    std::size_t k = 0;
    while (k < rest.size() && std::isspace(static_cast<unsigned char>(rest[k]))) ++k;
    rest = rest.substr(k);
    if (!rest.empty()) {
        const char c = rest[0];
        const std::string after = rest.substr(1);
        const bool unitAfter = after.empty() || std::isalpha(static_cast<unsigned char>(after[0])) || after[0] == '/';
        switch (c) {
        case 'G': case 'g': v *= 1e9; break;
        case 'M': v *= 1e6; break;
        case 'k': case 'K': v *= 1e3; break;
        case 'm':
            // "m" alone or "ms" = milli; "mhz"/"msps" (lower case) = mega
            if (after.empty() || after == "s") v *= 1e-3;
            else v *= 1e6;
            break;
        case 'u': v *= 1e-6; break;
        case 'n': v *= 1e-9; break;
        default:
            if (static_cast<unsigned char>(c) == 0xC2 && rest.size() > 1 && static_cast<unsigned char>(rest[1]) == 0xB5) {
                v *= 1e-6; // µ
            }
            break;
        }
        (void)unitAfter;
    }
    if (!std::isfinite(v)) {
        return false;
    }
    out = v;
    return true;
}

} // namespace sd

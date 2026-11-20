// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/ColorMap.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace sd {

namespace {

struct Stop {
    float t, r, g, b;
};

QRgb interpolate(const std::vector<Stop>& stops, float t) {
    if (t <= stops.front().t) return qRgb(int(stops.front().r * 255), int(stops.front().g * 255), int(stops.front().b * 255));
    for (std::size_t i = 1; i < stops.size(); ++i) {
        if (t <= stops[i].t) {
            const Stop& a = stops[i - 1];
            const Stop& b = stops[i];
            const float u = (t - a.t) / (b.t - a.t);
            auto c = [&](float x, float y) { return std::clamp(static_cast<int>(std::lround((x + (y - x) * u) * 255.0f)), 0, 255); };
            return qRgb(c(a.r, b.r), c(a.g, b.g), c(a.b, b.b));
        }
    }
    const Stop& l = stops.back();
    return qRgb(int(l.r * 255), int(l.g * 255), int(l.b * 255));
}

// Control points sampled from the published color maps.
const std::vector<Stop> kViridis{{0.00f, 0.267f, 0.005f, 0.329f}, {0.13f, 0.283f, 0.141f, 0.458f}, {0.25f, 0.254f, 0.265f, 0.530f},
                                 {0.38f, 0.207f, 0.372f, 0.553f}, {0.50f, 0.164f, 0.471f, 0.558f}, {0.63f, 0.128f, 0.567f, 0.551f},
                                 {0.75f, 0.135f, 0.659f, 0.518f}, {0.88f, 0.478f, 0.821f, 0.318f}, {1.00f, 0.993f, 0.906f, 0.144f}};
const std::vector<Stop> kInferno{{0.00f, 0.001f, 0.000f, 0.014f}, {0.13f, 0.090f, 0.042f, 0.227f}, {0.25f, 0.258f, 0.039f, 0.406f},
                                 {0.38f, 0.416f, 0.090f, 0.433f}, {0.50f, 0.578f, 0.148f, 0.404f}, {0.63f, 0.735f, 0.216f, 0.330f},
                                 {0.75f, 0.865f, 0.317f, 0.226f}, {0.88f, 0.973f, 0.513f, 0.071f}, {1.00f, 0.988f, 0.998f, 0.645f}};
const std::vector<Stop> kMagma{{0.00f, 0.001f, 0.000f, 0.014f}, {0.13f, 0.078f, 0.054f, 0.211f}, {0.25f, 0.232f, 0.059f, 0.437f},
                               {0.38f, 0.390f, 0.100f, 0.502f}, {0.50f, 0.550f, 0.161f, 0.506f}, {0.63f, 0.716f, 0.215f, 0.475f},
                               {0.75f, 0.868f, 0.288f, 0.409f}, {0.88f, 0.987f, 0.535f, 0.382f}, {1.00f, 0.987f, 0.991f, 0.750f}};
const std::vector<Stop> kTurbo{{0.00f, 0.190f, 0.072f, 0.232f}, {0.10f, 0.275f, 0.360f, 0.820f}, {0.20f, 0.200f, 0.615f, 0.990f},
                               {0.30f, 0.090f, 0.840f, 0.820f}, {0.40f, 0.180f, 0.970f, 0.560f}, {0.50f, 0.560f, 0.995f, 0.240f},
                               {0.60f, 0.840f, 0.910f, 0.200f}, {0.70f, 0.990f, 0.720f, 0.210f}, {0.80f, 0.970f, 0.450f, 0.110f},
                               {0.90f, 0.820f, 0.200f, 0.030f}, {1.00f, 0.480f, 0.016f, 0.010f}};
const std::vector<Stop> kClassic{{0.00f, 0.0f, 0.0f, 0.05f}, {0.25f, 0.0f, 0.0f, 0.6f}, {0.45f, 0.0f, 0.7f, 0.9f},
                                 {0.65f, 0.9f, 0.95f, 0.1f}, {0.85f, 1.0f, 0.3f, 0.0f}, {1.00f, 1.0f, 1.0f, 1.0f}};
const std::vector<Stop> kGray{{0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}};

} // namespace

ColorMap::ColorMap(ColorMapType type) : m_type(type) {
    const std::vector<Stop>* stops = &kTurbo;
    switch (type) {
    case ColorMapType::Turbo: stops = &kTurbo; break;
    case ColorMapType::Viridis: stops = &kViridis; break;
    case ColorMapType::Inferno: stops = &kInferno; break;
    case ColorMapType::Magma: stops = &kMagma; break;
    case ColorMapType::Classic: stops = &kClassic; break;
    case ColorMapType::Grayscale: stops = &kGray; break;
    }
    for (int i = 0; i < 256; ++i) {
        m_lut[static_cast<std::size_t>(i)] = interpolate(*stops, static_cast<float>(i) / 255.0f);
    }
}

QStringList ColorMap::names() {
    return {QStringLiteral("Turbo"), QStringLiteral("Viridis"), QStringLiteral("Inferno"), QStringLiteral("Magma"),
            QStringLiteral("Classic SDR"), QStringLiteral("Grayscale")};
}

} // namespace sd

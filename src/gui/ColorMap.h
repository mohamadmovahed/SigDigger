// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QColor>
#include <QStringList>

#include <array>

namespace sd {

enum class ColorMapType { Turbo, Viridis, Inferno, Magma, Classic, Grayscale };

/// 256-entry color lookup table (ARGB32) for spectrograms.
class ColorMap {
public:
    explicit ColorMap(ColorMapType type = ColorMapType::Turbo);
    QRgb color(float t) const { // t in 0..1
        const int i = t <= 0.0f ? 0 : t >= 1.0f ? 255 : static_cast<int>(t * 255.0f);
        return m_lut[static_cast<std::size_t>(i)];
    }
    const std::array<QRgb, 256>& table() const { return m_lut; }
    ColorMapType type() const { return m_type; }

    static QStringList names();

private:
    ColorMapType m_type;
    std::array<QRgb, 256> m_lut{};
};

} // namespace sd

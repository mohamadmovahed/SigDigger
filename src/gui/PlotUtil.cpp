// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/PlotUtil.h"

#include "gui/Theme.h"

#include <algorithm>
#include <cmath>

namespace sd {

std::vector<double> niceTicks(double lo, double hi, int count) {
    std::vector<double> ticks;
    if (!(hi > lo) || count < 1 || !std::isfinite(lo) || !std::isfinite(hi)) return ticks;
    const double raw = (hi - lo) / count;
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    double step = mag;
    for (double m : {1.0, 2.0, 2.5, 5.0, 10.0}) {
        if (m * mag >= raw) {
            step = m * mag;
            break;
        }
    }
    const double first = std::ceil(lo / step) * step;
    for (double v = first; v <= hi + step * 1e-9 && ticks.size() < 200; v += step) {
        ticks.push_back(std::abs(v) < step * 1e-9 ? 0.0 : v);
    }
    return ticks;
}

namespace {
QString scaled(double v, double step, double unit, const char* suffix) {
    const double s = std::abs(step / unit);
    int decimals = 0;
    if (s > 0 && s < 1) decimals = static_cast<int>(std::ceil(-std::log10(s) - 1e-9));
    decimals = std::clamp(decimals, 0, 9);
    return QString::number(v / unit, 'f', decimals) + QString::fromUtf8(suffix);
}
} // namespace

QString frequencyLabel(double hz, double step) {
    const double a = std::max(std::abs(hz), std::abs(step));
    if (a >= 1e9) return scaled(hz, step, 1e9, " GHz");
    if (a >= 1e6) return scaled(hz, step, 1e6, " MHz");
    if (a >= 1e3) return scaled(hz, step, 1e3, " kHz");
    return scaled(hz, step, 1.0, " Hz");
}

QString timeLabel(double s, double step) {
    const double st = std::abs(step);
    if (std::abs(s) >= 1.0 || st >= 0.1) return scaled(s, step, 1.0, " s");
    if (st >= 1e-4) return scaled(s, step, 1e-3, " ms");
    if (st >= 1e-7) return scaled(s, step, 1e-6, " \xC2\xB5s");
    return scaled(s, step, 1e-9, " ns");
}

PlotColors plotColors() {
    PlotColors c;
    const bool dark = isDarkTheme();
    const QColor accent = accentColor();
    c.background = dark ? QColor("#101114") : QColor("#fbfbfc");
    c.grid = dark ? QColor(255, 255, 255, 28) : QColor(0, 0, 0, 26);
    c.axisText = dark ? QColor("#a9aeb6") : QColor("#59616b");
    c.trace = accent;
    c.trace2 = dark ? QColor("#f5a524") : QColor("#d9480f");
    c.traceFaint = dark ? QColor(255, 255, 255, 70) : QColor(0, 0, 0, 60);
    c.selection = QColor(accent.red(), accent.green(), accent.blue(), 45);
    c.selectionEdge = accent;
    c.band = dark ? QColor(255, 211, 77, 50) : QColor(230, 160, 0, 45);
    c.cursor = dark ? QColor(255, 255, 255, 120) : QColor(0, 0, 0, 110);
    c.annotation = dark ? QColor("#4ade80") : QColor("#15803d");
    c.marker = dark ? QColor("#ff6b6b") : QColor("#c92a2a");
    return c;
}

} // namespace sd

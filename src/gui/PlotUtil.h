// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QColor>
#include <QString>

#include <vector>

class QPainter;
class QRect;

namespace sd {

/// "Nice" tick positions (1, 2, 5 x 10^n steps) covering [lo, hi] with about `count` ticks.
std::vector<double> niceTicks(double lo, double hi, int count);

/// Tick labels: frequency (Hz with prefix, relative to `step` for precision), time (s), dB.
QString frequencyLabel(double hz, double step);
QString timeLabel(double seconds, double step);

/// Theme-dependent colors for plots.
struct PlotColors {
    QColor background;
    QColor grid;
    QColor axisText;
    QColor trace;
    QColor trace2;
    QColor traceFaint;
    QColor selection;
    QColor selectionEdge;
    QColor band;
    QColor cursor;
    QColor annotation;
    QColor marker;
};
PlotColors plotColors();

} // namespace sd

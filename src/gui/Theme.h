// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QColor>
#include <QIcon>
#include <QString>

namespace sd {

enum class ThemeMode { System, Light, Dark };

/// Applies the Fusion style with SigDigger's light or dark palette and stylesheet to the whole application.
void applyTheme(ThemeMode mode);
ThemeMode currentThemeMode();
bool isDarkTheme();
QColor accentColor();

/// Line icon drawn in the current text color (accent when checked), sharp at any size.
/// Names: open, save, zoom-in, zoom-out, zoom-fit, tools, close, copy, select, hand, spectrum, waterfall,
/// spectrogram, time, constellation, bitdigger, report, info, measure, annotation, levels, recipe, goto, play, pause, rewind,
/// step-back, step-forward.
QIcon lineIcon(const QString& name);

/// The application icon (waterfall with a waveform and a search lens).
QIcon appIcon();
/// Paints the application icon into `rect`.
void paintAppIcon(class QPainter& p, const QRectF& rect);

} // namespace sd

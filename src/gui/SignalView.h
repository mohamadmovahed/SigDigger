// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/SignalModel.h"

#include <QWidget>

class QSplitter;

namespace sd {

class OverviewBar;
class SpectrogramView;
class SpectrumView;
class TimeView;

/// The views of one signal tab, stacked and synchronized through one SignalModel: spectrum on top, then the
/// spectrogram (time to the right) or waterfall (time downwards), then the time-domain plot, and the overview
/// bar showing (and moving) the visible part of the whole signal.
class SignalView : public QWidget {
    Q_OBJECT
public:
    enum class Layout { Spectrogram, Waterfall };

    explicit SignalView(SignalModel* model, QWidget* parent = nullptr);

    SignalModel* model() const { return m_model; }
    SpectrogramView* spectrogram() const { return m_spectrogram; }
    SpectrumView* spectrum() const { return m_spectrum; }
    TimeView* timeView() const { return m_time; }
    OverviewBar* overview() const { return m_overview; }

    void setLayoutMode(Layout l);
    Layout layoutMode() const { return m_layout; }
    void setSpectrumVisible(bool on);
    void setTimeVisible(bool on);
    QByteArray splitterState() const;
    void restoreSplitterState(const QByteArray& s);

signals:
    void contextMenuRequested(const QPoint& globalPos);
    void hoverText(const QString& text);

private:
    SignalModel* m_model;
    QSplitter* m_splitter;
    SpectrumView* m_spectrum;
    SpectrogramView* m_spectrogram;
    TimeView* m_time;
    OverviewBar* m_overview;
    Layout m_layout = Layout::Spectrogram;
};

} // namespace sd

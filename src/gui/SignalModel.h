// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/SignalSource.h"
#include "core/Types.h"
#include "dsp/Window.h"
#include "gui/ColorMap.h"

#include <QObject>

#include <memory>
#include <vector>

namespace sd {

/// What the time view plots.
enum class TimeMode { IQ, Magnitude, Phase, Frequency };

/// Shared state of one signal tab: the signal, what part of it is visible (time and frequency), the selection
/// (time range and frequency band), the cursor, display settings and annotations. All views of a tab show and
/// edit this one model, so they stay in sync.
class SignalModel : public QObject {
    Q_OBJECT
public:
    SignalModel(std::shared_ptr<const SignalSource> source, SignalInfo info, QObject* parent = nullptr);

    const std::shared_ptr<const SignalSource>& source() const { return m_source; }
    const SignalInfo& info() const { return m_info; }
    void setInfo(const SignalInfo& info);
    std::uint64_t sampleCount() const { return m_source ? m_source->sampleCount() : 0; }
    double sampleRate() const { return m_info.sampleRate; }
    double seconds(double samples) const { return samples / m_info.sampleRate; }

    // ---- visible time range (in samples, fractional) ----
    double viewStart() const { return m_viewStart; }
    double viewLength() const { return m_viewLength; }
    double viewEnd() const { return m_viewStart + m_viewLength; }
    void setView(double start, double length);
    void zoomTime(double factor, double anchorSample);
    void panTime(double samples);
    void fitTime();

    // ---- visible frequency range (baseband Hz) ----
    double freqLow() const { return m_freqLow; }
    double freqHigh() const { return m_freqHigh; }
    double nyquistLow() const { return m_info.complex ? -m_info.sampleRate / 2 : 0.0; }
    double nyquistHigh() const { return m_info.sampleRate / 2; }
    void setFreqView(double lo, double hi);
    void zoomFreq(double factor, double anchorHz);
    void fitFreq();

    // ---- selection ----
    bool hasSelection() const { return m_selEnd > m_selStart; }
    SamplePos selectionStart() const { return m_selStart; }
    SamplePos selectionEnd() const { return m_selEnd; }
    void setSelection(SamplePos start, SamplePos end);
    void clearSelection();
    bool hasBand() const { return m_bandHigh > m_bandLow; }
    double bandLow() const { return m_bandLow; }
    double bandHigh() const { return m_bandHigh; }
    void setBand(double lo, double hi);
    void clearBand();
    /// Number of equal parts the selection is divided into by the period cursors (0 = off). The rate
    /// periods / duration is shown as a symbol-rate measurement.
    int periods() const { return m_periods; }
    void setPeriods(int n);
    /// Symbol rate from the period cursors (0 when off or nothing selected).
    double cursorRate() const;

    // ---- cursor ----
    bool hasCursor() const { return m_hasCursor; }
    double cursorSample() const { return m_cursorSample; }
    double cursorFrequency() const { return m_cursorFreq; }
    bool cursorHasFrequency() const { return m_cursorHasFreq; }
    void setCursor(double sample, double freq, bool hasFreq);
    void clearCursor();

    // ---- display ----
    std::size_t fftSize() const { return m_fftSize; }
    void setFftSize(std::size_t n);
    WindowType window() const { return m_window; }
    void setWindow(WindowType w);
    float dbMin() const { return m_dbMin; }
    float dbMax() const { return m_dbMax; }
    void setLevels(float lo, float hi);
    bool autoLevels() const { return m_autoLevels; }
    void setAutoLevels(bool on);
    /// Called by the spectrogram with levels measured from what it shows (used while autoLevels is on).
    void suggestLevels(float lo, float hi);
    const ColorMap& colorMap() const { return m_colorMap; }
    void setColorMap(ColorMapType t);
    TimeMode timeMode() const { return m_timeMode; }
    void setTimeMode(TimeMode m);
    /// Hand tool: left drag in the views moves through the signal (time, and frequency in the spectrum and
    /// spectrogram) instead of selecting.
    bool handTool() const { return m_handTool; }
    void setHandTool(bool on);

    // ---- annotations ----
    const std::vector<Annotation>& annotations() const { return m_annotations; }
    void setAnnotations(std::vector<Annotation> a);
    void addAnnotations(const std::vector<Annotation>& a);
    void removeAnnotation(std::size_t index);
    void updateAnnotation(std::size_t index, const Annotation& a);
    int highlightedAnnotation() const { return m_highlight; }
    void setHighlightedAnnotation(int index);

    /// Points shown in the constellation panel instead of the selection (e.g. recovered symbols).
    const std::vector<cf>& constellation() const { return m_constellation; }
    void setConstellation(std::vector<cf> points);

signals:
    void viewChanged();
    void freqViewChanged();
    void selectionChanged();
    void cursorChanged();
    void displayChanged();     ///< FFT size, window, levels, color map, time mode
    void annotationsChanged();
    void infoChanged();
    void constellationChanged();
    void handToolChanged(bool on);

private:
    std::shared_ptr<const SignalSource> m_source;
    SignalInfo m_info;
    double m_viewStart = 0.0;
    double m_viewLength = 1.0;
    double m_freqLow = 0.0;
    double m_freqHigh = 0.0;
    SamplePos m_selStart = 0;
    SamplePos m_selEnd = 0;
    double m_bandLow = 0.0;
    double m_bandHigh = 0.0;
    int m_periods = 0;
    bool m_hasCursor = false;
    bool m_cursorHasFreq = false;
    double m_cursorSample = 0.0;
    double m_cursorFreq = 0.0;
    std::size_t m_fftSize = 1024;
    WindowType m_window = WindowType::BlackmanHarris;
    float m_dbMin = -110.0f;
    float m_dbMax = -10.0f;
    bool m_autoLevels = true;
    ColorMap m_colorMap;
    TimeMode m_timeMode = TimeMode::IQ;
    bool m_handTool = false;
    std::vector<Annotation> m_annotations;
    int m_highlight = -1;
    std::vector<cf> m_constellation;
};

} // namespace sd

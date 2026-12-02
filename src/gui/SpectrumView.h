// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "dsp/Spectrum.h"
#include "gui/BackgroundWorker.h"
#include "gui/SignalModel.h"

#include <QWidget>

#include <memory>

class QToolButton;

namespace sd {

/// How the spectrum is drawn (shared by all tabs; set in the spectrum's settings popup or View > Spectrum).
struct SpectrumSettings {
    bool average = true;       ///< Welch average of the shown range
    bool maxHold = true;       ///< largest value of each bin over the FFTs of the range
    bool minHold = false;      ///< smallest value of each bin
    bool persistentHold = false; ///< max / min hold keep their extremes across updates (playback) until reset
    double averaging = 0.0;    ///< 0..0.99: share of the previous spectrum kept at each update (exponential averaging)
    bool autoRange = true;     ///< vertical axis from the data
    double rangeLow = -120.0;  ///< dB, when not automatic
    double rangeHigh = 0.0;

    bool operator==(const SpectrumSettings&) const = default;
};

/// Power spectrum (Welch average, max and min hold) of the selected time range, or of the visible range when
/// nothing is selected. Shares the frequency axis with the waterfall. Drag = select a band; wheel = zoom
/// frequency; middle drag (or the hand tool) = pan; double click = clear the band. Over the dB axis: drag to move
/// it, wheel to zoom it, double click for automatic. The button in the corner opens the settings.
class SpectrumView : public QWidget {
    Q_OBJECT
public:
    explicit SpectrumView(SignalModel* model, QWidget* parent = nullptr);
    ~SpectrumView() override;

    QRect plotRect() const;
    /// Renders shown so far (tests).
    int resultCount() const { return m_results; }
    bool renderBusy() const { return m_pending || m_inFlight || m_worker->busy(); }
    const Psd* psd() const { return m_psd.get(); }
    void setSettings(const SpectrumSettings& s);
    const SpectrumSettings& settings() const { return m_settings; }
    /// Forgets the held extremes and the averaging history.
    void resetHolds();
    /// The vertical axis as drawn (dB).
    float rangeLow() const { return m_yLo; }
    float rangeHigh() const { return m_yHi; }
    /// The traces as drawn (dB per bin, FFT-shifted), after averaging and hold.
    const std::vector<float>& averageTrace() const { return m_avg; }
    const std::vector<float>& maxTrace() const { return m_max; }
    const std::vector<float>& minTrace() const { return m_min; }
    QToolButton* settingsButton() const { return m_settingsButton; }

signals:
    void contextMenuRequested(const QPoint& globalPos);
    void hoverText(const QString& text);
    /// The user changed the settings here (popup or axis): the window applies them to every tab.
    void settingsChanged(const SpectrumSettings& s);

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;

private:
    void scheduleRender();
    void startRender();
    double xToFreq(double x) const;
    double freqToX(double f) const;
    double dbToY(double db) const;
    double yToDb(double y) const;
    void takePsd(const Psd& psd);
    void autoRange();
    void changeSettings(const SpectrumSettings& s); ///< set + emit
    void showSettingsPopup();

    SignalModel* m_model;
    std::unique_ptr<BackgroundWorker> m_worker;
    std::shared_ptr<Psd> m_psd;
    double m_psdRate = 1.0;
    float m_yLo = -120.0f;
    float m_yHi = 0.0f;
    bool m_pending = false;
    int m_generation = 0;
    // One render at a time: while one runs, new requests only mark the view dirty; when the result arrives it is
    // shown and, if dirty, the next render starts. (Cancelling a running render on every request starves the
    // view during playback: no render would ever finish.)
    bool m_inFlight = false;
    int m_results = 0;
    bool m_dirty = false;
    void renderDone();
    SpectrumSettings m_settings;
    std::vector<float> m_avg, m_max, m_min; ///< drawn traces (dB)
    QToolButton* m_settingsButton = nullptr;
    float m_pressYLo = 0, m_pressYHi = 0;
    QString m_source; ///< "selection" / "view"
    enum class Drag { None, Band, Pan, Axis };
    Drag m_drag = Drag::None;
    QPointF m_pressPos;
    double m_pressFreq = 0;
    double m_pressFreqLow = 0;
};

} // namespace sd

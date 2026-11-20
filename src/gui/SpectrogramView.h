// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/BackgroundWorker.h"
#include "gui/SignalModel.h"

#include <QImage>
#include <QWidget>

#include <memory>
#include <vector>

namespace sd {

/// Margins shared by all plots of a tab so their axes line up.
inline constexpr int kPlotLeftMargin = 72;
inline constexpr int kPlotRightMargin = 10;

/// Spectrogram (time along x, frequency up) or waterfall (frequency along x, time downwards). Renders the
/// visible part of the signal in the background, one FFT (or an average of a few) per pixel column.
///
/// Mouse: drag = select a time range; Shift+drag = select a time range and a frequency band (box);
/// Ctrl+drag or drag on the frequency axis = select a band only; middle drag = pan; wheel = zoom time;
/// Ctrl+wheel = zoom frequency; Shift+wheel = scroll in time; double click = clear the selection.
class SpectrogramView : public QWidget {
    Q_OBJECT
public:
    explicit SpectrogramView(SignalModel* model, QWidget* parent = nullptr);
    ~SpectrogramView() override;

    void setOrientation(Qt::Orientation o);
    Qt::Orientation orientation() const { return m_orientation; }
    QRect plotRect() const;
    /// True while a render is queued or running (tests wait for it).
    bool renderBusy() const { return m_pending || m_inFlight || m_worker->busy(); }
    const QImage& image() const { return m_image; }
    /// Samples per pixel column along the time axis (playback steps are rounded to it).
    double columnSamples() const { return m_model->viewLength() / std::max(1, timeLength()); }
    /// Renders the view as it will be when its window starts at `viewStart` (playback draws ahead): when the model
    /// moves there, the finished picture is shown at once.
    void prefetch(double viewStart);
    /// Columns the last render copied from the one before (tests).
    int lastReusedColumns() const { return m_rendered ? m_rendered->reused : 0; }

signals:
    void contextMenuRequested(const QPoint& globalPos);
    void hoverText(const QString& text);

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    struct Rendered {
        std::vector<float> db; // nTime * nFreq, time-major
        int nTime = 0;
        int nFreq = 0;
        double viewStart = 0, viewLength = 1, freqLow = 0, freqHigh = 1;
        float lo = 0, hi = 0;
        std::size_t fftSize = 0;
        WindowType window = WindowType::Hann;
        double sampleRate = 0;
        const SignalSource* source = nullptr;
        int reused = 0; // columns copied from the previous render (playback / scrolling)
        bool prefetch = false;
        Qt::Orientation orientation = Qt::Horizontal;
    };

    void scheduleRender();
    void startRender();
    void launch(double viewStart, bool prefetch);
    bool usePrefetched();
    void onRendered(std::shared_ptr<Rendered> r);
    void recolor();

    bool horizontal() const { return m_orientation == Qt::Horizontal; }
    int timeLength() const;
    int freqLength() const;
    QPointF toWidget(double sample, double freq) const;
    double sampleAt(const QPointF& p) const;
    double freqAt(const QPointF& p) const;
    bool inFreqAxis(const QPointF& p) const;
    void drawAxes(QPainter& p);
    void drawOverlays(QPainter& p);

    SignalModel* m_model;
    Qt::Orientation m_orientation = Qt::Horizontal;
    std::unique_ptr<BackgroundWorker> m_worker;
    std::shared_ptr<Rendered> m_rendered;
    std::shared_ptr<Rendered> m_prefetched;
    bool m_prefetchWanted = false;
    double m_prefetchStart = 0.0;
    QImage m_image;
    bool m_pending = false;
    int m_generation = 0;
    // One render at a time: while one runs, new requests only mark the view dirty; when the result arrives it is
    // shown and, if dirty, the next render starts. (Cancelling a running render on every request starves the
    // view during playback: no render would ever finish.)
    bool m_inFlight = false;
    bool m_dirty = false;
    void renderDone();

    enum class Drag { None, Time, Box, Band, Pan };
    Drag m_drag = Drag::None;
    QPointF m_pressPos;
    double m_pressSample = 0;
    double m_pressFreq = 0;
    double m_pressViewStart = 0;
    double m_pressFreqLow = 0;
    bool m_moved = false;
};

} // namespace sd

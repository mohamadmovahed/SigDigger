// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/BackgroundWorker.h"
#include "gui/SignalModel.h"

#include <QWidget>

#include <memory>
#include <vector>

namespace sd {

/// Time-domain plot of the visible range: I and Q, magnitude, phase or instantaneous frequency. Zoomed out it
/// draws the min/max envelope per pixel column; zoomed in, the samples. Same mouse use as the spectrogram
/// (drag = select time, wheel = zoom, middle drag = pan, double click = clear).
class TimeView : public QWidget {
    Q_OBJECT
public:
    explicit TimeView(SignalModel* model, QWidget* parent = nullptr);
    ~TimeView() override;

    QRect plotRect() const;
    /// Renders shown so far (tests).
    int resultCount() const { return m_results; }
    /// Renders the plot for a window starting at `viewStart` ahead of time (see SpectrogramView::prefetch).
    void prefetch(double viewStart);
    /// Envelope columns the last render copied from the one before (tests).
    int lastReusedColumns() const { return m_data ? m_data->reused : 0; }
    bool renderBusy() const { return m_pending || m_inFlight || m_worker->busy(); }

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
    struct Data {
        TimeMode mode = TimeMode::IQ;
        int traces = 1;
        bool envelope = false;          // per-column min/max
        double viewStart = 0, viewLength = 1;
        std::vector<std::vector<float>> mn, mx; // envelope: [trace][column]
        std::vector<std::vector<float>> v;      // samples: [trace][i]
        SamplePos first = 0;            // samples: index of v[..][0]
        float lo = -1, hi = 1;
        const SignalSource* source = nullptr;
        double sampleRate = 0;
        int reused = 0;                 // envelope columns copied from the previous render
        bool prefetch = false;
        int width = 0;
    };

    void scheduleRender();
    void startRender();
    void launch(double viewStart, bool prefetch);
    bool usePrefetched();
    double xToSample(double x) const;
    double sampleToX(double s) const;
    double valueToY(double v) const;

    SignalModel* m_model;
    std::unique_ptr<BackgroundWorker> m_worker;
    std::shared_ptr<Data> m_data;
    std::shared_ptr<Data> m_prefetched;
    bool m_prefetchWanted = false;
    double m_prefetchStart = 0.0;
    bool m_pending = false;
    int m_generation = 0;
    // One render at a time: while one runs, new requests only mark the view dirty; when the result arrives it is
    // shown and, if dirty, the next render starts. (Cancelling a running render on every request starves the
    // view during playback: no render would ever finish.)
    bool m_inFlight = false;
    int m_results = 0;
    bool m_dirty = false;
    void renderDone();
    enum class Drag { None, Time, Pan };
    Drag m_drag = Drag::None;
    QPointF m_pressPos;
    double m_pressSample = 0;
    double m_pressViewStart = 0;
    bool m_moved = false;
};

} // namespace sd

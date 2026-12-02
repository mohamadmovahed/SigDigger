// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/BackgroundWorker.h"
#include "gui/SignalModel.h"

#include <QWidget>

#include <memory>
#include <vector>

class QTimer;

namespace sd {

/// The whole signal at a glance, under the views: its power over time, with the visible part highlighted (and
/// the selection, annotations and cursor marked). Shows which part of the signal the views show and moves them:
/// drag the highlighted window, click elsewhere to jump there, wheel to step, double click to show everything.
class OverviewBar : public QWidget {
    Q_OBJECT
public:
    explicit OverviewBar(SignalModel* model, QWidget* parent = nullptr);
    ~OverviewBar() override;

    QSize sizeHint() const override;
    /// Columns of the power envelope computed so far (tests).
    std::size_t envelopeColumns() const { return m_power.size(); }
    bool busy() const { return m_worker->busy(); }
    /// The rectangle of the visible window in widget coordinates.
    QRectF windowRect() const;

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;

private:
    void computeEnvelope();
    QRect barRect() const;
    double xToSample(double x) const;
    double sampleToX(double s) const;

    SignalModel* m_model;
    std::unique_ptr<BackgroundWorker> m_worker;
    std::vector<float> m_power;    ///< mean power (dB) per column of the whole signal
    std::vector<float> m_peak;     ///< peak power (dB) per column
    std::uint64_t m_envelopeCount = 0; ///< sample count the envelope was computed for
    QTimer* m_refresh;             ///< recomputes when the signal grows (live tabs)
    bool m_dragging = false;
    double m_grabOffset = 0.0;     ///< samples between the press point and the window start
};

} // namespace sd

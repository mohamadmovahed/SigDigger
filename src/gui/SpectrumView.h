// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "dsp/Spectrum.h"
#include "gui/BackgroundWorker.h"
#include "gui/SignalModel.h"

#include <QWidget>

#include <memory>

namespace sd {

/// Power spectrum (Welch average and max hold) of the selected time range, or of the visible range when nothing
/// is selected. Shares the frequency axis with the waterfall. Drag = select a band; wheel = zoom frequency;
/// middle drag = pan; double click = clear the band.
class SpectrumView : public QWidget {
    Q_OBJECT
public:
    explicit SpectrumView(SignalModel* model, QWidget* parent = nullptr);
    ~SpectrumView() override;

    QRect plotRect() const;
    bool renderBusy() const { return m_pending || m_worker->busy(); }
    const Psd* psd() const { return m_psd.get(); }
    void setShowMaxHold(bool on);
    bool showMaxHold() const { return m_maxHold; }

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

private:
    void scheduleRender();
    void startRender();
    double xToFreq(double x) const;
    double freqToX(double f) const;
    double dbToY(double db) const;

    SignalModel* m_model;
    std::unique_ptr<BackgroundWorker> m_worker;
    std::shared_ptr<Psd> m_psd;
    double m_psdRate = 1.0;
    float m_yLo = -120.0f;
    float m_yHi = 0.0f;
    bool m_pending = false;
    int m_generation = 0;
    bool m_maxHold = true;
    QString m_source; ///< "selection" / "view"
    enum class Drag { None, Band, Pan };
    Drag m_drag = Drag::None;
    QPointF m_pressPos;
    double m_pressFreq = 0;
    double m_pressFreqLow = 0;
};

} // namespace sd

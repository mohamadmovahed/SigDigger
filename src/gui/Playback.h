// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/SignalModel.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>

#include <functional>

class QTimer;

namespace sd {

/// Plays a signal: moves the visible time window forward at a chosen speed (a multiple of real time), like the
/// play button of a recording viewer. The window length is the model's view length. Steps are rounded to whole
/// spectrogram columns (see setQuantum) so the spectrogram only computes the new columns.
class PlaybackController : public QObject {
    Q_OBJECT
public:
    explicit PlaybackController(QObject* parent = nullptr);

    void setModel(SignalModel* model);
    SignalModel* model() const { return m_model; }

    bool isPlaying() const { return m_playing; }
    /// Speed as a multiple of real time (1 = the window moves by one second of signal per second).
    double speed() const { return m_speed; }
    void setSpeed(double x);
    /// Best effort ("Max"): ignore the speed and move as fast as the views (and the DVB-S2 decoder, see
    /// setBusyCheck) can draw, one step of bestEffortStep() x the window at a time. No part of the signal is
    /// skipped; how fast that is depends on the computer, not on real time.
    bool bestEffort() const { return m_bestEffort; }
    void setBestEffort(bool on);
    /// Step of best-effort playback as a fraction of the window (default 1/8: smooth, every sample shown).
    double bestEffortStep() const { return m_bestEffortStep; }
    void setBestEffortStep(double fraction) { m_bestEffortStep = fraction > 0 ? (fraction < 1 ? fraction : 1.0) : 0.125; }
    bool loop() const { return m_loop; }
    void setLoop(bool on) { m_loop = on; }
    /// Samples per step unit (a spectrogram column); 0 = no rounding.
    void setQuantum(std::function<double()> quantum) { m_quantum = std::move(quantum); }
    /// True while the views are still drawing the last step. Playback then waits, so the views never fall behind
    /// (no undrawn areas); if they cannot keep up with the speed, playback runs slower.
    void setBusyCheck(std::function<bool()> busy) { m_busy = std::move(busy); }
    /// Asks the views to draw the window starting at a sample ahead of time; playback moves there once they are
    /// ready (not busy), so each step shows a finished picture.
    void setPrefetch(std::function<void(double)> prefetch) { m_prefetch = std::move(prefetch); }
    /// Largest step as a fraction of the window (bounds the part the views have to draw new each step).
    void setMaxStepFraction(double f) { m_maxStep = f; }
    /// Speed actually reached over the last second (a multiple of real time; 0 when paused).
    double actualSpeed() const { return m_actual; }
    /// Frames per second of the animation.
    void setFrameRate(int fps);

    /// Sets the window length in seconds (keeps the window's start).
    void setWindowSeconds(double seconds);
    /// Advances the window by `samples` (the same rounding and end handling as playback). Returns false at the end.
    bool advance(double samples);
    /// Where advance(samples) would move the window start (false at the end without loop). Updates the step
    /// rounding carry like advance().
    bool nextStart(double samples, double& start);

public slots:
    void play();
    void pause();
    void toggle();
    void rewind();
    void stepForward();
    void stepBack();

signals:
    void playingChanged(bool playing);
    /// The speed actually reached changed (about once a second while playing).
    void actualSpeedChanged(double speed);

private:
    void tick();

    QPointer<SignalModel> m_model;
    QTimer* m_timer;
    QElapsedTimer m_clock;
    bool m_playing = false;
    double m_speed = 1.0;
    bool m_bestEffort = false;
    double m_bestEffortStep = 0.125;
    int m_interval = 33;
    bool m_loop = false;
    double m_carry = 0.0; ///< fraction of a step not applied yet
    std::function<double()> m_quantum;
    std::function<bool()> m_busy;
    std::function<void(double)> m_prefetch;
    bool m_hasNext = false;  ///< m_next is being drawn ahead
    double m_next = 0.0;
    double m_maxStep = 1.0;
    double m_due = 0.0;      ///< samples the clock asked for but not moved yet
    double m_actual = 0.0;
    double m_movedSinceReport = 0.0;
    QElapsedTimer m_reportClock;
};

} // namespace sd

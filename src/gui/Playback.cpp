// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/Playback.h"

#include <QTimer>

#include <algorithm>
#include <cmath>

namespace sd {

PlaybackController::PlaybackController(QObject* parent) : QObject(parent), m_timer(new QTimer(this)) {
    m_timer->setTimerType(Qt::PreciseTimer);
    m_timer->setInterval(33);
    connect(m_timer, &QTimer::timeout, this, &PlaybackController::tick);
}

void PlaybackController::setModel(SignalModel* model) {
    if (model == m_model) return;
    pause();
    m_model = model;
}

void PlaybackController::setSpeed(double x) {
    m_speed = std::clamp(x, 1e-6, 1e9);
}

void PlaybackController::setBestEffort(bool on) {
    m_bestEffort = on;
    m_due = 0.0;
    // Best effort checks often whether the views are ready, so a step follows as soon as they are.
    m_timer->setInterval(on ? 5 : m_interval);
}

void PlaybackController::setFrameRate(int fps) {
    m_interval = std::max(1, 1000 / std::clamp(fps, 1, 240));
    if (!m_bestEffort) m_timer->setInterval(m_interval);
}

void PlaybackController::setWindowSeconds(double seconds) {
    if (!m_model || seconds <= 0) return;
    m_model->setView(m_model->viewStart(), seconds * m_model->sampleRate());
}

bool PlaybackController::nextStart(double samples, double& start) {
    if (!m_model) return false;
    const double count = static_cast<double>(m_model->sampleCount());
    const double len = m_model->viewLength();
    const double last = std::max(0.0, count - len);
    double step = samples + m_carry;
    const double q = m_quantum ? m_quantum() : 0.0;
    if (q > 0 && std::isfinite(q)) {
        const double whole = std::floor(step / q) * q; // whole columns only; the rest carries over
        m_carry = step - whole;
        step = whole;
    } else {
        m_carry = 0.0;
    }
    start = m_model->viewStart();
    if (step == 0.0) return true;
    if (step > 0 && start >= last - 0.5) {
        if (!m_loop) return false;
        m_carry = 0.0;
        start = 0.0; // wrap around
        return true;
    }
    start = std::clamp(start + step, 0.0, last);
    return true;
}

bool PlaybackController::advance(double samples) {
    double start = 0.0;
    if (!nextStart(samples, start)) return false;
    m_model->setView(start, m_model->viewLength());
    return true;
}

void PlaybackController::play() {
    if (!m_model || m_playing) return;
    if (!m_loop && m_model->viewEnd() >= static_cast<double>(m_model->sampleCount()) - 0.5) {
        m_model->setView(0.0, m_model->viewLength()); // at the end: start over
    }
    m_playing = true;
    m_carry = 0.0;
    m_due = 0.0;
    m_hasNext = false;
    m_movedSinceReport = 0.0;
    m_reportClock.start();
    m_clock.start();
    m_timer->start();
    emit playingChanged(true);
}

void PlaybackController::pause() {
    if (!m_playing) return;
    m_playing = false;
    m_timer->stop();
    m_actual = 0.0;
    emit playingChanged(false);
    emit actualSpeedChanged(0.0);
}

void PlaybackController::toggle() {
    if (m_playing) pause();
    else play();
}

void PlaybackController::rewind() {
    if (!m_model) return;
    m_carry = 0.0;
    m_hasNext = false;
    m_model->setView(0.0, m_model->viewLength());
}

void PlaybackController::stepForward() {
    if (!m_model) return;
    m_carry = 0.0;
    m_hasNext = false;
    const double len = m_model->viewLength();
    m_model->setView(m_model->viewStart() + len, len);
}

void PlaybackController::stepBack() {
    if (!m_model) return;
    m_carry = 0.0;
    m_hasNext = false;
    const double len = m_model->viewLength();
    m_model->setView(m_model->viewStart() - len, len);
}

void PlaybackController::tick() {
    if (!m_model) {
        pause();
        return;
    }
    const double dt = std::min(static_cast<double>(m_clock.restart()) / 1000.0, 0.25);
    const double len = m_model->viewLength();
    // What real time asks for, but never more than a fraction of the window per step.
    if (m_bestEffort) {
        m_due = m_bestEffortStep * len; // a fixed step whenever the views are ready
    } else {
        m_due = std::min(m_due + dt * m_speed * m_model->sampleRate(), m_maxStep * len);
    }
    // While the views are drawing (the current or the next step), wait. What exceeds one step is dropped, so
    // playback runs slower than asked instead of the views falling behind.
    if (!(m_busy && m_busy())) {
        const double before = m_model->viewStart();
        if (m_prefetch) {
            if (m_hasNext) {
                // The next step is drawn: show it (the views use the finished pictures at once).
                m_hasNext = false;
                m_model->setView(m_next, len);
                m_movedSinceReport += std::abs(m_model->viewStart() - before);
            }
            double next = 0.0;
            const double step = m_due;
            m_due = 0.0;
            if (!nextStart(step, next)) {
                pause();
                return;
            }
            if (next != m_model->viewStart()) {
                m_next = next;
                m_hasNext = true;
                m_prefetch(next);
            }
        } else {
            const double step = m_due;
            m_due = 0.0;
            if (!advance(step)) {
                pause();
                return;
            }
            m_movedSinceReport += std::abs(m_model->viewStart() - before);
        }
    }
    if (m_reportClock.elapsed() >= 1000) {
        const double seconds = static_cast<double>(m_reportClock.restart()) / 1000.0;
        m_actual = m_movedSinceReport / m_model->sampleRate() / seconds;
        m_movedSinceReport = 0.0;
        emit actualSpeedChanged(m_actual);
    }
}
} // namespace sd

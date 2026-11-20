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

void PlaybackController::setFrameRate(int fps) {
    m_timer->setInterval(std::max(1, 1000 / std::clamp(fps, 1, 240)));
}

void PlaybackController::setWindowSeconds(double seconds) {
    if (!m_model || seconds <= 0) return;
    m_model->setView(m_model->viewStart(), seconds * m_model->sampleRate());
}

bool PlaybackController::advance(double samples) {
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
    if (step == 0.0) return true;
    double start = m_model->viewStart() + step;
    if (step > 0 && m_model->viewStart() >= last - 0.5) {
        if (!m_loop) return false;
        start = 0.0; // wrap around
        m_carry = 0.0;
    } else if (start > last) {
        start = last;
    } else if (start < 0) {
        start = 0;
    }
    m_model->setView(start, len);
    return true;
}

void PlaybackController::play() {
    if (!m_model || m_playing) return;
    if (!m_loop && m_model->viewEnd() >= static_cast<double>(m_model->sampleCount()) - 0.5) {
        m_model->setView(0.0, m_model->viewLength()); // at the end: start over
    }
    m_playing = true;
    m_carry = 0.0;
    m_clock.start();
    m_timer->start();
    emit playingChanged(true);
}

void PlaybackController::pause() {
    if (!m_playing) return;
    m_playing = false;
    m_timer->stop();
    emit playingChanged(false);
}

void PlaybackController::toggle() {
    if (m_playing) pause();
    else play();
}

void PlaybackController::rewind() {
    if (!m_model) return;
    m_carry = 0.0;
    m_model->setView(0.0, m_model->viewLength());
}

void PlaybackController::stepForward() {
    if (!m_model) return;
    m_carry = 0.0;
    const double len = m_model->viewLength();
    m_model->setView(m_model->viewStart() + len, len);
}

void PlaybackController::stepBack() {
    if (!m_model) return;
    m_carry = 0.0;
    const double len = m_model->viewLength();
    m_model->setView(m_model->viewStart() - len, len);
}

void PlaybackController::tick() {
    if (!m_model) {
        pause();
        return;
    }
    // Real elapsed time, so a slow frame does not slow the playback down.
    const double dt = std::min(static_cast<double>(m_clock.restart()) / 1000.0, 0.25);
    if (!advance(dt * m_speed * m_model->sampleRate())) pause();
}

} // namespace sd

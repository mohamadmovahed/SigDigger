// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/Dvbs2Monitor.h"

#include <QTimer>

#include <algorithm>

namespace sd {

namespace {
constexpr std::size_t kBlock = 1 << 16;
}

Dvbs2Monitor::Dvbs2Monitor(QObject* parent) : QObject(parent), m_timer(new QTimer(this)) {
    m_timer->setInterval(100);
    connect(m_timer, &QTimer::timeout, this, &Dvbs2Monitor::poll);
    m_thread = std::thread([this] { loop(); });
}

Dvbs2Monitor::~Dvbs2Monitor() {
    {
        std::lock_guard lock(m_mutex);
        m_quit = true;
    }
    m_cv.notify_all();
    m_thread.join();
}

void Dvbs2Monitor::setModel(SignalModel* model) {
    if (model == m_model) return;
    if (m_model) disconnect(m_model, nullptr, this, nullptr);
    m_model = model;
    if (model) {
        connect(model, &SignalModel::viewChanged, this, &Dvbs2Monitor::follow);
        connect(model, &SignalModel::infoChanged, this, [this] {
            if (m_enabled && m_model) restart(static_cast<SamplePos>(m_model->viewStart()));
        });
    }
    if (m_enabled && model) restart(static_cast<SamplePos>(model->viewStart()));
    else restart(0);
}

void Dvbs2Monitor::setEnabled(bool on) {
    if (on == m_enabled) return;
    m_enabled = on;
    if (on && m_model) {
        m_timer->start();
        restart(static_cast<SamplePos>(m_model->viewStart()));
    } else {
        m_timer->stop();
        std::lock_guard lock(m_mutex);
        m_threadTarget = m_pos.load(); // stop working
        m_target = m_threadTarget;
    }
    emit settingsChanged();
    emit updated();
}

void Dvbs2Monitor::setSettings(const Dvbs2Settings& s) {
    if (s == m_settings) return;
    m_settings = s;
    if (m_enabled && m_model) restart(static_cast<SamplePos>(m_model->viewStart()));
    emit settingsChanged();
}

void Dvbs2Monitor::setWaitForDecoder(bool on) {
    if (on == m_wait) return;
    m_wait = on;
    emit settingsChanged();
}

bool Dvbs2Monitor::busy() const {
    return m_enabled && m_model && (m_pos.load() < m_target || m_working.load());
}

Dvbs2Status Dvbs2Monitor::status() const {
    std::lock_guard lock(m_resultMutex);
    return m_status;
}

std::vector<cf> Dvbs2Monitor::constellation() const {
    std::lock_guard lock(m_resultMutex);
    return m_constellation;
}

QString Dvbs2Monitor::error() const {
    std::lock_guard lock(m_resultMutex);
    return m_error;
}

void Dvbs2Monitor::restart(SamplePos at) {
    if (!m_model) {
        std::lock_guard lock(m_mutex);
        m_source.reset();
        m_resetPending = true;
        m_resetAt = 0;
        m_threadTarget = 0;
        m_target = 0;
        m_cv.notify_all();
        return;
    }
    Dvbs2Settings s = m_settings;
    s.sampleRate = m_model->sampleRate();
    const auto end = static_cast<SamplePos>(std::min(m_model->viewEnd(), static_cast<double>(m_model->sampleCount())));
    {
        std::lock_guard lock(m_mutex);
        m_source = m_model->source();
        m_threadSettings = s;
        m_resetPending = true;
        m_resetAt = at;
        m_pos = at;
        m_threadTarget = m_enabled ? std::max(end, at) : at;
        m_target = m_threadTarget;
    }
    m_cv.notify_all();
    m_lastPolled = ~std::uint64_t{0};
}

void Dvbs2Monitor::follow() {
    if (!m_enabled || !m_model) return;
    const auto start = static_cast<SamplePos>(std::max(0.0, m_model->viewStart()));
    const auto end = static_cast<SamplePos>(std::min(m_model->viewEnd(), static_cast<double>(m_model->sampleCount())));
    const SamplePos pos = m_pos.load();
    // Continuous if the new window starts within what was asked for and does not end before what is decoded.
    const bool contiguous = start <= m_target && end + kBlock >= pos;
    if (!contiguous) {
        restart(start);
        return;
    }
    if (!m_wait && end > pos && end - pos > static_cast<SamplePos>(2.0 * m_model->viewLength()) + kBlock) {
        ++m_skips; // too far behind: catch up with the view
        restart(start);
        return;
    }
    if (end > m_target) {
        std::lock_guard lock(m_mutex);
        m_threadTarget = end;
        m_target = end;
    }
    m_cv.notify_all();
}

void Dvbs2Monitor::poll() {
    const SamplePos pos = m_pos.load();
    if (pos != m_lastPolled) {
        m_lastPolled = pos;
        emit updated();
    }
}

void Dvbs2Monitor::loop() {
    std::unique_ptr<Dvbs2Live> session;
    std::shared_ptr<const SignalSource> source;
    std::vector<cf> block(kBlock);
    bool flushed = false;
    while (true) {
        SamplePos target = 0;
        {
            std::unique_lock lock(m_mutex);
            m_working = false;
            m_cv.wait(lock, [this] { return m_quit || m_resetPending || m_pos.load() < m_threadTarget; });
            if (m_quit) return;
            m_working = true;
            if (m_resetPending) {
                m_resetPending = false;
                source = m_source;
                const Dvbs2Settings s = m_threadSettings;
                m_pos = m_resetAt;
                lock.unlock();
                session.reset();
                flushed = false;
                QString error;
                try {
                    if (source) session = std::make_unique<Dvbs2Live>(s);
                } catch (const std::exception& e) {
                    error = QString::fromStdString(e.what());
                }
                std::lock_guard r(m_resultMutex);
                m_status = Dvbs2Status{};
                m_constellation.clear();
                m_error = error;
                continue;
            }
            target = m_threadTarget;
        }
        const SamplePos pos = m_pos.load();
        if (!session || !source) {
            m_pos = target; // nothing to decode with: count as done
            continue;
        }
        const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(kBlock, target - pos));
        const std::size_t got = source->read(pos, block.data(), n);
        if (got > 0) session->process(block.data(), got);
        const SamplePos next = got > 0 ? pos + got : target;
        if (next >= source->sampleCount() && !flushed) {
            session->flush(); // the end of the signal: deliver the frames still in the decoder
            flushed = true;
        }
        Dvbs2Status st = session->status();
        std::vector<cf> c = session->constellation();
        {
            std::lock_guard r(m_resultMutex);
            m_status = std::move(st);
            if (!c.empty()) m_constellation = std::move(c);
        }
        // Only advance if no restart came in meanwhile (it set its own position).
        std::lock_guard lock(m_mutex);
        if (!m_resetPending) m_pos = next;
    }
}

} // namespace sd

// SPDX-License-Identifier: GPL-3.0-or-later
#include "gui/BackgroundWorker.h"

namespace sd {

BackgroundWorker::BackgroundWorker() : m_thread([this] { loop(); }) {}

BackgroundWorker::~BackgroundWorker() {
    {
        std::lock_guard lock(m_mutex);
        m_quit = true;
        m_hasNext = false;
        m_cancel = true;
    }
    m_cv.notify_all();
    m_thread.join();
}

void BackgroundWorker::request(Job job) {
    {
        std::lock_guard lock(m_mutex);
        m_next = std::move(job);
        m_hasNext = true;
        m_cancel = true; // stop the running job; the flag is reset before the next one starts
    }
    m_cv.notify_all();
}

void BackgroundWorker::cancel() {
    std::lock_guard lock(m_mutex);
    m_hasNext = false;
    m_next = nullptr;
    m_cancel = true;
}

bool BackgroundWorker::busy() const {
    std::lock_guard lock(m_mutex);
    return m_hasNext || m_running;
}

void BackgroundWorker::loop() {
    while (true) {
        Job job;
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait(lock, [this] { return m_quit || m_hasNext; });
            if (m_quit) return;
            job = std::move(m_next);
            m_next = nullptr;
            m_hasNext = false;
            m_cancel = false;
            m_running = true;
        }
        if (job) job(m_cancel);
        std::lock_guard lock(m_mutex);
        m_running = false;
    }
}

} // namespace sd

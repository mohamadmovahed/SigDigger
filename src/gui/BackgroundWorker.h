// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace sd {

/// One worker thread that runs the most recent job only: a new request cancels the running one (it sees
/// `cancelled` become true) and replaces any queued one. Views use it to render in the background; results are
/// posted back to the GUI thread by the job itself (QMetaObject::invokeMethod with a QPointer guard).
class BackgroundWorker {
public:
    using Job = std::function<void(const std::atomic<bool>& cancelled)>;

    BackgroundWorker();
    ~BackgroundWorker();
    BackgroundWorker(const BackgroundWorker&) = delete;
    BackgroundWorker& operator=(const BackgroundWorker&) = delete;

    void request(Job job);
    /// Cancels the running job and drops the queued one.
    void cancel();
    /// True while a job is queued or running (for tests).
    bool busy() const;

private:
    void loop();

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    Job m_next;
    bool m_hasNext = false;
    bool m_running = false;
    bool m_quit = false;
    std::atomic<bool> m_cancel{false};
    std::thread m_thread;
};

} // namespace sd

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <string>

namespace sd {

/// Shared between a running job and the UI: progress, cancellation.
class JobControl {
public:
    void cancel() { m_cancel.store(true, std::memory_order_relaxed); }
    bool cancelled() const { return m_cancel.load(std::memory_order_relaxed); }

    void setTotal(std::uint64_t total) {
        m_total.store(total, std::memory_order_relaxed);
        m_done.store(0, std::memory_order_relaxed);
    }
    void advance(std::uint64_t amount) { m_done.fetch_add(amount, std::memory_order_relaxed); }
    void setDone(std::uint64_t done) { m_done.store(done, std::memory_order_relaxed); }
    std::uint64_t total() const { return m_total.load(std::memory_order_relaxed); }
    std::uint64_t done() const { return m_done.load(std::memory_order_relaxed); }
    double fraction() const {
        const std::uint64_t t = total();
        return t ? std::min(1.0, static_cast<double>(done()) / static_cast<double>(t)) : 0.0;
    }

private:
    std::atomic<bool> m_cancel{false};
    std::atomic<std::uint64_t> m_total{0};
    std::atomic<std::uint64_t> m_done{0};
};

struct JobResult {
    bool cancelled = false;
    std::string error;
};

} // namespace sd

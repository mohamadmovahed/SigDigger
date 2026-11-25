// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "gui/SignalModel.h"
#include "tools/Dvbs2Live.h"

#include <QObject>
#include <QPointer>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

class QTimer;

namespace sd {

/// Decodes DVB-S2 / S2X in the background while a signal is viewed or played. It follows the model's visible
/// window: when the window moves on (playback, scrolling forward) only the new samples are decoded, so the
/// receiver keeps its lock; a jump (rewind, seeking) restarts it at the new place. With waitForDecoder (the
/// default) playback waits for it (see busy()); without, it skips ahead when it falls more than two windows
/// behind and counts the skip.
///
/// Threads: the decoding runs on its own thread; every public function is for the GUI thread.
class Dvbs2Monitor : public QObject {
    Q_OBJECT
public:
    explicit Dvbs2Monitor(QObject* parent = nullptr);
    ~Dvbs2Monitor() override;

    void setModel(SignalModel* model);
    SignalModel* model() const { return m_model; }
    void setEnabled(bool on);
    bool isEnabled() const { return m_enabled; }
    /// Symbol rate, carrier offset, roll-off, Gold code ... (sample rate is the model's). Restarts decoding.
    void setSettings(const Dvbs2Settings& s);
    Dvbs2Settings settings() const { return m_settings; }
    void setWaitForDecoder(bool on);
    bool waitForDecoder() const { return m_wait; }

    /// True while decoding has not reached the end of the visible window (playback waits on it when enabled and
    /// waitForDecoder is set).
    bool busy() const;
    Dvbs2Status status() const;
    std::vector<cf> constellation() const;
    /// Sample decoded up to, and the visible window end it is working towards.
    SamplePos decodedTo() const { return m_pos.load(); }
    SamplePos target() const { return m_target; }
    /// Restarts after the decoder fell too far behind (waitForDecoder off).
    std::uint64_t skips() const { return m_skips; }
    /// Problem with the settings (e.g. symbol rate too high), else empty.
    QString error() const;

signals:
    /// New state to show (about 10 times per second while decoding).
    void updated();
    /// setSettings(), setEnabled() or setWaitForDecoder() changed something (the panel shows it).
    void settingsChanged();

private:
    void follow();
    void restart(SamplePos at);
    void loop();
    void poll();

    QPointer<SignalModel> m_model;
    bool m_enabled = false;
    bool m_wait = true;
    Dvbs2Settings m_settings;
    SamplePos m_target = 0;   ///< GUI side copy of the target
    std::uint64_t m_skips = 0;
    QTimer* m_timer = nullptr;
    std::uint64_t m_lastPolled = ~std::uint64_t{0};

    // Shared with the decoding thread.
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_quit = false;
    bool m_resetPending = false;
    SamplePos m_resetAt = 0;
    std::shared_ptr<const SignalSource> m_source;
    Dvbs2Settings m_threadSettings;
    SamplePos m_threadTarget = 0;
    std::atomic<SamplePos> m_pos{0};
    std::atomic<bool> m_working{false};
    // Results, written by the decoding thread.
    mutable std::mutex m_resultMutex;
    Dvbs2Status m_status;
    std::vector<cf> m_constellation;
    QString m_error;
    std::thread m_thread;
};

} // namespace sd

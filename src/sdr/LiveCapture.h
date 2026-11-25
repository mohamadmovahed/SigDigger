// SPDX-License-Identifier: GPL-3.0-or-later
// Live capture: a thread reads an SDR into a ring buffer (the live signal) and optionally records to SigMF.
#pragma once

#include "core/SignalSource.h"
#include "sdr/SdrDevice.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace sd {

/// The samples received so far, of which the last `capacity` are kept. Positions count from the start of the
/// capture, so they never move: sampleCount() grows while receiving, and positions older than the kept history
/// read as zeros. Safe to read from any thread while one writer appends.
class LiveSignal final : public SignalSource {
public:
    LiveSignal(std::uint64_t capacity, std::string name);

    std::uint64_t sampleCount() const override { return m_count.load(std::memory_order_acquire); }
    std::string displayName() const override { return m_name; }
    std::size_t read(SamplePos pos, cf* dst, std::size_t count) const override;

    std::uint64_t capacity() const { return m_capacity; }
    /// First position still kept.
    std::uint64_t firstKept() const;

    /// Appends samples (one writer thread).
    void append(const cf* samples, std::size_t count);

private:
    std::vector<cf> m_ring;
    std::uint64_t m_capacity;
    std::string m_name;
    std::atomic<std::uint64_t> m_count{0};
    mutable std::mutex m_mutex; // held while copying, so a reader never sees half-overwritten samples
};

/// Counters of a running capture (read from any thread).
struct CaptureStats {
    std::uint64_t samples = 0;     ///< received
    std::uint64_t overflows = 0;   ///< times the device reported lost samples
    std::uint64_t recorded = 0;    ///< samples written to the recording
    std::uint64_t recordLost = 0;  ///< samples the recorder could not keep up with (overwritten in the ring)
    bool recording = false;
    bool running = false;
    std::string error;             ///< why the capture stopped, if it failed
};

/// Runs one device: start() opens the stream and a reader thread that appends to signal(); stop() ends it.
class LiveCapture {
public:
    /// `historySamples` is the ring buffer size (the part of the capture that can be viewed and analyzed).
    LiveCapture(std::unique_ptr<SdrDevice> device, std::uint64_t historySamples, std::string name);
    ~LiveCapture();
    LiveCapture(const LiveCapture&) = delete;
    LiveCapture& operator=(const LiveCapture&) = delete;

    bool start(std::string* error);
    void stop();
    bool running() const { return m_running.load(); }

    std::shared_ptr<const LiveSignal> signal() const { return m_signal; }
    SdrDevice& device() { return *m_device; }
    /// Sample rate and center frequency as received.
    SignalInfo info() const;

    bool tune(double frequency, std::string* error);
    bool setGain(double gain, bool agc, std::string* error);

    /// Starts writing everything received from now on to a SigMF recording (`path` names the base, the
    /// .sigmf-data or the .sigmf-meta file). The metadata is written when the recording stops.
    bool startRecording(const std::string& path, std::string* error);
    /// Ends the recording. Returns the path of the .sigmf-meta file (empty when nothing was recording).
    std::string stopRecording();

    CaptureStats stats() const;

private:
    void readLoop();
    void recordLoop();

    std::unique_ptr<SdrDevice> m_device;
    std::shared_ptr<LiveSignal> m_signal;
    std::thread m_reader;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stop{false};
    std::atomic<std::uint64_t> m_overflows{0};
    std::atomic<double> m_frequency{0.0};
    double m_sampleRate = 0.0;
    mutable std::mutex m_errorMutex;
    std::string m_error;

    // Recording
    std::thread m_recorder;
    std::mutex m_recordMutex;
    std::condition_variable m_recordWake;
    std::atomic<bool> m_recording{false};
    std::atomic<std::uint64_t> m_recorded{0};
    std::atomic<std::uint64_t> m_recordLost{0};
    std::uint64_t m_recordPos = 0;
    std::string m_recordBase;
    SignalInfo m_recordInfo;
};

} // namespace sd

// SPDX-License-Identifier: GPL-3.0-or-later
#include "sdr/LiveCapture.h"

#include "core/Paths.h"
#include "core/SampleFormat.h"
#include "core/SignalFile.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace sd {

// ---- LiveSignal ----------------------------------------------------------------------------------------

LiveSignal::LiveSignal(std::uint64_t capacity, std::string name)
    : m_ring(static_cast<std::size_t>(std::max<std::uint64_t>(capacity, 1))),
      m_capacity(std::max<std::uint64_t>(capacity, 1)), m_name(std::move(name)) {}

std::uint64_t LiveSignal::firstKept() const {
    const std::uint64_t n = sampleCount();
    return n > m_capacity ? n - m_capacity : 0;
}

void LiveSignal::append(const cf* samples, std::size_t count) {
    if (count > m_capacity) { // only the last `capacity` samples can be kept
        const std::size_t skip = count - static_cast<std::size_t>(m_capacity);
        samples += skip;
        count -= skip;
        m_count.fetch_add(skip, std::memory_order_acq_rel);
    }
    std::uint64_t pos = m_count.load(std::memory_order_relaxed);
    {
        std::lock_guard lock(m_mutex);
        std::size_t done = 0;
        while (done < count) {
            const auto slot = static_cast<std::size_t>((pos + done) % m_capacity);
            const std::size_t n = std::min(count - done, static_cast<std::size_t>(m_capacity) - slot);
            std::memcpy(m_ring.data() + slot, samples + done, n * sizeof(cf));
            done += n;
        }
    }
    m_count.store(pos + count, std::memory_order_release);
}

std::size_t LiveSignal::read(SamplePos pos, cf* dst, std::size_t count) const {
    std::lock_guard lock(m_mutex);
    const std::uint64_t total = m_count.load(std::memory_order_acquire);
    if (pos >= total) return 0;
    count = static_cast<std::size_t>(std::min<std::uint64_t>(count, total - pos));
    const std::uint64_t first = total > m_capacity ? total - m_capacity : 0;
    std::size_t done = 0;
    if (pos < first) { // no longer kept
        const auto gone = static_cast<std::size_t>(std::min<std::uint64_t>(count, first - pos));
        std::fill(dst, dst + gone, cf{});
        done = gone;
    }
    while (done < count) {
        const auto slot = static_cast<std::size_t>((pos + done) % m_capacity);
        const std::size_t n = std::min(count - done, static_cast<std::size_t>(m_capacity) - slot);
        std::memcpy(dst + done, m_ring.data() + slot, n * sizeof(cf));
        done += n;
    }
    return count;
}

// ---- LiveCapture ---------------------------------------------------------------------------------------

LiveCapture::LiveCapture(std::unique_ptr<SdrDevice> device, std::uint64_t historySamples, std::string name)
    : m_device(std::move(device)), m_signal(std::make_shared<LiveSignal>(historySamples, std::move(name))) {}

LiveCapture::~LiveCapture() {
    stop();
}

SignalInfo LiveCapture::info() const {
    SignalInfo i;
    i.sampleRate = m_sampleRate;
    i.centerFrequency = m_frequency.load();
    i.complex = true;
    return i;
}

bool LiveCapture::start(std::string* error) {
    if (m_running) return true;
    const SdrSettings s = m_device->settings();
    m_sampleRate = s.sampleRate;
    m_frequency = s.centerFrequency;
    if (!m_device->start(error)) return false;
    m_stop = false;
    m_running = true;
    {
        std::lock_guard lock(m_errorMutex);
        m_error.clear();
    }
    m_reader = std::thread([this] { readLoop(); });
    return true;
}

void LiveCapture::stop() {
    stopRecording();
    m_stop = true;
    if (m_reader.joinable()) m_reader.join();
    if (m_running.exchange(false)) m_device->stop();
}

void LiveCapture::readLoop() {
    // Blocks of about 10 ms (at least 4096 samples) keep the display smooth without many small reads.
    const auto block = static_cast<std::size_t>(std::clamp(m_sampleRate / 100.0, 4096.0, 1048576.0));
    std::vector<cf> buffer(block);
    std::string error;
    while (!m_stop) {
        bool overflow = false;
        const std::int64_t n = m_device->read(buffer.data(), buffer.size(), 200, overflow, &error);
        if (n < 0) {
            std::lock_guard lock(m_errorMutex);
            m_error = error.empty() ? "the device stopped" : error;
            break;
        }
        if (overflow) m_overflows.fetch_add(1);
        if (n > 0) {
            m_signal->append(buffer.data(), static_cast<std::size_t>(n));
            if (m_recording) m_recordWake.notify_one();
        }
    }
    if (m_running.exchange(false)) m_device->stop();
    m_recordWake.notify_one();
}

bool LiveCapture::tune(double frequency, std::string* error) {
    if (!m_device->tune(frequency, error)) return false;
    m_frequency = m_device->settings().centerFrequency;
    return true;
}

bool LiveCapture::setGain(double gain, bool agc, std::string* error) {
    return m_device->setGain(gain, agc, error);
}

namespace {

std::string recordingBase(std::string path) {
    for (const char* ext : {".sigmf-data", ".sigmf-meta", ".sigmf"}) {
        const std::string e = ext;
        if (path.size() > e.size() && path.compare(path.size() - e.size(), e.size(), e) == 0) {
            return path.substr(0, path.size() - e.size());
        }
    }
    return path;
}

} // namespace

bool LiveCapture::startRecording(const std::string& path, std::string* error) {
    if (m_recording) {
        if (error) *error = "already recording";
        return false;
    }
    if (!m_running) {
        if (error) *error = "the capture is not running";
        return false;
    }
    m_recordBase = recordingBase(path);
    std::FILE* f = nullptr;
#ifdef _WIN32
    f = _wfopen(toPath(m_recordBase + ".sigmf-data").c_str(), L"wb");
#else
    f = std::fopen((m_recordBase + ".sigmf-data").c_str(), "wb");
#endif
    if (!f) {
        if (error) *error = "cannot write " + m_recordBase + ".sigmf-data";
        return false;
    }
    m_recordInfo = info();
    m_recordPos = m_signal->sampleCount();
    m_recorded = 0;
    m_recordLost = 0;
    m_recording = true;
    m_recorder = std::thread([this, f] {
        std::vector<cf> chunk(1 << 18);
        std::unique_lock lock(m_recordMutex);
        for (;;) {
            const std::uint64_t end = m_signal->sampleCount();
            if (m_recordPos >= end) {
                if (!m_recording) break; // everything up to the stop is written
                m_recordWake.wait_for(lock, std::chrono::milliseconds(50));
                continue;
            }
            const std::uint64_t first = m_signal->firstKept();
            if (m_recordPos < first) { // the disk could not keep up: those samples are gone
                m_recordLost += first - m_recordPos;
                m_recordPos = first;
            }
            const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(chunk.size(), end - m_recordPos));
            lock.unlock();
            m_signal->read(m_recordPos, chunk.data(), n);
            const std::size_t written = std::fwrite(chunk.data(), sizeof(cf), n, f);
            lock.lock();
            m_recordPos += n;
            m_recorded += written;
            if (written != n) {
                std::lock_guard elock(m_errorMutex);
                m_error = "writing the recording failed (disk full?)";
                break;
            }
        }
        std::fclose(f);
    });
    return true;
}

std::string LiveCapture::stopRecording() {
    if (!m_recording) return {};
    {
        std::lock_guard lock(m_recordMutex);
        m_recording = false;
    }
    m_recordWake.notify_one();
    if (m_recorder.joinable()) m_recorder.join();
    SampleFormat format; // cf32_le
    const std::string meta = makeSigMFMeta(format, m_recordInfo, {}, "Recorded with SigDigger from " + m_device->description());
    std::ofstream out(toPath(m_recordBase + ".sigmf-meta"), std::ios::binary);
    out << meta;
    return m_recordBase + ".sigmf-meta";
}

CaptureStats LiveCapture::stats() const {
    CaptureStats s;
    s.samples = m_signal->sampleCount();
    s.overflows = m_overflows.load();
    s.recorded = m_recorded.load();
    s.recordLost = m_recordLost.load();
    s.recording = m_recording.load();
    s.running = m_running.load();
    std::lock_guard lock(m_errorMutex);
    s.error = m_error;
    return s;
}

} // namespace sd

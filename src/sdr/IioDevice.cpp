// SPDX-License-Identifier: GPL-3.0-or-later
// libiio backend for AD9361 / AD9363 / AD9364 receivers (ADALM-PLUTO, FMCOMMS2-5, ADRV9361, custom boards
// running iiod), local or over USB / the network.
#include "sdr/SdrBackends.h"

#include <iio.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <mutex>

namespace sd {

namespace {

std::string iioError(int err) {
    char buf[256] = {};
    iio_strerror(err < 0 ? -err : err, buf, sizeof buf);
    return buf;
}

class IioDevice final : public SdrDevice {
public:
    IioDevice(iio_context* ctx, std::string uri) : m_ctx(ctx), m_uri(std::move(uri)) {}
    ~IioDevice() override {
        stop();
        iio_context_destroy(m_ctx);
    }

    bool init(std::string* error) {
        m_phy = iio_context_find_device(m_ctx, "ad9361-phy");
        m_rx = iio_context_find_device(m_ctx, "cf-ad9361-lpc");
        if (!m_phy || !m_rx) {
            if (error) *error = "no AD9361-family receiver (ad9361-phy / cf-ad9361-lpc) at " + m_uri;
            return false;
        }
        m_lo = iio_device_find_channel(m_phy, "altvoltage0", true); // RX_LO
        m_rxCfg = iio_device_find_channel(m_phy, "voltage0", false);
        m_i = iio_device_find_channel(m_rx, "voltage0", false);
        m_q = iio_device_find_channel(m_rx, "voltage1", false);
        if (!m_lo || !m_rxCfg || !m_i || !m_q) {
            if (error) *error = "unexpected AD9361 driver layout at " + m_uri;
            return false;
        }
        const iio_data_format* f = iio_channel_get_data_format(m_i);
        m_scale = f && f->bits > 1 ? 1.0f / static_cast<float>(1u << (f->bits - 1)) : 1.0f / 2048.0f;
        iio_context_set_timeout(m_ctx, 2000);
        readBack();
        return true;
    }

    SdrCapabilities capabilities() const override {
        SdrCapabilities c;
        // Below about 2.08 MS/s the AD9361 needs FIR decimation filters loaded; resample in SigDigger instead.
        c.sampleRates = {{2.084e6, 61.44e6, 0.0}};
        c.frequency = {70e6, 6e9, 0.0}; // AD9363 (Pluto, stock firmware): 325 MHz - 3.8 GHz
        c.gain = {-3.0, 71.0, 1.0};
        c.bandwidths = {{200e3, 56e6, 0.0}};
        c.antennas = {"A_BALANCED", "B_BALANCED", "C_BALANCED"};
        c.hasAgc = true;
        return c;
    }

    bool configure(const SdrSettings& s, std::string* error) override {
        std::lock_guard lock(m_mutex);
        int r = 0;
        if (!s.antenna.empty()) r = writeText(m_rxCfg, "rf_port_select", s.antenna);
        if (r >= 0) r = iio_channel_attr_write_longlong(m_rxCfg, "sampling_frequency", std::llround(s.sampleRate));
        const double bw = s.bandwidth > 0 ? s.bandwidth : std::min(s.sampleRate, 56e6);
        if (r >= 0) r = iio_channel_attr_write_longlong(m_rxCfg, "rf_bandwidth", std::llround(bw));
        if (r >= 0) r = iio_channel_attr_write_longlong(m_lo, "frequency", std::llround(s.centerFrequency));
        if (r >= 0) r = applyGain(s.gain, s.agc);
        if (r < 0) {
            if (error) *error = "cannot configure the receiver: " + iioError(r);
            return false;
        }
        m_settings = s;
        readBack();
        return true;
    }

    SdrSettings settings() const override {
        std::lock_guard lock(m_mutex);
        return m_settings;
    }

    bool tune(double frequency, std::string* error) override {
        std::lock_guard lock(m_mutex);
        const int r = iio_channel_attr_write_longlong(m_lo, "frequency", std::llround(frequency));
        if (r < 0) {
            if (error) *error = "cannot tune: " + iioError(r);
            return false;
        }
        readBack();
        return true;
    }

    bool setGain(double gain, bool agc, std::string* error) override {
        std::lock_guard lock(m_mutex);
        const int r = applyGain(gain, agc);
        if (r < 0) {
            if (error) *error = "cannot set the gain: " + iioError(r);
            return false;
        }
        m_settings.gain = gain;
        m_settings.agc = agc;
        return true;
    }

    bool start(std::string* error) override {
        std::lock_guard lock(m_mutex);
        iio_channel_enable(m_i);
        iio_channel_enable(m_q);
        m_bufferSamples = static_cast<std::size_t>(std::clamp(m_settings.sampleRate / 50.0, 16384.0, 1048576.0));
        m_buffer = iio_device_create_buffer(m_rx, m_bufferSamples, false);
        if (!m_buffer) {
            if (error) *error = "cannot create the receive buffer: " + iioError(errno);
            return false;
        }
        m_pending = nullptr;
        m_pendingEnd = nullptr;
        return true;
    }

    std::int64_t read(cf* dst, std::size_t max, int, bool& overflow, std::string* error) override {
        overflow = false;
        std::lock_guard lock(m_mutex);
        if (!m_buffer) {
            if (error) *error = "the stream is not running";
            return -1;
        }
        if (m_pending == m_pendingEnd) {
            const ssize_t r = iio_buffer_refill(m_buffer);
            if (r < 0) {
                if (r == -ETIMEDOUT || r == -EAGAIN) return 0;
                if (error) *error = "read failed: " + iioError(static_cast<int>(r));
                return -1;
            }
            m_pending = static_cast<const char*>(iio_buffer_first(m_buffer, m_i));
            m_pendingEnd = static_cast<const char*>(iio_buffer_end(m_buffer));
            m_step = static_cast<std::size_t>(iio_buffer_step(m_buffer));
        }
        std::size_t n = 0;
        while (n < max && m_pending + 2 * sizeof(std::int16_t) <= m_pendingEnd) {
            std::int16_t iq[2];
            std::memcpy(iq, m_pending, sizeof iq);
            dst[n++] = cf(static_cast<float>(iq[0]) * m_scale, static_cast<float>(iq[1]) * m_scale);
            m_pending += m_step;
        }
        if (m_pending + 2 * sizeof(std::int16_t) > m_pendingEnd) m_pending = m_pendingEnd;
        return static_cast<std::int64_t>(n);
    }

    void stop() override {
        std::lock_guard lock(m_mutex);
        if (m_buffer) {
            iio_buffer_destroy(m_buffer);
            m_buffer = nullptr;
        }
        if (m_i) iio_channel_disable(m_i);
        if (m_q) iio_channel_disable(m_q);
    }

    std::string description() const override {
        const char* name = iio_context_get_attr_value(m_ctx, "hw_model");
        return std::string("IIO ") + (name ? name : "AD9361") + " (" + m_uri + ")";
    }

private:
    static int writeText(iio_channel* ch, const char* attr, const std::string& value) {
        const ssize_t r = iio_channel_attr_write(ch, attr, value.c_str());
        return r < 0 ? static_cast<int>(r) : 0;
    }

    int applyGain(double gain, bool agc) {
        int r = writeText(m_rxCfg, "gain_control_mode", agc ? "slow_attack" : "manual");
        if (r >= 0 && !agc) r = iio_channel_attr_write_double(m_rxCfg, "hardwaregain", gain);
        return r;
    }

    void readBack() {
        long long v = 0;
        if (iio_channel_attr_read_longlong(m_rxCfg, "sampling_frequency", &v) == 0) m_settings.sampleRate = static_cast<double>(v);
        if (iio_channel_attr_read_longlong(m_lo, "frequency", &v) == 0) m_settings.centerFrequency = static_cast<double>(v);
        if (iio_channel_attr_read_longlong(m_rxCfg, "rf_bandwidth", &v) == 0) m_settings.bandwidth = static_cast<double>(v);
    }

    iio_context* m_ctx;
    std::string m_uri;
    iio_device* m_phy = nullptr;
    iio_device* m_rx = nullptr;
    iio_channel* m_lo = nullptr;
    iio_channel* m_rxCfg = nullptr;
    iio_channel* m_i = nullptr;
    iio_channel* m_q = nullptr;
    iio_buffer* m_buffer = nullptr;
    std::size_t m_bufferSamples = 0;
    const char* m_pending = nullptr;
    const char* m_pendingEnd = nullptr;
    std::size_t m_step = 4;
    float m_scale = 1.0f / 2048.0f;
    mutable std::mutex m_mutex; // libiio calls from the capture and GUI threads are serialized
    SdrSettings m_settings;
};

class IioBackend final : public SdrBackend {
public:
    std::string name() const override { return "IIO"; }
    std::string argsHint() const override { return "ip:192.168.2.1  (or usb:1.2.5, local:)"; }
    std::vector<SdrDeviceInfo> enumerate() override {
        std::vector<SdrDeviceInfo> out;
        iio_scan_context* scan = iio_create_scan_context(nullptr, 0);
        if (!scan) return out;
        iio_context_info** list = nullptr;
        const ssize_t n = iio_scan_context_get_info_list(scan, &list);
        for (ssize_t i = 0; i < n; ++i) {
            const std::string uri = iio_context_info_get_uri(list[i]);
            const char* desc = iio_context_info_get_description(list[i]);
            out.push_back({name(), (desc && *desc ? std::string(desc) : uri) + " [" + uri + "]", uri});
        }
        if (list) iio_context_info_list_free(list);
        iio_scan_context_destroy(scan);
        return out;
    }
    std::unique_ptr<SdrDevice> open(const std::string& args, std::string* error) override {
        const std::string uri = args.empty() ? std::string("ip:192.168.2.1") : args;
        iio_context* ctx = iio_create_context_from_uri(uri.c_str());
        if (!ctx) {
            if (error) *error = "cannot connect to " + uri + ": " + iioError(errno);
            return nullptr;
        }
        auto dev = std::make_unique<IioDevice>(ctx, uri);
        if (!dev->init(error)) return nullptr;
        return dev;
    }
};

} // namespace

std::unique_ptr<SdrBackend> makeIioBackend() {
    return std::make_unique<IioBackend>();
}

} // namespace sd

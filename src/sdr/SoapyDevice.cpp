// SPDX-License-Identifier: GPL-3.0-or-later
// SoapySDR backend: RTL-SDR, HackRF, Airspy, SDRplay, LimeSDR, USRP, PlutoSDR, ... through their Soapy modules.
#include "sdr/SdrBackends.h"

#include <SoapySDR/Device.hpp>
#include <SoapySDR/Errors.hpp>
#include <SoapySDR/Formats.hpp>
#include <SoapySDR/Logger.hpp>

#include <algorithm>
#include <mutex>
#include <stdexcept>

namespace sd {

namespace {

std::string labelOf(const SoapySDR::Kwargs& k) {
    auto get = [&](const char* key) {
        const auto it = k.find(key);
        return it == k.end() ? std::string() : it->second;
    };
    std::string label = get("label");
    if (label.empty()) label = get("product");
    if (label.empty()) label = get("driver");
    const std::string serial = get("serial");
    if (!serial.empty() && label.find(serial) == std::string::npos) label += " (" + serial + ")";
    return label;
}

class SoapyDevice final : public SdrDevice {
public:
    explicit SoapyDevice(SoapySDR::Device* dev) : m_dev(dev) {}
    ~SoapyDevice() override {
        stop();
        SoapySDR::Device::unmake(m_dev);
    }

    SdrCapabilities capabilities() const override {
        SdrCapabilities c;
        const int ch = m_settings.channel;
        try {
            for (const auto& r : m_dev->getSampleRateRange(SOAPY_SDR_RX, ch)) c.sampleRates.push_back({r.minimum(), r.maximum(), r.step()});
            if (c.sampleRates.empty()) {
                for (double v : m_dev->listSampleRates(SOAPY_SDR_RX, ch)) c.sampleRates.push_back({v, v, 0.0});
            }
            const auto f = m_dev->getFrequencyRange(SOAPY_SDR_RX, ch);
            if (!f.empty()) c.frequency = {f.front().minimum(), f.back().maximum(), 0.0};
            const auto g = m_dev->getGainRange(SOAPY_SDR_RX, ch);
            c.gain = {g.minimum(), g.maximum(), g.step()};
            for (const auto& r : m_dev->getBandwidthRange(SOAPY_SDR_RX, ch)) c.bandwidths.push_back({r.minimum(), r.maximum(), r.step()});
            c.antennas = m_dev->listAntennas(SOAPY_SDR_RX, ch);
            c.hasAgc = m_dev->hasGainMode(SOAPY_SDR_RX, ch);
        } catch (const std::exception&) {
        }
        return c;
    }

    bool configure(const SdrSettings& s, std::string* error) override {
        try {
            const int ch = s.channel;
            if (!s.antenna.empty()) m_dev->setAntenna(SOAPY_SDR_RX, ch, s.antenna);
            m_dev->setSampleRate(SOAPY_SDR_RX, ch, s.sampleRate);
            if (s.bandwidth > 0) m_dev->setBandwidth(SOAPY_SDR_RX, ch, s.bandwidth);
            m_dev->setFrequency(SOAPY_SDR_RX, ch, s.centerFrequency);
            if (m_dev->hasGainMode(SOAPY_SDR_RX, ch)) m_dev->setGainMode(SOAPY_SDR_RX, ch, s.agc);
            if (!s.agc) m_dev->setGain(SOAPY_SDR_RX, ch, s.gain);
            std::lock_guard lock(m_mutex);
            m_settings = s;
            m_settings.sampleRate = m_dev->getSampleRate(SOAPY_SDR_RX, ch);
            m_settings.centerFrequency = m_dev->getFrequency(SOAPY_SDR_RX, ch);
            return true;
        } catch (const std::exception& e) {
            if (error) *error = e.what();
            return false;
        }
    }

    SdrSettings settings() const override {
        std::lock_guard lock(m_mutex);
        return m_settings;
    }

    bool tune(double frequency, std::string* error) override {
        try {
            m_dev->setFrequency(SOAPY_SDR_RX, m_settings.channel, frequency);
            std::lock_guard lock(m_mutex);
            m_settings.centerFrequency = m_dev->getFrequency(SOAPY_SDR_RX, m_settings.channel);
            return true;
        } catch (const std::exception& e) {
            if (error) *error = e.what();
            return false;
        }
    }

    bool setGain(double gain, bool agc, std::string* error) override {
        try {
            const int ch = m_settings.channel;
            if (m_dev->hasGainMode(SOAPY_SDR_RX, ch)) m_dev->setGainMode(SOAPY_SDR_RX, ch, agc);
            if (!agc) m_dev->setGain(SOAPY_SDR_RX, ch, gain);
            std::lock_guard lock(m_mutex);
            m_settings.gain = gain;
            m_settings.agc = agc;
            return true;
        } catch (const std::exception& e) {
            if (error) *error = e.what();
            return false;
        }
    }

    bool start(std::string* error) override {
        try {
            m_stream = m_dev->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32, {static_cast<std::size_t>(m_settings.channel)});
            const int r = m_dev->activateStream(m_stream);
            if (r != 0) {
                if (error) *error = std::string("cannot start the stream: ") + SoapySDR::errToStr(r);
                m_dev->closeStream(m_stream);
                m_stream = nullptr;
                return false;
            }
            return true;
        } catch (const std::exception& e) {
            if (error) *error = e.what();
            m_stream = nullptr;
            return false;
        }
    }

    std::int64_t read(cf* dst, std::size_t max, int timeoutMs, bool& overflow, std::string* error) override {
        overflow = false;
        if (!m_stream) {
            if (error) *error = "the stream is not running";
            return -1;
        }
        void* buffs[] = {dst};
        int flags = 0;
        long long timeNs = 0;
        const int r = m_dev->readStream(m_stream, buffs, max, flags, timeNs, static_cast<long>(timeoutMs) * 1000);
        if (r >= 0) return r;
        switch (r) {
        case SOAPY_SDR_TIMEOUT: return 0;
        case SOAPY_SDR_OVERFLOW: overflow = true; return 0;
        default:
            if (++m_errors < 10) return 0; // transient (e.g. a lost USB packet)
            if (error) *error = std::string("read failed: ") + SoapySDR::errToStr(r);
            return -1;
        }
    }

    void stop() override {
        if (!m_stream) return;
        try {
            m_dev->deactivateStream(m_stream);
            m_dev->closeStream(m_stream);
        } catch (const std::exception&) {
        }
        m_stream = nullptr;
    }

    std::string description() const override {
        try {
            return "SoapySDR " + m_dev->getDriverKey() + " " + m_dev->getHardwareKey();
        } catch (const std::exception&) {
            return "SoapySDR device";
        }
    }

private:
    SoapySDR::Device* m_dev;
    SoapySDR::Stream* m_stream = nullptr;
    mutable std::mutex m_mutex;
    SdrSettings m_settings;
    int m_errors = 0;
};

class SoapyBackend final : public SdrBackend {
public:
    SoapyBackend() { SoapySDR::setLogLevel(SOAPY_SDR_WARNING); }
    std::string name() const override { return "SoapySDR"; }
    std::string argsHint() const override { return "driver=rtlsdr  (or driver=hackrf, driver=airspy, driver=uhd, ...)"; }
    std::vector<SdrDeviceInfo> enumerate() override {
        std::vector<SdrDeviceInfo> out;
        try {
            for (const auto& k : SoapySDR::Device::enumerate()) {
                const auto driver = k.find("driver");
                if (driver != k.end() && driver->second == "audio") continue; // sound cards: not what people look for
                out.push_back({name(), labelOf(k), SoapySDR::KwargsToString(k)});
            }
        } catch (const std::exception&) {
        }
        return out;
    }
    std::unique_ptr<SdrDevice> open(const std::string& args, std::string* error) override {
        try {
            SoapySDR::Device* dev = SoapySDR::Device::make(args);
            if (!dev) {
                if (error) *error = "no device for \"" + args + "\"";
                return nullptr;
            }
            return std::make_unique<SoapyDevice>(dev);
        } catch (const std::exception& e) {
            if (error) *error = e.what();
            return nullptr;
        }
    }
};

} // namespace

std::unique_ptr<SdrBackend> makeSoapyBackend() {
    return std::make_unique<SoapyBackend>();
}

} // namespace sd

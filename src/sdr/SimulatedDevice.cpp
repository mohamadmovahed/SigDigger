// SPDX-License-Identifier: GPL-3.0-or-later
// A simulated receiver, so the live view can be tried (and tested) without hardware.
#include "sdr/SdrDevice.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <numbers>
#include <random>
#include <thread>

namespace sd {

namespace {

/// What is "on the air" (absolute frequencies), seen through the tuner.
class SimulatedDevice final : public SdrDevice {
public:
    explicit SimulatedDevice(bool realTime) : m_realTime(realTime) {}

    SdrCapabilities capabilities() const override {
        SdrCapabilities c;
        c.sampleRates = {{50e3, 50e6, 0.0}};
        c.frequency = {1e6, 6e9, 0.0};
        c.gain = {0.0, 60.0, 1.0};
        c.antennas = {"RX"};
        c.hasAgc = true;
        return c;
    }

    bool configure(const SdrSettings& s, std::string* error) override {
        if (s.sampleRate < 50e3 || s.sampleRate > 50e6) {
            if (error) *error = "the simulated receiver supports 50 kS/s to 50 MS/s";
            return false;
        }
        std::lock_guard lock(m_mutex);
        m_settings = s;
        return true;
    }
    SdrSettings settings() const override {
        std::lock_guard lock(m_mutex);
        return m_settings;
    }
    bool tune(double frequency, std::string*) override {
        std::lock_guard lock(m_mutex);
        m_settings.centerFrequency = frequency;
        return true;
    }
    bool setGain(double gain, bool agc, std::string*) override {
        std::lock_guard lock(m_mutex);
        m_settings.gain = gain;
        m_settings.agc = agc;
        return true;
    }

    bool start(std::string*) override {
        m_started = std::chrono::steady_clock::now();
        m_produced = 0;
        return true;
    }
    void stop() override {}

    std::int64_t read(cf* dst, std::size_t max, int timeoutMs, bool& overflow, std::string*) override {
        overflow = false;
        SdrSettings s;
        {
            std::lock_guard lock(m_mutex);
            s = m_settings;
        }
        std::size_t n = max;
        if (m_realTime) { // deliver samples at the sample rate: wait until they are "received"
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
            for (;;) {
                const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_started).count();
                const double due = elapsed * s.sampleRate - static_cast<double>(m_produced);
                if (due >= static_cast<double>(max)) break;
                if (std::chrono::steady_clock::now() >= deadline) {
                    n = due > 0 ? static_cast<std::size_t>(due) : 0;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        generate(dst, n, s);
        m_produced += n;
        return static_cast<std::int64_t>(n);
    }

    std::string description() const override { return "Simulated receiver"; }

private:
    struct Carrier {
        double frequency; // absolute Hz
        double level;     // amplitude
        int kind;         // 0 tone, 1 QPSK bursts, 2 FM voice-like
    };

    void generate(cf* dst, std::size_t n, const SdrSettings& s) {
        static const Carrier carriers[] = {
            {100.0e6, 0.30, 0}, {100.3e6, 0.10, 2}, {99.6e6, 0.15, 1}, {433.92e6, 0.20, 1}, {1090e6, 0.25, 1},
            {2.437e9, 0.12, 1}, {145.5e6, 0.05, 2},
        };
        const double fs = s.sampleRate;
        const double gain = std::pow(10.0, (std::clamp(s.agc ? 30.0 : s.gain, 0.0, 60.0) - 30.0) / 20.0);
        const double noise = 0.01 * gain;
        std::normal_distribution<float> gauss(0.0f, static_cast<float>(noise / std::numbers::sqrt2));
        for (std::size_t i = 0; i < n; ++i) dst[i] = cf(gauss(m_rng), gauss(m_rng));
        const double symbolRate = std::min(fs / 8.0, 250e3);
        for (std::size_t c = 0; c < std::size(carriers); ++c) {
            const Carrier& k = carriers[c];
            const double offset = k.frequency - s.centerFrequency;
            if (std::abs(offset) > fs * 0.45) continue;
            double& phase = m_phase[c];
            const double step = 2.0 * std::numbers::pi * offset / fs;
            const double a = k.level * gain;
            for (std::size_t i = 0; i < n; ++i) {
                const double t = static_cast<double>(m_produced + i) / fs;
                cf v;
                if (k.kind == 0) {
                    v = cf(1.0f, 0.0f);
                } else if (k.kind == 1) {
                    // Bursts: on for 60 % of each 100 ms; random QPSK symbols at symbolRate (no shaping).
                    if (std::fmod(t + 0.013 * static_cast<double>(c), 0.1) > 0.06) continue;
                    // Smooth (raised-cosine) transitions between symbols keep the spectrum compact.
                    const double symPos = t * symbolRate;
                    const auto sym = static_cast<std::uint64_t>(symPos);
                    if (sym != m_symbolIndex[c]) {
                        m_symbolIndex[c] = sym;
                        m_prevSymbol[c] = m_symbol[c];
                        m_symbol[c] = static_cast<int>(m_rng() & 3u);
                    }
                    const double w = 0.5 - 0.5 * std::cos(std::numbers::pi * (symPos - static_cast<double>(sym)));
                    auto point = [](int k) {
                        const double ph = std::numbers::pi / 4 + std::numbers::pi / 2 * k;
                        return cf(static_cast<float>(std::cos(ph)), static_cast<float>(std::sin(ph)));
                    };
                    v = point(m_prevSymbol[c]) * static_cast<float>(1.0 - w) + point(m_symbol[c]) * static_cast<float>(w);
                } else {
                    // FM with a 1 kHz tone, 5 kHz deviation.
                    m_fmPhase[c] += 2.0 * std::numbers::pi * 5e3 * std::sin(2.0 * std::numbers::pi * 1e3 * t) / fs;
                    v = cf(static_cast<float>(std::cos(m_fmPhase[c])), static_cast<float>(std::sin(m_fmPhase[c])));
                }
                const double p = phase + step * static_cast<double>(i);
                dst[i] += static_cast<float>(a) * v * cf(static_cast<float>(std::cos(p)), static_cast<float>(std::sin(p)));
            }
            phase = std::remainder(phase + step * static_cast<double>(n), 2.0 * std::numbers::pi);
        }
    }

    bool m_realTime;
    mutable std::mutex m_mutex;
    SdrSettings m_settings;
    std::chrono::steady_clock::time_point m_started;
    std::uint64_t m_produced = 0;
    std::mt19937 m_rng{12345};
    double m_phase[8] = {};
    double m_fmPhase[8] = {};
    std::uint64_t m_symbolIndex[8] = {};
    int m_symbol[8] = {};
    int m_prevSymbol[8] = {};
};

class SimulatedBackend final : public SdrBackend {
public:
    explicit SimulatedBackend(bool realTime) : m_realTime(realTime) {}
    std::string name() const override { return "Simulated"; }
    std::string argsHint() const override { return ""; }
    std::vector<SdrDeviceInfo> enumerate() override { return {{name(), "Simulated receiver (test signals)", ""}}; }
    std::unique_ptr<SdrDevice> open(const std::string&, std::string*) override {
        return std::make_unique<SimulatedDevice>(m_realTime);
    }

private:
    bool m_realTime;
};

} // namespace

std::unique_ptr<SdrBackend> makeSimulatedBackend(bool realTime) {
    return std::make_unique<SimulatedBackend>(realTime);
}

double SdrCapabilities::closestSampleRate(double rate) const {
    double best = rate;
    double bestDist = -1.0;
    for (const SdrRange& r : sampleRates) {
        double v = std::clamp(rate, r.min, std::max(r.min, r.max));
        if (r.step > 0) v = r.min + std::round((v - r.min) / r.step) * r.step;
        const double d = std::abs(v - rate);
        if (bestDist < 0 || d < bestDist) {
            best = v;
            bestDist = d;
        }
    }
    return best;
}

} // namespace sd

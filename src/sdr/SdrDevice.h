// SPDX-License-Identifier: GPL-3.0-or-later
// Live SDR input: devices and the backends that find and open them (simulated, SoapySDR, libiio).
#pragma once

#include "core/Types.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sd {

/// A device found by a backend. `args` opens it (backend-specific: SoapySDR keyword arguments, an IIO URI).
struct SdrDeviceInfo {
    std::string backend; ///< backend name, e.g. "SoapySDR"
    std::string label;   ///< for the device list, e.g. "RTL-SDR (00000001)"
    std::string args;    ///< passed to SdrBackend::open
};

/// A continuous range of values (step 0: any value).
struct SdrRange {
    double min = 0.0;
    double max = 0.0;
    double step = 0.0;
};

/// What a device supports (empty ranges: unknown).
struct SdrCapabilities {
    std::vector<SdrRange> sampleRates; ///< ranges or single values (min == max)
    SdrRange frequency;
    SdrRange gain;                     ///< dB
    std::vector<SdrRange> bandwidths;
    std::vector<std::string> antennas;
    bool hasAgc = false;

    /// The supported sample rate closest to `rate` (or `rate` when nothing is known).
    double closestSampleRate(double rate) const;
};

/// Receiver settings.
struct SdrSettings {
    double sampleRate = 2.4e6;
    double centerFrequency = 100e6;
    double bandwidth = 0.0; ///< analog filter bandwidth (0: the device's default for the sample rate)
    double gain = 30.0;     ///< dB
    bool agc = false;
    std::string antenna;    ///< empty: the default
    int channel = 0;
};

/// One opened receiver. Not thread-safe except where noted: the capture thread calls read(), the GUI thread
/// calls tune() / setGain() while streaming (backends make these safe to call concurrently with read()).
class SdrDevice {
public:
    virtual ~SdrDevice() = default;

    virtual SdrCapabilities capabilities() const = 0;
    /// Applies all settings (before start()). Returns false with a reason.
    virtual bool configure(const SdrSettings& settings, std::string* error) = 0;
    /// Settings as the device actually uses them (sample rate and frequency after rounding).
    virtual SdrSettings settings() const = 0;

    /// Changes the center frequency or the gain while streaming.
    virtual bool tune(double frequency, std::string* error) = 0;
    virtual bool setGain(double gain, bool agc, std::string* error) = 0;

    virtual bool start(std::string* error) = 0;
    /// Reads up to `max` samples, waiting up to `timeoutMs`. Returns the number read (0 on timeout), or -1 on
    /// an error (with `error`). `overflow` is set when the device dropped samples before these.
    virtual std::int64_t read(cf* dst, std::size_t max, int timeoutMs, bool& overflow, std::string* error) = 0;
    virtual void stop() = 0;

    /// Short description for the window title and SigMF "hw" field.
    virtual std::string description() const = 0;
};

/// A way to reach devices.
class SdrBackend {
public:
    virtual ~SdrBackend() = default;
    virtual std::string name() const = 0;
    /// Text for the args field when it is typed by hand, e.g. "driver=rtlsdr" or "ip:192.168.2.1".
    virtual std::string argsHint() const = 0;
    /// Devices that can be found automatically (may take a second or two).
    virtual std::vector<SdrDeviceInfo> enumerate() = 0;
    virtual std::unique_ptr<SdrDevice> open(const std::string& args, std::string* error) = 0;
};

/// All backends built in: "Simulated" (always), "SoapySDR" and "IIO" (when built with them).
std::vector<std::unique_ptr<SdrBackend>> makeSdrBackends();

/// The simulated receiver: noise, a few carriers and a QPSK signal that comes and goes, generated at the set
/// sample rate in real time (or as fast as read if `realTime` is false, for tests).
std::unique_ptr<SdrBackend> makeSimulatedBackend(bool realTime = true);

} // namespace sd

// SPDX-License-Identifier: GPL-3.0-or-later
// A DVB-S2 / S2X decoding session for live display (the DVB-S2 panel): samples go in block by block, the state
// (lock, MODCOD, Es/N0, offsets, counters) and the constellation of the last frame come out. Hides the dvbs2rx
// library, so the GUI does not need its headers.
#pragma once

#include "core/Types.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace sd {

/// Settings of a decoding session.
struct Dvbs2Settings {
    double sampleRate = 1e6;    ///< input samples per second
    double symbolRate = 5e5;    ///< symbols per second
    double carrierOffset = 0.0; ///< Hz; the carrier is shifted to 0 Hz first
    double rolloff = 0.20;
    int gold = 0;               ///< PL scrambling code
    int ldpcIterations = 50;
    bool ldpcInt8 = false;
    int ldpcThreads = 0;        ///< 0 = all cores
    /// Frames are collected into batches for the LDPC decoder; a batch is decoded at the latest after this much
    /// signal (seconds). Short = the display follows closely; long = more efficient.
    double maxLatency = 0.05;

    bool operator==(const Dvbs2Settings&) const = default;
};

/// What the receiver knows now.
struct Dvbs2Status {
    bool locked = false;
    std::uint64_t framesDetected = 0;
    std::uint64_t framesOk = 0;
    std::uint64_t framesFailed = 0;
    std::uint64_t dummyFrames = 0;
    std::uint64_t unsupportedFrames = 0;
    std::uint64_t headerErrors = 0;
    std::uint64_t syncLosses = 0;
    std::uint64_t tsPackets = 0;     ///< TS packets recovered (all transport streams)
    std::uint64_t tsCrcErrors = 0;
    std::string modcod;              ///< MODCOD of the last decoded frame ("" before the first)
    std::string headerModcod;        ///< MODCOD of the last PL header seen (known before decoding)
    bool pilots = false;
    std::string streamType;          ///< of the last decoded frame: "TS", "generic", "GSE"
    float esn0Db = 0.0f;
    double carrierHz = 0.0;          ///< total carrier offset (given + found), Hz
    double clockPpm = 0.0;           ///< symbol clock offset
    float ldpcIterations = 0.0f;     ///< mean of the last batch
    double samplesPerSymbol = 0.0;   ///< at the decoder input (after resampling)
    std::map<std::string, std::uint64_t> modcods; ///< decoded frames per MODCOD
};

/// One decoding session. Throws std::invalid_argument for impossible settings (e.g. under 1.5 samples per
/// symbol). Not thread-safe: process(), flush(), status() and constellation() from one thread.
class Dvbs2Live {
public:
    explicit Dvbs2Live(const Dvbs2Settings& settings);
    ~Dvbs2Live();
    Dvbs2Live(const Dvbs2Live&) = delete;
    Dvbs2Live& operator=(const Dvbs2Live&) = delete;

    /// Decodes the next contiguous block of input samples.
    void process(const cf* samples, std::size_t n);
    /// Finishes frames waiting for the decoder (end of the input).
    void flush();
    Dvbs2Status status() const;
    /// Equalised data symbols of the last frame (up to 2048).
    std::vector<cf> constellation() const;
    const Dvbs2Settings& settings() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

/// Roll-off factors offered in menus (DVB-S2 and S2X).
std::vector<double> dvbs2Rolloffs();

} // namespace sd

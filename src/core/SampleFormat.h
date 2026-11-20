// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/Types.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sd {

/// Numeric type of one component (I, Q or a real sample) in a file.
enum class SampleType {
    F32, ///< 32-bit IEEE float
    F64, ///< 64-bit IEEE float
    I32, ///< signed 32-bit integer, full scale 2^31
    I24, ///< signed 24-bit integer (WAV), full scale 2^23
    I16, ///< signed 16-bit integer, full scale 32768
    I8,  ///< signed 8-bit integer, full scale 128
    U8,  ///< unsigned 8-bit, offset 127.5 (RTL-SDR)
    U16, ///< unsigned 16-bit, offset 32767.5
};

/// How samples are stored: component type, complex (interleaved I/Q) or real, byte order.
struct SampleFormat {
    SampleType type = SampleType::F32;
    bool complex = true;
    bool bigEndian = false;
    bool swapIQ = false; ///< file stores Q before I

    bool operator==(const SampleFormat&) const = default;

    /// Bytes of one component.
    std::size_t componentBytes() const;
    /// Bytes of one (complex or real) sample.
    std::size_t sampleBytes() const { return componentBytes() * (complex ? 2 : 1); }

    /// Short name as used in file extensions and SigMF ("cf32_le", "ri16_be", "cu8").
    std::string name() const;
    /// Readable description, e.g. "Complex float 32-bit (cf32)".
    std::string description() const;
    /// Parses a name as returned by name(), also accepting common aliases ("cs16", "cfile", "fc32", "s8").
    static bool parse(const std::string& text, SampleFormat& out);
};

/// All formats offered in the "Open as" dialog, in menu order.
std::vector<SampleFormat> standardFormats();

/// Converts `count` samples from raw bytes to complex floats in the range about [-1, 1).
/// Real formats give samples with a zero imaginary part.
void convertSamples(const std::uint8_t* src, std::size_t count, const SampleFormat& format, cf* dst);

/// Converts complex floats to raw bytes (clipping integers to full scale). For real formats only I is written.
void encodeSamples(const cf* src, std::size_t count, const SampleFormat& format, std::uint8_t* dst);

} // namespace sd

// SPDX-License-Identifier: GPL-3.0-or-later
// Signal file containers: raw sample files, SigMF recordings and WAV files. Probing guesses the format, sample
// rate and center frequency from the file's header, its SigMF metadata or its name.
#pragma once

#include "core/Job.h"
#include "core/SampleFormat.h"
#include "core/SignalSource.h"
#include "core/Types.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sd {

enum class Container { Raw, SigMF, Wav };

/// How to read a signal file. Filled by probeSignalFile() and, for raw files, confirmed by the user.
struct SignalFile {
    std::string path;     ///< the file the user opened
    std::string dataPath; ///< the file with the samples (differs for SigMF: .sigmf-data next to .sigmf-meta)
    Container container = Container::Raw;
    SampleFormat format;
    SignalInfo info;
    std::uint64_t headerBytes = 0;                ///< bytes to skip before the first sample
    std::uint64_t dataBytes = ~std::uint64_t{0};  ///< bytes of sample data (WAV data chunk); all by default
    std::vector<Annotation> annotations;          ///< SigMF annotations
    std::string description;                      ///< SigMF description / hardware, WAV notes
    bool formatFromHeader = false; ///< format and rate come from a header or metadata (no need to ask)
    bool rateGuessed = false;      ///< sample rate guessed from the file name
    bool frequencyGuessed = false; ///< center frequency guessed from the file name
    bool remembered = false;       ///< format and rates are the ones last used for this file
};

/// Looks at the file (extension, header, SigMF metadata, name) and fills `out`. Returns false with `error` if
/// the file cannot be read.
bool probeSignalFile(const std::string& path, SignalFile& out, std::string* error = nullptr);

/// Guesses the sample format from a file extension (".cf32", ".cs16", ".cu8", ".cfile", ".raw" ...).
/// Returns false when the extension says nothing.
bool formatFromExtension(const std::string& path, SampleFormat& out);

/// Reads sample rate and center frequency hints from a file name, e.g. "capture_433.92MHz_2Msps.cf32" or gqrx's
/// "gqrx_20240101_101010_433920000_2000000_fc.raw". Returns which were found.
struct NameHints {
    bool hasRate = false;
    bool hasFrequency = false;
    double rate = 0.0;
    double frequency = 0.0;
    bool hasFormat = false;
    SampleFormat format;
};
NameHints hintsFromName(const std::string& fileName);

/// Opens the samples described by `f`.
std::shared_ptr<const SignalSource> openSignalFile(const SignalFile& f, std::string* error = nullptr);

/// Parses SigMF metadata text into `out` (format, rate, frequency, annotations).
bool parseSigMFMeta(const std::string& text, SignalFile& out, std::string* error = nullptr);
/// Builds SigMF metadata for a recording.
std::string makeSigMFMeta(const SampleFormat& format, const SignalInfo& info, const std::vector<Annotation>& annotations,
                          const std::string& description);

/// Parses a WAV header (RIFF / RF64 chunks: fmt, data, auxi). Fills format, rate, data range and, from an SDR#
/// / HDSDR "auxi" chunk, the center frequency. Two channels are read as I/Q.
bool parseWavHeader(const std::uint8_t* data, std::uint64_t size, SignalFile& out, std::string* error = nullptr);

/// Export formats.
enum class ExportContainer { Raw, SigMF, Wav };

/// Writes samples [begin, end) of `src` to `path` in `format`. SigMF writes `<base>.sigmf-data` and
/// `<base>.sigmf-meta` (path may name either or the base). Returns false with `error` on failure.
bool exportSignal(const SignalSource& src, SamplePos begin, SamplePos end, const SignalInfo& info,
                  const std::vector<Annotation>& annotations, const std::string& path, ExportContainer container,
                  const SampleFormat& format, JobControl* control = nullptr, std::string* error = nullptr);

/// Writes packed bits to a file (as is: 8 bits per byte, MSB first; the last byte is zero-padded).
bool exportBits(const BitBuffer& bits, const std::string& path, std::string* error = nullptr);

} // namespace sd

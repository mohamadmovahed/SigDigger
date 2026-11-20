// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/MappedFile.h"
#include "core/SampleFormat.h"
#include "core/Types.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace sd {

/// Read-only random-access complex signal. Implementations must allow concurrent read() calls from several
/// threads (views render in the background while tools run).
class SignalSource {
public:
    virtual ~SignalSource() = default;

    virtual std::uint64_t sampleCount() const = 0;
    virtual std::string displayName() const = 0;

    /// Copies samples [pos, pos + count) to `dst` as complex floats. Returns the number of samples copied
    /// (fewer at the end of the signal).
    virtual std::size_t read(SamplePos pos, cf* dst, std::size_t count) const = 0;

    /// Convenience: reads into a vector (resized to the samples actually read).
    std::vector<cf> readVector(SamplePos pos, std::size_t count) const;
};

/// Samples stored in a memory-mapped file in any SampleFormat, starting `offset` bytes into the file.
class FileSignal final : public SignalSource {
public:
    FileSignal(std::shared_ptr<const MappedFile> file, std::uint64_t offset, std::uint64_t byteLength,
               SampleFormat format);

    std::uint64_t sampleCount() const override { return m_count; }
    std::string displayName() const override { return m_file->displayName(); }
    std::size_t read(SamplePos pos, cf* dst, std::size_t count) const override;

    const SampleFormat& format() const { return m_format; }
    const std::shared_ptr<const MappedFile>& file() const { return m_file; }

private:
    std::shared_ptr<const MappedFile> m_file;
    std::uint64_t m_offset;
    SampleFormat m_format;
    std::uint64_t m_count;
};

/// Samples in memory (tests, small tool outputs).
class MemorySignal final : public SignalSource {
public:
    explicit MemorySignal(std::vector<cf> samples, std::string name = "memory")
        : m_samples(std::move(samples)), m_name(std::move(name)) {}

    std::uint64_t sampleCount() const override { return m_samples.size(); }
    std::string displayName() const override { return m_name; }
    std::size_t read(SamplePos pos, cf* dst, std::size_t count) const override;

    const std::vector<cf>& samples() const { return m_samples; }

private:
    std::vector<cf> m_samples;
    std::string m_name;
};

/// A window [begin, begin + length) of another signal.
class SliceSignal final : public SignalSource {
public:
    SliceSignal(std::shared_ptr<const SignalSource> base, SamplePos begin, std::uint64_t length);

    std::uint64_t sampleCount() const override { return m_length; }
    std::string displayName() const override { return m_base->displayName(); }
    std::size_t read(SamplePos pos, cf* dst, std::size_t count) const override;

private:
    std::shared_ptr<const SignalSource> m_base;
    SamplePos m_begin;
    std::uint64_t m_length;
};

/// Collects a tool's output samples. They stay in memory up to a limit, then go to an anonymous temporary
/// file (cf32), so outputs can be as large as the input. finish() returns them as a read-only SignalSource
/// (memory-mapped for large outputs).
class SignalWriter {
public:
    explicit SignalWriter(std::uint64_t memoryLimitBytes = std::uint64_t{128} << 20);
    ~SignalWriter();
    SignalWriter(const SignalWriter&) = delete;
    SignalWriter& operator=(const SignalWriter&) = delete;

    void write(const cf* samples, std::size_t count);
    void write(cf sample) { write(&sample, 1); }
    void write(const std::vector<cf>& v) { write(v.data(), v.size()); }

    std::uint64_t sampleCount() const { return m_count; }

    /// Ends writing and returns the data. The writer must not be used afterwards.
    std::shared_ptr<const SignalSource> finish(std::string name);

private:
    void flush();

    std::vector<cf> m_buffer;
    std::uint64_t m_memoryLimit;
    std::FILE* m_file = nullptr;
    std::uint64_t m_count = 0;
};

/// Packed bits produced by a demodulator (MSB first in each byte), for export and for BitDigger.
class BitBuffer {
public:
    void push(bool bit) {
        if ((m_count & 7) == 0) {
            m_bytes.push_back(0);
        }
        if (bit) {
            m_bytes.back() = static_cast<std::uint8_t>(m_bytes.back() | (0x80u >> (m_count & 7)));
        }
        ++m_count;
    }
    /// Pushes the low `n` bits of `value`, most significant first.
    void pushBits(std::uint32_t value, unsigned n) {
        for (unsigned i = n; i-- > 0;) {
            push((value >> i) & 1u);
        }
    }
    bool bit(std::uint64_t i) const { return (m_bytes[i >> 3] >> (7 - (i & 7))) & 1u; }
    std::uint64_t size() const { return m_count; }
    bool empty() const { return m_count == 0; }
    const std::vector<std::uint8_t>& bytes() const { return m_bytes; }
    void clear() {
        m_bytes.clear();
        m_count = 0;
    }

private:
    std::vector<std::uint8_t> m_bytes;
    std::uint64_t m_count = 0;
};

/// Reads [begin, end) of a signal in blocks, for tools that stream through their input.
class BlockReader {
public:
    BlockReader(const SignalSource& src, SamplePos begin, SamplePos end, std::size_t blockSize = 1 << 16)
        : m_src(src), m_pos(begin), m_end(std::min<SamplePos>(end, src.sampleCount())), m_blockSize(blockSize) {}

    /// Next block (empty at the end).
    const std::vector<cf>& next() {
        const std::size_t n = m_pos >= m_end ? 0 : static_cast<std::size_t>(std::min<std::uint64_t>(m_end - m_pos, m_blockSize));
        m_block.resize(n);
        if (n) {
            m_block.resize(m_src.read(m_pos, m_block.data(), n));
            m_pos += m_block.size();
        }
        return m_block;
    }
    bool atEnd() const { return m_pos >= m_end; }
    SamplePos position() const { return m_pos; }

private:
    const SignalSource& m_src;
    SamplePos m_pos;
    SamplePos m_end;
    std::size_t m_blockSize;
    std::vector<cf> m_block;
};

} // namespace sd

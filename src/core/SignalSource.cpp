// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/SignalSource.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace sd {

std::vector<cf> SignalSource::readVector(SamplePos pos, std::size_t count) const {
    std::vector<cf> v(count);
    v.resize(read(pos, v.data(), count));
    return v;
}

// ---- FileSignal ---------------------------------------------------------------------------------

FileSignal::FileSignal(std::shared_ptr<const MappedFile> file, std::uint64_t offset, std::uint64_t byteLength,
                       SampleFormat format)
    : m_file(std::move(file)), m_offset(offset), m_format(format) {
    const std::uint64_t size = m_file->size();
    m_offset = std::min(m_offset, size);
    const std::uint64_t avail = std::min(byteLength, size - m_offset);
    m_count = avail / m_format.sampleBytes();
}

std::size_t FileSignal::read(SamplePos pos, cf* dst, std::size_t count) const {
    if (pos >= m_count) {
        return 0;
    }
    const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(count, m_count - pos));
    convertSamples(m_file->data() + m_offset + pos * m_format.sampleBytes(), n, m_format, dst);
    return n;
}

// ---- MemorySignal / SliceSignal ------------------------------------------------------------------

std::size_t MemorySignal::read(SamplePos pos, cf* dst, std::size_t count) const {
    if (pos >= m_samples.size()) {
        return 0;
    }
    const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(count, m_samples.size() - pos));
    std::memcpy(dst, m_samples.data() + pos, n * sizeof(cf));
    return n;
}

SliceSignal::SliceSignal(std::shared_ptr<const SignalSource> base, SamplePos begin, std::uint64_t length)
    : m_base(std::move(base)) {
    const std::uint64_t total = m_base->sampleCount();
    m_begin = std::min(begin, total);
    m_length = std::min(length, total - m_begin);
}

std::size_t SliceSignal::read(SamplePos pos, cf* dst, std::size_t count) const {
    if (pos >= m_length) {
        return 0;
    }
    return m_base->read(m_begin + pos, dst, static_cast<std::size_t>(std::min<std::uint64_t>(count, m_length - pos)));
}

// ---- SignalWriter -------------------------------------------------------------------------------

namespace {

/// Tool output in an anonymous temporary file (cf32), memory-mapped read-only. The file disappears when closed.
class TempFileSignal final : public SignalSource {
public:
    TempFileSignal(std::FILE* file, std::uint64_t count, std::string name)
        : m_file(file), m_count(count), m_name(std::move(name)) {
        std::fflush(m_file);
        const std::uint64_t bytes = m_count * sizeof(cf);
#ifdef _WIN32
        auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(m_file)));
        m_mapping = CreateFileMappingW(handle, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!m_mapping) {
            throw std::runtime_error("Cannot map tool output");
        }
        m_data = static_cast<const cf*>(MapViewOfFile(m_mapping, FILE_MAP_READ, 0, 0, 0));
#else
        void* addr = mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fileno(m_file), 0);
        m_data = addr == MAP_FAILED ? nullptr : static_cast<const cf*>(addr);
#endif
        if (!m_data) {
            throw std::runtime_error("Cannot map tool output");
        }
    }
    ~TempFileSignal() override {
#ifdef _WIN32
        UnmapViewOfFile(m_data);
        CloseHandle(m_mapping);
#else
        munmap(const_cast<cf*>(m_data), m_count * sizeof(cf));
#endif
        std::fclose(m_file);
    }
    std::uint64_t sampleCount() const override { return m_count; }
    std::string displayName() const override { return m_name; }
    std::size_t read(SamplePos pos, cf* dst, std::size_t count) const override {
        if (pos >= m_count) {
            return 0;
        }
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(count, m_count - pos));
        std::memcpy(dst, m_data + pos, n * sizeof(cf));
        return n;
    }

private:
    std::FILE* m_file;
    std::uint64_t m_count;
    std::string m_name;
    const cf* m_data = nullptr;
#ifdef _WIN32
    HANDLE m_mapping = nullptr;
#endif
};

} // namespace

SignalWriter::SignalWriter(std::uint64_t memoryLimitBytes)
    : m_memoryLimit(std::max<std::uint64_t>(memoryLimitBytes / sizeof(cf), 1024)) {}

SignalWriter::~SignalWriter() {
    if (m_file) {
        std::fclose(m_file);
    }
}

void SignalWriter::write(const cf* samples, std::size_t count) {
    m_buffer.insert(m_buffer.end(), samples, samples + count);
    m_count += count;
    if (m_buffer.size() >= m_memoryLimit) {
        flush();
    }
}

void SignalWriter::flush() {
    if (m_buffer.empty()) {
        return;
    }
    if (!m_file) {
        m_file = std::tmpfile();
        if (!m_file) {
            throw std::runtime_error("Cannot create a temporary file for tool output");
        }
    }
    if (std::fwrite(m_buffer.data(), sizeof(cf), m_buffer.size(), m_file) != m_buffer.size()) {
        throw std::runtime_error("Cannot write tool output (disk full?)");
    }
    m_buffer.clear();
}

std::shared_ptr<const SignalSource> SignalWriter::finish(std::string name) {
    if (!m_file) {
        return std::make_shared<MemorySignal>(std::move(m_buffer), std::move(name));
    }
    flush();
    if (m_count == 0) {
        return std::make_shared<MemorySignal>(std::vector<cf>{}, std::move(name));
    }
    std::FILE* f = std::exchange(m_file, nullptr);
    return std::make_shared<TempFileSignal>(f, m_count, std::move(name));
}

} // namespace sd

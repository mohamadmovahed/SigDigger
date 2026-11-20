// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/SampleFormat.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace sd {

namespace {

template <typename T>
T byteswap(T v) {
    T r;
    auto* a = reinterpret_cast<const unsigned char*>(&v);
    auto* b = reinterpret_cast<unsigned char*>(&r);
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        b[i] = a[sizeof(T) - 1 - i];
    }
    return r;
}

const char* typeCode(SampleType t) {
    switch (t) {
    case SampleType::F32: return "f32";
    case SampleType::F64: return "f64";
    case SampleType::I32: return "i32";
    case SampleType::I24: return "i24";
    case SampleType::I16: return "i16";
    case SampleType::I8: return "i8";
    case SampleType::U8: return "u8";
    case SampleType::U16: return "u16";
    }
    return "f32";
}

template <typename T>
T loadLE(const std::uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    if constexpr (std::endian::native == std::endian::big && sizeof(T) > 1) {
        v = byteswap(v);
    }
    return v;
}

template <typename T>
T loadBE(const std::uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    if constexpr (std::endian::native == std::endian::little && sizeof(T) > 1) {
        v = byteswap(v);
    }
    return v;
}

template <typename T>
T load(const std::uint8_t* p, bool be) {
    return be ? loadBE<T>(p) : loadLE<T>(p);
}

template <typename T>
void store(std::uint8_t* p, T v, bool be) {
    if constexpr (sizeof(T) > 1) {
        const bool swap = be != (std::endian::native == std::endian::big);
        if (swap) {
            v = byteswap(v);
        }
    }
    std::memcpy(p, &v, sizeof(T));
}

float component(const std::uint8_t* p, SampleType t, bool be) {
    switch (t) {
    case SampleType::F32: return std::bit_cast<float>(load<std::uint32_t>(p, be));
    case SampleType::F64: return static_cast<float>(std::bit_cast<double>(load<std::uint64_t>(p, be)));
    case SampleType::I32: return static_cast<float>(static_cast<std::int32_t>(load<std::uint32_t>(p, be)) * (1.0 / 2147483648.0));
    case SampleType::I24: {
        std::int32_t v = be ? (p[0] << 16) | (p[1] << 8) | p[2] : (p[2] << 16) | (p[1] << 8) | p[0];
        if (v & 0x800000) {
            v -= 0x1000000;
        }
        return static_cast<float>(v) * (1.0f / 8388608.0f);
    }
    case SampleType::I16: return static_cast<float>(static_cast<std::int16_t>(load<std::uint16_t>(p, be))) * (1.0f / 32768.0f);
    case SampleType::I8: return static_cast<float>(static_cast<std::int8_t>(p[0])) * (1.0f / 128.0f);
    case SampleType::U8: return (static_cast<float>(p[0]) - 127.5f) * (1.0f / 128.0f);
    case SampleType::U16: return (static_cast<float>(load<std::uint16_t>(p, be)) - 32767.5f) * (1.0f / 32768.0f);
    }
    return 0.0f;
}

template <typename I>
I clipRound(double v, double lo, double hi) {
    return static_cast<I>(std::lround(std::clamp(v, lo, hi)));
}

void putComponent(std::uint8_t* p, float x, SampleType t, bool be) {
    switch (t) {
    case SampleType::F32: store<std::uint32_t>(p, std::bit_cast<std::uint32_t>(x), be); break;
    case SampleType::F64: store<std::uint64_t>(p, std::bit_cast<std::uint64_t>(static_cast<double>(x)), be); break;
    case SampleType::I32:
        store<std::uint32_t>(p, static_cast<std::uint32_t>(clipRound<std::int64_t>(x * 2147483648.0, -2147483648.0, 2147483647.0)), be);
        break;
    case SampleType::I24: {
        const auto v = static_cast<std::uint32_t>(clipRound<std::int32_t>(x * 8388608.0, -8388608.0, 8388607.0));
        if (be) {
            p[0] = static_cast<std::uint8_t>(v >> 16);
            p[1] = static_cast<std::uint8_t>(v >> 8);
            p[2] = static_cast<std::uint8_t>(v);
        } else {
            p[0] = static_cast<std::uint8_t>(v);
            p[1] = static_cast<std::uint8_t>(v >> 8);
            p[2] = static_cast<std::uint8_t>(v >> 16);
        }
        break;
    }
    case SampleType::I16:
        store<std::uint16_t>(p, static_cast<std::uint16_t>(clipRound<std::int32_t>(x * 32768.0, -32768.0, 32767.0)), be);
        break;
    case SampleType::I8: p[0] = static_cast<std::uint8_t>(clipRound<std::int32_t>(x * 128.0, -128.0, 127.0)); break;
    case SampleType::U8: p[0] = clipRound<std::uint8_t>(x * 128.0 + 127.5, 0.0, 255.0); break;
    case SampleType::U16:
        store<std::uint16_t>(p, clipRound<std::uint16_t>(x * 32768.0 + 32767.5, 0.0, 65535.0), be);
        break;
    }
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

} // namespace

std::size_t SampleFormat::componentBytes() const {
    switch (type) {
    case SampleType::F32: return 4;
    case SampleType::F64: return 8;
    case SampleType::I32: return 4;
    case SampleType::I24: return 3;
    case SampleType::I16: return 2;
    case SampleType::I8: return 1;
    case SampleType::U8: return 1;
    case SampleType::U16: return 2;
    }
    return 4;
}

std::string SampleFormat::name() const {
    std::string n = complex ? "c" : "r";
    n += typeCode(type);
    if (componentBytes() > 1) {
        n += bigEndian ? "_be" : "_le";
    }
    return n;
}

std::string SampleFormat::description() const {
    std::string d = complex ? "Complex " : "Real ";
    switch (type) {
    case SampleType::F32: d += "float 32-bit"; break;
    case SampleType::F64: d += "float 64-bit"; break;
    case SampleType::I32: d += "int 32-bit"; break;
    case SampleType::I24: d += "int 24-bit"; break;
    case SampleType::I16: d += "int 16-bit"; break;
    case SampleType::I8: d += "int 8-bit"; break;
    case SampleType::U8: d += "unsigned 8-bit"; break;
    case SampleType::U16: d += "unsigned 16-bit"; break;
    }
    if (componentBytes() > 1 && bigEndian) {
        d += ", big endian";
    }
    if (swapIQ) {
        d += ", Q first";
    }
    return d + " (" + name() + ")";
}

bool SampleFormat::parse(const std::string& textIn, SampleFormat& out) {
    std::string t = lower(textIn);
    // Common aliases.
    if (t == "cfile" || t == "fc32" || t == "cf" || t == "complex64") t = "cf32";
    if (t == "cs16" || t == "sc16" || t == "iq16") t = "ci16";
    if (t == "cs8" || t == "sc8" || t == "iq8") t = "ci8";
    if (t == "cs32") t = "ci32";
    if (t == "cs24") t = "ci24";
    if (t == "complex128") t = "cf64";
    if (t == "f32" || t == "float" || t == "float32") t = "rf32";
    if (t == "f64" || t == "float64") t = "rf64";
    if (t == "s16" || t == "int16") t = "ri16";
    if (t == "s8" || t == "int8") t = "ri8";
    if (t == "u8" || t == "uint8") t = "ru8";
    if (t.size() > 3 && t[0] == 'r' && (t[1] == 's')) t = "ri" + t.substr(2);
    if (t.size() > 3 && t[0] == 'c' && (t[1] == 's')) t = "ci" + t.substr(2);

    SampleFormat f;
    if (t.empty() || (t[0] != 'c' && t[0] != 'r')) {
        return false;
    }
    f.complex = t[0] == 'c';
    std::string rest = t.substr(1);
    const auto us = rest.find('_');
    std::string endian;
    if (us != std::string::npos) {
        endian = rest.substr(us + 1);
        rest = rest.substr(0, us);
    }
    if (rest == "f32") f.type = SampleType::F32;
    else if (rest == "f64") f.type = SampleType::F64;
    else if (rest == "i32") f.type = SampleType::I32;
    else if (rest == "i24") f.type = SampleType::I24;
    else if (rest == "i16") f.type = SampleType::I16;
    else if (rest == "i8") f.type = SampleType::I8;
    else if (rest == "u8") f.type = SampleType::U8;
    else if (rest == "u16") f.type = SampleType::U16;
    else return false;
    if (endian == "be") f.bigEndian = true;
    else if (!endian.empty() && endian != "le") return false;
    out = f;
    return true;
}

std::vector<SampleFormat> standardFormats() {
    std::vector<SampleFormat> v;
    for (bool complex : {true, false}) {
        for (SampleType t : {SampleType::F32, SampleType::F64, SampleType::I32, SampleType::I24, SampleType::I16,
                             SampleType::I8, SampleType::U8, SampleType::U16}) {
            v.push_back({t, complex, false, false});
        }
    }
    return v;
}

void convertSamples(const std::uint8_t* src, std::size_t count, const SampleFormat& f, cf* dst) {
    const std::size_t cb = f.componentBytes();
    const bool be = f.bigEndian;
    // Fast paths for the common little-endian formats.
    if (!be && std::endian::native == std::endian::little && f.complex && !f.swapIQ) {
        if (f.type == SampleType::F32) {
            std::memcpy(dst, src, count * 8);
            return;
        }
        if (f.type == SampleType::I16) {
            for (std::size_t i = 0; i < count; ++i) {
                std::int16_t iq[2];
                std::memcpy(iq, src + i * 4, 4);
                dst[i] = cf(iq[0] * (1.0f / 32768.0f), iq[1] * (1.0f / 32768.0f));
            }
            return;
        }
        if (f.type == SampleType::I8) {
            for (std::size_t i = 0; i < count; ++i) {
                dst[i] = cf(static_cast<std::int8_t>(src[2 * i]) * (1.0f / 128.0f),
                            static_cast<std::int8_t>(src[2 * i + 1]) * (1.0f / 128.0f));
            }
            return;
        }
        if (f.type == SampleType::U8) {
            for (std::size_t i = 0; i < count; ++i) {
                dst[i] = cf((src[2 * i] - 127.5f) * (1.0f / 128.0f), (src[2 * i + 1] - 127.5f) * (1.0f / 128.0f));
            }
            return;
        }
    }
    if (f.complex) {
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint8_t* p = src + i * 2 * cb;
            const float a = component(p, f.type, be);
            const float b = component(p + cb, f.type, be);
            dst[i] = f.swapIQ ? cf(b, a) : cf(a, b);
        }
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            dst[i] = cf(component(src + i * cb, f.type, be), 0.0f);
        }
    }
}

void encodeSamples(const cf* src, std::size_t count, const SampleFormat& f, std::uint8_t* dst) {
    const std::size_t cb = f.componentBytes();
    for (std::size_t i = 0; i < count; ++i) {
        if (f.complex) {
            std::uint8_t* p = dst + i * 2 * cb;
            const float a = f.swapIQ ? src[i].imag() : src[i].real();
            const float b = f.swapIQ ? src[i].real() : src[i].imag();
            putComponent(p, a, f.type, f.bigEndian);
            putComponent(p + cb, b, f.type, f.bigEndian);
        } else {
            putComponent(dst + i * cb, src[i].real(), f.type, f.bigEndian);
        }
    }
}

} // namespace sd

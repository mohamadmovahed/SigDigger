// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/SignalFile.h"

#include "core/Json.h"
#include "core/Paths.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

namespace sd {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string replaceSuffix(const std::string& s, const std::string& oldSuffix, const std::string& newSuffix) {
    return s.substr(0, s.size() - oldSuffix.size()) + newSuffix;
}

bool readText(const std::string& path, std::string& out) {
    std::ifstream f(toPath(path), std::ios::binary);
    if (!f) {
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

double unitScale(const std::string& unit) {
    if (unit.empty()) return 1.0;
    switch (unit[0]) {
    case 'k': case 'K': return 1e3;
    case 'm': case 'M': return 1e6;
    case 'g': case 'G': return 1e9;
    default: return 1.0;
    }
}

std::uint32_t le32(const std::uint8_t* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint16_t le16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}
std::uint64_t le64(const std::uint8_t* p) {
    return le32(p) | (static_cast<std::uint64_t>(le32(p + 4)) << 32);
}

void put16(std::vector<std::uint8_t>& v, std::uint32_t x) {
    v.push_back(static_cast<std::uint8_t>(x));
    v.push_back(static_cast<std::uint8_t>(x >> 8));
}
void put32(std::vector<std::uint8_t>& v, std::uint32_t x) {
    put16(v, x & 0xFFFF);
    put16(v, x >> 16);
}
void putTag(std::vector<std::uint8_t>& v, const char* tag) {
    v.insert(v.end(), tag, tag + 4);
}

} // namespace

bool formatFromExtension(const std::string& path, SampleFormat& out) {
    std::string name = lower(fromPath(toPath(path).filename()));
    const auto dot = name.rfind('.');
    if (dot == std::string::npos) {
        return false;
    }
    const std::string ext = name.substr(dot + 1);
    if (ext == "raw" || ext == "bin" || ext == "dat" || ext == "iq") {
        return false;
    }
    if (ext == "cfile" || ext == "fc32" || ext == "complex") {
        out = SampleFormat{SampleType::F32, true};
        return true;
    }
    if (ext == "sc16" || ext == "cs16" || ext == "c16") {
        out = SampleFormat{SampleType::I16, true};
        return true;
    }
    if (ext == "sc8" || ext == "cs8" || ext == "c8") {
        out = SampleFormat{SampleType::I8, true};
        return true;
    }
    if (ext == "cu8" || ext == "u8") {
        out = SampleFormat{SampleType::U8, ext == "cu8"};
        return true;
    }
    return SampleFormat::parse(ext, out);
}

NameHints hintsFromName(const std::string& fileName) {
    NameHints h;
    const std::string name = fromPath(toPath(fileName).filename());

    // gqrx: gqrx_YYYYMMDD_HHMMSS_<freq>_<rate>_fc.raw (complex float)
    static const std::regex gqrx(R"(gqrx_\d+_\d+_(\d+)_(\d+)_fc)", std::regex::icase);
    std::smatch m;
    if (std::regex_search(name, m, gqrx)) {
        h.hasFrequency = true;
        h.frequency = std::stod(m[1].str());
        h.hasRate = true;
        h.rate = std::stod(m[2].str());
        h.hasFormat = true;
        h.format = SampleFormat{SampleType::F32, true};
        return h;
    }
    // Sample rate: "2Msps", "2.4 MSPS", "250ksps", "fs=2e6", "sr2400000", "2.048MS-s", "2MSs"
    static const std::regex rate(R"((\d+(?:\.\d+)?)\s*([kKmMgG])?\s*(?:sps|s/s|S/s|SPS|Sps|ms/s|MS/s|S-s|Ss)(?![a-zA-Z]))");
    static const std::regex rateKey(R"((?:^|[_\-. ])(?:fs|sr|rate|samplerate)[=_\-]?(\d+(?:\.\d+)?(?:e\d+)?)\s*([kKmMgG])?)", std::regex::icase);
    if (std::regex_search(name, m, rate)) {
        h.hasRate = true;
        h.rate = std::stod(m[1].str()) * unitScale(m[2].str());
    } else if (std::regex_search(name, m, rateKey)) {
        h.hasRate = true;
        h.rate = std::stod(m[1].str()) * unitScale(m[2].str());
    }
    // Frequency: "433.92MHz", "1090 MHz", "100000000Hz", "fc=433.92M"
    static const std::regex freq(R"((\d+(?:\.\d+)?)\s*([kKmMgG])?[hH][zZ])");
    static const std::regex freqKey(R"((?:^|[_\-. ])(?:fc|freq|f)[=_\-]?(\d+(?:\.\d+)?(?:e\d+)?)\s*([kKmMgG])?(?![a-zA-Z]))", std::regex::icase);
    if (std::regex_search(name, m, freq)) {
        h.hasFrequency = true;
        h.frequency = std::stod(m[1].str()) * unitScale(m[2].str());
    } else if (std::regex_search(name, m, freqKey)) {
        h.hasFrequency = true;
        h.frequency = std::stod(m[1].str()) * unitScale(m[2].str());
    }
    return h;
}

bool parseSigMFMeta(const std::string& text, SignalFile& out, std::string* error) {
    std::string err;
    const Json meta = Json::parse(text, &err);
    if (!meta.isObject()) {
        if (error) *error = "Invalid SigMF metadata: " + err;
        return false;
    }
    const Json& global = meta["global"];
    const std::string datatype = global["core:datatype"].toString();
    SampleFormat format;
    if (!SampleFormat::parse(datatype, format)) {
        if (error) *error = "Unsupported SigMF datatype \"" + datatype + "\"";
        return false;
    }
    out.container = Container::SigMF;
    out.format = format;
    out.info.complex = format.complex;
    out.info.sampleRate = global["core:sample_rate"].toNumber(out.info.sampleRate);
    out.description = global["core:description"].toString();
    const std::string hw = global["core:hw"].toString();
    if (!hw.empty()) {
        out.description += (out.description.empty() ? "" : "\n") + std::string("Hardware: ") + hw;
    }
    const Json& captures = meta["captures"];
    std::uint64_t firstSample = 0;
    if (captures.isArray() && !captures.array().empty()) {
        const Json& c0 = captures.array().front();
        out.info.centerFrequency = c0["core:frequency"].toNumber(0.0);
        firstSample = static_cast<std::uint64_t>(c0["core:sample_start"].toNumber(0.0));
        const double headerBytes = c0["core:header_bytes"].toNumber(0.0);
        out.headerBytes = static_cast<std::uint64_t>(headerBytes);
    }
    (void)firstSample;
    out.annotations.clear();
    for (const Json& a : meta["annotations"].array()) {
        Annotation an;
        an.start = static_cast<SamplePos>(a["core:sample_start"].toNumber(0.0));
        an.length = static_cast<std::uint64_t>(a["core:sample_count"].toNumber(0.0));
        if (a.contains("core:freq_lower_edge") && a.contains("core:freq_upper_edge")) {
            an.freqLow = a["core:freq_lower_edge"].toNumber() - out.info.centerFrequency;
            an.freqHigh = a["core:freq_upper_edge"].toNumber() - out.info.centerFrequency;
        }
        an.label = a["core:label"].toString();
        an.comment = a["core:comment"].toString();
        if (an.label.empty()) {
            an.label = a["core:description"].toString(); // older SigMF versions
        }
        out.annotations.push_back(std::move(an));
    }
    out.formatFromHeader = true;
    return true;
}

std::string makeSigMFMeta(const SampleFormat& format, const SignalInfo& info, const std::vector<Annotation>& annotations,
                          const std::string& description) {
    Json meta;
    Json global;
    global.set("core:datatype", format.name());
    global.set("core:sample_rate", info.sampleRate);
    global.set("core:version", "1.0.0");
    if (!description.empty()) {
        global.set("core:description", description);
    }
    global.set("core:recorder", "SigDigger");
    meta.set("global", global);
    Json capture;
    capture.set("core:sample_start", 0);
    if (info.centerFrequency != 0.0) {
        capture.set("core:frequency", info.centerFrequency);
    }
    meta.set("captures", Json(Json::Array{capture}));
    Json anns(Json::Array{});
    for (const Annotation& a : annotations) {
        Json j;
        j.set("core:sample_start", static_cast<std::uint64_t>(a.start));
        j.set("core:sample_count", a.length);
        if (a.hasBand()) {
            j.set("core:freq_lower_edge", a.freqLow + info.centerFrequency);
            j.set("core:freq_upper_edge", a.freqHigh + info.centerFrequency);
        }
        if (!a.label.empty()) j.set("core:label", a.label);
        if (!a.comment.empty()) j.set("core:comment", a.comment);
        anns.push(std::move(j));
    }
    meta.set("annotations", anns);
    return meta.dump(2) + "\n";
}

bool parseWavHeader(const std::uint8_t* d, std::uint64_t size, SignalFile& out, std::string* error) {
    auto fail = [&](const char* what) {
        if (error) *error = what;
        return false;
    };
    if (size < 12 || (std::memcmp(d, "RIFF", 4) != 0 && std::memcmp(d, "RF64", 4) != 0) || std::memcmp(d + 8, "WAVE", 4) != 0) {
        return fail("Not a WAV file");
    }
    const bool rf64 = std::memcmp(d, "RF64", 4) == 0;
    std::uint64_t ds64Data = 0;
    std::uint64_t pos = 12;
    bool haveFmt = false;
    bool haveData = false;
    unsigned channels = 0;
    unsigned bits = 0;
    unsigned tag = 0;
    double rate = 0;
    while (pos + 8 <= size) {
        const std::uint8_t* c = d + pos;
        std::uint64_t len = le32(c + 4);
        const std::uint64_t body = pos + 8;
        if (std::memcmp(c, "ds64", 4) == 0 && body + 16 <= size) {
            ds64Data = le64(d + body + 8);
        } else if (std::memcmp(c, "fmt ", 4) == 0 && body + 16 <= size) {
            tag = le16(d + body);
            channels = le16(d + body + 2);
            rate = le32(d + body + 4);
            bits = le16(d + body + 14);
            if (tag == 0xFFFE && len >= 40 && body + 26 <= size) {
                tag = le16(d + body + 24); // sub-format GUID starts with the format tag
            }
            haveFmt = true;
        } else if (std::memcmp(c, "auxi", 4) == 0 && body + 36 <= size) {
            // SDR# / HDSDR: two SYSTEMTIMEs (start, stop), then the center frequency in Hz.
            const double f = le32(d + body + 32);
            if (f > 0) {
                out.info.centerFrequency = f;
            }
        } else if (std::memcmp(c, "data", 4) == 0) {
            if (rf64 && len == 0xFFFFFFFFu) {
                len = ds64Data;
            }
            out.headerBytes = body;
            out.dataBytes = std::min<std::uint64_t>(len, size - body);
            haveData = true;
            if (haveFmt) {
                break; // samples follow; later chunks are not needed
            }
        }
        pos = body + len + (len & 1);
    }
    if (!haveFmt || !haveData) {
        return fail("WAV file without fmt or data chunk");
    }
    if (channels < 1 || channels > 2) {
        return fail("Only WAV files with one (real) or two (I/Q) channels can be opened");
    }
    SampleFormat f;
    f.complex = channels == 2;
    if (tag == 3) {
        if (bits == 32) f.type = SampleType::F32;
        else if (bits == 64) f.type = SampleType::F64;
        else return fail("Unsupported float WAV sample size");
    } else if (tag == 1) {
        if (bits == 8) f.type = SampleType::U8;
        else if (bits == 16) f.type = SampleType::I16;
        else if (bits == 24) f.type = SampleType::I24;
        else if (bits == 32) f.type = SampleType::I32;
        else return fail("Unsupported PCM WAV sample size");
    } else {
        return fail("Unsupported WAV encoding (only PCM and float)");
    }
    out.container = Container::Wav;
    out.format = f;
    out.info.sampleRate = rate;
    out.info.complex = f.complex;
    out.formatFromHeader = true;
    return true;
}

bool probeSignalFile(const std::string& path, SignalFile& out, std::string* error) {
    out = SignalFile{};
    out.path = path;
    out.dataPath = path;
    const std::string low = lower(path);

    if (endsWith(low, ".sigmf-meta") || endsWith(low, ".sigmf-data")) {
        const bool isMeta = endsWith(low, ".sigmf-meta");
        const std::string meta = isMeta ? path : replaceSuffix(path, ".sigmf-data", ".sigmf-meta");
        out.dataPath = isMeta ? replaceSuffix(path, ".sigmf-meta", ".sigmf-data") : path;
        std::string text;
        if (!readText(meta, text)) {
            if (error) *error = "Cannot read the SigMF metadata file " + meta;
            return false;
        }
        if (!parseSigMFMeta(text, out, error)) {
            return false;
        }
        std::error_code ec;
        if (!fs::exists(toPath(out.dataPath), ec)) {
            if (error) *error = "The SigMF data file is missing: " + out.dataPath;
            return false;
        }
        return true;
    }
    if (endsWith(low, ".sigmf")) {
        if (error) *error = "SigMF archives (.sigmf) are not supported yet; extract the .sigmf-meta and .sigmf-data files.";
        return false;
    }

    // WAV: look at the header.
    {
        std::ifstream f(toPath(path), std::ios::binary);
        if (!f) {
            if (error) *error = "Cannot open " + path;
            return false;
        }
        std::vector<std::uint8_t> head(1 << 16);
        f.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
        head.resize(static_cast<std::size_t>(f.gcount()));
        if (head.size() >= 12 && (std::memcmp(head.data(), "RIFF", 4) == 0 || std::memcmp(head.data(), "RF64", 4) == 0)) {
            std::error_code ec;
            const std::uint64_t fileSize = fs::file_size(toPath(path), ec);
            std::string werr;
            if (parseWavHeader(head.data(), head.size(), out, &werr)) {
                // dataBytes was limited to what we read; extend to the real file size.
                if (!ec) {
                    const std::uint32_t declared = le32(head.data() + out.headerBytes - 4);
                    out.dataBytes = declared == 0xFFFFFFFFu || declared == 0 ? fileSize - out.headerBytes
                                                                            : std::min<std::uint64_t>(declared, fileSize - out.headerBytes);
                }
                const NameHints h = hintsFromName(path);
                if (out.info.centerFrequency == 0.0 && h.hasFrequency) {
                    out.info.centerFrequency = h.frequency;
                    out.frequencyGuessed = true;
                }
                return true;
            }
            if (error) *error = werr;
            return false;
        }
    }

    // Raw file: extension and name hints.
    out.container = Container::Raw;
    out.format = SampleFormat{SampleType::F32, true};
    const NameHints h = hintsFromName(path);
    SampleFormat ext;
    if (formatFromExtension(path, ext)) {
        out.format = ext;
    } else if (h.hasFormat) {
        out.format = h.format;
    }
    out.info.complex = out.format.complex;
    if (h.hasRate) {
        out.info.sampleRate = h.rate;
        out.rateGuessed = true;
    }
    if (h.hasFrequency) {
        out.info.centerFrequency = h.frequency;
        out.frequencyGuessed = true;
    }
    return true;
}

std::shared_ptr<const SignalSource> openSignalFile(const SignalFile& f, std::string* error) {
    std::shared_ptr<const MappedFile> file = MappedFile::open(toPath(f.dataPath), error);
    if (!file) {
        return nullptr;
    }
    return std::make_shared<FileSignal>(file, f.headerBytes, f.dataBytes, f.format);
}

bool exportSignal(const SignalSource& src, SamplePos begin, SamplePos end, const SignalInfo& info,
                  const std::vector<Annotation>& annotations, const std::string& pathIn, ExportContainer container,
                  const SampleFormat& formatIn, JobControl* control, std::string* error) {
    auto fail = [&](const std::string& what) {
        if (error) *error = what;
        return false;
    };
    end = std::min<SamplePos>(end, src.sampleCount());
    if (end <= begin) {
        return fail("Nothing to export");
    }
    SampleFormat format = formatIn;
    std::string dataPath = pathIn;
    std::string metaPath;
    if (container == ExportContainer::SigMF) {
        std::string base = pathIn;
        const std::string low = lower(base);
        if (endsWith(low, ".sigmf-data")) base = base.substr(0, base.size() - 11);
        else if (endsWith(low, ".sigmf-meta")) base = base.substr(0, base.size() - 11);
        dataPath = base + ".sigmf-data";
        metaPath = base + ".sigmf-meta";
    }
    if (container == ExportContainer::Wav) {
        format.bigEndian = false;
        format.swapIQ = false;
        if (format.type == SampleType::I8) format.type = SampleType::U8; // 8-bit WAV is unsigned
        if (format.type == SampleType::U16) format.type = SampleType::I16;
    }
    std::FILE* out = nullptr;
#ifdef _WIN32
    out = _wfopen(toPath(dataPath).c_str(), L"wb");
#else
    out = std::fopen(dataPath.c_str(), "wb");
#endif
    if (!out) {
        return fail("Cannot create " + dataPath);
    }
    const std::uint64_t count = end - begin;
    const std::uint64_t dataBytes = count * format.sampleBytes();
    if (container == ExportContainer::Wav) {
        if (dataBytes > 0xFFFFFFF0ull) {
            std::fclose(out);
            return fail("The selection is too large for a WAV file (4 GB limit); use raw or SigMF.");
        }
        std::vector<std::uint8_t> h;
        const unsigned channels = format.complex ? 2 : 1;
        const unsigned bits = static_cast<unsigned>(format.componentBytes() * 8);
        const bool isFloat = format.type == SampleType::F32 || format.type == SampleType::F64;
        const bool hasAuxi = info.centerFrequency > 0 && info.centerFrequency < 4.29e9;
        const std::uint32_t auxiLen = hasAuxi ? 36 : 0;
        putTag(h, "RIFF");
        put32(h, static_cast<std::uint32_t>(4 + 24 + (hasAuxi ? 8 + auxiLen : 0) + 8 + dataBytes));
        putTag(h, "WAVE");
        putTag(h, "fmt ");
        put32(h, 16);
        put16(h, isFloat ? 3 : 1);
        put16(h, channels);
        put32(h, static_cast<std::uint32_t>(std::lround(info.sampleRate)));
        put32(h, static_cast<std::uint32_t>(std::lround(info.sampleRate) * channels * bits / 8));
        put16(h, channels * bits / 8);
        put16(h, bits);
        if (hasAuxi) {
            putTag(h, "auxi");
            put32(h, auxiLen);
            h.insert(h.end(), 32, 0); // start / stop time unknown
            put32(h, static_cast<std::uint32_t>(std::lround(info.centerFrequency)));
        }
        putTag(h, "data");
        put32(h, static_cast<std::uint32_t>(dataBytes));
        std::fwrite(h.data(), 1, h.size(), out);
    }
    constexpr std::size_t kBlock = 1 << 16;
    std::vector<cf> block(kBlock);
    std::vector<std::uint8_t> bytes(kBlock * format.sampleBytes());
    if (control) control->setTotal(count);
    for (SamplePos p = begin; p < end;) {
        if (control && control->cancelled()) {
            std::fclose(out);
            return fail("Cancelled");
        }
        const std::size_t n = src.read(p, block.data(), static_cast<std::size_t>(std::min<std::uint64_t>(kBlock, end - p)));
        if (n == 0) break;
        encodeSamples(block.data(), n, format, bytes.data());
        if (std::fwrite(bytes.data(), 1, n * format.sampleBytes(), out) != n * format.sampleBytes()) {
            std::fclose(out);
            return fail("Cannot write " + dataPath + " (disk full?)");
        }
        p += n;
        if (control) control->advance(n);
    }
    std::fclose(out);
    if (container == ExportContainer::SigMF) {
        std::vector<Annotation> shifted;
        for (Annotation a : annotations) {
            if (a.start + a.length <= begin || a.start >= end) continue;
            const SamplePos s = std::max<SamplePos>(a.start, begin);
            const SamplePos e = std::min<SamplePos>(a.start + a.length, end);
            a.start = s - begin;
            a.length = e - s;
            shifted.push_back(a);
        }
        SignalInfo i = info;
        i.complex = format.complex;
        std::ofstream m(toPath(metaPath), std::ios::binary);
        if (!m) {
            return fail("Cannot create " + metaPath);
        }
        m << makeSigMFMeta(format, i, shifted, "");
    }
    return true;
}

bool exportBits(const BitBuffer& bits, const std::string& path, std::string* error) {
    std::ofstream f(toPath(path), std::ios::binary);
    if (!f) {
        if (error) *error = "Cannot create " + path;
        return false;
    }
    f.write(reinterpret_cast<const char*>(bits.bytes().data()), static_cast<std::streamsize>(bits.bytes().size()));
    if (!f) {
        if (error) *error = "Cannot write " + path;
        return false;
    }
    return true;
}

} // namespace sd

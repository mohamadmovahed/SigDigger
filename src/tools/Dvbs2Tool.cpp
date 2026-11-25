// SPDX-License-Identifier: GPL-3.0-or-later
// DVB-S2 / DVB-S2X receiver tool: IQ -> BBFRAMEs -> MPEG transport streams, using the dvbs2rx library
// (third_party/dvbs2rx, copied from Kilid) and its LDPC decoder (third_party/ldpc).
#include "tools/ToolUtil.h"

#include "dsp/Nco.h"
#include "dsp/Resampler.h"

#include <dvbs2rx/receiver.hpp>
#include <dvbs2rx/ts.hpp>

#include <cmath>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <mutex>

namespace sd {

namespace {

constexpr double kBig = 1e12;
constexpr double kRolloffs[] = {0.35, 0.25, 0.20, 0.15, 0.10, 0.05};
constexpr std::uint64_t kMaxBits = std::uint64_t{1} << 32;     // 512 MB of bits for BitDigger
constexpr std::uint64_t kMaxSymbols = std::uint64_t{1} << 24;  // symbols written to the output tab

const char* streamTypeName(dvbs2rx::StreamType t) {
    switch (t) {
    case dvbs2rx::StreamType::kTransport: return "transport stream";
    case dvbs2rx::StreamType::kGenericPacketized: return "generic packetized";
    case dvbs2rx::StreamType::kGenericContinuous: return "generic continuous";
    case dvbs2rx::StreamType::kGseHem: return "GSE (high efficiency)";
    }
    return "unknown";
}

/// Everything the frame callback (on the receiver's FEC thread) collects.
struct Collector {
    enum class BitsMode { TsPackets, DataFields, BbFrames, None };

    struct Stream {
        dvbs2rx::StreamType type = dvbs2rx::StreamType::kTransport;
        std::unique_ptr<dvbs2rx::TsDeframer> ts;
        std::FILE* file = nullptr;
        std::string path;
        std::uint64_t frames = 0;
        std::uint64_t packets = 0;
        bool broken = false; ///< frames were lost since the last one of this stream
        std::string modcod;
    };

    std::mutex mutex;
    BitsMode bitsMode = BitsMode::TsPackets;
    std::string tsPath; ///< "" = do not write
    BitBuffer bits;
    bool bitsFull = false;
    int bitsStream = -1; ///< ISI whose bits go to BitDigger (the first stream seen)
    std::map<int, Stream> streams;
    std::map<std::string, std::uint64_t> modcods;
    std::uint64_t failed = 0;
    std::uint64_t ok = 0;
    float esn0 = 0.0F;
    float cfo = 0.0F;
    std::string error;

    ~Collector() {
        for (auto& [isi, s] : streams) {
            if (s.file) std::fclose(s.file);
        }
    }

    void pushBytes(std::span<const std::uint8_t> bytes) {
        if (bitsFull) return;
        if (bits.size() + bytes.size() * 8 > kMaxBits) {
            bitsFull = true;
            return;
        }
        for (std::uint8_t b : bytes) bits.pushBits(b, 8);
    }

    std::string pathFor(int isi) const {
        if (isi < 0 || streams.empty() || streams.begin()->first == isi) return tsPath;
        // Further streams of a multi-stream signal: name_isi<N>.ts next to the first.
        const auto dot = tsPath.rfind('.');
        const auto slash = tsPath.find_last_of("/\\");
        const bool hasExt = dot != std::string::npos && (slash == std::string::npos || dot > slash);
        return (hasExt ? tsPath.substr(0, dot) : tsPath) + "_isi" + std::to_string(isi) + (hasExt ? tsPath.substr(dot) : ".ts");
    }

    void frame(const dvbs2rx::FrameResult& f) {
        std::lock_guard lock(mutex);
        esn0 = f.esn0_db;
        cfo = f.cfo;
        if (!f.fec.bch_ok) {
            // A lost frame: every stream continues after a gap.
            ++failed;
            for (auto& [isi, s] : streams) s.broken = true;
            return;
        }
        ++ok;
        ++modcods[std::string(f.modcod->name) + (f.pilots ? ", pilots" : "")];
        if (!f.header) return; // BBHEADER CRC-8 failed
        const dvbs2rx::BbHeader& h = *f.header;
        const int isi = h.single_stream ? -1 : static_cast<int>(h.isi);
        const bool isNew = !streams.count(isi);
        Stream& s = streams[isi];
        if (isNew) {
            s.type = h.stream;
            if (h.stream == dvbs2rx::StreamType::kTransport) {
                s.ts = std::make_unique<dvbs2rx::TsDeframer>([this, isi](std::span<const std::uint8_t, 188> p) { packet(isi, p); });
                if (!tsPath.empty()) {
                    s.path = pathFor(isi);
                    s.file = std::fopen(s.path.c_str(), "wb");
                    if (!s.file && error.empty()) error = "Cannot create " + s.path;
                }
            }
            if (bitsStream == -2) bitsStream = isi; // first stream seen
        }
        ++s.frames;
        s.modcod = std::string(f.modcod->name);
        const std::size_t dataBytes = std::min<std::size_t>(h.dfl / 8u, f.bbframe.size() > 10 ? f.bbframe.size() - 10 : 0);
        const auto data = f.bbframe.subspan(10, dataBytes);
        if (s.ts) s.ts->push(h, data, !s.broken);
        s.broken = false;
        if (isi == bitsStream) {
            if (bitsMode == BitsMode::DataFields) pushBytes(data);
            else if (bitsMode == BitsMode::BbFrames) pushBytes(f.bbframe);
        }
    }

    void packet(int isi, std::span<const std::uint8_t, 188> p) {
        Stream& s = streams[isi];
        ++s.packets;
        if (s.file) std::fwrite(p.data(), 1, p.size(), s.file);
        if (bitsMode == BitsMode::TsPackets && isi == bitsStream) pushBytes(p);
    }
};

} // namespace

void registerDvbs2Tools(ToolSink& sink) {
    std::vector<std::string> rolloffs;
    for (double r : kRolloffs) rolloffs.push_back(fmtNum("%.2f", r));
    addTool(
        sink,
        {"demod.dvbs2", "DVB-S2 / S2X Receiver", "Demodulation",
         "Receives a DVB-S2 (EN 302 307-1) or DVB-S2X (EN 302 307-2) carrier: frame synchronisation, carrier and "
         "timing recovery, PL descrambling, demapping, LDPC and BCH decoding, BBFRAMEs and MPEG transport streams. "
         "All DVB-S2 MODCODs and the DVB-S2X MODCODs up to 32APSK, normal and short frames, pilots on or off, "
         "CCM / VCM / ACM, single or multiple input streams. Center the carrier (or give its offset) and enter the "
         "symbol rate; a band selection can be cut out first with Filter > Extract Channel. Writes the transport "
         "stream(s) to a .ts file, opens the equalised symbols in a new tab and gives the bits for BitDigger."},
        {ParamDef::real("rate", "Symbol rate", 5e6, 1.0, kBig, "Bd", Fill::SymbolRate),
         ParamDef::real("carrier", "Carrier offset", 0.0, -kBig, kBig, "Hz", Fill::Carrier,
                        "Frequency of the carrier relative to 0 Hz. The receiver finds offsets up to about 15 % of the "
                        "symbol rate by itself."),
         ParamDef::choice("rolloff", "Roll-off", rolloffs, 2, "DVB-S2: 0.35, 0.25, 0.20; DVB-S2X also 0.15, 0.10, 0.05"),
         ParamDef::integer("gold", "PL scrambling code (Gold n)", 0, 0, 262141, "0 for almost all broadcasts"),
         ParamDef::integer("iterations", "LDPC iterations (maximum)", 50, 1, 500),
         ParamDef::boolean("int8", "Fast 8-bit LDPC (about 0.1 dB worse)", false),
         ParamDef::choice("bits", "Bits for BitDigger", {"TS packets", "BBFRAME data fields", "Whole BBFRAMEs (with header)", "None"}, 0,
                          "Taken from the first stream; data fields are what generic and GSE streams carry."),
         [] {
             ParamDef p;
             p.id = "ts";
             p.label = "Transport stream file (empty = do not write)";
             p.type = ParamDef::Type::SaveFile;
             p.choices = {"MPEG transport stream (*.ts);;All files (*)"};
             p.tooltip = "Further streams of a multi-stream signal go to <name>_isi<N>.ts";
             return p;
         }()},
        [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& control) {
            const double fs = in.info.sampleRate;
            const double rs = v.real("rate");
            const double offset = v.real("carrier");
            const double rolloff = kRolloffs[std::clamp<std::size_t>(static_cast<std::size_t>(v.integer("rolloff")), 0, 5)];

            // The receiver runs at a fractional number of samples per symbol >= 1.5; very oversampled input is
            // brought down to about 2.5 samples per symbol first (cheaper, same result).
            std::unique_ptr<Resampler> resampler;
            double sps = fs / rs;
            if (sps > 4.0) {
                std::uint64_t up = 1, down = 1;
                rationalApproximation(2.5 / sps, 4096, up, down);
                resampler = std::make_unique<Resampler>(up, down, 0.8, 60.0);
                sps *= static_cast<double>(up) / static_cast<double>(down);
            }

            auto col = std::make_shared<Collector>();
            col->tsPath = v.text("ts");
            col->bitsMode = static_cast<Collector::BitsMode>(std::clamp<std::int64_t>(v.integer("bits"), 0, 3));
            col->bitsStream = -2; // set by the first stream seen

            dvbs2rx::ReceiverConfig cfg;
            cfg.samples_per_symbol = sps;
            cfg.rolloff = rolloff;
            cfg.gold_n = static_cast<int>(v.integer("gold"));
            cfg.ldpc.max_iterations = static_cast<int>(v.integer("iterations"));
            cfg.ldpc.int8 = v.flag("int8");
            cfg.ldpc.threads = 0; // all cores
            cfg.deliver_failed_frames = true;
            cfg.block_when_busy = true; // a file: wait for the decoder instead of dropping frames
            // Declared after the collector so it is destroyed (and its FEC thread joined) first.
            auto rx = std::make_unique<dvbs2rx::Receiver>(cfg, [col](const dvbs2rx::FrameResult& f) { col->frame(f); });

            Nco nco(-offset / fs);
            std::vector<cf> tmp;
            std::uint64_t lastDetected = 0;
            std::uint64_t symbolsOut = 0;
            std::deque<cf> recent;
            auto takeConstellation = [&] {
                const dvbs2rx::ReceiverStats st = rx->stats();
                if (st.frames_detected == lastDetected) return;
                lastDetected = st.frames_detected;
                const auto c = rx->constellation();
                if (symbolsOut < kMaxSymbols) {
                    out.samples.write(reinterpret_cast<const cf*>(c.data()), c.size());
                    symbolsOut += c.size();
                }
                for (const auto& s : c) {
                    recent.push_back(cf(s.real(), s.imag()));
                    if (recent.size() > 4000) recent.pop_front();
                }
            };
            auto feed = [&](std::vector<cf>& block) {
                if (offset != 0.0) nco.mix(block.data(), block.size());
                if (resampler) {
                    tmp.clear();
                    resampler->process(block.data(), block.size(), tmp);
                    block.swap(tmp);
                }
                rx->process(std::span<const dvbs2rx::Complex>(reinterpret_cast<const dvbs2rx::Complex*>(block.data()), block.size()));
                takeConstellation();
            };
            if (!forEachBlock(in, control, feed)) return;
            if (resampler) {
                tmp.clear();
                resampler->flush(tmp);
                rx->process(std::span<const dvbs2rx::Complex>(reinterpret_cast<const dvbs2rx::Complex*>(tmp.data()), tmp.size()));
            }
            rx->flush();
            takeConstellation();
            const dvbs2rx::ReceiverStats st = rx->stats();
            rx.reset(); // FEC thread done: the collector is ours alone now

            std::lock_guard lock(col->mutex);
            for (auto& [isi, s] : col->streams) {
                if (s.file) {
                    std::fclose(s.file);
                    s.file = nullptr;
                }
            }
            out.bits = std::move(col->bits);
            out.bitsPerSymbol = 0;
            out.constellation.assign(recent.begin(), recent.end());
            out.info.sampleRate = rs;
            out.info.centerFrequency = 0.0;
            out.info.complex = true;
            out.outputName = "DVB-S2 symbols";
            const double cfoHz = static_cast<double>(st.cfo) * rs;
            if (st.frames_detected > 0) {
                out.measurements["carrier"] = offset + cfoHz;
                out.measurements["symbol_rate"] = rs;
            }

            std::string r = "DVB-S2 / S2X reception, " + baudText(rs) + fmtNum(", roll-off %.2f", rolloff) +
                            fmtNum(", %.2f samples/symbol\n", sps);
            r += st.locked ? "  Locked\n" : (st.frames_detected ? "  Lock lost at the end\n" : "  No frame found (check the symbol rate, carrier, roll-off and Gold code)\n");
            r += "  PL frames: " + std::to_string(st.frames_detected) + " detected, " + std::to_string(st.frames_ok) + " decoded, " +
                 std::to_string(st.frames_failed) + " FEC failures, " + std::to_string(st.dummy_frames) + " dummy, " +
                 std::to_string(st.unsupported_frames) + " unsupported MODCOD, " + std::to_string(st.header_crc_errors) +
                 " BBHEADER errors, " + std::to_string(st.sync_losses) + " sync losses\n";
            if (st.frames_detected > 0) {
                r += fmtNum("  Es/N0 %.1f dB", st.esn0_db) + ", carrier offset " + hzText(offset + cfoHz) +
                     fmtNum(" (%+.1f Hz found by the receiver)", cfoHz) + fmtNum(", symbol clock %+.1f ppm", st.timing_offset * 1e6) +
                     fmtNum(", LDPC %.1f iterations\n", st.ldpc_iterations);
            }
            if (!col->modcods.empty()) {
                r += "  MODCODs:";
                for (const auto& [name, n] : col->modcods) r += " " + name + " (" + std::to_string(n) + ")";
                r += "\n";
            }
            for (const auto& [isi, s] : col->streams) {
                r += "  Stream " + (isi < 0 ? std::string("(single)") : "ISI " + std::to_string(isi)) + ": " + streamTypeName(s.type) +
                     ", " + std::to_string(s.frames) + " BBFRAMEs";
                if (s.ts) {
                    const auto& ts = s.ts->stats();
                    r += ", " + std::to_string(ts.packets) + " TS packets (" + std::to_string(ts.null_packets) + " null re-inserted, " +
                         std::to_string(ts.crc_errors) + " CRC errors, " + std::to_string(ts.resyncs) + " resyncs)";
                    if (!s.path.empty()) r += " -> " + s.path;
                }
                r += "\n";
            }
            if (!col->tsPath.empty() && col->streams.empty()) r += "  No transport stream found: nothing written.\n";
            if (!col->error.empty()) r += "  " + col->error + "\n";
            if (!out.bits.empty()) {
                r += "  Bits for BitDigger: " + std::to_string(out.bits.size()) + " (" +
                     std::vector<std::string>{"TS packets", "BBFRAME data fields", "whole BBFRAMEs"}[static_cast<std::size_t>(col->bitsMode)] +
                     (col->bitsFull ? ", stopped at 512 MB" : "") + ")\n";
            }
            r += "  The new tab holds the equalised data symbols of the frames (" + std::to_string(symbolsOut) + ").\n";
            out.report = r;
        },
        [](const ParamValues& v, const ToolInput& in) -> std::string {
            const double rs = v.real("rate");
            if (rs <= 0) return "Enter the symbol rate.";
            if (in.info.sampleRate / rs < 1.5) return "The symbol rate is too high for the sample rate (need 1.5 samples/symbol or more).";
            if (in.length() < 20000) return "The input is too short for DVB-S2 frames.";
            return {};
        });
}

} // namespace sd

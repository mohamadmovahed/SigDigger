// SPDX-License-Identifier: GPL-3.0-or-later
// DVB-S2 test signals: a transport stream sent with the reference modulator of dvbs2rx.
#pragma once

#include "core/Types.h"
#include "dsp/Nco.h"

#include <dvbs2rx/bbframe.hpp>
#include <dvbs2rx/fec.hpp>
#include <dvbs2rx/modcod.hpp>
#include <dvbs2rx/modulator.hpp>

#include <array>
#include <cmath>
#include <random>
#include <stdexcept>
#include <vector>

namespace sd::test {

using Packet = std::array<std::uint8_t, 188>;

struct Sent {
    std::vector<cf> iq;
    std::vector<Packet> packets;
};

/// `frames` BBFRAMEs of a transport stream (high-efficiency mode: sync bytes removed, packets run across frames),
/// modulated at `sps` samples per symbol, shifted by `cfo` (cycles per sample), Es/N0 `esn0Db`.
inline Sent transmit(const char* modcodName, dvbs2rx::FrameSize size, bool pilots, int frames, int sps, double rolloff,
              double cfo, double esn0Db) {
    const dvbs2rx::ModCod* m = dvbs2rx::findModCod(modcodName, size);
    if (!m) throw std::invalid_argument("unknown MODCOD");
    dvbs2rx::FecCodec probe(*m, dvbs2rx::LdpcSettings{1, 1, false});
    const std::size_t kbch = probe.kbch();
    const std::size_t fieldBytes = (kbch - 80) / 8;
    // Enough packets for all frames.
    const std::size_t nPackets = static_cast<std::size_t>(frames) * fieldBytes / 187 + 2;
    Sent s;
    std::mt19937 rng(7);
    std::vector<std::uint8_t> stream;
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < nPackets; ++i) {
        Packet p;
        for (auto& b : p) b = static_cast<std::uint8_t>(rng());
        p[0] = 0x47;
        p[1] &= 0x1F; // never the null PID
        s.packets.push_back(p);
        starts.push_back(stream.size());
        stream.insert(stream.end(), p.begin() + 1, p.end()); // HEM: sync byte removed
    }
    dvbs2rx::Modulator mod;
    std::vector<dvbs2rx::Complex> symbols;
    for (int f = 0; f < frames; ++f) {
        const std::size_t off = static_cast<std::size_t>(f) * fieldBytes;
        dvbs2rx::BbHeader h;
        h.stream = dvbs2rx::StreamType::kTransport;
        h.hem = true;
        h.upl = 188 * 8;
        h.sync = 0x47;
        h.syncd = 0xFFFF;
        for (std::size_t st : starts) {
            if (st >= off && st < off + fieldBytes) {
                h.syncd = static_cast<std::uint16_t>((st - off) * 8);
                break;
            }
        }
        std::vector<std::uint8_t> bits(fieldBytes * 8);
        dvbs2rx::unpackBits(std::span<const std::uint8_t>(stream.data() + off, fieldBytes), bits);
        const auto bb = dvbs2rx::makeBbFrame(h, bits, kbch);
        const auto pl = mod.plframe(*m, pilots, bb);
        symbols.insert(symbols.end(), pl.begin(), pl.end());
    }
    const auto iq = dvbs2rx::Modulator::shape(symbols, sps, rolloff);
    s.iq.resize(iq.size());
    std::normal_distribution<float> noise(0.0f, static_cast<float>(std::sqrt(sps / std::pow(10.0, esn0Db / 10.0) / 2.0)));
    for (std::size_t i = 0; i < iq.size(); ++i) s.iq[i] = cf(iq[i].real(), iq[i].imag()) + cf(noise(rng), noise(rng));
    Nco nco(cfo);
    nco.mix(s.iq.data(), s.iq.size());
    return s;
}


} // namespace sd::test

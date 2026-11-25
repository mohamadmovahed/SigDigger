// SPDX-License-Identifier: GPL-3.0-or-later
#include "tools/Dvbs2Live.h"

#include "dsp/Nco.h"
#include "dsp/Resampler.h"

#include <dvbs2rx/receiver.hpp>
#include <dvbs2rx/ts.hpp>

#include <algorithm>
#include <mutex>
#include <stdexcept>

namespace sd {

std::vector<double> dvbs2Rolloffs() {
    return {0.35, 0.25, 0.20, 0.15, 0.10, 0.05};
}

struct Dvbs2Live::Impl {
    Dvbs2Settings settings;
    double sps = 0.0;
    Nco nco;
    std::unique_ptr<Resampler> resampler;
    std::vector<cf> work;
    std::vector<cf> resampled;
    // Filled by the frame callback (the receiver's FEC thread).
    mutable std::mutex mutex;
    Dvbs2Status fromFrames;
    std::map<int, std::unique_ptr<dvbs2rx::TsDeframer>> ts;
    std::map<int, bool> broken;
    std::unique_ptr<dvbs2rx::Receiver> rx; // last: destroyed (FEC thread joined) first

    explicit Impl(const Dvbs2Settings& s) : settings(s), nco(-s.carrierOffset / s.sampleRate) {
        if (s.sampleRate <= 0 || s.symbolRate <= 0) throw std::invalid_argument("The sample rate and symbol rate must be above 0.");
        sps = s.sampleRate / s.symbolRate;
        if (sps < 1.5) throw std::invalid_argument("The symbol rate is too high for the sample rate (need 1.5 samples/symbol or more).");
        if (sps > 4.0) {
            // Very oversampled input: down to about 2.5 samples per symbol first (cheaper, same result).
            std::uint64_t up = 1, down = 1;
            rationalApproximation(2.5 / sps, 4096, up, down);
            resampler = std::make_unique<Resampler>(up, down, 0.8, 60.0);
            sps *= static_cast<double>(up) / static_cast<double>(down);
        }
        dvbs2rx::ReceiverConfig cfg;
        cfg.samples_per_symbol = sps;
        cfg.rolloff = s.rolloff;
        cfg.gold_n = s.gold;
        cfg.ldpc.max_iterations = s.ldpcIterations;
        cfg.ldpc.int8 = s.ldpcInt8;
        cfg.ldpc.threads = s.ldpcThreads;
        cfg.deliver_failed_frames = true;
        cfg.block_when_busy = true;
        cfg.max_latency_symbols = static_cast<std::size_t>(std::max(1.0, s.maxLatency * s.symbolRate));
        rx = std::make_unique<dvbs2rx::Receiver>(cfg, [this](const dvbs2rx::FrameResult& f) { frame(f); });
    }

    void frame(const dvbs2rx::FrameResult& f) {
        std::lock_guard lock(mutex);
        if (!f.fec.bch_ok) {
            for (auto& [isi, b] : broken) b = true;
            return;
        }
        fromFrames.modcod = std::string(f.modcod->name);
        fromFrames.pilots = f.pilots;
        ++fromFrames.modcods[fromFrames.modcod + (f.pilots ? ", pilots" : "")];
        if (!f.header) return;
        const dvbs2rx::BbHeader& h = *f.header;
        switch (h.stream) {
        case dvbs2rx::StreamType::kTransport: fromFrames.streamType = "TS"; break;
        case dvbs2rx::StreamType::kGseHem: fromFrames.streamType = "GSE"; break;
        default: fromFrames.streamType = "generic"; break;
        }
        if (h.stream != dvbs2rx::StreamType::kTransport) return;
        const int isi = h.single_stream ? -1 : h.isi;
        auto& d = ts[isi];
        if (!d) d = std::make_unique<dvbs2rx::TsDeframer>([this](std::span<const std::uint8_t, 188>) { ++fromFrames.tsPackets; });
        const std::size_t bytes = std::min<std::size_t>(h.dfl / 8u, f.bbframe.size() > 10 ? f.bbframe.size() - 10 : 0);
        const std::uint64_t crcBefore = d->stats().crc_errors;
        d->push(h, f.bbframe.subspan(10, bytes), !broken[isi]);
        broken[isi] = false;
        fromFrames.tsCrcErrors += d->stats().crc_errors - crcBefore;
    }
};

Dvbs2Live::Dvbs2Live(const Dvbs2Settings& settings) : m(std::make_unique<Impl>(settings)) {}

Dvbs2Live::~Dvbs2Live() {
    m->rx.reset(); // join the FEC thread while the rest still exists
}

void Dvbs2Live::process(const cf* samples, std::size_t n) {
    m->work.assign(samples, samples + n);
    if (m->settings.carrierOffset != 0.0) m->nco.mix(m->work.data(), n);
    const std::vector<cf>* in = &m->work;
    if (m->resampler) {
        m->resampled.clear();
        m->resampler->process(m->work.data(), n, m->resampled);
        in = &m->resampled;
    }
    m->rx->process(std::span<const dvbs2rx::Complex>(reinterpret_cast<const dvbs2rx::Complex*>(in->data()), in->size()));
}

void Dvbs2Live::flush() {
    if (m->resampler) {
        m->resampled.clear();
        m->resampler->flush(m->resampled);
        m->rx->process(std::span<const dvbs2rx::Complex>(reinterpret_cast<const dvbs2rx::Complex*>(m->resampled.data()), m->resampled.size()));
    }
    m->rx->flush();
}

Dvbs2Status Dvbs2Live::status() const {
    Dvbs2Status s;
    {
        std::lock_guard lock(m->mutex);
        s = m->fromFrames;
    }
    const dvbs2rx::ReceiverStats st = m->rx->stats();
    s.locked = st.locked;
    s.framesDetected = st.frames_detected;
    s.framesOk = st.frames_ok;
    s.framesFailed = st.frames_failed;
    s.dummyFrames = st.dummy_frames;
    s.unsupportedFrames = st.unsupported_frames;
    s.headerErrors = st.header_crc_errors;
    s.syncLosses = st.sync_losses;
    s.esn0Db = st.esn0_db;
    s.carrierHz = m->settings.carrierOffset + static_cast<double>(st.cfo) * m->settings.symbolRate;
    s.clockPpm = static_cast<double>(st.timing_offset) * 1e6;
    s.ldpcIterations = st.ldpc_iterations;
    s.samplesPerSymbol = m->sps;
    if (st.frames_detected > 0) {
        if (const dvbs2rx::ModCod* mc = dvbs2rx::findModCod(st.last_pls)) {
            s.headerModcod = std::string(mc->name);
        }
    }
    return s;
}

std::vector<cf> Dvbs2Live::constellation() const {
    const auto c = m->rx->constellation();
    std::vector<cf> out(c.size());
    for (std::size_t i = 0; i < c.size(); ++i) out[i] = cf(c[i].real(), c[i].imag());
    return out;
}

const Dvbs2Settings& Dvbs2Live::settings() const {
    return m->settings;
}

} // namespace sd

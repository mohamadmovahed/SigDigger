// SPDX-License-Identifier: GPL-3.0-or-later
// Demodulators: AM, FM, PSK / QAM, FSK and ASK / OOK. Digital demodulators output the symbols as a new tab and
// the bits, which can be opened in BitDigger.
#include "tools/ToolUtil.h"

#include "dsp/Demod.h"
#include "dsp/Fir.h"
#include "dsp/Nco.h"
#include "dsp/Resampler.h"

#include <cmath>
#include <deque>

namespace sd {

namespace {

constexpr double kBig = 1e12;

/// Brings a signal to a working rate of about `targetSps` samples per symbol (only when it has many more, or
/// fewer than 2). Returns the resulting samples per symbol.
struct SpsAdapter {
    std::unique_ptr<Resampler> resampler;
    double sps;

    SpsAdapter(double inSps, double targetSps) : sps(inSps) {
        if (inSps > 2.0 * targetSps || inSps < 2.0) {
            std::uint64_t up = 1, down = 1;
            rationalApproximation(targetSps / inSps, 1024, up, down);
            resampler = std::make_unique<Resampler>(up, down, 0.9, 60.0);
            sps = inSps * static_cast<double>(up) / static_cast<double>(down);
        }
    }
    void process(std::vector<cf>& block, std::vector<cf>& tmp) {
        if (!resampler) return;
        tmp.clear();
        resampler->process(block.data(), block.size(), tmp);
        block.swap(tmp);
    }
    void flush(std::vector<cf>& out) {
        if (resampler) resampler->flush(out);
    }
};

std::string rateCheck(const ParamValues& v, const ToolInput& in, const char* id = "rate") {
    const double rs = v.real(id);
    if (rs <= 0) return "Enter the symbol rate (estimate it with Analysis > Estimate Symbol Rate).";
    if (in.info.sampleRate / rs < 1.5) return "The symbol rate is too high for the sample rate (need 1.5 samples/symbol or more).";
    if (in.length() < 64) return "The input range is too short.";
    return {};
}

/// Phase index (0..m-1) of a constellation point, counted from the first point (whole multiples of 2 pi / m,
/// so rounding is safe).
std::uint32_t phaseIndex(cf point, cf first, unsigned m) {
    const double a = std::remainder(std::arg(point) - std::arg(first), kTwoPi);
    const long k = std::lround(a / (kTwoPi / m));
    return static_cast<std::uint32_t>(((k % static_cast<long>(m)) + static_cast<long>(m)) % static_cast<long>(m));
}

} // namespace

void registerDemodTools(ToolSink& sink) {
    addTool(sink, {"demod.am", "AM Demodulator", "Demodulation",
                   "Envelope detector: outputs |x| as a real signal, optionally without its DC part (the carrier)."},
            {ParamDef::boolean("dc", "Remove DC (carrier level)", true)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const bool dc = v.flag("dc");
                double avg = -1.0;
                const double a = std::exp(-kTwoPi * 10.0 / in.info.sampleRate); // 10 Hz DC tracker
                forEachBlock(in, c, [&](std::vector<cf>& b) {
                    for (cf& s : b) {
                        const double m = std::abs(s);
                        if (avg < 0) avg = m;
                        avg = a * avg + (1 - a) * m;
                        s = cf(static_cast<float>(dc ? m - avg : m), 0.0f);
                    }
                    out.samples.write(b);
                });
                out.info.complex = false;
                out.info.centerFrequency = 0.0;
                out.outputName = "AM audio";
            });

    addTool(sink, {"demod.fm", "FM Demodulator", "Demodulation",
                   "Quadrature discriminator: outputs the instantaneous frequency divided by the maximum deviation "
                   "(so full deviation is 1.0), with optional de-emphasis for broadcast audio. Center the signal "
                   "first (Frequency Shift or Extract Channel)."},
            {ParamDef::real("deviation", "Maximum deviation", 5e3, 1e-3, kBig, "Hz"),
             ParamDef::choice("deemph", "De-emphasis", {"None", "50 \xC2\xB5s (Europe)", "75 \xC2\xB5s (Americas)"}, 0)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const double fs = in.info.sampleRate;
                const double k = fs / (kTwoPi * v.real("deviation"));
                const int de = static_cast<int>(v.integer("deemph"));
                const double tau = de == 1 ? 50e-6 : de == 2 ? 75e-6 : 0.0;
                const double alpha = tau > 0 ? 1.0 - std::exp(-1.0 / (fs * tau)) : 1.0;
                double y = 0.0;
                cf prev(1, 0);
                forEachBlock(in, c, [&](std::vector<cf>& b) {
                    for (cf& s : b) {
                        const double f = std::arg(s * std::conj(prev)) * k;
                        prev = s;
                        y += alpha * (f - y);
                        s = cf(static_cast<float>(y), 0.0f);
                    }
                    out.samples.write(b);
                });
                out.info.complex = false;
                out.info.centerFrequency = 0.0;
                out.outputName = "FM audio";
            });

    addTool(sink, {"demod.psk", "PSK / QAM Demodulator", "Demodulation",
                   "Coherent demodulator: carrier offset removal, root-raised-cosine matched filter, Gardner symbol "
                   "timing recovery, decision-directed carrier tracking and slicing to bits (Gray coded). Opens the "
                   "symbols (one sample per symbol) in a new tab and gives the bits for BitDigger. The carrier phase "
                   "is ambiguous (BPSK: 2, QPSK/QAM: 4, 8PSK: 8 ways); use differential decoding when the signal is "
                   "differentially encoded, or resolve it in BitDigger."},
            {ParamDef::choice("mod", "Modulation", modulationNames(), 1),
             ParamDef::real("rate", "Symbol rate", 9600.0, 1e-6, kBig, "Bd", Fill::SymbolRate),
             ParamDef::real("carrier", "Carrier offset", 0.0, -kBig, kBig, "Hz", Fill::Carrier,
                            "Frequency of the signal's center relative to 0 Hz (Analysis > Carrier Analysis estimates it)."),
             ParamDef::real("rolloff", "RRC roll-off", 0.35, 0.05, 1.0),
             ParamDef::boolean("mf", "Matched filter (RRC)", true),
             ParamDef::real("tbw", "Timing loop bandwidth", 0.01, 0.0005, 0.1, "", Fill::None, "Relative to the symbol rate."),
             ParamDef::real("cbw", "Carrier loop bandwidth", 0.01, 0.0, 0.1, "", Fill::None, "Relative to the symbol rate; 0 = no carrier tracking."),
             ParamDef::boolean("diff", "Differential decoding (PSK)", false)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const auto mod = static_cast<Modulation>(v.integer("mod"));
                const Constellation cons = makeConstellation(mod);
                const double fs = in.info.sampleRate;
                const double rs = v.real("rate");
                Nco nco(-v.real("carrier") / fs);
                SpsAdapter adapt(fs / rs, 4.0);
                const double sps = adapt.sps;
                FirFilter mf(designRrc(v.real("rolloff"), sps, 10));
                Agc agc(1.0, 2e-4);
                SymbolSync sync(sps, v.real("tbw"));
                CarrierSync carrier(cons, v.real("cbw"));
                const bool track = v.real("cbw") > 0;
                const bool useMf = v.flag("mf");
                const bool diff = v.flag("diff");
                const bool isPsk = mod == Modulation::BPSK || mod == Modulation::QPSK || mod == Modulation::PSK8;
                const unsigned m = static_cast<unsigned>(cons.points.size());
                Agc symAgc(1.0, 2e-3);
                std::vector<cf> tmp, filtered, symbols;
                std::uint32_t prevIndex = 0;
                double evmErr = 0.0, evmRef = 0.0;
                std::size_t count = 0;
                std::deque<cf> recent;
                auto handleSymbols = [&](std::vector<cf>& syms) {
                    symAgc.process(syms.data(), syms.size());
                    for (cf& s : syms) {
                        if (track) s = carrier.process(s);
                        const std::size_t k = cons.nearest(s);
                        const cf d = cons.points[k];
                        if (count > 200) {
                            evmErr += std::norm(s - d);
                            evmRef += std::norm(d);
                        }
                        ++count;
                        if (diff && isPsk) {
                            const std::uint32_t idx = phaseIndex(d, cons.points[0], m);
                            const std::uint32_t delta = (idx + m - prevIndex) % m;
                            prevIndex = idx;
                            out.bits.pushBits(m == 2 ? delta : (delta ^ (delta >> 1)), cons.bitsPerSymbol);
                        } else {
                            out.bits.pushBits(cons.labels[k], cons.bitsPerSymbol);
                        }
                        recent.push_back(s);
                        if (recent.size() > 4000) recent.pop_front();
                    }
                    out.samples.write(syms);
                };
                auto stage = [&](std::vector<cf>& b) {
                    nco.mix(b.data(), b.size());
                    adapt.process(b, tmp);
                    filtered.clear();
                    if (useMf) mf.process(b.data(), b.size(), filtered);
                    else filtered = b;
                    agc.process(filtered.data(), filtered.size());
                    symbols.clear();
                    sync.process(filtered.data(), filtered.size(), symbols);
                    handleSymbols(symbols);
                };
                if (!forEachBlock(in, c, stage)) return;
                // Flush the filters.
                std::vector<cf> tail;
                adapt.flush(tail);
                filtered.clear();
                if (useMf) {
                    mf.process(tail.data(), tail.size(), filtered);
                    mf.flush(filtered);
                } else {
                    filtered = tail;
                }
                agc.process(filtered.data(), filtered.size());
                symbols.clear();
                sync.process(filtered.data(), filtered.size(), symbols);
                handleSymbols(symbols);

                out.info.sampleRate = rs;
                out.info.centerFrequency = 0.0;
                out.info.complex = true;
                out.bitsPerSymbol = cons.bitsPerSymbol;
                out.constellation.assign(recent.begin(), recent.end());
                out.outputName = cons.name + " symbols";
                std::string r = cons.name + " demodulation\n";
                r += "  Symbols: " + std::to_string(count) + ", bits: " + std::to_string(out.bits.size()) + "\n";
                if (evmRef > 0) {
                    const double evm = std::sqrt(evmErr / evmRef);
                    r += "  EVM " + fmtNum("%.1f %%", evm * 100) + ", MER " + fmtNum("%.1f dB\n", -20 * std::log10(std::max(evm, 1e-9)));
                }
                r += "  Symbol rate tracked: " + baudText(rs * sps / sync.period()) +
                     fmtNum(" (%+.1f ppm)\n", (sps / sync.period() - 1.0) * 1e6);
                if (track) {
                    r += "  Residual carrier: " + hzText(carrier.frequency() / kTwoPi * rs) + "\n";
                }
                r += diff ? "  Differential decoding: on\n" : "  Phase ambiguity: try the rotations if no sync word is found.\n";
                out.report = r;
            },
            [](const ParamValues& v, const ToolInput& in) { return rateCheck(v, in); });

    addTool(sink, {"demod.fsk", "FSK Demodulator", "Demodulation",
                   "Non-coherent FSK: frequency discriminator, integrate over a symbol, timing recovery and level "
                   "slicing (2 or 4 tones, Gray coded). The tone levels are found from the data. Opens the "
                   "frequency at each symbol in a new tab and gives the bits for BitDigger."},
            {ParamDef::choice("levels", "Tones", {"2 (2-FSK, MSK, GFSK)", "4 (4-FSK)"}, 0),
             ParamDef::real("rate", "Symbol rate", 9600.0, 1e-6, kBig, "Bd", Fill::SymbolRate),
             ParamDef::real("carrier", "Center frequency", 0.0, -kBig, kBig, "Hz", Fill::Carrier,
                            "Middle between the tones, relative to 0 Hz."),
             ParamDef::real("tbw", "Timing loop bandwidth", 0.01, 0.0005, 0.1),
             ParamDef::boolean("invert", "Invert (higher tone = 0)", false)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const unsigned m = v.integer("levels") == 1 ? 4 : 2;
                const double fs = in.info.sampleRate;
                const double rs = v.real("rate");
                Nco nco(-v.real("carrier") / fs);
                SpsAdapter adapt(fs / rs, 8.0);
                const double sps = adapt.sps;
                const double rate2 = sps * rs;
                // Integrate over about one symbol.
                const auto L = static_cast<std::size_t>(std::max(1.0, std::round(sps)));
                FirFilter integrate(std::vector<float>(L, 1.0f / static_cast<float>(L)));
                SymbolSync sync(sps, v.real("tbw"));
                std::vector<cf> tmp, freq, smooth, syms;
                std::vector<float> f;
                cf prev(1, 0);
                std::vector<float> levelsData;
                std::vector<double> thresholds;
                std::vector<float> pending; // symbols before the levels are known
                double scale = 0.0;
                const bool invert = v.flag("invert");
                auto decide = [&](float x) {
                    unsigned idx = 0;
                    for (double t : thresholds) idx += x > t;
                    if (invert) idx = m - 1 - idx;
                    out.bits.pushBits(m == 2 ? idx : (idx ^ (idx >> 1)), m == 2 ? 1 : 2);
                };
                auto learn = [&]() {
                    const auto centers = kMeans1d(pending, static_cast<int>(m));
                    thresholds.clear();
                    for (std::size_t i = 0; i + 1 < centers.size(); ++i) thresholds.push_back((centers[i] + centers[i + 1]) / 2.0);
                    levelsData.assign(centers.begin(), centers.end());
                    for (float x : pending) decide(x);
                    pending.clear();
                };
                auto stage = [&](std::vector<cf>& b) {
                    nco.mix(b.data(), b.size());
                    adapt.process(b, tmp);
                    f.clear();
                    instantaneousFrequency(b.data(), b.size(), rate2, prev, f);
                    freq.resize(f.size());
                    for (std::size_t i = 0; i < f.size(); ++i) freq[i] = cf(f[i], 0.0f);
                    smooth.clear();
                    integrate.process(freq.data(), freq.size(), smooth);
                    if (scale == 0.0 && !smooth.empty()) {
                        double acc = 0;
                        for (cf s : smooth) acc += std::norm(s);
                        scale = std::sqrt(acc / static_cast<double>(smooth.size()));
                        if (scale <= 0) scale = 1.0;
                    }
                    for (cf& s : smooth) s /= static_cast<float>(scale);
                    syms.clear();
                    sync.process(smooth.data(), smooth.size(), syms);
                    for (cf& s : syms) {
                        const float x = s.real() * static_cast<float>(scale);
                        s = cf(x, 0.0f);
                        if (thresholds.empty()) {
                            pending.push_back(x);
                            if (pending.size() >= 4000) learn();
                        } else {
                            decide(x);
                        }
                    }
                    out.samples.write(syms);
                };
                if (!forEachBlock(in, c, stage)) return;
                if (!pending.empty()) learn();
                out.info.sampleRate = rs;
                out.info.centerFrequency = 0.0;
                out.info.complex = false;
                out.bitsPerSymbol = m == 2 ? 1 : 2;
                out.outputName = std::to_string(m) + "-FSK symbols";
                std::string r = std::to_string(m) + "-FSK demodulation\n  Tones (relative to the center):";
                for (float l : levelsData) r += " " + hzText(l);
                r += "\n";
                if (levelsData.size() >= 2) {
                    const double spacing = (levelsData.back() - levelsData.front()) / (m - 1);
                    r += "  Tone spacing " + hzText(spacing) + fmtNum(", modulation index h = %.3f\n", spacing / rs);
                }
                r += "  Bits: " + std::to_string(out.bits.size()) + "\n";
                out.report = r;
            },
            [](const ParamValues& v, const ToolInput& in) { return rateCheck(v, in); });

    addTool(sink, {"demod.ask", "ASK / OOK Demodulator", "Demodulation",
                   "Amplitude keying: envelope, integrate over a symbol, timing recovery and level slicing "
                   "(2 levels = OOK / 2-ASK, 4 levels = 4-ASK, Gray coded)."},
            {ParamDef::choice("levels", "Levels", {"2 (OOK / 2-ASK)", "4 (4-ASK)"}, 0),
             ParamDef::real("rate", "Symbol rate", 9600.0, 1e-6, kBig, "Bd", Fill::SymbolRate),
             ParamDef::real("tbw", "Timing loop bandwidth", 0.01, 0.0005, 0.1)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const unsigned m = v.integer("levels") == 1 ? 4 : 2;
                const double fs = in.info.sampleRate;
                const double rs = v.real("rate");
                SpsAdapter adapt(fs / rs, 8.0);
                const double sps = adapt.sps;
                const auto L = static_cast<std::size_t>(std::max(1.0, std::round(sps)));
                FirFilter integrate(std::vector<float>(L, 1.0f / static_cast<float>(L)));
                SymbolSync sync(sps, v.real("tbw"));
                std::vector<cf> tmp, env, smooth, syms;
                double mean = -1.0;
                std::vector<float> pending;
                std::vector<double> thresholds, centers;
                auto decide = [&](float x) {
                    unsigned idx = 0;
                    for (double t : thresholds) idx += x > t;
                    out.bits.pushBits(m == 2 ? idx : (idx ^ (idx >> 1)), m == 2 ? 1 : 2);
                };
                auto learn = [&]() {
                    centers = kMeans1d(pending, static_cast<int>(m));
                    thresholds.clear();
                    for (std::size_t i = 0; i + 1 < centers.size(); ++i) thresholds.push_back((centers[i] + centers[i + 1]) / 2.0);
                    for (float x : pending) decide(x);
                    pending.clear();
                };
                auto stage = [&](std::vector<cf>& b) {
                    adapt.process(b, tmp);
                    env.resize(b.size());
                    for (std::size_t i = 0; i < b.size(); ++i) env[i] = cf(std::abs(b[i]), 0.0f);
                    smooth.clear();
                    integrate.process(env.data(), env.size(), smooth);
                    if (mean < 0 && !smooth.empty()) {
                        double acc = 0;
                        for (cf s : smooth) acc += s.real();
                        mean = acc / static_cast<double>(smooth.size());
                    }
                    // Zero-mean for the timing detector.
                    for (cf& s : smooth) s -= cf(static_cast<float>(mean), 0.0f);
                    syms.clear();
                    sync.process(smooth.data(), smooth.size(), syms);
                    for (cf& s : syms) {
                        const float x = s.real() + static_cast<float>(mean);
                        s = cf(x, 0.0f);
                        if (thresholds.empty()) {
                            pending.push_back(x);
                            if (pending.size() >= 4000) learn();
                        } else {
                            decide(x);
                        }
                    }
                    out.samples.write(syms);
                };
                if (!forEachBlock(in, c, stage)) return;
                if (!pending.empty()) learn();
                out.info.sampleRate = rs;
                out.info.centerFrequency = 0.0;
                out.info.complex = false;
                out.bitsPerSymbol = m == 2 ? 1 : 2;
                out.outputName = m == 2 ? "OOK symbols" : "4-ASK symbols";
                std::string r = std::to_string(m) + "-level ASK demodulation\n  Levels:";
                for (double cx : centers) r += fmtNum(" %.4f", cx);
                r += "\n  Bits: " + std::to_string(out.bits.size()) + "\n";
                out.report = r;
            },
            [](const ParamValues& v, const ToolInput& in) { return rateCheck(v, in); });
}

} // namespace sd

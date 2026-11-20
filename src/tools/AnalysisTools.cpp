// SPDX-License-Identifier: GPL-3.0-or-later
// Blind analysis tools: signal parameters, symbol rate, modulation, carrier lines, bursts.
#include "tools/ToolUtil.h"

#include "dsp/Analysis.h"
#include "dsp/Resampler.h"

#include <cmath>

namespace sd {

namespace {

constexpr double kBig = 1e12;

/// Default size limit of the estimation tools, in millions of samples.
constexpr std::int64_t kDefaultLimitMega = 16;

/// The input range as a stream, limited to the first `limit` million samples: these tools estimate parameters
/// from a part of the signal (select the part to analyze), they do not need the whole recording. When a band is
/// selected and used, it is moved to 0 Hz and filtered (rate about 4x its width). Read block by block.
StreamSpec makeSpec(const ToolInput& in, const ParamValues& v, std::string& note) {
    StreamSpec spec;
    spec.source = &in.source;
    spec.begin = in.begin;
    spec.sampleRate = in.info.sampleRate;
    const auto limit = static_cast<std::uint64_t>(std::max<std::int64_t>(v.integer("limit", kDefaultLimitMega), 1)) * 1'000'000u;
    const std::uint64_t len = std::min<std::uint64_t>(in.length(), limit);
    spec.end = in.begin + len;
    if (v.flag("band") && in.hasBand && in.bandWidth() > 0) {
        spec.band = true;
        spec.center = in.bandCenter();
        spec.bandwidth = in.bandWidth();
        note += "Analyzed the selected band " + hzText(in.bandLow) + " .. " + hzText(in.bandHigh) + " (moved to 0 Hz).\n";
    }
    note += "Input: " + std::to_string(len) + " samples (" + formatTime(static_cast<double>(len) / in.info.sampleRate) + ")";
    if (len < in.length()) {
        note += ", the first " + std::to_string(limit / 1'000'000u) + " M of the " + std::to_string(in.length()) +
                " samples given (select the part to analyze, or raise the limit)";
    }
    note += ".\n";
    return spec;
}

ParamDef limitParam() {
    return ParamDef::integer("limit", "Analyze at most (million samples)", kDefaultLimitMega, 1, 2000,
                             "Estimates use only this many samples from the start of the input. Select the part of the "
                             "signal to analyze; a few hundred thousand symbols are plenty.");
}

ParamDef useBandParam() {
    return ParamDef::boolean("band", "Use only the selected frequency band", true,
                             "When a band is selected in the waterfall or spectrum, it is moved to 0 Hz and filtered "
                             "first, so other signals do not disturb the analysis.");
}

std::string needSamples(const ToolInput& in, std::uint64_t n) {
    return in.length() < n ? "Select at least " + std::to_string(n) + " samples." : std::string();
}

} // namespace

void registerAnalysisTools(ToolSink& sink) {
    addTool(sink, {"analysis.params", "Signal Parameters", "Analysis",
                   "Measures power, peak-to-average ratio, DC offset, IQ imbalance and, from the spectrum, the "
                   "occupied bandwidth, center frequency and SNR."},
            {useBandParam(), limitParam(), ParamDef::choice("fft", "FFT size", {"256", "1024", "4096", "16384", "65536"}, 2)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& control) {
                std::string note;
                const StreamSpec spec = makeSpec(in, v, note);
                const std::size_t fftSize = std::size_t{256} << (2 * v.integer("fft"));
                BlockStream stream(spec);
                const double fs = stream.sampleRate();
                ComplexWelch welch(fftSize, WindowType::BlackmanHarris);
                double p = 0.0, peak = 0.0, ii = 0.0, qq = 0.0, iq = 0.0;
                cd mean(0, 0);
                std::uint64_t count = 0;
                control.setTotal(spec.inputLength());
                std::vector<cf> block;
                while (stream.next(block)) {
                    if (control.cancelled()) return;
                    for (cf s : block) {
                        const double a = std::norm(s);
                        p += a;
                        peak = std::max(peak, a);
                        mean += cd(s);
                        ii += static_cast<double>(s.real()) * s.real();
                        qq += static_cast<double>(s.imag()) * s.imag();
                        iq += static_cast<double>(s.real()) * s.imag();
                    }
                    count += block.size();
                    welch.push(block.data(), block.size());
                    control.setDone(stream.consumed());
                }
                if (count == 0) return;
                const double n = static_cast<double>(count);
                p /= n;
                mean /= n;
                // Covariance of I and Q around their means.
                ii = ii / n - mean.real() * mean.real();
                qq = qq / n - mean.imag() * mean.imag();
                iq = iq / n - mean.real() * mean.imag();
                const Psd psd = welch.result();

                const SpectrumStats st = analyzeSpectrum(psd, fs);
                std::string r = note;
                r += "Mean power: " + fmtNum("%.2f dBFS", 10 * std::log10(std::max(p, 1e-30))) +
                     ", peak " + fmtNum("%.2f dBFS", 10 * std::log10(std::max(peak, 1e-30))) +
                     ", PAPR " + fmtNum("%.2f dB\n", 10 * std::log10(std::max(peak, 1e-30) / std::max(p, 1e-30)));
                r += "DC offset: I " + fmtNum("%.5f", mean.real()) + ", Q " + fmtNum("%.5f", mean.imag()) +
                     fmtNum(" (%.1f dBc)\n", 10 * std::log10(std::max(std::norm(mean), 1e-30) / std::max(p, 1e-30)));
                if (in.info.complex && ii > 0 && qq > 0) {
                    const double gain = 10 * std::log10(ii / qq);
                    const double phase = std::asin(std::clamp(iq / std::sqrt(ii * qq), -1.0, 1.0)) * 180.0 / kPi;
                    r += "IQ imbalance: gain " + fmtNum("%.2f dB", gain) + ", phase " + fmtNum("%.2f deg", phase) +
                         " (meaningful for wide noise-like signals)\n";
                }
                r += "Spectrum (" + std::to_string(fftSize) + "-point FFT, " + std::to_string(psd.averages) + " averages):\n";
                r += "  Noise floor " + fmtNum("%.1f dBFS/bin", st.noiseFloorDb) + ", peak " + fmtNum("%.1f dBFS", st.peakDb) +
                     " at " + hzText(st.peakFrequency) + "\n";
                if (st.signalFound) {
                    r += "  Signal center " + hzText(st.centerFrequency) +
                         (in.info.centerFrequency != 0 ? " (RF " + hzText(in.info.centerFrequency + st.centerFrequency + (v.flag("band") && in.hasBand ? in.bandCenter() : 0.0)) + ")" : std::string()) + "\n";
                    r += "  Occupied bandwidth (99 %): " + hzText(st.occupiedBandwidth) + "  (" + hzText(st.occupiedLow) + " .. " +
                         hzText(st.occupiedHigh) + ")\n";
                    r += "  -3 dB bandwidth " + hzText(st.bandwidth3dB) + ", -10 dB bandwidth " + hzText(st.bandwidth10dB) + "\n";
                    r += "  SNR in the occupied band: " + fmtNum("%.1f dB\n", st.snrDb);
                    const double base = v.flag("band") && in.hasBand ? in.bandCenter() : 0.0;
                    out.measurements["carrier"] = base + st.centerFrequency;
                    out.measurements["bandwidth"] = st.occupiedBandwidth;
                } else {
                    r += "  No signal stands more than 6 dB above the noise floor.\n";
                }
                out.report = r;
            },
            [](const ParamValues&, const ToolInput& in) { return needSamples(in, 64); });

    addTool(sink, {"analysis.symbolrate", "Estimate Symbol Rate", "Analysis",
                   "Finds the symbol rate blindly from spectral lines of the signal's envelope, its sample-to-sample "
                   "changes and its frequency changes (cyclostationary features). Select one signal in time and "
                   "frequency for the best result; more symbols give a sharper estimate."},
            {useBandParam(), limitParam(), ParamDef::real("min", "Lowest rate (0 = auto)", 0.0, 0.0, kBig, "Bd"),
             ParamDef::real("max", "Highest rate (0 = auto)", 0.0, 0.0, kBig, "Bd")},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& control) {
                std::string note;
                const SymbolRateEstimate e = estimateSymbolRate(makeSpec(in, v, note), v.real("min"), v.real("max"), &control);
                if (control.cancelled()) return;
                out.report = note + e.report;
                if (e.best() > 0) {
                    out.measurements["symbol_rate"] = e.best();
                    out.report += "\nBest estimate: " + baudText(e.best()) + " (" +
                                  fmtNum("%.4f", in.info.sampleRate / e.best()) + " samples/symbol at the input rate).\n" +
                                  "It is now offered by the matched filter, resampler and demodulators.\n";
                }
            },
            [](const ParamValues&, const ToolInput& in) { return needSamples(in, 256); });

    addTool(sink, {"analysis.modulation", "Estimate Modulation", "Analysis",
                   "Blind modulation recognition: measures the spectrum, envelope, frequency levels, M-th power "
                   "lines, symbol rate and, after timing recovery, the constellation (rings, cumulants), and ranks "
                   "the likely modulations (CW, AM, FM, OOK/ASK, 2/4-FSK, MSK, BPSK, QPSK, 8PSK, 16/64QAM, OFDM-like). "
                   "Select one signal in time and frequency."},
            {useBandParam(), limitParam(), ParamDef::boolean("symbols", "Open the recovered symbols in a new tab", true)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& control) {
                std::string note;
                const ModulationAnalysis a = classifyModulation(makeSpec(in, v, note), &control);
                if (control.cancelled()) return;
                out.report = note + a.report;
                out.constellation = a.constellation;
                const double base = v.flag("band") && in.hasBand ? in.bandCenter() : 0.0;
                if (a.rate.best() > 0) out.measurements["symbol_rate"] = a.rate.best();
                if (a.spectrum.signalFound) out.measurements["carrier"] = base + a.spectrum.centerFrequency;
                if (v.flag("symbols") && !a.constellation.empty()) {
                    out.samples.write(a.constellation);
                    out.info.sampleRate = a.rate.best();
                    out.info.centerFrequency = 0.0;
                    out.info.complex = true;
                    out.outputName = "Symbols (" + (a.guesses.empty() ? std::string("unknown") : a.guesses.front().name) + ")";
                }
            },
            [](const ParamValues&, const ToolInput& in) { return needSamples(in, 1024); });

    addTool(sink, {"analysis.carrier", "Carrier Analysis (M-th Power)", "Analysis",
                   "Raises the signal to the powers 1, 2, 4 and 8 and looks for spectral lines: x^1 shows a residual "
                   "carrier (AM, ASK), x^2 a BPSK carrier at twice its frequency, x^4 QPSK / QAM, x^8 8PSK. Gives "
                   "the carrier frequency offset for the demodulators."},
            {useBandParam(), limitParam()},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& control) {
                std::string note;
                const StreamSpec spec = makeSpec(in, v, note);
                const std::vector<PowerLine> lines = powerLines(spec, &control);
                if (control.cancelled()) return;
                const double base = spec.band ? spec.center : 0.0;
                std::string r = note + "Power  Line height  Line at        Carrier\n";
                double bestScore = 12.0;
                double carrier = 0.0;
                bool found = false;
                for (const PowerLine& l : lines) {
                    char buf[256];
                    std::snprintf(buf, sizeof buf, "x^%-4d %7.1f dB   %-14s %s%s\n", l.order, l.scoreDb, hzText(l.lineFrequency).c_str(),
                                  hzText(base + l.carrier).c_str(), l.scoreDb >= 12 ? "  (strong)" : "");
                    r += buf;
                    // Lowest order with a strong line gives the carrier.
                    if (!found && l.scoreDb >= bestScore) {
                        carrier = base + l.carrier;
                        found = true;
                    }
                }
                if (found) {
                    r += "\nCarrier estimate: " + hzText(carrier) + " (from the lowest power with a strong line)\n";
                    out.measurements["carrier"] = carrier;
                } else {
                    r += "\nNo strong line: suppressed-carrier signal of high order, FSK, or too noisy.\n";
                }
                out.report = r;
            },
            [](const ParamValues&, const ToolInput& in) { return needSamples(in, 256); });

    addTool(sink, {"analysis.bursts", "Detect Bursts", "Analysis",
                   "Finds bursts (transmissions) whose power stays above the noise floor by a threshold, lists them "
                   "and marks them as annotations. Optionally opens all bursts one after another in a new tab."},
            {ParamDef::real("threshold", "Threshold above noise", 10.0, 0.5, 100.0, "dB"),
             ParamDef::real("min", "Shortest burst", 0.0, 0.0, kBig, "s"),
             ParamDef::real("hold", "Bridge gaps shorter than", 0.0, 0.0, kBig, "s"),
             ParamDef::real("smooth", "Power averaging (0 = auto)", 0.0, 0.0, kBig, "s"),
             ParamDef::boolean("extract", "Open the bursts in a new tab (with gaps between them)", false),
             ParamDef::boolean("annotate", "Add the bursts as annotations", true)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& control) {
                BurstOptions o;
                o.thresholdDb = v.real("threshold");
                o.minDuration = v.real("min");
                o.holdTime = v.real("hold");
                o.smoothing = v.real("smooth");
                double noise = 0.0;
                const auto bursts = detectBursts(in.source, in.begin, in.end, in.info.sampleRate, o, &noise, &control);
                if (control.cancelled()) return;
                const double fs = in.info.sampleRate;
                std::string r = "Noise floor " + fmtNum("%.1f dBFS", noise) + ", threshold " +
                                fmtNum("%.1f dBFS", noise + o.thresholdDb) + "\n";
                r += std::to_string(bursts.size()) + " burst(s)\n";
                r += "  #     Start            Duration       Power      SNR\n";
                std::size_t k = 0;
                for (const Burst& b : bursts) {
                    ++k;
                    if (k <= 500) {
                        char buf[256];
                        std::snprintf(buf, sizeof buf, "  %-5zu %-16s %-14s %6.1f dBFS %5.1f dB\n", k,
                                      formatTime(static_cast<double>(b.start) / fs, 6).c_str(),
                                      formatTime(static_cast<double>(b.length) / fs).c_str(), b.powerDb, b.snrDb);
                        r += buf;
                    }
                    if (v.flag("annotate")) {
                        Annotation a;
                        a.start = b.start;
                        a.length = b.length;
                        a.label = "Burst " + std::to_string(k);
                        a.comment = fmtNum("%.1f dB SNR", b.snrDb);
                        out.annotations.push_back(a);
                    }
                }
                if (bursts.size() > 500) r += "  ... (first 500 listed)\n";
                if (bursts.size() >= 2) {
                    // Repetition interval
                    std::vector<double> gaps;
                    for (std::size_t i = 1; i < bursts.size(); ++i) gaps.push_back(static_cast<double>(bursts[i].start - bursts[i - 1].start) / fs);
                    std::nth_element(gaps.begin(), gaps.begin() + static_cast<std::ptrdiff_t>(gaps.size() / 2), gaps.end());
                    r += "Median spacing between burst starts: " + formatTime(gaps[gaps.size() / 2]) + "\n";
                }
                out.report = r;
                if (v.flag("extract") && !bursts.empty()) {
                    const auto gap = static_cast<std::size_t>(std::max(16.0, fs * 1e-3));
                    std::vector<cf> zeros(gap, cf(0, 0));
                    for (const Burst& b : bursts) {
                        BlockReader rd(in.source, b.start, b.start + b.length);
                        while (!rd.atEnd()) out.samples.write(rd.next());
                        out.samples.write(zeros);
                    }
                    out.outputName = "Bursts";
                }
            },
            [](const ParamValues&, const ToolInput& in) { return needSamples(in, 64); });
}

} // namespace sd

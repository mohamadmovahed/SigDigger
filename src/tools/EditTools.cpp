// SPDX-License-Identifier: GPL-3.0-or-later
// Edit, filter and resample tools.
#include "tools/ToolUtil.h"

#include "dsp/Fir.h"
#include "dsp/Nco.h"
#include "dsp/Resampler.h"

#include <cmath>

namespace sd {

namespace {

constexpr double kBig = 1e12;

std::string needLength(const ToolInput& in) {
    return in.length() == 0 ? std::string("The input range is empty.") : std::string();
}

/// Streams the input through a FirFilter (delay compensated) into the output.
void runFilter(const ToolInput& in, FirFilter& f, ToolOutput& out, JobControl& control) {
    std::vector<cf> y;
    const bool ok = forEachBlock(in, control, [&](std::vector<cf>& block) {
        y.clear();
        f.process(block.data(), block.size(), y);
        out.samples.write(y);
    });
    if (!ok) return;
    y.clear();
    f.flush(y);
    out.samples.write(y);
}

double transitionOr(double t, double cutoff) {
    return t > 0 ? t : std::max(std::abs(cutoff) * 0.1, 1e-9);
}

} // namespace

void registerEditTools(ToolSink& sink) {
    // ---- Edit ----------------------------------------------------------------------------------------
    addTool(sink, {"edit.crop", "Crop", "Edit",
                   "Copies the input range to a new tab. Choose \"Selection\" to keep only the selected time range. "
                   "To keep only a frequency band as well, use Filter > Extract Channel."},
            {},
            [](const ToolInput& in, const ParamValues&, ToolOutput& out, JobControl& c) {
                forEachBlock(in, c, [&](std::vector<cf>& b) { out.samples.write(b); });
                out.outputName = "Crop";
            },
            [](const ParamValues&, const ToolInput& in) { return needLength(in); });

    addTool(sink, {"edit.shift", "Frequency Shift", "Edit",
                   "Moves a frequency to 0 Hz (multiplies by a complex exponential). With a band selected, its "
                   "center is filled in. The center frequency of the output is adjusted so RF frequencies stay right."},
            {ParamDef::real("freq", "Frequency to move to 0 Hz", 0.0, -kBig, kBig, "Hz", Fill::BandCenter),
             ParamDef::boolean("keep", "Keep RF frequencies (adjust the center frequency)", true)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const double f = v.real("freq");
                Nco nco(-f / in.info.sampleRate);
                forEachBlock(in, c, [&](std::vector<cf>& b) {
                    nco.mix(b.data(), b.size());
                    out.samples.write(b);
                });
                if (v.flag("keep")) out.info.centerFrequency += f;
                out.info.complex = true;
                out.outputName = "Shift " + hzText(-f);
            });

    addTool(sink, {"edit.gain", "Gain / Normalize", "Edit",
                   "Scales the signal by a gain, or so that its RMS or peak level reaches a target (in dB full scale)."},
            {ParamDef::choice("mode", "Mode", {"Gain", "Normalize RMS to", "Normalize peak to"}, 1),
             ParamDef::real("db", "Value", -10.0, -300, 300, "dB")},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const int mode = static_cast<int>(v.integer("mode"));
                double gain = std::pow(10.0, v.real("db") / 20.0);
                if (mode != 0) {
                    double sum = 0.0, peak = 0.0;
                    if (!forEachBlock(in, c, [&](std::vector<cf>& b) {
                            for (cf s : b) {
                                const double p = std::norm(s);
                                sum += p;
                                peak = std::max(peak, p);
                            }
                        })) return;
                    const double level = mode == 1 ? std::sqrt(sum / std::max<double>(1.0, static_cast<double>(in.length())))
                                                   : std::sqrt(peak);
                    gain = level > 0 ? gain / level : 1.0;
                    out.report = "Applied gain " + fmtNum("%.2f dB", 20.0 * std::log10(gain)) + "\n";
                }
                const auto g = static_cast<float>(gain);
                forEachBlock(in, c, [&](std::vector<cf>& b) {
                    for (cf& s : b) s *= g;
                    out.samples.write(b);
                });
                out.outputName = "Gain";
            });

    addTool(sink, {"edit.dc", "Remove DC Offset", "Edit",
                   "Removes a constant offset (the mean of the input), or slowly varying offsets with a running "
                   "high-pass filter."},
            {ParamDef::choice("mode", "Method", {"Subtract the mean", "Running high-pass"}, 0),
             ParamDef::real("cutoff", "High-pass corner", 10.0, 1e-6, kBig, "Hz")},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                if (v.integer("mode") == 0) {
                    cd sum(0, 0);
                    if (!forEachBlock(in, c, [&](std::vector<cf>& b) {
                            for (cf s : b) sum += cd(s);
                        })) return;
                    const cf mean(cd(sum / std::max<double>(1.0, static_cast<double>(in.length()))));
                    forEachBlock(in, c, [&](std::vector<cf>& b) {
                        for (cf& s : b) s -= mean;
                        out.samples.write(b);
                    });
                    out.report = "Removed DC offset " + fmtNum("I %.6f", mean.real()) + fmtNum(", Q %.6f\n", mean.imag());
                } else {
                    const double a = std::exp(-kTwoPi * v.real("cutoff") / in.info.sampleRate);
                    cd avg(0, 0);
                    bool first = true;
                    forEachBlock(in, c, [&](std::vector<cf>& b) {
                        for (cf& s : b) {
                            if (first) {
                                avg = cd(s);
                                first = false;
                            }
                            avg = a * avg + (1.0 - a) * cd(s);
                            s -= cf(avg);
                        }
                        out.samples.write(b);
                    });
                }
                out.outputName = "DC removed";
            });

    addTool(sink, {"edit.conjugate", "Spectral Inversion", "Edit",
                   "Mirrors the spectrum around 0 Hz (complex conjugate, swaps upper and lower sideband)."},
            {},
            [](const ToolInput& in, const ParamValues&, ToolOutput& out, JobControl& c) {
                forEachBlock(in, c, [&](std::vector<cf>& b) {
                    for (cf& s : b) s = std::conj(s);
                    out.samples.write(b);
                });
                out.outputName = "Inverted";
            });

    addTool(sink, {"edit.analytic", "Real to Complex", "Edit",
                   "Turns a real signal into a complex (analytic) one with a Hilbert filter, which removes the "
                   "negative frequencies. Optionally moves fs/4 to 0 Hz and halves the sample rate (an IF capture "
                   "becomes baseband IQ)."},
            {ParamDef::boolean("shift", "Shift fs/4 to 0 Hz and halve the sample rate", false),
             ParamDef::integer("taps", "Filter length (taps)", 255, 15, 8191)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const auto taps = static_cast<std::size_t>(v.integer("taps")) | 1u;
                const double tw = 4.0 / static_cast<double>(taps);
                std::vector<cf> h = designBandpass(tw, 0.5 - tw, taps, WindowType::Kaiser, 8.0);
                for (cf& t : h) t *= 2.0f; // keep the amplitude of the positive frequencies
                const bool shift = v.flag("shift");
                FirFilter f(h, shift ? 2 : 1, true);
                Nco nco(-0.25);
                std::vector<cf> y;
                auto emit = [&](std::vector<cf>& block) {
                    for (cf& s : block) s = cf(s.real(), 0.0f);
                    if (shift) nco.mix(block.data(), block.size());
                    y.clear();
                    f.process(block.data(), block.size(), y);
                    out.samples.write(y);
                };
                if (!forEachBlock(in, c, emit)) return;
                y.clear();
                f.flush(y);
                out.samples.write(y);
                out.info.complex = true;
                if (shift) {
                    out.info.centerFrequency += in.info.sampleRate / 4.0;
                    out.info.sampleRate /= 2.0;
                }
                out.outputName = "Analytic";
            });

    addTool(sink, {"edit.component", "Complex to Real", "Edit",
                   "Keeps one real component of the complex signal: I, Q, magnitude, phase (radians) or "
                   "instantaneous frequency (Hz)."},
            {ParamDef::choice("part", "Component", {"I (real part)", "Q (imaginary part)", "Magnitude", "Phase",
                                                     "Instantaneous frequency"}, 0)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const int part = static_cast<int>(v.integer("part"));
                cf prev(0, 0);
                bool first = true;
                const double k = in.info.sampleRate / kTwoPi;
                forEachBlock(in, c, [&](std::vector<cf>& b) {
                    for (cf& s : b) {
                        float r = 0.0f;
                        switch (part) {
                        case 0: r = s.real(); break;
                        case 1: r = s.imag(); break;
                        case 2: r = std::abs(s); break;
                        case 3: r = std::arg(s); break;
                        default:
                            r = first ? 0.0f : static_cast<float>(std::arg(s * std::conj(prev)) * k);
                            prev = s;
                            first = false;
                        }
                        s = cf(r, 0.0f);
                    }
                    out.samples.write(b);
                });
                out.info.complex = false;
                out.outputName = std::vector<std::string>{"I", "Q", "Magnitude", "Phase", "Frequency"}[static_cast<std::size_t>(part)];
            });

    // ---- Filter --------------------------------------------------------------------------------------
    const std::vector<ParamDef> common{ParamDef::real("transition", "Transition width (0 = 10 %)", 0.0, 0.0, kBig, "Hz"),
                                       ParamDef::real("atten", "Stopband attenuation", 60.0, 20.0, 150.0, "dB")};
    auto with = [&](std::vector<ParamDef> p) {
        p.insert(p.end(), common.begin(), common.end());
        return p;
    };

    addTool(sink, {"filter.lowpass", "Low-Pass Filter", "Filter",
                   "Keeps frequencies between -cutoff and +cutoff (FIR, Kaiser window, linear phase, delay compensated)."},
            with({ParamDef::real("cutoff", "Cutoff", 10e3, 0.0, kBig, "Hz", Fill::BandHigh)}),
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const double fs = in.info.sampleRate;
                const double fc = v.real("cutoff");
                FirFilter f(designLowpassAuto(fc / fs, transitionOr(v.real("transition"), fc) / fs, v.real("atten"), 1 << 18));
                runFilter(in, f, out, c);
                out.outputName = "Low-pass " + hzText(fc);
            },
            [](const ParamValues& v, const ToolInput& in) {
                if (v.real("cutoff") <= 0 || v.real("cutoff") >= in.info.sampleRate / 2) return std::string("The cutoff must be between 0 and half the sample rate.");
                return needLength(in);
            });

    addTool(sink, {"filter.highpass", "High-Pass Filter", "Filter",
                   "Removes frequencies between -cutoff and +cutoff (e.g. DC and slow drifts)."},
            with({ParamDef::real("cutoff", "Cutoff", 1e3, 0.0, kBig, "Hz")}),
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const double fs = in.info.sampleRate;
                const double fc = v.real("cutoff");
                const double tw = transitionOr(v.real("transition"), fc) / fs;
                FirFilter f(designHighpass(fc / fs, std::min<std::size_t>(kaiserTaps(tw, v.real("atten")), 1 << 18),
                                           WindowType::Kaiser, kaiserBeta(v.real("atten"))));
                runFilter(in, f, out, c);
                out.outputName = "High-pass " + hzText(fc);
            },
            [](const ParamValues& v, const ToolInput& in) {
                if (v.real("cutoff") <= 0 || v.real("cutoff") >= in.info.sampleRate / 2) return std::string("The cutoff must be between 0 and half the sample rate.");
                return needLength(in);
            });

    auto bandValidate = [](const ParamValues& v, const ToolInput& in) {
        const double lo = v.real("low"), hi = v.real("high"), half = in.info.sampleRate / 2;
        if (hi <= lo) return std::string("The upper edge must be above the lower edge.");
        if (lo < -half || hi > half) return std::string("The band must lie within +- half the sample rate.");
        return needLength(in);
    };
    addTool(sink, {"filter.bandpass", "Band-Pass Filter", "Filter",
                   "Keeps one band of frequencies (any band, also off center: complex FIR). Select the band in the "
                   "waterfall or spectrum first to fill in its edges. The sample rate does not change; use "
                   "Extract Channel to also move the band to 0 Hz and reduce the rate."},
            with({ParamDef::real("low", "Lower edge", -10e3, -kBig, kBig, "Hz", Fill::BandLow),
                  ParamDef::real("high", "Upper edge", 10e3, -kBig, kBig, "Hz", Fill::BandHigh)}),
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const double fs = in.info.sampleRate;
                const double lo = v.real("low"), hi = v.real("high");
                const double tw = transitionOr(v.real("transition"), hi - lo) / fs;
                FirFilter f(designBandpass(lo / fs, hi / fs, std::min<std::size_t>(kaiserTaps(tw, v.real("atten")), 1 << 18),
                                           WindowType::Kaiser, kaiserBeta(v.real("atten"))));
                runFilter(in, f, out, c);
                out.outputName = "Band-pass";
            },
            bandValidate);

    addTool(sink, {"filter.bandstop", "Band-Stop Filter", "Filter",
                   "Removes one band of frequencies (an interferer, a carrier). Select the band first to fill in its edges."},
            with({ParamDef::real("low", "Lower edge", -1e3, -kBig, kBig, "Hz", Fill::BandLow),
                  ParamDef::real("high", "Upper edge", 1e3, -kBig, kBig, "Hz", Fill::BandHigh)}),
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const double fs = in.info.sampleRate;
                const double lo = v.real("low"), hi = v.real("high");
                const double tw = transitionOr(v.real("transition"), hi - lo) / fs;
                FirFilter f(designBandstop(lo / fs, hi / fs, std::min<std::size_t>(kaiserTaps(tw, v.real("atten")), 1 << 18),
                                           WindowType::Kaiser, kaiserBeta(v.real("atten"))));
                runFilter(in, f, out, c);
                out.outputName = "Band-stop";
            },
            bandValidate);

    addTool(sink, {"filter.channel", "Extract Channel", "Filter",
                   "Moves a channel to 0 Hz, filters it to its bandwidth and lowers the sample rate. Select the "
                   "channel in the waterfall (Shift+drag) or in the spectrum to fill in its center and width. "
                   "The output keeps the right RF center frequency."},
            {ParamDef::real("center", "Channel center", 0.0, -kBig, kBig, "Hz", Fill::BandCenter),
             ParamDef::real("bw", "Bandwidth", 25e3, 1e-3, kBig, "Hz", Fill::BandWidth),
             ParamDef::real("oversample", "Output rate / bandwidth", 2.0, 1.0, 1000.0, "",
                            Fill::None, "The output sample rate is the bandwidth times this factor (2 = twice the bandwidth)."),
             ParamDef::real("rate", "Output rate (0 = from the factor)", 0.0, 0.0, kBig, "S/s"),
             ParamDef::real("atten", "Stopband attenuation", 60.0, 20.0, 150.0, "dB")},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const double fs = in.info.sampleRate;
                const double bw = v.real("bw");
                double rate = v.real("rate") > 0 ? v.real("rate") : bw * v.real("oversample");
                rate = std::min(rate, fs);
                ChannelExtractor ex(fs, v.real("center"), bw, rate, 0.0, v.real("atten"));
                std::vector<cf> y;
                if (!forEachBlock(in, c, [&](std::vector<cf>& b) {
                        y.clear();
                        ex.process(b.data(), b.size(), y);
                        out.samples.write(y);
                    })) return;
                y.clear();
                ex.flush(y);
                out.samples.write(y);
                out.info.sampleRate = ex.outputRate();
                out.info.centerFrequency += v.real("center");
                out.info.complex = true;
                out.report = "Channel " + hzText(in.info.centerFrequency + v.real("center")) + ", bandwidth " + hzText(bw) +
                             ", output rate " + rateText(ex.outputRate()) + "\n";
                out.outputName = "Channel " + hzText(v.real("center"));
            },
            [](const ParamValues& v, const ToolInput& in) {
                if (v.real("bw") > in.info.sampleRate) return std::string("The bandwidth is larger than the sample rate.");
                return needLength(in);
            });

    addTool(sink, {"filter.matched", "Matched Filter", "Filter",
                   "Filters with a pulse shape matched to the symbols: root-raised-cosine (most PSK / QAM), raised "
                   "cosine, Gaussian (GMSK / GFSK) or rectangular (integrate and dump)."},
            {ParamDef::choice("pulse", "Pulse", {"Root raised cosine", "Raised cosine", "Gaussian", "Rectangular"}, 0),
             ParamDef::real("rate", "Symbol rate", 9600.0, 1e-6, kBig, "Bd", Fill::SymbolRate),
             ParamDef::real("beta", "Roll-off / BT", 0.35, 0.01, 1.0),
             ParamDef::integer("span", "Length (symbols)", 8, 1, 64)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                const double sps = in.info.sampleRate / v.real("rate");
                const int span = static_cast<int>(v.integer("span"));
                std::vector<float> h;
                switch (v.integer("pulse")) {
                case 0: h = designRrc(v.real("beta"), sps, span); break;
                case 1: h = designRaisedCosine(v.real("beta"), sps, span); break;
                case 2: h = designGaussian(v.real("beta"), sps, span); break;
                default: h.assign(static_cast<std::size_t>(std::max(1.0, std::round(sps))), 1.0f); break;
                }
                double sum = 0.0;
                for (float t : h) sum += t;
                for (float& t : h) t = static_cast<float>(t / sum); // unit DC gain
                FirFilter f(h);
                runFilter(in, f, out, c);
                out.outputName = "Matched filter";
            },
            [](const ParamValues& v, const ToolInput& in) {
                if (in.info.sampleRate / v.real("rate") < 1.0) return std::string("The symbol rate is above the sample rate.");
                return needLength(in);
            });

    addTool(sink, {"filter.average", "Moving Average", "Filter", "Averages every N consecutive samples (smoothing)."},
            {ParamDef::integer("n", "Length (samples)", 8, 1, 1 << 20)},
            [](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                FirFilter f(std::vector<float>(static_cast<std::size_t>(v.integer("n")), 1.0f / static_cast<float>(v.integer("n"))));
                runFilter(in, f, out, c);
                out.outputName = "Average";
            });

    // ---- Resample ------------------------------------------------------------------------------------
    auto runResample = [](const ToolInput& in, ToolOutput& out, JobControl& c, std::uint64_t up, std::uint64_t down,
                          double passband, double atten) {
        Resampler r(up, down, passband, atten);
        std::vector<cf> y;
        if (!forEachBlock(in, c, [&](std::vector<cf>& b) {
                y.clear();
                r.process(b.data(), b.size(), y);
                out.samples.write(y);
            })) return;
        y.clear();
        r.flush(y);
        out.samples.write(y);
        out.info.sampleRate = in.info.sampleRate * static_cast<double>(up) / static_cast<double>(down);
        out.report = "Resampled by " + std::to_string(up) + "/" + std::to_string(down) + " to " + rateText(out.info.sampleRate) + "\n";
    };

    addTool(sink, {"resample.rate", "Resample", "Resample",
                   "Changes the sample rate to any rate (polyphase FIR; the ratio is exact for integer rates, "
                   "otherwise the closest fraction with a denominator up to 4096)."},
            {ParamDef::real("rate", "Output sample rate", 48e3, 1e-3, kBig, "S/s", Fill::SampleRate),
             ParamDef::real("passband", "Passband (% of the output band)", 80.0, 10.0, 98.0, "%"),
             ParamDef::real("atten", "Stopband attenuation", 70.0, 20.0, 150.0, "dB")},
            [runResample](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                std::uint64_t up = 1, down = 1;
                Resampler::factors(in.info.sampleRate, v.real("rate"), up, down);
                runResample(in, out, c, up, down, v.real("passband") / 100.0, v.real("atten"));
                out.outputName = "Resampled " + rateText(out.info.sampleRate);
            },
            [](const ParamValues& v, const ToolInput& in) {
                const double r = v.real("rate") / in.info.sampleRate;
                if (r > 4096 || r < 1.0 / 1e6) return std::string("The rate change is too large.");
                return needLength(in);
            });

    addTool(sink, {"resample.decimate", "Decimate", "Resample",
                   "Lowers the sample rate by an integer factor after an anti-alias filter."},
            {ParamDef::integer("n", "Factor", 2, 1, 1'000'000)},
            [runResample](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                runResample(in, out, c, 1, static_cast<std::uint64_t>(v.integer("n")), 0.8, 70.0);
                out.outputName = "Decimated by " + std::to_string(v.integer("n"));
            });

    addTool(sink, {"resample.interpolate", "Interpolate", "Resample",
                   "Raises the sample rate by an integer factor (zero stuffing and an interpolation filter)."},
            {ParamDef::integer("n", "Factor", 2, 1, 4096)},
            [runResample](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                runResample(in, out, c, static_cast<std::uint64_t>(v.integer("n")), 1, 0.9, 70.0);
                out.outputName = "Interpolated by " + std::to_string(v.integer("n"));
            });

    addTool(sink, {"resample.sps", "Resample to Samples per Symbol", "Resample",
                   "Resamples so that each symbol has a chosen number of samples (e.g. 4 or 8), which helps "
                   "demodulators and makes symbols line up in the time view."},
            {ParamDef::real("rate", "Symbol rate", 9600.0, 1e-6, kBig, "Bd", Fill::SymbolRate),
             ParamDef::real("sps", "Samples per symbol", 4.0, 1.0, 1024.0)},
            [runResample](const ToolInput& in, const ParamValues& v, ToolOutput& out, JobControl& c) {
                std::uint64_t up = 1, down = 1;
                Resampler::factors(in.info.sampleRate, v.real("rate") * v.real("sps"), up, down);
                runResample(in, out, c, up, down, 0.9, 70.0);
                out.outputName = fmtNum("%g samples/symbol", v.real("sps"));
            });
}

} // namespace sd

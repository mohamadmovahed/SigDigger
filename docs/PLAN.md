# SigDigger - Project Plan

SigDigger is a cross-platform (Linux and Windows) desktop tool for analyzing IQ recordings: spectrum, waterfall,
spectrogram and time views, signal conditioning (filtering, cropping, resampling), blind analysis (symbol rate,
carrier, modulation) and demodulation to bits. It is the signal-side companion of
[BitDigger](https://github.com/mohamadmovahed/BitDigger), which takes the bits from there.

## 1. Decisions

| Topic | Decision | Why |
|---|---|---|
| Language / GUI / build | **C++20, Qt 6 Widgets (6.4+ to build, 6.8 LTS for releases), CMake + Ninja** | Same stack as BitDigger: one way to build, package and extend both tools. |
| Code sharing with BitDigger | **Copied and adapted** (jobs, memory mapping, plugin loader, tool dialog, recipes, theme, CI, packaging); the repositories stay independent | Agreed with the owner. A shared library can still be split out later if both keep the same pieces. |
| Data model | Everything is a **complex float signal** read through `SignalSource::read(pos, dst, n)`; files of any format are converted on read | Tools and views need one sample type; conversion is cheap compared with FFTs. |
| File access | **Read-only memory mapping**, 64-bit sample positions; tool outputs are cf32 in memory or in a memory-mapped temporary file | 100 GB recordings open instantly; a tool output can be as large as its input. |
| DSP | **Own implementation** (FFT radix-2 + Bluestein, Kaiser FIR design, overlap-save filtering, polyphase resampler) | No extra dependency to build on Windows; fast enough for interactive use. FFTW / SIMD can be added behind the same interface (M8). |
| Flows | **Tabs + recipes** (as in BitDigger): every tool output is a tab; each tab keeps the chain of steps that made it; recipes are saved JSON chains | Agreed with the owner. A node-graph editor is not planned. |
| Inputs | Raw IQ (all common sample formats), SigMF, WAV, real-valued files; live SDR (M6: SoapySDR, libiio, simulated) | Agreed with the owner. |
| BitDigger hand-off | Bits are written as a file plus a `.bitdigger` view file (row width) and BitDigger is started on it | Agreed with the owner. Keeps the two programs independent. |
| Extensibility | C++ plugins with the same model as BitDigger (`ITool`, parameters build the dialog) | C++ for speed; Python scripting with NumPy (M5), like BitDigger's, for quick experiments. |
| Tests | Catch2: unit tests on synthetic signals (formats, FFT, filters, resampler, estimators, demodulators, tools) and offscreen GUI tests (open, render, select, run a flow, replay a recipe) | Every estimator and demodulator is checked against known parameters. |
| License | GPL-3.0-or-later | Same as BitDigger. |

## 2. Architecture

```
┌──────────────────────────────── GUI (Qt Widgets) ────────────────────────────────┐
│ Tab = SignalModel (time range, freq range, selection, band, cursor, display)     │
│   SpectrumView · SpectrogramView (spectrogram / waterfall) · TimeView            │
│   Panels: Measurements (period cursors) · Constellation · Annotations · Report    │
│ ToolDialog (generated) · Recipes · Background job with progress / cancel         │
└───────────────▲──────────────────────────────▲───────────────────────────────────┘
                │ renders visible part          │ params, range, band, measurements
┌───────────────┴──────────────────────────────┴───────────────────────────────────┐
│ tools: Edit · Filter · Resample · Analysis · Demodulation  (ITool, plugins)      │
│ dsp:   Fft · Window · Fir · Resampler · ChannelExtractor · Spectrum (Welch)      │
│        Analysis (spectrum stats, symbol rate, M-th power, classifier, bursts)    │
│        Demod (constellations, Gardner SymbolSync, CarrierSync, AGC)              │
│ sdr:   SdrDevice (Simulated · SoapySDR · IIO) · LiveSignal ring · LiveCapture    │
│ core:  MappedFile · SampleFormat · SignalSource / FileSignal / SignalWriter      │
│        SignalFile (raw / SigMF / WAV probe, open, export) · Json · Units         │
└──────────────────────────────────────────────────────────────────────────────────┘
```

- Views never read the whole signal: the spectrogram computes one FFT (or an average of up to 8) per pixel
  column of the visible range, the time view one min/max pair per column. Rendering runs on a worker thread per
  view that always works on the latest request only.
- Processing tools (edit, filter, resample, demodulation) stream through their input in blocks of 64k samples,
  whatever its size. Estimation tools work on a selected part of the signal, limited to 16 M samples by default
  (adjustable per run); they read it through a `BlockStream` (optionally with a channel filter for the selected band) feeding accumulators (Welch spectra of
  the cyclostationary features and of x^M, moments, a random sample of frequency values, symbol statistics per
  segment). Output samples go to a `SignalWriter`.
- **Playback** moves the visible window (the model's view) at a multiple of real time; steps are rounded to
  whole spectrogram columns so the spectrogram copies the columns it already has and computes only the new ones.
- A selected **band** (Shift+drag in the spectrogram, drag in the spectrum) is passed to tools: parameters with a
  `Fill` hint take its center / width / edges, and analysis tools can move it to 0 Hz and filter it first.
- **Measurements** (symbol rate, carrier, period-cursor rate) are kept per tab and fill later tools' settings, so
  a flow like *estimate symbol rate -> demodulate* needs no typing.

## 3. Blind analysis methods

| Estimate | Method |
|---|---|
| Bandwidth, center, SNR | Welch PSD; noise floor from the 5-30 % percentile band; region above noise + 3 dB around the peak; 99 % power edges; in-band SNR. |
| Symbol rate | Spectral lines of |x|^2, |x[n]-x[n-1]|^2, (dFM/dt)^2, FM^2 and |x| (cyclostationary features), against the local median of the averaged spectrum; parabolic interpolation; agreement across features; fundamental of a harmonic series. |
| Carrier / PSK order | Lines in the spectrum of x^M (M = 1, 2, 4, 8) against the local median; carrier = line / M. Two equal x^2 lines one symbol rate apart indicate MSK. |
| Modulation | Envelope variation, FSK levels (histogram modes and time spent near them), M-th power lines, symbol rate, and on recovered symbols: amplitude rings, phase clusters, cumulants C40 / C42. Rule-based scores, normalized to a ranking; the report lists the evidence. |
| Bursts | Power envelope (automatic averaging window), 10th percentile noise floor, hysteresis threshold, gap bridging, minimum duration. |

## 4. Milestones

Status: **M0-M6b done** (except M5b), plus playback and the DVB-S2 / S2X receiver.

| # | Milestone | Content |
|---|---|---|
| M0 | Skeleton | CMake, Qt window, theme, CI on Linux and Windows, packaging (NSIS installer, ZIP, tar.gz). |
| M1 | Large-file viewer | Raw / SigMF / WAV input with format guessing, spectrum, spectrogram / waterfall, time plot, synchronized zoom / pan / selection, measurements and period cursors, annotations, export. |
| M2 | Conditioning tools | Plugin API, generated dialogs with selection fills, background jobs; shift, gain, DC, inversion, real/complex, FIR filters, channel extraction, matched filter, resampling. |
| M3 | Blind analysis | Signal parameters, symbol rate, carrier lines, modulation classifier, burst detection. |
| M4 | Demodulation and flows | AM, FM, PSK / QAM, FSK, ASK / OOK with bits; recipes; BitDigger hand-off; constellation panel. |
| M4b | DVB-S2 / S2X | Receiver tool on the `dvbs2rx` library (copied from Kilid with its `ldpc` decoder, `third_party/`): IQ to BBFRAMEs and TS files, symbols tab, bits for BitDigger; the DVB-S2 panel decodes during playback (background thread following the visible window, playback paced by it). Next: GSE / generic stream decapsulation, 64-256APSK, VL-SNR. |
| M5 | Python scripting | Embedded Python with NumPy (as in BitDigger): console with the signal as a complex64 array, `@sd.tool` Python tools with generated dialogs (done; interpreter in a module loaded at runtime, private Python in the Windows packages). |
| M5b | Audio | Listen while playing (AM / FM / SSB demodulated audio, or the IQ itself) through Qt Multimedia. |
| M6 | Live SDR input | Done: SoapySDR and libiio (AD9361 family) backends plus a simulated receiver (`src/sdr`, no Qt); live tab over a ring buffer with fixed sample positions (views follow the newest samples like playback), tuning and gain while receiving, SigMF recording on its own thread, snapshots for tools and recipes. Next: more device settings (sensor readouts, DC / IQ correction), recording triggers (burst / time), Windows packages with SoapySDR and libiio. |
| M6b | AI agents | Done: MCP server (as in BitDigger 0.4) with signal tools (spectrum, statistics, bursts, raw samples / bits within the user's data policy, every SigDigger tool with a time range and band) and actions with the user's permission (view, selection, annotations, playback, tool output tabs, signal info, Python tools); `sigdigger-mcp` stdio bridge and headless mode; MCP over HTTP with a token; in-app AI Chat (Anthropic or OpenAI-compatible). |
| M7 | More analysis | Cyclic spectrum (SCF) view, OFDM parameters (FFT size and cyclic prefix from autocorrelation), spread-spectrum chip rate, burst-by-burst demodulation with per-burst sync, GMSK / CPM demodulator, AFC for drifting carriers, eye diagram view. |
| M8 | Release 1.0 | Performance (SIMD FFT / filters or optional FFTW, parallel spectrogram columns), user documentation, more file formats (SigMF archives, `.complex16u` etc.). |

## 5. Performance notes (first version, 4 cores)

- Spectrogram: ~2000 columns x 1024-point FFT in about 50 ms on one core per view, independent of the file
  size (the views read only what they show).
- Filters with more than 64 taps use FFT overlap-save; Extract Channel decimates in stages, so cutting a narrow
  channel from a wide recording costs a few FFTs per input block.
- Estimation tools are limited to 16 M samples by default (about 3 s for the symbol rate and 6 s for the
  modulation on one core); processing tools stream inputs of any size.
- Playback renders only the new spectrogram columns of each frame.

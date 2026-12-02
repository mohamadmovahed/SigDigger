# SigDigger

IQ signal analyzer for Linux and Windows: look at a recording in the spectrum, waterfall, spectrogram and time
views, cut out and clean up the signal you want, estimate its symbol rate and modulation blindly, demodulate it
and hand the bits to [BitDigger](https://github.com/mohamadmovahed/BitDigger) for bit-level analysis.

SigDigger is BitDigger's companion for the signal side and is built the same way: C++20, Qt 6 Widgets, files of
any size memory-mapped, every tool runs in the background and opens its output as a new tab, and the chain of
tools that made a tab can be saved as a **recipe** (a flow) and replayed on other recordings.

![SigDigger: a QPSK channel extracted from a recording, its modulation estimated and demodulated](docs/images/sigdigger-dark.png)

## Features

### Input
- **Raw IQ files** of any size (memory-mapped, 64-bit offsets): complex or real samples as float 32/64,
  int 32/24/16/8, unsigned 8/16 (RTL-SDR `cu8`), little or big endian, I/Q or Q/I order, header bytes to skip.
- Raw files say nothing reliable about their samples (`.dat`, `.data`, `.raw`, `.bin` ...), so every time one is
  opened a dialog asks for the format, sample rate, center frequency and header bytes. It starts from the
  settings last used for that file (kept in `<file>.sigdigger`), otherwise from a guess based on the extension
  (`.cf32`, `.cfile`, `.cs16`, `.cs8`, `.cu8`, ...) and the name (`433.92MHz`, `2.4Msps`, gqrx's
  `gqrx_<date>_<time>_<freq>_<rate>_fc.raw`).
- The **sample rate and RF center frequency** of any signal can be changed by hand in the **Signal** panel (type
  e.g. `2.4M` / `433.92M` and press Enter) or with File > Signal Properties. Values measured in Hz on the signal
  (annotation bands, symbol rate, carrier) are rescaled with the rate, and the change is remembered for the file
  (also for SigMF and WAV files, whose header values it overrides).
- **SigMF** recordings (`.sigmf-meta` + `.sigmf-data`): datatype, sample rate, center frequency and
  annotations.
- **WAV** files: one channel = real, two channels = I/Q (PCM 8/16/24/32-bit, float 32/64, RF64), center
  frequency from the SDR# / HDSDR `auxi` chunk.
- **Live SDR** input (see [Live SDR](#live-sdr)): SoapySDR devices, AD9361-family receivers through libiio, and
  a simulated receiver.

### Views
All views of a tab share one time range, frequency range, selection and cursor:

- **Spectrum**: average, max hold and min hold of the selection (or of the visible range), each on or off, peak
  marker, frequency axis in RF when the center frequency is known. The **⚙** button in its corner (or View >
  Spectrum) sets the traces, an **averaging ratio** (exponential averaging between updates while the window moves:
  0 = off, 0.9 = strong smoothing), **Keep max / min while playing** (held extremes until *Reset Hold*) and the
  **vertical axis**: automatic, or top and bottom in dB. Dragging or wheeling over the dB axis sets it by hand too;
  double click the axis to go back to automatic. These settings apply to every tab and are remembered.
- **Spectrogram** (time to the right) or **waterfall** (time downwards, `Ctrl+1` / `Ctrl+2`): rendered in the
  background for the visible part only, so a 100 GB recording scrolls and zooms like a small one. FFT size
  64-65536, seven windows, six color maps, automatic or manual color scale.
- **Time plot**: I and Q, magnitude, phase or instantaneous frequency; min/max envelope when zoomed out, samples
  when zoomed in.
- **Constellation**: the selected samples, or without a selection the newest 20 000 samples of the visible window
  (every N-th from an offset, to look at the symbol instants), or the symbols a demodulator recovered. It follows
  the window during playback and live reception.
- **Measurements**: cursor time and frequency, selection duration, band edges, center and width, and **period
  cursors**: the selection is divided into N parts; stretch it until the lines fall on symbol boundaries and read
  the symbol rate.
- **Annotations**: from SigMF, from burst detection or added by hand; shown as boxes in the spectrogram.
- **Overview bar** (under the views): the whole signal's power over time, with the part the views show
  highlighted, plus the selection and annotations. Drag the highlighted part to move through the signal, click
  elsewhere to jump there, wheel to step half a window, double click to show everything. The status bar shows the
  time span on screen ("Showing 1.2 s .. 1.25 s (50 ms)").

**Playback** (Play menu and the second toolbar): the views show a time window of a chosen length (`Window`,
e.g. `100m` for 100 ms) and **Play** (`Space`) moves it through the recording at a chosen speed, given as a
multiple of real time (`0.01x` ... `1000x`, or any value typed in), optionally in a loop. **Max** plays at best
effort instead: the window moves by 1/8 of its length each time the views (and the DVB-S2 panel, when it decodes)
have drawn the last step, so playback is as fast as the computer allows, stays smooth and never skips any part of
the signal, whether that is slower or faster than real time; the toolbar shows the speed reached. `Page Up` / `Page Down`
step one window back / forward, `Home` goes to the start. While playing, the spectrogram and time plot draw the
next step ahead (only the columns that scroll in, the spectrogram on all cores) and the window moves when that
picture is ready, so the views never show undrawn parts. When a recording is too fast to draw in real time (e.g.
hundreds of MS/s), playback runs as fast as the views can draw and the toolbar shows the speed reached. Tools can run on the visible window only (*Visible window* in every tool dialog).

**Hand tool** (`H`, the hand on the toolbar or View > Hand Tool): dragging in the views moves through the signal
(time, and frequency in the spectrum and spectrogram) instead of selecting; press `H` again to select.

Mouse: drag = select a time range; **Shift+drag** = select time and frequency (box); **Ctrl+drag**, or drag in the
spectrum = select a frequency band; wheel = zoom time; Ctrl+wheel = zoom frequency; Shift+wheel = scroll;
middle drag = pan; double click = clear; right click = tools for the selection.

![Waterfall layout](docs/images/waterfall.png)

### Tools
Every tool works on the whole signal or the selection. Settings that depend on the signal are filled in from
the selection (band center / width / edges) or from earlier measurements (symbol rate, carrier).

| Menu | Tools |
|---|---|
| Edit | Crop, Frequency Shift (keeps RF frequencies right), Gain / Normalize, Remove DC, Spectral Inversion, Real to Complex (Hilbert, optional fs/4 shift), Complex to Real (I, Q, magnitude, phase, frequency) |
| Filter | Low-pass, High-pass, Band-pass, Band-stop (FIR, Kaiser design, linear phase, FFT convolution for long filters), **Extract Channel** (shift + filter + decimate in stages + exact output rate), Matched Filter (RRC, RC, Gaussian, rectangular), Moving Average |
| Resample | Resample to any rate (polyphase, exact for integer rates), Decimate, Interpolate, Resample to N Samples per Symbol |
| Analysis | Signal Parameters (power, PAPR, DC, IQ imbalance, occupied bandwidth, SNR), **Estimate Symbol Rate**, **Estimate Modulation**, Carrier Analysis (M-th power lines), Detect Bursts |
| Demodulation | AM, FM (with de-emphasis), **PSK / QAM** (BPSK, QPSK, 8PSK, 16/32/64QAM, 2/4-ASK, OOK; RRC matched filter, Gardner timing, decision-directed carrier loop, Gray or differential decoding), **FSK** (2 / 4 tones), **ASK / OOK** |
| DVB-S2 / S2X | **DVB-S2 / S2X Receiver**: all DVB-S2 MODCODs and the DVB-S2X MODCODs up to 32APSK, normal and short frames, pilots on/off, CCM/VCM/ACM, single and multiple input streams; frame sync, carrier and timing recovery, LDPC + BCH; writes the transport stream(s) to `.ts`, opens the equalised symbols in a tab and gives TS packets, BBFRAME data fields or whole BBFRAMEs to BitDigger |

### DVB-S2 while playing
The **DVB-S2** panel (View > Panels) runs the DVB-S2 / S2X receiver on what the views show. Enter the symbol
rate, carrier offset, roll-off and Gold code (or take the measured ones), tick *Decode what is shown* and play:
the panel shows the lock state, the MODCOD (from the frame headers at once, then from the decoded frames),
Es/N0, the carrier and symbol clock offsets, the LDPC iterations, the frames found / at the decoder / decoded /
failed, the TS packets and the constellation of the last frame. The decoder keeps its lock as long as the window
moves on (playback, scrolling forward); a jump restarts it at the new place. With *Playback waits for the
decoder* (default) no frame is skipped; without, playback keeps its speed and the decoder skips ahead when it
falls behind.

![The DVB-S2 panel while a recording plays](docs/images/dvbs2.png)

### Live SDR
File > Open Live SDR... (Ctrl+L) receives from a device into a **live tab**:

- **SoapySDR** backend: RTL-SDR, HackRF, Airspy, SDRplay, LimeSDR, USRP, bladeRF, PlutoSDR, ... (whatever
  SoapySDR modules are installed); *Find* lists the connected devices, or type arguments such as
  `driver=rtlsdr,serial=0001`.
- **IIO** backend (libiio): AD9361 / AD9363 / AD9364 receivers (ADALM-PLUTO, FMCOMMS2-5, ADRV9361, own boards
  running `iiod`), by USB or the network (`ip:192.168.2.1`, `usb:1.2.5`). Sample rates from 2.084 MS/s (lower rates
  need the AD9361 FIR filters; resample in SigDigger instead).
- **Simulated** receiver: noise, a tone, an FM carrier and QPSK bursts around 100 MHz (also 433.92 MHz,
  1090 MHz, 2.437 GHz), in real time, to try the live view without hardware.

The last *History* seconds (default 2 s, at most 1 GiB) stay in memory: the views follow the newest samples like
playback does (only new spectrogram columns are computed), and with *Follow* off the view stays where it is to
look back. The **Live** panel tunes and sets the gain while receiving, **records** everything from the moment
*Record* is pressed to a SigMF file (written by its own thread; the recording opens as a tab when it stops),
takes **snapshots** (the selection or the visible part as a normal tab, for tools and recipes) and stops the
receiver. Tools, the DVB-S2 panel and Python (`sd.signal()`) also work on the live tab itself.
`SigDigger --live Simulated --rate 2M --frequency 100.2M` (or `--live SoapySDR:driver=rtlsdr`,
`--live IIO:ip:192.168.2.1`) starts receiving from the command line.

![Live waterfall from the simulated receiver](docs/images/live.png)

### Blind analysis
Processing tools (edit, filter, resample, demodulation) stream through their input block by block (64k
samples per read, output to a memory-mapped temporary file when large), so they handle recordings of any size.
The estimation tools (signal parameters, symbol rate, modulation, carrier) work on a part of the signal: select
it (without a selection they start on the visible window); they use at most the first 16 M samples of their
input by default (*Analyze at most*, adjustable), which is far more than an estimate needs.

- **Symbol rate**: spectral lines of features that are cyclostationary at the symbol rate - the squared
  envelope (PSK / QAM with pulse shaping), the squared sample difference (unshaped PSK), the squared change of the
  instantaneous frequency (FSK) and the envelope (ASK). Lines are found against the local median of the averaged
  spectrum, interpolated, merged across features, and the fundamental of a harmonic series is preferred.
- **Carrier**: lines in the spectrum of x^1, x^2, x^4 and x^8 show an unsuppressed carrier, BPSK, QPSK / QAM and
  8PSK carriers.
- **Modulation**: combines the spectrum (bandwidth, SNR), envelope variation, frequency levels, M-th power lines,
  symbol rate and - after matched filtering, timing recovery and carrier removal - the constellation (amplitude
  rings, phase clusters, fourth-order cumulants) into a ranked list: CW, AM, FM, OOK/ASK, 2-FSK, 4-FSK, MSK/GMSK,
  BPSK, 4-ASK, QPSK, 8PSK, 16QAM, 64QAM, OFDM / noise-like. The report lists every measured feature, so a
  doubtful decision can be checked. It is a heuristic: select one signal in time and frequency, with enough
  symbols, for a good result. The symbol rate search stops at the occupied bandwidth.

![A demodulated QPSK signal: one sample per symbol, the constellation and the report](docs/images/symbols.png)

### Flows: tabs and recipes
- A tool's output opens as a new tab (a signal at its own sample rate and center frequency), on which more tools
  can run: e.g. *Extract Channel -> Estimate Modulation -> PSK Demodulator*.
- Each tab remembers the chain of tools and settings that made it (analysis steps included). **Tools > Recipes >
  Save Recipe of This Tab** stores it as a named JSON recipe; **Run** replays it on any other recording in one
  step. Recipes are `.sigdigger-recipe` files in the recipes folder (Tools > Recipes > Open Recipes Folder).

### To BitDigger
Demodulators give bits along with the symbol tab. **File > Open Bits in BitDigger** (`Ctrl+B`) writes them to a
file (8 bits per byte, MSB first) with a `.bitdigger` view file that sets the row width, and starts BitDigger on
it (found next to SigDigger, on the `PATH`, in the usual install folders, or located once by hand).
**File > Save Bits As** writes the same files anywhere. In BitDigger, *Resolve BPSK / QPSK Phase Ambiguity*,
*Sync Word Search*, descramblers and decoders take over.

### Export
**File > Save Signal As** writes the whole signal or the selection as SigMF (with annotations), WAV (with the
center frequency in an `auxi` chunk) or raw samples, in any sample format.

## Building

Requirements: CMake 3.21+, Ninja, a C++20 compiler (GCC 13+, Clang 17+ or MSVC 2022) and Qt 6.4 or newer.
Catch2 v3 is used if installed, otherwise downloaded automatically. Python scripting is optional (see
[Python scripting](#python-scripting)), and so are the live SDR backends: SoapySDR (`libsoapysdr-dev`, on Windows
the PothosSDR / radioconda SoapySDR) and libiio (`libiio-dev`, on Windows the libiio installer); each is used
when found (`-DSIGDIGGER_WITH_SOAPY=OFF` / `-DSIGDIGGER_WITH_IIO=OFF` leave them out). There are no other dependencies (the FFT,
filters and resamplers are part of SigDigger; the DVB-S2 receiver and its LDPC decoder are included in
`third_party/`, `-DSIGDIGGER_WITH_DVBS2=OFF` leaves them out).

### Linux (Ubuntu 24.04)

```sh
sudo apt install build-essential cmake ninja-build qt6-base-dev libgl-dev catch2 python3-dev pybind11-dev python3-numpy \
    libsoapysdr-dev soapysdr-module-all libiio-dev
cmake --preset release
cmake --build --preset release
ctest --preset release
./build/release/src/app/SigDigger [files]
```

`-DSIGDIGGER_BUILD_GUI=OFF` builds only the core, DSP and tool libraries and their tests (no Qt needed).

### Windows

Install Visual Studio 2022 (C++ workload) and Qt 6.8 for MSVC 2022 64-bit, then from a
*x64 Native Tools Command Prompt*:

```bat
set CMAKE_PREFIX_PATH=C:\Qt\6.8.3\msvc2022_64
cmake --preset release
cmake --build --preset release
ctest --preset release
build\release\src\app\SigDigger.exe
```

`cpack --config build/release/CPackConfig.cmake` creates the installer and a ZIP with the Qt runtime included.
CI builds both on every push (Actions -> CI -> artifact *SigDigger-windows*) and publishes them as a GitHub
Release for version tags.

## Python scripting

Tools > Python > Python Console (Ctrl+Shift+P) opens a console with the `sigdigger` module as `sd` and NumPy as
`np`:

```python
>>> s = sd.signal(); s                   # current tab
<sigdigger.Signal 'capture.cf32', 80000000 samples at 20000000.000000 S/s>
>>> a, b = sd.selection()                 # selected time range (samples), or None
>>> x = s.samples(a, b - a)               # NumPy complex64 array (at most 2^27 samples per call)
>>> sd.open_samples(x * np.exp(-2j * np.pi * 0.1 * np.arange(len(x))), name="shifted")   # new tab
>>> sd.annotate(a, b - a, "burst"); sd.set_band(-50e3, 50e3); sd.set_view(0, 1e6)
```

Also `sd.band()`, `sd.view()`, `sd.measurements()` (symbol rate, carrier, ... measured on the tab) and
`sd.select(start, end)`. A tool script (any `*.py` in the `scripts` folder next to SigDigger, in the folder
opened by Tools > Python > Open Scripts Folder, or in `SIGDIGGER_SCRIPT_PATH`):

```python
import numpy as np
import sigdigger as sd

@sd.tool("my.mix", "Frequency Shift", "My Tools", "Moves the selected band to 0 Hz.",
         params=[sd.Real("shift", "Shift", 0.0, -1e12, 1e12, unit="Hz", fill="band_center")])
def mix(x, params, ctx):
    n = np.arange(ctx.start, ctx.start + len(x))
    y = x * np.exp(-2j * np.pi * params["shift"] / ctx.sample_rate * n)
    return dict(samples=y, center_frequency=ctx.center_frequency + params["shift"])
```

Settings: `sd.Int`, `sd.Real` (with a unit and an optional fill from the views: `band_center`, `band_width`,
`band_low`, `band_high`, `symbol_rate`, `carrier`, `sample_rate`), `sd.Bool`, `sd.Choice`, `sd.Text` and
`sd.SaveFile`. A tool returns an array (new tab), a string (report), `(array, report)` or a dict with any of
`samples`, `sample_rate`, `center_frequency`, `complex`, `name`, `report`, `bits` (for BitDigger),
`measurements` and `annotations`. `ctx` has `start`, `end`, `sample_rate`, `center_frequency`, `complex`,
`band`, `measurements`, `progress(fraction)` and `cancelled()`. See `scripts/examples.py`; Tools > Python >
Reload Python Tools picks up changes.

Python tools run in the background like the built-in ones and receive at most 2^27 samples (1 GiB); select a
part of larger signals. Console commands run on the GUI thread.

Build requirements: Python 3.8+ development files and pybind11 (`apt install python3-dev pybind11-dev
python3-numpy`, or `pip install pybind11 numpy` on Windows). Without them SigDigger builds without scripting
(or pass `-DSIGDIGGER_WITH_PYTHON=OFF`). The interpreter is in a separate module (`sigdigger_python.dll` / `.so`
next to the executable) that is loaded only if Python is installed, so SigDigger also runs on machines without
Python; scripting then shows as not available. The Windows installer and ZIP include a private Python with NumPy
(the official embeddable distribution). `SigDigger --python-self-test` checks that scripting and NumPy work.
With several Pythons installed, choose the one to build against with `-DPython3_EXECUTABLE=/usr/bin/python3.12`.

## AI agents (MCP) and AI Chat

AI agents can analyse the signals open in SigDigger: ask Claude Code, Codex, Gemini CLI, LM Studio or any other
[Model Context Protocol](https://modelcontextprotocol.io) client "what is in this recording?" and it uses
SigDigger's own tools to find out (spectrum, bursts, symbol rate, modulation, demodulation) and quotes sample
positions and frequencies so you can check them. Or use the built-in **AI Chat** (View > AI Chat), which needs no
other program.

1. **View > AI Agents (MCP)** (Ctrl+Shift+M) and tick **Allow AI agents to use SigDigger**. It is off until you
   switch it on.
2. Register the `sigdigger-mcp` program (installed next to SigDigger) once in your client. The panel shows the
   exact commands with the right path, e.g.

   ```
   claude mcp add sigdigger -- /path/to/sigdigger-mcp
   codex mcp add sigdigger -- /path/to/sigdigger-mcp
   gemini mcp add sigdigger /path/to/sigdigger-mcp
   ```

   or, in clients configured with JSON (Claude Desktop, Cursor, LM Studio, ...):
   `{"mcpServers": {"sigdigger": {"command": "/path/to/sigdigger-mcp"}}}`.
3. Ask the agent about your signals. It works on the open tabs (recordings, tool outputs, live captures) and sees
   your visible window, selection, band, measurements and annotations.

**What agents may see** is your choice, enforced by SigDigger whatever the client or model does:
*Statistics only* (power, spectra, estimates, burst positions and tool reports, never IQ samples or demodulated
bits), *Limited raw samples* (default: up to 4096 samples or bits per call, optionally only from your selection)
or *Full access*. Untick *Allow analysis tool reports* to hide reports that may quote decoded content. Every call
is listed in the panel's activity log with its arguments and result; **Cancel Running Calls** stops them.

Tools to look at the signals (they change nothing):

| Tool | What it does |
|---|---|
| `list_tabs`, `tab_summary` | open tabs: sample rate, center frequency, length, live or not, window, selection, band, measurements, annotations, demodulated bits |
| `spectrum` | Welch PSD of a range: noise floor, strongest bin, occupied band, SNR, every signal standing out of the noise (edges, width, level, RF frequency), coarse spectrum |
| `signal_statistics` | mean / peak power, crest factor, DC offset, I/Q imbalance, clipping, power profile over time |
| `find_bursts` | energy detector: bursts with start, length, power, SNR; typical durations and repetition |
| `read_samples`, `read_bits` | raw IQ samples (optionally decimated, I/Q or magnitude/phase) and demodulated bits, within the data policy |
| `list_analysis_tools`, `run_analysis_tool` | SigDigger's tools (filters, channel extraction, resampling, signal parameters, symbol rate, carrier, modulation classifier, demodulators, DVB-S2, plugins, Python tools) with a time range and a band, returning reports, measurements, annotations and a summary of the output |

Ranges are given as samples (`start`/`length`), seconds (`start_time`/`duration`, SI suffixes allowed: `"20m"`),
the user's selection or the visible window; bands as baseband Hz (`band_low`/`band_high`).

Actions, so the agent can show you what it found; each needs your permission, set per kind in the panel:

| Kind (default) | Actions |
|---|---|
| Change the view (*Allow*) | `switch_tab`; `set_view` (time window, frequency range); `select` (time range and/or band); `annotate`; `playback` (play / pause / rewind, speed or max, window) |
| Open tabs, signal info (*Ask me*) | `open_tool_output` (run a tool and open its output as a new tab, recorded in the tab's recipe); `set_signal_info` (correct sample rate / center frequency) |
| Add Python tools (*Ask me*, always) | `add_python_tool`: saves `agent_<name>.py` in your scripts folder and loads it into the Tools menu; you see the code before it is saved |

With *Ask me*, the request appears at the top of the AI Agents panel: **Allow**, **Deny**, or **Always Allow** for
that kind. *Never* refuses without asking. Tabs an agent opens say so in their origin, and their recipe replays
the steps without an AI.

`sigdigger-mcp` talks MCP over stdin/stdout and forwards tool calls to the running SigDigger over a local socket
only your user account can open. **Over HTTP:** tick *Also serve MCP over HTTP* (port 8765 by default; this
computer only unless you allow others); every request needs the access token shown there, e.g.
`claude mcp add --transport http sigdigger http://127.0.0.1:8765/mcp --header "Authorization: Bearer <token>"`.
**Headless:** `sigdigger-mcp --headless` serves the same tools without the window, for scripts and servers: the
agent opens files with `open_file` (only inside `--root`; for raw files it can give `format`, `sample_rate` and
`center_frequency`), and the command line sets what is allowed: `--policy stats|limited[:SAMPLES]|full`,
`--no-reports`, `--allow none|view|view,create`, `--plugins DIR`, `--http PORT`. `sigdigger-mcp --help` lists
everything.

### AI Chat

**View > AI Chat** (Ctrl+Shift+I) talks with a model inside SigDigger, using the same tools, data policy,
permissions and activity log as MCP clients.

- **Anthropic (Claude):** an API key (or `ANTHROPIC_API_KEY`); `claude-opus-5-5` by default, with an effort
  setting, automatic fallback when a safety classifier declines, and prompt caching.
- **OpenAI-compatible:** OpenAI, or a local server such as Ollama (`http://localhost:11434/v1`) or LM Studio
  (`http://localhost:1234/v1`) with the model name it serves. Small local models handle a few tool calls; larger
  ones longer investigations.

The panel says where your questions and tool results go. Each question may use up to *Tool calls per question*
tools (40 by default). **Stop** ends a request; **New Chat** forgets the conversation. "sample N" and "samples
A-B" in answers are links that select that time range. The API key is kept for the session unless you tick
*Remember* (stored unencrypted in SigDigger's settings).

## Writing a plugin

A plugin is a shared library with two exported functions (see `src/plugin_api/SigDiggerPlugin.h`); SigDigger
builds the settings dialog from the tool's parameters:

```cpp
#include "plugin_api/SigDiggerPlugin.h"

class ConjugateTool : public sd::ITool {
public:
    sd::ToolInfo info() const override {
        return {"my.conjugate", "Conjugate", "My Tools", "Mirrors the spectrum."};
    }
    std::vector<sd::ParamDef> params() const override { return {}; }
    void run(const sd::ToolInput& in, const sd::ParamValues&, sd::ToolOutput& out, sd::JobControl& control) const override {
        control.setTotal(in.length());
        sd::BlockReader reader(in.source, in.begin, in.end);
        while (!reader.atEnd() && !control.cancelled()) {
            std::vector<sd::cf> block = reader.next();
            for (sd::cf& s : block) s = std::conj(s);
            out.samples.write(block);
            control.advance(block.size());
        }
    }
};

SD_PLUGIN_EXPORT int sigdigger_plugin_api_version() { return sd::kPluginApiVersion; }
SD_PLUGIN_EXPORT void sigdigger_register_tools(sd::ToolSink& sink) { sink.add(std::make_unique<ConjugateTool>()); }
```

Parameters can be integers, real numbers with units (typed as `2.4M`, `12.5k`) that fill themselves from the
selected band or the measured symbol rate (`sd::Fill`), check boxes, choices, text and file names. A tool can
output samples (with a new sample rate / center frequency), bits, annotations on the input, measurements and
constellation points. Build it like `plugins/example` (a CMake `MODULE` library linked to
`sigdigger_plugin_api`) with the same compiler as SigDigger and copy it into the `plugins` folder next to the
executable (or a folder in `SIGDIGGER_PLUGIN_PATH`). **Tools > Plugins** lists what was loaded.

## Layout

```
src/core        Qt-free core: memory-mapped files, sample formats, signal sources, SigMF / WAV, JSON, units
src/dsp         FFT, windows, FIR design and filtering, resampler, channel extractor, PSD, blind analysis,
                demodulator building blocks
src/plugin_api  Tool / plugin interface (header)
src/tools       Built-in tools (edit, filter, resample, analysis, demodulation)
src/gui         Qt Widgets UI: views, panels, tool dialogs, recipes, Python console, main window
src/sdr         Live SDR input (no Qt): devices (simulated, SoapySDR, libiio), ring-buffer live signal, SigMF recording
src/agent       AI agents: agent tools, MCP server (local socket and HTTP), AI Chat client (Qt Core / Network only)
src/mcp_bridge  sigdigger-mcp: the stdio MCP server clients start (forwards to SigDigger, or --headless)
src/python      Embedded Python (pybind11 module "sigdigger", loaded at runtime) and Python tools
scripts         Example Python tool scripts
src/app         Executable entry point
plugins/example Example external plugin (Raise to Power N)
third_party     dvbs2rx (DVB-S2/S2X receiver, from Kilid) and ldpc (LDPC / BCH, from Ldpc); see third_party/README.md
tests           Catch2 unit tests (formats, DSP, analysis, demodulation, tools, live capture, Python, AI agents / MCP) and offscreen GUI tests
docs            Project plan and screenshots
```

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).

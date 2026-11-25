# SigDigger example tool scripts.
#
# Every *.py file in the "scripts" folder next to SigDigger, in the user's scripts folder (Tools > Python >
# Open Scripts Folder) and in SIGDIGGER_SCRIPT_PATH is loaded at start-up and with Tools > Python > Reload
# Python Tools. Functions decorated with @sd.tool appear in the Tools menu with a generated settings dialog.
#
# A tool gets the input range as a NumPy complex64 array, a dict of its settings and a context object
# (ctx.sample_rate, ctx.center_frequency, ctx.band, ctx.measurements, ctx.progress(f), ctx.cancelled()).
# It returns an array (opened as a new tab), a string (report), (array, report), or a dict (see help(sd.tool)).
import numpy as np
import sigdigger as sd


@sd.tool("python.power_report", "Power Statistics (Python)", category="Python",
         description="Mean power, peak power and crest factor of the selection.")
def power_report(x, params, ctx):
    p = np.abs(x) ** 2
    if len(p) == 0:
        return "No samples"
    mean = float(p.mean())
    peak = float(p.max())
    to_db = lambda v: 10 * np.log10(v) if v > 0 else float("-inf")
    return (f"Samples: {len(x)}\n"
            f"Mean power: {to_db(mean):.2f} dB\n"
            f"Peak power: {to_db(peak):.2f} dB\n"
            f"Crest factor: {to_db(peak) - to_db(mean):.2f} dB")


@sd.tool("python.mix", "Frequency Shift (Python)", category="Python",
         description="Multiplies by a complex exponential: the selected band center moves to 0 Hz.",
         params=[sd.Real("shift", "Shift", 0.0, -1e12, 1e12, unit="Hz", fill="band_center")])
def mix(x, params, ctx):
    n = np.arange(ctx.start, ctx.start + len(x), dtype=np.float64)
    phase = -2 * np.pi * params["shift"] / ctx.sample_rate * n
    y = x * np.exp(1j * phase).astype(np.complex64)
    return dict(samples=y, center_frequency=ctx.center_frequency + params["shift"],
                name=f"Shifted {params['shift']:g} Hz")


@sd.tool("python.decimate", "Decimate (Python)", category="Python",
         description="Moving-average filter and keep every N-th sample (a quick look, not a proper resampler).",
         params=[sd.Int("factor", "Factor", 4, 2, 1000)])
def decimate(x, params, ctx):
    n = params["factor"]
    usable = len(x) // n * n
    y = x[:usable].reshape(-1, n).mean(axis=1).astype(np.complex64)
    return dict(samples=y, sample_rate=ctx.sample_rate / n, name=f"Decimated by {n}")


@sd.tool("python.threshold_bursts", "Mark Strong Parts (Python)", category="Python",
         description="Annotates the parts whose power is above a threshold relative to the median.",
         params=[sd.Real("threshold", "Threshold above median", 10.0, 0.0, 100.0, unit="dB"),
                 sd.Int("window", "Averaging window (samples)", 256, 1, 1 << 20)])
def threshold_bursts(x, params, ctx):
    w = params["window"]
    p = np.abs(x) ** 2
    if len(p) < w:
        return "Too few samples"
    avg = np.convolve(p, np.ones(w) / w, mode="same")
    level = np.median(avg) * 10 ** (params["threshold"] / 10)
    above = np.concatenate(([False], avg > level, [False]))
    edges = np.flatnonzero(np.diff(above.astype(np.int8)))
    starts, ends = edges[0::2], edges[1::2]
    notes = [dict(start=int(ctx.start + a), length=int(b - a), label="strong") for a, b in zip(starts, ends)]
    return dict(annotations=notes, report=f"{len(notes)} part(s) above the threshold")

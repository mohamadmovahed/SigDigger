# dvbs2rx: DVB-S2 / DVB-S2X receiver library (IQ to BBFRAME)

A standalone C++20 library that turns complex baseband samples of a DVB-S2 (ETSI EN 302 307-1)
or DVB-S2X (EN 302 307-2) carrier into BBFRAMEs, and BBFRAMEs of transport streams into MPEG-TS
packets. It depends only on the standard library and the [`ldpc`](https://github.com/mohamadmovahed/Ldpc)
library (LDPC decoding, DVB BCH, bit interleaver); it has **no Kilid dependency** and can be
copied out of this repository and built on its own. Kilid uses it in `receivers/dvbs2x/`.

## Scope

| Supported | Not supported (frame length known, frames skipped and counted) |
|---|---|
| Normal (64 800) and short (16 200) FECFRAMEs | Medium frames, VL-SNR MODCODs (pi/2-BPSK, PLS 129/131) |
| All 28 + 24 DVB-S2 MODCODs (QPSK, 8PSK, 16APSK, 32APSK) | DVB-S2X 64APSK, 128APSK, 256APSK |
| DVB-S2X MODCODs up to 32APSK (QPSK, 8PSK, 2+4+2, 8+8, 4+12, 4+12+16rb, 4+8+4+16APSK) | Super-frames (Annex E), channel bonding |
| Pilots on/off, dummy frames, CCM/VCM/ACM, any PL scrambling code | GSE / generic stream decapsulation (BBFRAMEs are delivered) |
| Roll-off 0.35 .. 0.05, any input rate >= 1.5 samples per symbol | |
| TS recovery: normal and high-efficiency mode, ISSY (short), null-packet deletion | |

## API

| Header | Purpose |
|---|---|
| `dvbs2rx/modcod.hpp` | MODCOD table (`modcods()`, `findModCod()`), PLFRAME lengths |
| `dvbs2rx/constellation.hpp` | `ConstellationMap`: points, mapping, max-log demapping |
| `dvbs2rx/plframe.hpp` | SOF/PLS code, `plHeaderSymbols()`, `decodePls()`, `PlScrambler` (Gold sequence), pilot layout |
| `dvbs2rx/bbframe.hpp` | CRC-8, BB scrambler (`bbScramble`, `bbScrambleBytes`), `BbHeader`, `unpackBbFrame()` |
| `dvbs2rx/fec.hpp` | `FecCodec`: BBFRAME <-> FECFRAME (BCH, LDPC, interleaver) of one MODCOD; `bbframeBits()` |
| `dvbs2rx/demodulator.hpp` | `Demodulator`: IQ -> `SoftFrame` (LLRs of one FECFRAME), no threads |
| `dvbs2rx/receiver.hpp` | `Receiver`: `Demodulator` + `FecCodec` -> `FrameResult` (BBFRAME bytes and header) |
| `dvbs2rx/ts.hpp` | `TsDeframer`: BBFRAME data fields -> 188-byte TS packets |
| `dvbs2rx/modulator.hpp` | Reference transmitter (`Modulator`, `makeBbFrame`, RRC `shape`) for tests and signal generation |

Minimal use:

```cpp
#include <dvbs2rx/receiver.hpp>
#include <dvbs2rx/ts.hpp>

dvbs2rx::TsDeframer ts([](std::span<const std::uint8_t, 188> packet) { /* write it */ });
std::uint64_t last = 0;
dvbs2rx::ReceiverConfig cfg;          // 2 samples/symbol, roll-off 0.20, gold code 0
dvbs2rx::Receiver rx(cfg, [&](const dvbs2rx::FrameResult& f) {
  if (f.header) {                     // BBHEADER CRC-8 ok; f.bbframe = Kbch/8 bytes
    ts.push(*f.header, f.bbframe.subspan(10), f.frame_number == last + 1);
  }
  last = f.frame_number;
});
rx.process(samples);                  // std::span<const std::complex<float>>, any block size
rx.flush();
```

`Receiver` runs LDPC/BCH on an internal thread (`ReceiverConfig::fec_thread`) and the LDPC
decoder on `LdpcSettings::threads` cores; the callback runs on the FEC thread. Applications that
manage their own threads (Kilid) use `Demodulator` and `FecCodec` directly: the demodulator never
creates threads, and `FecCodec` with `threads = 1` does not either.

## Signal processing

1. Mixer (NCO), RRC matched filter (split I/Q, vectorised), block AGC.
2. Gardner timing recovery with a 4-point Farrow interpolator (PI loop, Bn*T = 0.002), any
   fractional samples-per-symbol >= 1.5; the loop integrator is the symbol-clock offset.
3. Frame search: differential correlation over the SOF and the PLSC pair structure (insensitive
   to carrier offsets up to `max_cfo`), coherent SOF pre-check on a carrier grid, then a
   phase-free GLRT over all 256 PL headers on a narrow carrier grid. A lock is confirmed by the
   next header; large offsets re-tune the front-end NCO once confirmed.
4. Tracking: the next header is found within +-2 symbols (SOF correlation) and decided by the
   GLRT; three misses (with a constant-length assumption in between) return to search.
5. Carrier recovery per frame: coherent grid search of the header, pilot blocks and the next
   SOF; a scalar Kalman filter fuses the per-frame estimates; pilot frames resolve the
   2 pi/1476 ambiguity of the pilot spacing on the data (decision error of the neighbouring
   lobes) and then interpolate the block phases; frames without pilots use a second-order
   decision-directed loop whose frequency feeds back into the tracked carrier.
6. Amplitude and Es/N0 from the known symbols, PL descrambling, pilot removal, max-log
   demapping (closed form for QPSK), LLRs in transmission order.
7. `FecCodec`: deinterleaving, layered offset-min-sum LDPC (SIMD across frames), BCH
   (Berlekamp-Massey + Chien); `unpackBbFrame()` descrambles and checks the BBHEADER.

## Validation

* Unit tests (`tests/`, 37): tables and frame lengths of every MODCOD, PLS code distance and
  decoding with noise, Gold sequence, BB scrambler (`0x03 0xF6 0x08...`), CRC-8, BBHEADER
  (normal and high-efficiency mode), constellation energy/labels, FEC round trip of every
  supported S2 short and S2X normal code, receiver end to end with AWGN, carrier offset,
  fractional timing, 80 ppm clock offset, 3 samples/symbol, ACM with dummy frames, APSK
  without pilots, QPSK 1/4 at -1.5 dB, noise-only input, TS deframing (straddling packets,
  HEM, null-packet deletion, lost frames).
* **Interoperability with GNU Radio gr-dtv (independent implementation):** gr-dtv
  (`dvb_bbheader` -> `dvb_bbscrambler` -> `dvb_bch` -> `dvb_ldpc` -> `dvbs2_interleaver` ->
  `dvbs2_modulator` -> `dvbs2_physical`) generated transport streams for all 28 DVB-S2 normal,
  all 24 DVB-S2 short and all 40 supported DVB-S2X MODCODs; every one was decoded by this
  library with every TS packet bit-exact (after RRC shaping, AWGN and a carrier offset). This
  confirms the constellation labelling (incl. 16/32APSK), gamma values, interleaver patterns,
  PLS codes, PL scrambling and the BB layer. Three of these vectors are kept in Kilid's
  `tests/testdata/dvbs2/`.

## Performance

4-vCPU 2.1 GHz Xeon VM, GCC 13, `-O2`/`-O3`, no `-march` (SSE2 only), Es/N0 ~10 dB:

| | Throughput |
|---|---|
| `Demodulator` alone, one core | 43 ns/sample (QPSK, 8PSK), 75 ns/sample (32APSK): 13-23 Msps |
| `Receiver`, 8PSK 3/5 normal, 4 cores | 10.6 Msps input = 5.3 MBd |
| `Receiver`, QPSK 1/2 normal, 4 cores | 18.9 Msps input = 9.5 MBd |

LDPC dominates; near threshold it needs many more iterations. 20 MBd needs more cores and an
AVX2/AVX-512 build of `ldpc` (its kernels are selected at run time).

## Building on its own

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DDVBS2RX_LDPC_DIR=/path/to/Ldpc
cmake --build build && ./build/tests/dvbs2rx_tests
```

Without `DVBS2RX_LDPC_DIR` an existing `ldpc::ldpc` target, `find_package(ldpc)` or FetchContent
of the ldpc repository is used. GoogleTest comes from the system or FetchContent.

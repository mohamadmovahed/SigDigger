/// @file
/// @brief Reference DVB-S2/S2X transmitter (BBFRAME -> PLFRAME -> shaped IQ). Used to test
///        the receiver and to generate signals; not optimised for real-time use.
#pragma once

#include <complex>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "dvbs2rx/bbframe.hpp"
#include "dvbs2rx/fec.hpp"
#include "dvbs2rx/modcod.hpp"

namespace dvbs2rx {

using Complex = std::complex<float>;

/// Root-raised-cosine taps.
/// @param sps Samples per symbol (> 1, may be fractional).
/// @param rolloff Roll-off factor (0.05 .. 0.35).
/// @param span_symbols Filter length in symbols (taps = span * sps + 1, odd).
/// @return Taps normalised to unit energy.
std::vector<float> rrcTaps(double sps, double rolloff, int span_symbols);

/// Builds a BBFRAME of @p kbch bits: BBHEADER, @p payload bits (up to kbch - 80) and zero
/// padding; sets DFL from the payload size and BB-scrambles the frame.
/// @return kbch bits (one byte per bit), ready for FecCodec::encode().
std::vector<std::uint8_t> makeBbFrame(BbHeader header, std::span<const std::uint8_t> payload_bits,
                                      std::size_t kbch);

/// Transmitter of PLFRAMEs. Thread safety: not thread-safe (caches one FecCodec per MODCOD).
class Modulator {
 public:
  /// @param gold_n PL scrambling code number (0 = default).
  explicit Modulator(int gold_n = 0);
  ~Modulator();
  Modulator(const Modulator&) = delete;
  Modulator& operator=(const Modulator&) = delete;
  Modulator(Modulator&&) = delete;
  Modulator& operator=(Modulator&&) = delete;

  /// One PLFRAME at one sample per symbol.
  /// @param modcod Supported MODCOD. @param pilots Insert pilot blocks.
  /// @param bbframe Kbch bits from makeBbFrame() (already BB-scrambled).
  std::vector<Complex> plframe(const ModCod& modcod, bool pilots,
                               std::span<const std::uint8_t> bbframe);

  /// One dummy PLFRAME (3330 symbols).
  std::vector<Complex> dummyFrame() const;

  /// Upsamples by integer @p sps with RRC pulse shaping. The output has unit average power per
  /// sample; complex AWGN of variance sps / (Es/N0) gives the wanted Es/N0.
  /// @return symbols.size() * sps samples; symbol k is centred on sample k * sps.
  static std::vector<Complex> shape(std::span<const Complex> symbols, int sps, double rolloff,
                                    int span_symbols = 16);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace dvbs2rx

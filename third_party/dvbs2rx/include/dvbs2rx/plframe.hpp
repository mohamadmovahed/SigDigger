/// @file
/// @brief Physical layer framing of DVB-S2/S2X: PLHEADER (SOF + PLS code, pi/2-BPSK), PL
///        scrambling (Gold sequence n) and pilot positions (EN 302 307-1 clause 5.5,
///        EN 302 307-2 clause 5.5.2).
#pragma once

#include <array>
#include <complex>
#include <cstdint>
#include <span>
#include <vector>

#include "dvbs2rx/modcod.hpp"

namespace dvbs2rx {

using Complex = std::complex<float>;

/// The 26 SOF bits (0x18D2E82, MSB first).
std::array<std::uint8_t, 26> sofBits() noexcept;

/// The 64 PLS code bits of @p pls (8 bits b0..b7, b0 = MSB), scrambled, ready to modulate.
std::array<std::uint8_t, 64> plsBits(std::uint8_t pls) noexcept;

/// The 90 pi/2-BPSK symbols of the PLHEADER of @p pls (with the S2X pi/2 phase jump after the
/// SOF when b0 = 1). Unit energy.
std::array<Complex, kHeaderSymbols> plHeaderSymbols(std::uint8_t pls) noexcept;

/// Result of decoding a PLS code.
struct PlsDecision {
  std::uint8_t pls = 0;  ///< best code value (0..255)
  float metric = 0.0F;   ///< normalised correlation of the best code, 0..1
  float margin = 0.0F;   ///< best minus second-best normalised correlation
};

/// Maximum-likelihood decision of the PLS code from the 64 received PLS symbols (symbols 26..89
/// of the header) after carrier phase correction: correlates against all 256 codes.
PlsDecision decodePls(std::span<const Complex, 64> symbols) noexcept;

/// The complex PL scrambling sequence of Gold code @p n: values R in {0,1,2,3}, the multiplier
/// is exp(j R pi / 2) (EN 302 307-1 clause 5.5.4). Precomputed for 66 420 symbols.
///
/// Thread safety: immutable after construction.
class PlScrambler {
 public:
  /// Symbols covered (the longest PLFRAME body).
  static constexpr int kLength = 66420;
  /// @param gold_n Gold code number 0 .. 262 141 (0 = broadcast default).
  explicit PlScrambler(int gold_n = 0);
  /// @return R values, index = symbol after the PLHEADER.
  std::span<const std::uint8_t> sequence() const noexcept { return seq_; }
  /// @return The Gold code number.
  int goldN() const noexcept { return n_; }
  /// Scrambles (sign = +1) or descrambles (sign = -1) symbols starting at body position @p offset.
  void apply(std::span<Complex> symbols, int offset, bool descramble) const noexcept;

 private:
  int n_ = 0;
  std::vector<std::uint8_t> seq_;
};

/// Layout of a PLFRAME body (after the 90-symbol header): which positions hold data and which
/// pilots.
struct PlFrameLayout {
  int slots = 0;         ///< data slots S
  int pilot_blocks = 0;  ///< pilot blocks
  int body_symbols = 0;  ///< S x 90 + pilot_blocks x 36

  /// @param pls PLS code (pilot bit read from b7). @param modcod Its MODCOD.
  static PlFrameLayout of(const ModCod& modcod, bool pilots) noexcept;
  /// @param block Pilot block index. @return Its first body position.
  static int pilotStart(int block) noexcept {
    return (block + 1) * kPilotPeriodSlots * kSlotSymbols + block * kPilotSymbols;
  }
};

/// The pilot / dummy symbol before scrambling: (1 + j) / sqrt(2).
inline const Complex kPilotSymbol{0.70710678F, 0.70710678F};

}  // namespace dvbs2rx

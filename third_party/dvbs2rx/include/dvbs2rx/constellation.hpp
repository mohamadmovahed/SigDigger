/// @file
/// @brief Constellation points of the DVB-S2/S2X MODCODs (unit average energy) and a soft
///        demapper (max-log LLRs, LLR = log P(0)/P(1)).
#pragma once

#include <complex>
#include <cstdint>
#include <span>
#include <vector>

#include "dvbs2rx/modcod.hpp"

namespace dvbs2rx {

using Complex = std::complex<float>;

/// The points of one MODCOD's constellation: points()[label] where label is the symbol's bits
/// with the first transmitted bit as MSB. Scaled to unit average energy.
///
/// Thread safety: immutable after construction.
class ConstellationMap {
 public:
  /// Builds the map of @p modcod. Throws std::invalid_argument for unsupported MODCODs.
  explicit ConstellationMap(const ModCod& modcod);

  /// @return Bits per symbol.
  int bitsPerSymbol() const noexcept { return bits_; }
  /// @return The points, index = label.
  std::span<const Complex> points() const noexcept { return points_; }

  /// Maps bits (one byte each, MSB first per symbol) to symbols.
  /// @param bits bitsPerSymbol() x out.size() bits. @param out Symbols.
  void map(std::span<const std::uint8_t> bits, std::span<Complex> out) const;

  /// Max-log LLRs (log P(bit=0)/P(bit=1)) of each symbol's bits, MSB first.
  /// @param symbols Received symbols (same scale as points()).
  /// @param noise_var Complex noise variance per symbol (> 0).
  /// @param llr bitsPerSymbol() x symbols.size() outputs.
  void demap(std::span<const Complex> symbols, float noise_var, std::span<float> llr) const;

  /// @return The label of the nearest point.
  int nearest(Complex symbol) const noexcept;

 private:
  int bits_ = 2;
  bool qpsk_ = false;
  std::vector<Complex> points_;
  std::vector<float> re_;  // points as separate arrays (vectorisable distance loop)
  std::vector<float> im_;
  std::vector<std::uint8_t> split_;  // per bit: labels with bit = 0, then with bit = 1
};

}  // namespace dvbs2rx

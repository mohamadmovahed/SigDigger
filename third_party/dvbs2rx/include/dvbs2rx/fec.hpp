/// @file
/// @brief DVB-S2/S2X FEC of one MODCOD on top of the `ldpc` library: BBFRAME <-> FECFRAME
///        (BCH, LDPC, bit interleaver).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "dvbs2rx/modcod.hpp"

namespace dvbs2rx {

/// Settings of the LDPC decoder (see ldpc::DecoderConfig).
struct LdpcSettings {
  int max_iterations = 50;  ///< layered iterations
  int threads = 0;    ///< decoder threads, 0 = all cores; 1 = no threads (calling thread only)
  bool int8 = false;  ///< 8-bit fixed point (faster, about 0.1 dB worse)
};

/// @return Kbch, the BBFRAME length in bits of @p modcod (0 if unsupported). Table lookup.
std::size_t bbframeBits(const ModCod& modcod) noexcept;

/// Outcome of decoding one FECFRAME.
struct FecResult {
  bool ldpc_converged = false;  ///< all LDPC parity checks satisfied
  int ldpc_iterations = 0;      ///< iterations used
  bool bch_ok = false;          ///< BCH decoded (no or correctable errors)
  int bch_corrected = 0;        ///< bits the BCH decoder flipped
};

/// Encoder/decoder of one MODCOD's FECFRAME. Construction builds the LDPC matrix (tens of ms
/// for normal frames): keep one per MODCOD.
///
/// Thread safety: encode() is not thread-safe either (lazy encoder); decode() one caller at a
/// time. With LdpcSettings::threads == 1 the codec never creates threads.
class FecCodec {
 public:
  /// @param modcod A supported MODCOD. @param settings Decoder settings.
  /// Throws std::invalid_argument for unsupported MODCODs.
  FecCodec(const ModCod& modcod, const LdpcSettings& settings = {});
  ~FecCodec();
  FecCodec(const FecCodec&) = delete;
  FecCodec& operator=(const FecCodec&) = delete;
  FecCodec(FecCodec&&) noexcept;
  FecCodec& operator=(FecCodec&&) noexcept;

  /// @return The MODCOD.
  const ModCod& modcod() const noexcept;
  /// @return BBFRAME bits (Kbch).
  std::size_t kbch() const noexcept;
  /// @return FECFRAME bits (nldpc).
  std::size_t nldpc() const noexcept;
  /// @return Frames to pass to decode() at once for full speed (SIMD lanes x threads).
  std::size_t batchSize() const noexcept;

  /// BBFRAME (Kbch bits, already BB-scrambled) -> FECFRAME in transmission (interleaved)
  /// order (nldpc bits).
  void encode(std::span<const std::uint8_t> bbframe, std::span<std::uint8_t> fecframe) const;

  /// Decodes @p count FECFRAMEs at once (better LDPC throughput).
  /// @param llr count x nldpc LLRs in transmission order (log P(0)/P(1)).
  /// @param bbframes count x Kbch output bits (still BB-scrambled).
  /// @param results count results.
  void decode(std::span<const float> llr, std::size_t count, std::span<std::uint8_t> bbframes,
              std::span<FecResult> results);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace dvbs2rx

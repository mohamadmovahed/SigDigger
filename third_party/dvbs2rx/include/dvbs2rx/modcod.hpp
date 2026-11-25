/// @file
/// @brief DVB-S2 / DVB-S2X MODCOD table: PLS code values, modulation, LDPC code, radius ratios,
///        bit interleaver patterns and PLFRAME lengths (EN 302 307-1 table 12, EN 302 307-2
///        tables 9a/9b, 10-12, 17a/17b).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace dvbs2rx {

/// FECFRAME length.
enum class FrameSize : std::uint8_t {
  kNormal,  ///< 64 800 bits
  kShort,   ///< 16 200 bits
  kMedium,  ///< 32 400 bits (VL-SNR only; not decoded)
};

/// Constellation family (labels and angles; the radius ratios come with each MODCOD).
enum class Constellation : std::uint8_t {
  kQpsk,             ///< Gray QPSK (EN 302 307-1 figure 9)
  k8Psk,             ///< Gray 8PSK (EN 302 307-1 figure 10)
  k8Apsk242,         ///< 2+4+2APSK (EN 302 307-2 table 10a)
  k16Apsk412,        ///< 4+12APSK = DVB-S2 16APSK (EN 302 307-1 figure 11)
  k16Apsk88,         ///< 8+8APSK, rings (EN 302 307-2 table 11c)
  k16Apsk88Table18,  ///< 8+8APSK 18/30 points (table 11e)
  k16Apsk88Table20,  ///< 8+8APSK 20/30 points (table 11e)
  k32Apsk41216,      ///< 4+12+16APSK = DVB-S2 32APSK (EN 302 307-1 figure 12)
  k32Apsk41216rb,    ///< 4+12+16rbAPSK (EN 302 307-2 table 12c)
  k32Apsk48416,      ///< 4+8+4+16APSK (EN 302 307-2 table 12d)
  kUnsupported,      ///< 64/128/256APSK, pi/2-BPSK (VL-SNR): length known, not decoded
};

/// One MODCOD, keyed by its PLS code value with the pilot bit cleared.
struct ModCod {
  std::uint8_t pls = 0;   ///< PLS code (b0..b7, b7 = 0); S2: MODCOD << 2 | short << 1
  std::string_view name;  ///< e.g. "QPSK 1/2", "8PSK 23/36", "4+12APSK 26/45"
  bool s2x = false;       ///< defined by EN 302 307-2 (b0 = 1)
  FrameSize frame = FrameSize::kNormal;
  std::string_view ldpc_rate;  ///< code identifier for ldpc::dvb_* ("1/2", "132/180", ...)
  Constellation constellation = Constellation::kQpsk;
  int bits_per_symbol = 2;       ///< eta_MOD
  std::array<float, 3> gamma{};  ///< radius ratios R2/R1, R3/R1, R4/R1 (0 = unused)
  std::string_view interleaver;  ///< read-out pattern ("" = no interleaving), e.g. "102"
  bool supported = true;         ///< decodable by this library

  /// @return Codeword bits (64 800 or 16 200; 32 400 for medium frames).
  int fecframeBits() const noexcept;
  /// @return Symbols of the XFECFRAME (S x 90).
  int xfecSymbols() const noexcept;
  /// @return Slots S of the XFECFRAME.
  int slots() const noexcept { return xfecSymbols() / 90; }
};

/// Symbols of one PLHEADER / slot / pilot block.
inline constexpr int kHeaderSymbols = 90;
inline constexpr int kSlotSymbols = 90;
inline constexpr int kPilotSymbols = 36;
inline constexpr int kPilotPeriodSlots = 16;
/// Slots of a dummy PLFRAME (EN 302 307-1 clause 5.5.1).
inline constexpr int kDummySlots = 36;

/// @return Every MODCOD this library knows (supported or not), ascending PLS value.
std::span<const ModCod> modcods();

/// @param pls PLS code value; the pilot bit (b7) is ignored.
/// @return The MODCOD, or null for dummy frames and values with no defined XFECFRAME.
const ModCod* findModCod(std::uint8_t pls) noexcept;

/// @param name A MODCOD name as in ModCod::name. @param frame Frame size.
/// @return The MODCOD, or null.
const ModCod* findModCod(std::string_view name, FrameSize frame) noexcept;

/// @return true for the DVB-S2 dummy PLFRAME (MODCOD 0, b0 = 0).
constexpr bool isDummy(std::uint8_t pls) noexcept { return (pls & 0xFCU) == 0; }
/// @return true when the PLS code announces pilots (b7), for MODCODs where it means that.
constexpr bool hasPilots(std::uint8_t pls) noexcept { return (pls & 1U) != 0; }

/// Length of a whole PLFRAME (header, XFECFRAME, pilots) in symbols for any PLS value whose
/// length is defined, including MODCODs this library cannot decode (so that a receiver keeps
/// lock across them), dummy frames, VL-SNR frames and the reserved values of table 17b.
/// @param pls PLS code value. @return Symbols, or 0 when the length is not defined.
int plframeSymbols(std::uint8_t pls) noexcept;

}  // namespace dvbs2rx

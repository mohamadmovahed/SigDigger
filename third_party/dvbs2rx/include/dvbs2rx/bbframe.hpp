/// @file
/// @brief BBFRAME level of DVB-S2/S2X: CRC-8, BB scrambling (PRBS 1 + X^14 + X^15) and the
///        10-byte BBHEADER (EN 302 307-1 clauses 5.1.4, 5.1.6, 5.2.2; EN 302 307-2 table 2).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace dvbs2rx {

/// CRC-8 of DVB-S2 (g = X^8 + X^7 + X^6 + X^4 + X^2 + 1, register starts at 0, MSB first).
/// @param bytes Data. @return The CRC.
std::uint8_t crc8(std::span<const std::uint8_t> bytes) noexcept;

/// XORs @p bits (one byte per bit, a whole BBFRAME from its first bit) with the BB
/// scrambling sequence; applying it twice restores the input.
void bbScramble(std::span<std::uint8_t> bits) noexcept;

/// Same as bbScramble() on packed bytes (MSB first): XORs @p bytes with the BB scrambling
/// sequence from the first bit of the BBFRAME. Allocation-free (static table, built on first
/// use). @param bytes At most 7 274 bytes (the longest BBFRAME, 58 192 bits).
void bbScrambleBytes(std::span<std::uint8_t> bytes) noexcept;

/// Stream type of MATYPE-1 (TS/GS field).
enum class StreamType : std::uint8_t {
  kGenericPacketized = 0,  ///< 00
  kGenericContinuous = 1,  ///< 01
  kGseHem = 2,             ///< 10 (S2X: GSE high efficiency mode)
  kTransport = 3,          ///< 11
};

/// The BBHEADER fields.
struct BbHeader {
  StreamType stream = StreamType::kTransport;  ///< TS/GS
  bool single_stream = true;                   ///< SIS/MIS
  bool ccm = true;                             ///< CCM/ACM
  bool issyi = false;                          ///< ISSY field present
  bool npd = false;                            ///< null-packet deletion
  std::uint8_t ro = 0;   ///< RO bits (00 = 0.35, 01 = 0.25, 10 = 0.20, 11 = S2X low range marker)
  std::uint8_t isi = 0;  ///< MATYPE-2 (ISI when multiple streams)
  std::uint16_t upl = 188 * 8;  ///< user packet length, bits
  std::uint16_t dfl = 0;        ///< data field length, bits
  std::uint8_t sync = 0x47;     ///< user packet sync byte
  std::uint16_t syncd = 0;      ///< bits to the first packet in the data field
  bool hem = false;  ///< high efficiency mode (CRC-8 field XORed with MODE = 1); else normal mode

  /// @return The 10 bytes including the CRC-8.
  std::array<std::uint8_t, 10> encode() const noexcept;
  /// Parses 10 bytes. @param bytes The header. @return The fields (hem set when the CRC-8
  /// field matches CRC-8 XOR 1), or nothing when neither mode matches.
  static std::optional<BbHeader> decode(std::span<const std::uint8_t, 10> bytes) noexcept;
};

/// BB-descrambles a decoded BBFRAME and packs it into bytes.
/// @param bits Kbch bits (one byte per bit) as FecCodec::decode() returns them; descrambled
///        in place. @param bytes Output, at least (Kbch + 7) / 8 bytes.
/// @return The BBHEADER, or nothing when its CRC-8 fails.
std::optional<BbHeader> unpackBbFrame(std::span<std::uint8_t> bits,
                                      std::span<std::uint8_t> bytes) noexcept;

/// Packs bits (one byte per bit, MSB first) into bytes; trailing bits are zero padded.
std::vector<std::uint8_t> packBits(std::span<const std::uint8_t> bits);
/// Unpacks bytes into bits (MSB first). @param bytes Input. @param bits Output (8 per byte).
void unpackBits(std::span<const std::uint8_t> bytes, std::span<std::uint8_t> bits) noexcept;

}  // namespace dvbs2rx

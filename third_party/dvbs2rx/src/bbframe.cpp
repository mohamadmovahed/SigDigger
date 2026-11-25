#include "dvbs2rx/bbframe.hpp"

#include <algorithm>

namespace dvbs2rx {

std::uint8_t crc8(std::span<const std::uint8_t> bytes) noexcept {
  std::uint8_t crc = 0;
  for (const std::uint8_t byte : bytes) {
    crc ^= byte;
    for (int i = 0; i < 8; ++i) {
      crc = (crc & 0x80U) != 0 ? static_cast<std::uint8_t>((crc << 1U) ^ 0xD5U)
                               : static_cast<std::uint8_t>(crc << 1U);
    }
  }
  return crc;
}

void bbScramble(std::span<std::uint8_t> bits) noexcept {
  // Register cells 1..15 in bits 0..14; initial value 100101010000000 (cell 1 first).
  std::uint32_t reg = 0b000000010101001U;
  for (std::uint8_t& bit : bits) {
    const std::uint32_t out = ((reg >> 13U) ^ (reg >> 14U)) & 1U;  // cells 14 and 15
    reg = ((reg << 1U) | out) & 0x7FFFU;
    bit = static_cast<std::uint8_t>(bit ^ out);
  }
}

void bbScrambleBytes(std::span<std::uint8_t> bytes) noexcept {
  constexpr std::size_t kMaxBytes = 58192 / 8;
  static const std::array<std::uint8_t, kMaxBytes> kTable = [] {
    std::array<std::uint8_t, kMaxBytes * 8> bits{};
    bbScramble(bits);  // the sequence itself (input zeros)
    std::array<std::uint8_t, kMaxBytes> t{};
    for (std::size_t i = 0; i < bits.size(); ++i) {
      t[i / 8] = static_cast<std::uint8_t>(t[i / 8] | (bits[i] << (7 - i % 8)));
    }
    return t;
  }();
  const std::size_t n = std::min(bytes.size(), kMaxBytes);
  for (std::size_t i = 0; i < n; ++i) {
    bytes[i] ^= kTable[i];
  }
}

std::array<std::uint8_t, 10> BbHeader::encode() const noexcept {
  std::array<std::uint8_t, 10> b{};
  b[0] = static_cast<std::uint8_t>((static_cast<unsigned>(stream) << 6U) |
                                   (single_stream ? 0x20U : 0U) | (ccm ? 0x10U : 0U) |
                                   (issyi ? 0x08U : 0U) | (npd ? 0x04U : 0U) | (ro & 3U));
  b[1] = isi;
  b[2] = static_cast<std::uint8_t>(upl >> 8U);
  b[3] = static_cast<std::uint8_t>(upl & 0xFFU);
  b[4] = static_cast<std::uint8_t>(dfl >> 8U);
  b[5] = static_cast<std::uint8_t>(dfl & 0xFFU);
  b[6] = sync;
  b[7] = static_cast<std::uint8_t>(syncd >> 8U);
  b[8] = static_cast<std::uint8_t>(syncd & 0xFFU);
  b[9] =
      static_cast<std::uint8_t>(crc8(std::span<const std::uint8_t>(b.data(), 9)) ^ (hem ? 1U : 0U));
  return b;
}

std::optional<BbHeader> BbHeader::decode(std::span<const std::uint8_t, 10> b) noexcept {
  const std::uint8_t crc = crc8(std::span<const std::uint8_t>(b.data(), 9));
  if (crc != b[9] && (crc ^ 1U) != b[9]) {
    return std::nullopt;
  }
  BbHeader h;
  h.hem = crc != b[9];
  h.stream = static_cast<StreamType>(b[0] >> 6U);
  h.single_stream = (b[0] & 0x20U) != 0;
  h.ccm = (b[0] & 0x10U) != 0;
  h.issyi = (b[0] & 0x08U) != 0;
  h.npd = (b[0] & 0x04U) != 0;
  h.ro = static_cast<std::uint8_t>(b[0] & 3U);
  h.isi = b[1];
  h.upl = static_cast<std::uint16_t>((b[2] << 8U) | b[3]);
  h.dfl = static_cast<std::uint16_t>((b[4] << 8U) | b[5]);
  h.sync = b[6];
  h.syncd = static_cast<std::uint16_t>((b[7] << 8U) | b[8]);
  return h;
}

std::optional<BbHeader> unpackBbFrame(std::span<std::uint8_t> bits,
                                      std::span<std::uint8_t> bytes) noexcept {
  bbScramble(bits);
  const std::size_t n = (bits.size() + 7) / 8;
  if (bytes.size() < n || bits.size() < 80) {
    return std::nullopt;
  }
  std::fill_n(bytes.begin(), n, std::uint8_t{0});
  for (std::size_t i = 0; i < bits.size(); ++i) {
    bytes[i / 8] = static_cast<std::uint8_t>(bytes[i / 8] | ((bits[i] & 1U) << (7 - i % 8)));
  }
  return BbHeader::decode(std::span<const std::uint8_t, 10>(bytes.data(), 10));
}

std::vector<std::uint8_t> packBits(std::span<const std::uint8_t> bits) {
  std::vector<std::uint8_t> out((bits.size() + 7) / 8, 0);
  for (std::size_t i = 0; i < bits.size(); ++i) {
    if ((bits[i] & 1U) != 0) {
      out[i / 8] = static_cast<std::uint8_t>(out[i / 8] | (0x80U >> (i % 8)));
    }
  }
  return out;
}

void unpackBits(std::span<const std::uint8_t> bytes, std::span<std::uint8_t> bits) noexcept {
  for (std::size_t i = 0; i < bytes.size() * 8 && i < bits.size(); ++i) {
    bits[i] = static_cast<std::uint8_t>((bytes[i / 8] >> (7 - i % 8)) & 1U);
  }
}

}  // namespace dvbs2rx

#include <gtest/gtest.h>

#include <array>
#include <vector>

#include "dvbs2rx/bbframe.hpp"

using namespace dvbs2rx;

TEST(BbFrame, Crc8KnownValues) {
  EXPECT_EQ(crc8({}), 0);
  // A single 1 bit at the end: remainder is the polynomial itself.
  const std::array<std::uint8_t, 1> one{0x01};
  EXPECT_EQ(crc8(one), 0xD5);
  // Appending the CRC yields a zero remainder.
  std::vector<std::uint8_t> msg{0x12, 0x34, 0x56, 0x78, 0x9A};
  msg.push_back(crc8(msg));
  EXPECT_EQ(crc8(msg), 0);
}

TEST(BbFrame, ScramblerSequenceStart) {
  // Same PRBS and initial state as the DVB energy dispersal: the sequence starts 0x03 0xF6 0x08.
  std::vector<std::uint8_t> bits(24, 0);
  bbScramble(bits);
  const std::vector<std::uint8_t> expected{0x03, 0xF6, 0x08};
  EXPECT_EQ(packBits(bits), expected);
}

TEST(BbFrame, ScramblerIsInvolution) {
  std::vector<std::uint8_t> bits(5000);
  for (std::size_t i = 0; i < bits.size(); ++i) {
    bits[i] = static_cast<std::uint8_t>((i * 7 + i / 3) & 1U);
  }
  auto copy = bits;
  bbScramble(copy);
  EXPECT_NE(copy, bits);
  bbScramble(copy);
  EXPECT_EQ(copy, bits);
}

TEST(BbFrame, HeaderRoundTripAndCrcCheck) {
  BbHeader h;
  h.stream = StreamType::kGenericContinuous;
  h.single_stream = false;
  h.ccm = false;
  h.issyi = true;
  h.npd = true;
  h.ro = 2;
  h.isi = 17;
  h.upl = 0;
  h.dfl = 58112;
  h.sync = 0;
  h.syncd = 1234;
  auto bytes = h.encode();
  const auto decoded = BbHeader::decode(bytes);
  ASSERT_TRUE(decoded.has_value());
  if (!decoded.has_value()) {
    return;
  }
  const BbHeader* d = &*decoded;
  EXPECT_EQ(d->stream, h.stream);
  EXPECT_EQ(d->single_stream, h.single_stream);
  EXPECT_EQ(d->ccm, h.ccm);
  EXPECT_EQ(d->issyi, h.issyi);
  EXPECT_EQ(d->npd, h.npd);
  EXPECT_EQ(d->ro, h.ro);
  EXPECT_EQ(d->isi, h.isi);
  EXPECT_EQ(d->dfl, h.dfl);
  EXPECT_EQ(d->syncd, h.syncd);
  bytes[4] ^= 0x10U;
  EXPECT_FALSE(BbHeader::decode(bytes).has_value());
}

TEST(BbFrame, PackUnpack) {
  const std::vector<std::uint8_t> bytes{0xA5, 0x3C, 0xFF, 0x00};
  std::vector<std::uint8_t> bits(32);
  unpackBits(bytes, bits);
  EXPECT_EQ(bits[0], 1);
  EXPECT_EQ(bits[1], 0);
  EXPECT_EQ(packBits(bits), bytes);
}

TEST(BbFrame, PackedScramblerMatchesBitScrambler) {
  std::vector<std::uint8_t> bits(58192);
  for (std::size_t i = 0; i < bits.size(); ++i) {
    bits[i] = static_cast<std::uint8_t>((i * 13 + i / 7) & 1U);
  }
  auto bytes = packBits(bits);
  bbScramble(bits);
  bbScrambleBytes(bytes);
  EXPECT_EQ(bytes, packBits(bits));
}

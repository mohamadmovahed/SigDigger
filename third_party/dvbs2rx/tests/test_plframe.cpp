#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <random>
#include <set>

#include "dvbs2rx/plframe.hpp"

using namespace dvbs2rx;

TEST(PlFrame, SofAndHeaderSymbols) {
  const auto sof = sofBits();
  // 0x18D2E82 = 01 1000 1101 0010 1110 1000 0010
  EXPECT_EQ(sof[0], 0);
  EXPECT_EQ(sof[1], 1);
  EXPECT_EQ(sof[2], 1);
  EXPECT_EQ(sof[25], 0);
  const auto h = plHeaderSymbols(0x04);
  for (const Complex& s : h) {
    EXPECT_NEAR(std::abs(s), 1.0F, 1e-5);
  }
  // pi/2-BPSK: consecutive symbols are 90 degrees apart (up to the bit sign).
  for (int k = 1; k < 26; ++k) {
    const float d = std::abs(
        (h[static_cast<std::size_t>(k)] * std::conj(h[static_cast<std::size_t>(k - 1)])).real());
    EXPECT_NEAR(d, 0.0F, 1e-5);
  }
}

TEST(PlFrame, PlsCodesAreDistinctWithLargeDistance) {
  std::set<std::uint64_t> codes;
  int dmin = 64;
  std::vector<std::uint64_t> all;
  for (int v = 0; v < 256; ++v) {
    const auto b = plsBits(static_cast<std::uint8_t>(v));
    std::uint64_t w = 0;
    for (int i = 0; i < 64; ++i) {
      w = (w << 1) | b[static_cast<std::size_t>(i)];
    }
    all.push_back(w);
    codes.insert(w);
  }
  EXPECT_EQ(codes.size(), 256U);
  for (std::size_t i = 0; i < 128; ++i) {  // S2 half: (64,7) code, dmin 32
    for (std::size_t j = i + 1; j < 128; ++j) {
      dmin = std::min(dmin, std::popcount(all[i] ^ all[j]));
    }
  }
  EXPECT_EQ(dmin, 32);
}

TEST(PlFrame, DecodePlsAllValuesWithNoiseAndPhase) {
  std::mt19937 rng(7);
  std::normal_distribution<float> n(0.0F, 0.5F);  // about 3 dB Es/N0
  for (int v = 0; v < 256; ++v) {
    const auto h = plHeaderSymbols(static_cast<std::uint8_t>(v));
    std::array<Complex, 64> pls{};
    for (int i = 0; i < 64; ++i) {
      pls[static_cast<std::size_t>(i)] =
          h[26 + static_cast<std::size_t>(i)] + Complex{n(rng), n(rng)};
    }
    const auto d = decodePls(pls);
    EXPECT_EQ(d.pls, v);
    EXPECT_GT(d.margin, 0.0F);
  }
}

TEST(PlFrame, GoldSequenceStartAndScramblingRoundTrip) {
  const PlScrambler s0(0);
  // R(i) is 0..3; the sequence is balanced over the frame.
  std::array<int, 4> hist{};
  for (const auto r : s0.sequence()) {
    ASSERT_LT(r, 4);
    hist[r]++;
  }
  for (const int h : hist) {
    EXPECT_NEAR(h, PlScrambler::kLength / 4.0, PlScrambler::kLength / 40.0);
  }
  // Known start for n = 0 (x = 1,0,0..., y = all ones): z(0) = 0, R(0) = 2 z(131072) + 0.
  EXPECT_EQ(s0.sequence()[0] & 1, 0);
  std::vector<Complex> v(1000, Complex{0.6F, -0.8F});
  auto w = v;
  s0.apply(w, 100, false);
  s0.apply(w, 100, true);
  for (std::size_t i = 0; i < v.size(); ++i) {
    EXPECT_NEAR(std::abs(w[i] - v[i]), 0.0F, 1e-6);
  }
  EXPECT_THROW(PlScrambler(-1), std::invalid_argument);
}

TEST(PlFrame, PilotLayout) {
  const ModCod* q = findModCod("QPSK 1/2", FrameSize::kNormal);
  const auto l = PlFrameLayout::of(*q, true);
  EXPECT_EQ(l.slots, 360);
  EXPECT_EQ(l.pilot_blocks, 22);
  EXPECT_EQ(l.body_symbols, 360 * 90 + 22 * 36);
  EXPECT_EQ(PlFrameLayout::pilotStart(0), 1440);
  EXPECT_EQ(PlFrameLayout::pilotStart(1), 2 * 1440 + 36);
}

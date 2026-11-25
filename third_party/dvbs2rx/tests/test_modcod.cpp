#include <gtest/gtest.h>

#include <set>

#include "dvbs2rx/modcod.hpp"

using namespace dvbs2rx;

TEST(ModCod, S2FrameLengths) {
  // EN 302 307-1 clause 5.5.2: normal QPSK 32 400 + 90 (+ 22 pilot blocks x 36).
  EXPECT_EQ(plframeSymbols(0x04), 32490);            // QPSK 1/4 normal, no pilots
  EXPECT_EQ(plframeSymbols(0x05), 32490 + 22 * 36);  // with pilots
  EXPECT_EQ(plframeSymbols(0x06), 8190);             // QPSK 1/4 short
  EXPECT_EQ(plframeSymbols(0x07), 8190 + 5 * 36);
  EXPECT_EQ(plframeSymbols(12 << 2), 21690);  // 8PSK 3/5 normal
  EXPECT_EQ(plframeSymbols(18 << 2), 16290);  // 16APSK 2/3
  EXPECT_EQ(plframeSymbols(24 << 2), 13050);  // 32APSK 3/4
  EXPECT_EQ(plframeSymbols((24 << 2) | 1), 13050 + 8 * 36);
  EXPECT_EQ(plframeSymbols(0), 90 + 36 * 90);  // dummy
}

TEST(ModCod, Lookup) {
  const ModCod* m = findModCod(static_cast<std::uint8_t>((4 << 2) | 1));  // QPSK 1/2 + pilots
  ASSERT_NE(m, nullptr);
  EXPECT_EQ(m->name, "QPSK 1/2");
  EXPECT_EQ(m->frame, FrameSize::kNormal);
  EXPECT_EQ(m->fecframeBits(), 64800);
  EXPECT_EQ(m->slots(), 360);
  const ModCod* s = findModCod("8PSK 3/5", FrameSize::kShort);
  ASSERT_NE(s, nullptr);
  EXPECT_EQ(s->fecframeBits(), 16200);
  EXPECT_EQ(s->slots(), 60);
  EXPECT_EQ(s->interleaver, "210");
  EXPECT_EQ(findModCod("QPSK 9/10", FrameSize::kShort), nullptr);  // normal only
  EXPECT_TRUE(isDummy(0));
  EXPECT_TRUE(isDummy(1));
  EXPECT_FALSE(isDummy(4));
}

TEST(ModCod, TableConsistency) {
  std::set<int> seen;
  int s2 = 0;
  int s2x = 0;
  for (const ModCod& m : modcods()) {
    EXPECT_EQ(m.pls & 1, 0) << m.name;
    EXPECT_TRUE(seen.insert(m.pls).second) << "duplicate pls " << int(m.pls);
    EXPECT_EQ(findModCod(m.pls), &m);
    EXPECT_EQ(findModCod(static_cast<std::uint8_t>(m.pls | 1)), &m);
    EXPECT_EQ(m.s2x, (m.pls & 0x80) != 0) << m.name;
    if (!m.supported) {
      continue;
    }
    (m.s2x ? s2x : s2)++;
    EXPECT_EQ(m.xfecSymbols() % 90, 0) << m.name;
    EXPECT_EQ(m.xfecSymbols() * m.bits_per_symbol, m.fecframeBits()) << m.name;
    if (!m.interleaver.empty()) {
      EXPECT_EQ(static_cast<int>(m.interleaver.size()), m.bits_per_symbol) << m.name;
    }
  }
  EXPECT_EQ(s2, 28 + 24);  // S2: 28 normal + 24 short (no 9/10 short)
  EXPECT_GT(s2x, 30);
}

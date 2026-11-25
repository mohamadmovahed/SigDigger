#include <gtest/gtest.h>

#include <cmath>
#include <numbers>
#include <random>
#include <vector>

#include "dvbs2rx/constellation.hpp"

using namespace dvbs2rx;

TEST(Constellation, UnitEnergyAndDistinctPointsForAllSupported) {
  for (const ModCod& m : modcods()) {
    if (!m.supported) {
      continue;
    }
    const ConstellationMap c(m);
    ASSERT_EQ(c.points().size(), std::size_t{1} << m.bits_per_symbol) << m.name;
    double e = 0;
    double dmin = 1e9;
    for (std::size_t i = 0; i < c.points().size(); ++i) {
      e += std::norm(c.points()[i]);
      for (std::size_t j = i + 1; j < c.points().size(); ++j) {
        dmin = std::min(dmin, double(std::abs(c.points()[i] - c.points()[j])));
      }
    }
    EXPECT_NEAR(e / double(c.points().size()), 1.0, 1e-3) << m.name;
    EXPECT_GT(dmin, 0.05) << m.name;
  }
}

TEST(Constellation, QpskAnd8PskLabels) {
  const ConstellationMap q(*findModCod("QPSK 1/2", FrameSize::kNormal));
  const float a = 1.0F / std::numbers::sqrt2_v<float>;
  EXPECT_NEAR(q.points()[0].real(), a, 1e-5);
  EXPECT_NEAR(q.points()[0].imag(), a, 1e-5);
  EXPECT_NEAR(q.points()[3].real(), -a, 1e-5);
  EXPECT_NEAR(q.points()[3].imag(), -a, 1e-5);
  EXPECT_NEAR(q.points()[1].real(), a, 1e-5);  // b0 -> I, b1 -> Q
  EXPECT_NEAR(q.points()[1].imag(), -a, 1e-5);
  const ConstellationMap p(*findModCod("8PSK 3/5", FrameSize::kNormal));
  EXPECT_NEAR(std::arg(p.points()[0]), std::numbers::pi / 4, 1e-5);  // 000 at pi/4
  EXPECT_NEAR(std::arg(p.points()[1]), 0.0, 1e-5);                   // 001 at 0
  EXPECT_NEAR(std::arg(p.points()[4]), std::numbers::pi / 2, 1e-5);  // 100 at pi/2
}

TEST(Constellation, MapDemapHighSnr) {
  std::mt19937 rng(1);
  for (const ModCod& m : modcods()) {
    if (!m.supported || m.frame != FrameSize::kNormal) {
      continue;
    }
    const ConstellationMap c(m);
    const int b = c.bitsPerSymbol();
    std::vector<std::uint8_t> bits(static_cast<std::size_t>(b) * 200);
    for (auto& x : bits) {
      x = static_cast<std::uint8_t>(rng() & 1U);
    }
    std::vector<Complex> sym(200);
    c.map(bits, sym);
    std::vector<float> llr(bits.size());
    c.demap(sym, 0.01F, llr);
    for (std::size_t i = 0; i < bits.size(); ++i) {
      ASSERT_EQ(llr[i] < 0 ? 1 : 0, bits[i]) << m.name << " bit " << i;
    }
    for (std::size_t s = 0; s < sym.size(); ++s) {
      int idx = 0;
      for (int k = 0; k < b; ++k) {
        idx = (idx << 1) | bits[s * static_cast<std::size_t>(b) + static_cast<std::size_t>(k)];
      }
      ASSERT_EQ(c.nearest(sym[s]), idx) << m.name;
    }
  }
}

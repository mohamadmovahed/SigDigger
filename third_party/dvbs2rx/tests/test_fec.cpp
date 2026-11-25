#include <gtest/gtest.h>

#include <random>
#include <vector>

#include "dvbs2rx/fec.hpp"

using namespace dvbs2rx;

namespace {

void roundTrip(const ModCod& m, int flips) {
  FecCodec codec(m, LdpcSettings{30, 1, false});
  std::mt19937 rng(m.pls);
  std::vector<std::uint8_t> bb(codec.kbch());
  for (auto& b : bb) {
    b = static_cast<std::uint8_t>(rng() & 1U);
  }
  std::vector<std::uint8_t> fec(codec.nldpc());
  codec.encode(bb, fec);
  std::vector<float> llr(fec.size());
  for (std::size_t i = 0; i < fec.size(); ++i) {
    llr[i] = fec[i] != 0 ? -4.0F : 4.0F;
  }
  for (int f = 0; f < flips; ++f) {
    const std::size_t i = rng() % llr.size();
    llr[i] = -llr[i] * 0.25F;
  }
  std::vector<std::uint8_t> out(bb.size());
  FecResult r;
  codec.decode(llr, 1, out, std::span<FecResult>(&r, 1));
  EXPECT_TRUE(r.ldpc_converged) << m.name;
  EXPECT_TRUE(r.bch_ok) << m.name;
  EXPECT_EQ(out, bb) << m.name;
}

}  // namespace

TEST(Fec, ShortFramesRoundTripAllSupported) {
  for (const ModCod& m : modcods()) {
    if (m.supported && m.frame == FrameSize::kShort) {
      roundTrip(m, 20);
    }
  }
}

TEST(Fec, NormalFramesRoundTripSample) {
  for (const char* name : {"QPSK 1/4", "8PSK 3/5", "16APSK 9/10", "32APSK 3/4"}) {
    roundTrip(*findModCod(name, FrameSize::kNormal), 50);
  }
}

TEST(Fec, NormalS2xRoundTripAll) {
  for (const ModCod& m : modcods()) {
    if (m.supported && m.s2x && m.frame == FrameSize::kNormal) {
      roundTrip(m, 30);
    }
  }
}

TEST(Fec, RejectsUnsupported) {
  for (const ModCod& m : modcods()) {
    if (!m.supported) {
      EXPECT_THROW(FecCodec{m}, std::invalid_argument);
      break;
    }
  }
}

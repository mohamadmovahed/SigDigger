#include "dvbs2rx/plframe.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dvbs2rx {

namespace {

constexpr std::uint32_t kSof = 0x18D2E82U;  // 26 bits
// Rows of the (32,7) generator: b0 (S2X only, EN 302 307-2 figure 20), then the DVB-S2 rows
// for b1..b6 (EN 302 307-1 figure 13b). y1 is the MSB of each row.
constexpr std::array<std::uint32_t, 7> kGenerator = {
    0x90AC2DDDU, 0x55555555U, 0x33333333U, 0x0F0F0F0FU, 0x00FF00FFU, 0x0000FFFFU, 0xFFFFFFFFU};
// PLS scrambling sequence (64 bits, MSB = first bit).
constexpr std::uint64_t kPlsScramble = 0x719D83C953422DFAULL;
constexpr float kInvSqrt2 = 0.70710678F;

// All 256 scrambled 64-bit PLS codes as +-1 (bit 0 -> +1), built once.
const std::array<std::array<std::int8_t, 64>, 256>& plsCodebook() {
  static const auto kBook = [] {
    std::array<std::array<std::int8_t, 64>, 256> out{};
    for (int v = 0; v < 256; ++v) {
      const auto bits = plsBits(static_cast<std::uint8_t>(v));
      for (int i = 0; i < 64; ++i) {
        out[static_cast<std::size_t>(v)][static_cast<std::size_t>(i)] =
            bits[static_cast<std::size_t>(i)] != 0 ? -1 : 1;
      }
    }
    return out;
  }();
  return kBook;
}

}  // namespace

std::array<std::uint8_t, 26> sofBits() noexcept {
  std::array<std::uint8_t, 26> out{};
  for (int i = 0; i < 26; ++i) {
    out[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((kSof >> (25 - i)) & 1U);
  }
  return out;
}

std::array<std::uint8_t, 64> plsBits(std::uint8_t pls) noexcept {
  std::uint32_t y = 0;
  for (int b = 0; b < 7; ++b) {
    if (((pls >> (7 - b)) & 1U) != 0) {  // b0 is the MSB of the 8-bit value
      y ^= kGenerator[b];
    }
  }
  const bool b7 = (pls & 1U) != 0;
  std::array<std::uint8_t, 64> out{};
  for (int i = 0; i < 32; ++i) {
    const auto yi = static_cast<std::uint8_t>((y >> (31 - i)) & 1U);
    out[(static_cast<std::size_t>(2) * static_cast<std::size_t>(i))] = yi;
    out[(static_cast<std::size_t>(2) * static_cast<std::size_t>(i) + 1)] =
        static_cast<std::uint8_t>(yi ^ (b7 ? 1U : 0U));
  }
  for (int i = 0; i < 64; ++i) {
    out[static_cast<std::size_t>(i)] ^= static_cast<std::uint8_t>((kPlsScramble >> (63 - i)) & 1U);
  }
  return out;
}

std::array<Complex, kHeaderSymbols> plHeaderSymbols(std::uint8_t pls) noexcept {
  std::array<std::uint8_t, kHeaderSymbols> y{};
  const auto sof = sofBits();
  const auto code = plsBits(pls);
  std::copy(sof.begin(), sof.end(), y.begin());
  std::copy(code.begin(), code.end(), y.begin() + 26);
  const bool s2x = (pls & 0x80U) != 0;
  std::array<Complex, kHeaderSymbols> out{};
  for (int k = 0; k < kHeaderSymbols; ++k) {  // k = 0-based symbol index
    const float a = (1.0F - 2.0F * static_cast<float>(y[static_cast<std::size_t>(k)])) * kInvSqrt2;
    // Odd 1-based symbols (k even): I = Q = a; even (k odd): I = -a, Q = a.
    Complex s = (k % 2 == 0) ? Complex{a, a} : Complex{-a, a};
    if (s2x && k >= 26) {
      s *= Complex{0.0F, 1.0F};  // pi/2 jump after the SOF for S2X MODCODs
    }
    out[static_cast<std::size_t>(k)] = s;
  }
  return out;
}

PlsDecision decodePls(std::span<const Complex, 64> symbols) noexcept {
  // Undo the pi/2-BPSK rotation, assuming b0 = 0 and b0 = 1 (S2X adds a pi/2 jump); project on
  // the real axis and correlate with each code of the matching half.
  std::array<float, 64> soft0{};
  std::array<float, 64> soft1{};
  float energy = 0.0F;
  for (int i = 0; i < 64; ++i) {
    const int k = i + 26;
    const Complex rot0 =
        (k % 2 == 0) ? Complex{kInvSqrt2, -kInvSqrt2} : Complex{-kInvSqrt2, -kInvSqrt2};
    const Complex z = symbols[static_cast<std::size_t>(i)];
    soft0[static_cast<std::size_t>(i)] = (z * rot0).real();
    soft1[static_cast<std::size_t>(i)] = (z * rot0 * Complex{0.0F, -1.0F}).real();
    energy += std::abs(z);
  }
  const auto& book = plsCodebook();
  float best = -1e30F;
  float second = -1e30F;
  int best_v = 0;
  for (int v = 0; v < 256; ++v) {
    const auto& soft = (v & 0x80) != 0 ? soft1 : soft0;
    float c = 0.0F;
    for (int i = 0; i < 64; ++i) {
      c += soft[static_cast<std::size_t>(i)] *
           static_cast<float>(book[static_cast<std::size_t>(v)][static_cast<std::size_t>(i)]);
    }
    if (c > best) {
      second = best;
      best = c;
      best_v = v;
    } else if (c > second) {
      second = c;
    }
  }
  const float norm = energy > 0.0F ? energy : 1.0F;
  return {static_cast<std::uint8_t>(best_v), best / norm, (best - second) / norm};
}

PlScrambler::PlScrambler(int gold_n) : n_(gold_n), seq_(static_cast<std::size_t>(kLength)) {
  constexpr int kPeriod = (1 << 18) - 1;
  if (gold_n < 0 || gold_n > kPeriod - 1) {
    throw std::invalid_argument("PL scrambling code number must be in [0, 262141]");
  }
  // m-sequences x (1 + x^7 + x^18) and y (1 + y^5 + y^7 + y^10 + y^18), one full period each.
  std::vector<std::uint8_t> x(static_cast<std::size_t>(kPeriod));
  std::vector<std::uint8_t> y(static_cast<std::size_t>(kPeriod));
  x[0] = 1;
  for (int i = 0; i < 18; ++i) {
    y[static_cast<std::size_t>(i)] = 1;
  }
  for (int i = 0; i + 18 < kPeriod; ++i) {
    const auto u = static_cast<std::size_t>(i);
    x[u + 18] = static_cast<std::uint8_t>(x[u + 7] ^ x[u]);
    y[u + 18] = static_cast<std::uint8_t>(y[u + 10] ^ y[u + 7] ^ y[u + 5] ^ y[u]);
  }
  const auto z = [&](int i) {
    return static_cast<int>(x[static_cast<std::size_t>((i + gold_n) % kPeriod)] ^
                            y[static_cast<std::size_t>(i)]);
  };
  for (int i = 0; i < kLength; ++i) {
    seq_[static_cast<std::size_t>(i)] =
        static_cast<std::uint8_t>(2 * z((i + 131072) % kPeriod) + z(i));
  }
}

void PlScrambler::apply(std::span<Complex> symbols, int offset, bool descramble) const noexcept {
  static const std::array<Complex, 4> kRot = {Complex{1, 0}, Complex{0, 1}, Complex{-1, 0},
                                              Complex{0, -1}};
  for (std::size_t i = 0; i < symbols.size(); ++i) {
    const int pos = offset + static_cast<int>(i);
    if (pos >= kLength) {
      break;
    }
    int r = seq_[static_cast<std::size_t>(pos)];
    if (descramble) {
      r = (4 - r) & 3;
    }
    symbols[i] *= kRot[r];
  }
}

PlFrameLayout PlFrameLayout::of(const ModCod& modcod, bool pilots) noexcept {
  PlFrameLayout l;
  l.slots = modcod.slots();
  l.pilot_blocks = pilots ? (l.slots - 1) / kPilotPeriodSlots : 0;
  l.body_symbols = l.slots * kSlotSymbols + l.pilot_blocks * kPilotSymbols;
  return l;
}

}  // namespace dvbs2rx

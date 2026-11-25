#include "dvbs2rx/constellation.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>

namespace dvbs2rx {

namespace {

constexpr float kPi = std::numbers::pi_v<float>;

Complex polar(float radius, float angle_over_pi) { return std::polar(radius, angle_over_pi * kPi); }

/// DVB-S2 16APSK (= S2X 4+12APSK), EN 302 307-1 figure 11: bits b0 b1 choose the point of the
/// first quadrant, b2 the sign of I, b3 the sign of Q.
std::vector<Complex> apsk16(float gamma) {
  const float r1 = 1.0F;
  const float r2 = gamma;
  std::vector<Complex> pts(16);
  for (int label = 0; label < 16; ++label) {
    const int sel = label >> 2;
    Complex base;
    switch (sel) {
      case 0:
        base = polar(r2, 1.0F / 4.0F);
        break;  // 00xx: outer, pi/4
      case 1:
        base = polar(r2, 1.0F / 12.0F);
        break;  // 01xx: outer, pi/12
      case 2:
        base = polar(r2, 5.0F / 12.0F);
        break;  // 10xx: outer, 5pi/12
      default:
        base = polar(r1, 1.0F / 4.0F);
        break;  // 11xx: inner, pi/4
    }
    const float i = ((label >> 1) & 1) != 0 ? -base.real() : base.real();
    const float q = (label & 1) != 0 ? -base.imag() : base.imag();
    pts[static_cast<std::size_t>(label)] = {i, q};
  }
  return pts;
}

/// DVB-S2 32APSK (= 4+12+16APSK), EN 302 307-1 figure 12.
std::vector<Complex> apsk32(float g1, float g2) {
  const float r1 = 1.0F;
  const float r2 = g1;
  const float r3 = g2;
  struct P {
    float r;
    float angle;  // in units of pi
  };
  // Label order 0..31; angles from the figure.
  const std::array<P, 32> table = {{
      {r2, 1.0F / 4},   {r2, 5.0F / 12}, {r2, -1.0F / 4},   {r2, -5.0F / 12}, {r2, 3.0F / 4},
      {r2, 7.0F / 12},  {r2, -3.0F / 4}, {r2, -7.0F / 12},  {r3, 1.0F / 8},   {r3, 3.0F / 8},
      {r3, -1.0F / 4},  {r3, -1.0F / 2}, {r3, 3.0F / 4},    {r3, 1.0F / 2},   {r3, -7.0F / 8},
      {r3, -5.0F / 8},  {r2, 1.0F / 12}, {r1, 1.0F / 4},    {r2, -1.0F / 12}, {r1, -1.0F / 4},
      {r2, 11.0F / 12}, {r1, 3.0F / 4},  {r2, -11.0F / 12}, {r1, -3.0F / 4},  {r3, 0.0F},
      {r3, 1.0F / 4},   {r3, -1.0F / 8}, {r3, -3.0F / 8},   {r3, 7.0F / 8},   {r3, 5.0F / 8},
      {r3, 1.0F},       {r3, -3.0F / 4},
  }};
  std::vector<Complex> pts(32);
  for (int i = 0; i < 32; ++i) {
    pts[static_cast<std::size_t>(i)] = polar(table[i].r, table[i].angle);
  }
  return pts;
}

/// Rows of a "label with free bits" table: the label pattern fixes some bits; p and q bits pick
/// the column. Angles are in units of pi, for (p,q) = (0,0), (0,1), (1,0), (1,1).
struct RingRow {
  int ring;  // 0 = R1, 1 = R2, 2 = R3, 3 = R4
  std::array<float, 4> angle;
};

std::vector<Complex> apsk242(float g1, float g2) {
  // EN 302 307-2 table 10a; labels "p00", "p01", "p10", "p11": bit b0 = p.
  const std::array<float, 3> radius = {{1.0F, g1, g2}};
  const std::array<RingRow, 4> rows = {{
      {0, {1.0F, 0.0F, 0, 0}},              // p00 -> R1
      {1, {1.0F + 0.352F, -0.352F, 0, 0}},  // p01 -> R2
      {1, {1.0F - 0.352F, 0.352F, 0, 0}},   // p10 -> R2
      {2, {1.0F, 0.0F, 0, 0}},              // p11 -> R3
  }};
  std::vector<Complex> pts(8);
  for (int label = 0; label < 8; ++label) {
    const int p = (label >> 2) & 1;
    const RingRow& row = rows[label & 3];
    pts[static_cast<std::size_t>(label)] = polar(radius[row.ring], row.angle[p]);
  }
  return pts;
}

std::vector<Complex> apsk88(float gamma) {
  // EN 302 307-2 table 11c; labels "0qp0" .. "1qp1": b0 ring, b1 = q, b2 = p, b3 row.
  std::vector<Complex> pts(16);
  const std::array<std::array<float, 4>, 2> angles = {
      {{1.0F / 8, 15.0F / 8, 7.0F / 8, 9.0F / 8}, {3.0F / 8, 13.0F / 8, 5.0F / 8, 11.0F / 8}}};
  for (int label = 0; label < 16; ++label) {
    const int ring = (label >> 3) & 1;
    const int q = (label >> 2) & 1;
    const int p = (label >> 1) & 1;
    const int row = label & 1;
    const int column = p * 2 + q;  // (p,q) = (0,0), (0,1), (1,0), (1,1)
    pts[static_cast<std::size_t>(label)] = polar(ring == 0 ? 1.0F : gamma, angles[row][column]);
  }
  return pts;
}

std::vector<Complex> apsk88Table(bool rate20) {
  // EN 302 307-2 table 11e (labels 0000 .. 1111).
  const std::array<std::array<float, 2>, 16> a18 = {{{0.4718F, 0.2606F},
                                                     {0.2606F, 0.4718F},
                                                     {-0.4718F, 0.2606F},
                                                     {-0.2606F, 0.4718F},
                                                     {0.4718F, -0.2606F},
                                                     {0.2606F, -0.4718F},
                                                     {-0.4718F, -0.2606F},
                                                     {-0.2606F, -0.4718F},
                                                     {1.2088F, 0.4984F},
                                                     {0.4984F, 1.2088F},
                                                     {-1.2088F, 0.4984F},
                                                     {-0.4984F, 1.2088F},
                                                     {1.2088F, -0.4984F},
                                                     {0.4984F, -1.2088F},
                                                     {-1.2088F, -0.4984F},
                                                     {-0.4984F, -1.2088F}}};
  const std::array<std::array<float, 2>, 16> a20 = {{{0.5061F, 0.2474F},
                                                     {0.2474F, 0.5061F},
                                                     {-0.5061F, 0.2474F},
                                                     {-0.2474F, 0.5061F},
                                                     {0.5061F, -0.2474F},
                                                     {0.2474F, -0.5061F},
                                                     {-0.5061F, -0.2474F},
                                                     {-0.2474F, -0.5061F},
                                                     {1.2007F, 0.4909F},
                                                     {0.4909F, 1.2007F},
                                                     {-1.2007F, 0.4909F},
                                                     {-0.4909F, 1.2007F},
                                                     {1.2007F, -0.4909F},
                                                     {0.4909F, -1.2007F},
                                                     {-1.2007F, -0.4909F},
                                                     {-0.4909F, -1.2007F}}};
  std::vector<Complex> pts(16);
  for (int i = 0; i < 16; ++i) {
    const std::array<float, 2>& v =
        rate20 ? a20[static_cast<std::size_t>(i)] : a18[static_cast<std::size_t>(i)];
    pts[static_cast<std::size_t>(i)] = {v[0], v[1]};
  }
  return pts;
}

std::vector<Complex> apsk41216rb(float g1, float g2) {
  // EN 302 307-2 table 12c; labels "p00q0".."p11q1": b0 = p, b1 b2 row, b3 = q, b4 row.
  const std::array<float, 3> radius = {{1.0F, g1, g2}};
  const std::array<RingRow, 8> rows = {{
      {2, {11.0F / 16, 5.0F / 16, 21.0F / 16, 27.0F / 16}},  // p00q0
      {2, {9.0F / 16, 7.0F / 16, 23.0F / 16, 25.0F / 16}},   // p00q1
      {1, {3.0F / 4, 1.0F / 4, 5.0F / 4, 7.0F / 4}},         // p01q0
      {1, {7.0F / 12, 5.0F / 12, 17.0F / 12, 19.0F / 12}},   // p01q1
      {2, {13.0F / 16, 3.0F / 16, 19.0F / 16, 29.0F / 16}},  // p10q0
      {2, {15.0F / 16, 1.0F / 16, 17.0F / 16, 31.0F / 16}},  // p10q1
      {1, {11.0F / 12, 1.0F / 12, 13.0F / 12, 23.0F / 12}},  // p11q0
      {0, {3.0F / 4, 1.0F / 4, 5.0F / 4, 7.0F / 4}},         // p11q1
  }};
  std::vector<Complex> pts(32);
  for (int label = 0; label < 32; ++label) {
    const int p = (label >> 4) & 1;
    const int mid = (label >> 2) & 3;  // b1 b2
    const int q = (label >> 1) & 1;
    const int last = label & 1;  // b4
    const RingRow& row = rows[mid * 2 + last];
    pts[static_cast<std::size_t>(label)] = polar(radius[row.ring], row.angle[p * 2 + q]);
  }
  return pts;
}

std::vector<Complex> apsk48416(float g1, float g2, float g3) {
  // EN 302 307-2 table 12d; labels "00pq0".."11pq1": b0 b1 row, b2 = p, b3 = q, b4 row.
  const std::array<float, 4> radius = {{1.0F, g1, g2, g3}};
  const std::array<RingRow, 8> rows = {{
      {0, {1.0F / 4, 7.0F / 4, 3.0F / 4, 5.0F / 4}},         // 00pq0 R1
      {3, {7.0F / 16, 25.0F / 16, 9.0F / 16, 23.0F / 16}},   // 00pq1 R4
      {1, {1.0F / 12, 23.0F / 12, 11.0F / 12, 13.0F / 12}},  // 01pq0 R2
      {3, {1.0F / 16, 31.0F / 16, 15.0F / 16, 17.0F / 16}},  // 01pq1 R4
      {1, {5.0F / 12, 19.0F / 12, 7.0F / 12, 17.0F / 12}},   // 10pq0 R2
      {3, {5.0F / 16, 27.0F / 16, 11.0F / 16, 21.0F / 16}},  // 10pq1 R4
      {2, {1.0F / 4, 7.0F / 4, 3.0F / 4, 5.0F / 4}},         // 11pq0 R3
      {3, {3.0F / 16, 29.0F / 16, 13.0F / 16, 19.0F / 16}},  // 11pq1 R4
  }};
  std::vector<Complex> pts(32);
  for (int label = 0; label < 32; ++label) {
    const int head = (label >> 3) & 3;  // b0 b1
    const int p = (label >> 2) & 1;
    const int q = (label >> 1) & 1;
    const int last = label & 1;
    const RingRow& row = rows[head * 2 + last];
    pts[static_cast<std::size_t>(label)] = polar(radius[row.ring], row.angle[p * 2 + q]);
  }
  return pts;
}

}  // namespace

ConstellationMap::ConstellationMap(const ModCod& m) : bits_(m.bits_per_symbol) {
  switch (m.constellation) {
    case Constellation::kQpsk:
      for (int label = 0; label < 4; ++label) {
        points_.emplace_back(((label >> 1) & 1) != 0 ? -1.0F : 1.0F,
                             (label & 1) != 0 ? -1.0F : 1.0F);
      }
      break;
    case Constellation::k8Psk: {
      // EN 302 307-1 figure 10 (Gray): 000 pi/4, 001 0, 010 pi, 011 5pi/4,
      // 100 pi/2, 101 7pi/4, 110 3pi/4, 111 3pi/2.
      const std::array<float, 8> angle = {
          {1.0F / 4, 0.0F, 1.0F, 5.0F / 4, 1.0F / 2, 7.0F / 4, 3.0F / 4, 3.0F / 2}};
      for (const float a : angle) {
        points_.push_back(polar(1.0F, a));
      }
      break;
    }
    case Constellation::k8Apsk242:
      points_ = apsk242(m.gamma[0], m.gamma[1]);
      break;
    case Constellation::k16Apsk412:
      points_ = apsk16(m.gamma[0]);
      break;
    case Constellation::k16Apsk88:
      points_ = apsk88(m.gamma[0]);
      break;
    case Constellation::k16Apsk88Table18:
      points_ = apsk88Table(false);
      break;
    case Constellation::k16Apsk88Table20:
      points_ = apsk88Table(true);
      break;
    case Constellation::k32Apsk41216:
      points_ = apsk32(m.gamma[0], m.gamma[1]);
      break;
    case Constellation::k32Apsk41216rb:
      points_ = apsk41216rb(m.gamma[0], m.gamma[1]);
      break;
    case Constellation::k32Apsk48416:
      points_ = apsk48416(m.gamma[0], m.gamma[1], m.gamma[2]);
      break;
    case Constellation::kUnsupported:
      throw std::invalid_argument("constellation of " + std::string(m.name) + " is not supported");
  }
  // Unit average energy.
  double energy = 0.0;
  for (const Complex& p : points_) {
    energy += std::norm(p);
  }
  const auto scale =
      static_cast<float>(1.0 / std::sqrt(energy / static_cast<double>(points_.size())));
  for (Complex& p : points_) {
    p *= scale;
    re_.push_back(p.real());
    im_.push_back(p.imag());
  }
  qpsk_ = m.constellation == Constellation::kQpsk;
  // Per bit: labels with the bit 0, then labels with the bit 1.
  for (int b = 0; b < bits_; ++b) {
    const int mask = 1 << (bits_ - 1 - b);
    for (int want = 0; want < 2; ++want) {
      for (int k = 0; k < static_cast<int>(points_.size()); ++k) {
        if (((k & mask) != 0) == (want == 1)) {
          split_.push_back(static_cast<std::uint8_t>(k));
        }
      }
    }
  }
}

void ConstellationMap::map(std::span<const std::uint8_t> bits, std::span<Complex> out) const {
  for (std::size_t s = 0; s < out.size(); ++s) {
    int label = 0;
    for (int b = 0; b < bits_; ++b) {
      label = (label << 1) |
              (bits[s * static_cast<std::size_t>(bits_) + static_cast<std::size_t>(b)] & 1);
    }
    out[s] = points_[static_cast<std::size_t>(label)];
  }
}

void ConstellationMap::demap(std::span<const Complex> symbols, float noise_var,
                             std::span<float> llr) const {
  const float inv = 1.0F / std::max(noise_var, 1e-9F);
  if (qpsk_) {
    // Gray QPSK: max-log is exact and linear, LLR = 4 a x / N0 with a = 1/sqrt(2).
    const float k = 4.0F * 0.70710678F * inv;
    for (std::size_t s = 0; s < symbols.size(); ++s) {
      llr[2 * s] = k * symbols[s].real();
      llr[2 * s + 1] = k * symbols[s].imag();
    }
    return;
  }
  const std::size_t m = points_.size();
  const auto bits = static_cast<std::size_t>(bits_);
  const std::size_t half = m / 2;
  std::array<float, 32> dist{};
  for (std::size_t s = 0; s < symbols.size(); ++s) {
    const float x = symbols[s].real();
    const float y = symbols[s].imag();
    for (std::size_t k = 0; k < m; ++k) {
      const float dx = x - re_[k];
      const float dy = y - im_[k];
      dist[k] = dx * dx + dy * dy;
    }
    for (std::size_t b = 0; b < bits; ++b) {
      const std::uint8_t* i0 = split_.data() + (2 * b) * half;
      const std::uint8_t* i1 = i0 + half;
      float d0 = dist[i0[0]];
      float d1 = dist[i1[0]];
      for (std::size_t k = 1; k < half; ++k) {
        d0 = std::min(d0, dist[i0[k]]);
        d1 = std::min(d1, dist[i1[k]]);
      }
      // log P(0)/P(1) ~ (min d1 - min d0) / N0 under max-log.
      llr[s * bits + b] = (d1 - d0) * inv;
    }
  }
}

int ConstellationMap::nearest(Complex symbol) const noexcept {
  int best = 0;
  float best_d = std::numeric_limits<float>::max();
  for (std::size_t k = 0; k < points_.size(); ++k) {
    const float dx = symbol.real() - re_[k];
    const float dy = symbol.imag() - im_[k];
    const float d = dx * dx + dy * dy;
    if (d < best_d) {
      best_d = d;
      best = static_cast<int>(k);
    }
  }
  return best;
}

}  // namespace dvbs2rx

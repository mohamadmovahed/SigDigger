#include "dvbs2rx/modulator.hpp"

#include <cmath>
#include <map>
#include <memory>
#include <numbers>
#include <stdexcept>

#include "dvbs2rx/constellation.hpp"
#include "dvbs2rx/plframe.hpp"

namespace dvbs2rx {

std::vector<float> rrcTaps(double sps, double rolloff, int span_symbols) {
  if (sps <= 1.0 || rolloff <= 0.0 || rolloff > 1.0 || span_symbols < 2) {
    throw std::invalid_argument("rrcTaps: bad parameters");
  }
  const int half = static_cast<int>(std::floor(span_symbols * sps / 2.0));
  std::vector<float> taps((static_cast<std::size_t>(2) * static_cast<std::size_t>(half) + 1));
  const double b = rolloff;
  double energy = 0.0;
  for (int i = -half; i <= half; ++i) {
    const double t = i / sps;  // in symbols
    double h = 0.0;
    if (std::abs(t) < 1e-9) {
      h = 1.0 - b + 4.0 * b / std::numbers::pi;
    } else if (std::abs(std::abs(4.0 * b * t) - 1.0) < 1e-9) {
      h = b / std::numbers::sqrt2 *
          ((1.0 + 2.0 / std::numbers::pi) * std::sin(std::numbers::pi / (4.0 * b)) +
           (1.0 - 2.0 / std::numbers::pi) * std::cos(std::numbers::pi / (4.0 * b)));
    } else {
      const double pt = std::numbers::pi * t;
      h = (std::sin(pt * (1.0 - b)) + 4.0 * b * t * std::cos(pt * (1.0 + b))) /
          (pt * (1.0 - (4.0 * b * t) * (4.0 * b * t)));
    }
    taps[(static_cast<std::size_t>(i) + static_cast<std::size_t>(half))] = static_cast<float>(h);
    energy += h * h;
  }
  const double norm = 1.0 / std::sqrt(energy);
  for (float& t : taps) {
    t = static_cast<float>(t * norm);
  }
  return taps;
}

std::vector<std::uint8_t> makeBbFrame(BbHeader header, std::span<const std::uint8_t> payload_bits,
                                      std::size_t kbch) {
  if (payload_bits.size() + 80 > kbch) {
    throw std::invalid_argument("makeBbFrame: payload does not fit");
  }
  header.dfl = static_cast<std::uint16_t>(payload_bits.size());
  std::vector<std::uint8_t> bits(kbch, 0);
  const auto h = header.encode();
  unpackBits(h, std::span<std::uint8_t>(bits.data(), 80));
  std::copy(payload_bits.begin(), payload_bits.end(), bits.begin() + 80);
  bbScramble(bits);
  return bits;
}

struct Modulator::Impl {
  PlScrambler scrambler;
  std::map<std::uint8_t, std::unique_ptr<FecCodec>> codecs;
  explicit Impl(int n) : scrambler(n) {}
};

Modulator::Modulator(int gold_n) : impl_(std::make_unique<Impl>(gold_n)) {}
Modulator::~Modulator() = default;

std::vector<Complex> Modulator::plframe(const ModCod& modcod, bool pilots,
                                        std::span<const std::uint8_t> bbframe) {
  auto& codec = impl_->codecs[modcod.pls];
  if (!codec) {
    codec = std::make_unique<FecCodec>(modcod, LdpcSettings{1, 1, false});
  }
  std::vector<std::uint8_t> fec(codec->nldpc());
  codec->encode(bbframe, fec);
  const ConstellationMap map(modcod);
  std::vector<Complex> data(fec.size() / static_cast<std::size_t>(modcod.bits_per_symbol));
  map.map(fec, data);

  const auto pls = static_cast<std::uint8_t>(modcod.pls | (pilots ? 1U : 0U));
  const auto layout = PlFrameLayout::of(modcod, pilots);
  std::vector<Complex> out;
  out.reserve(
      (static_cast<std::size_t>(kHeaderSymbols) + static_cast<std::size_t>(layout.body_symbols)));
  const auto header = plHeaderSymbols(pls);
  out.insert(out.end(), header.begin(), header.end());
  std::size_t d = 0;
  for (int slot = 0; slot < layout.slots; ++slot) {
    if (pilots && slot > 0 && slot % kPilotPeriodSlots == 0) {
      out.insert(out.end(), kPilotSymbols, kPilotSymbol);
    }
    out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(d),
               data.begin() + static_cast<std::ptrdiff_t>(d + kSlotSymbols));
    d += kSlotSymbols;
  }
  impl_->scrambler.apply(std::span<Complex>(out).subspan(kHeaderSymbols), 0, false);
  return out;
}

std::vector<Complex> Modulator::dummyFrame() const {
  std::vector<Complex> out;
  const auto header = plHeaderSymbols(0);
  out.insert(out.end(), header.begin(), header.end());
  out.insert(out.end(),
             (static_cast<std::size_t>(kDummySlots) * static_cast<std::size_t>(kSlotSymbols)),
             kPilotSymbol);
  impl_->scrambler.apply(std::span<Complex>(out).subspan(kHeaderSymbols), 0, false);
  return out;
}

std::vector<Complex> Modulator::shape(std::span<const Complex> symbols, int sps, double rolloff,
                                      int span_symbols) {
  const auto taps = rrcTaps(sps, rolloff, span_symbols);
  // Unit-energy taps: matched filtering by the same taps restores the symbol amplitude. The
  // sqrt(sps) gain gives unit average power per output sample (Es = sps per symbol), so AWGN of
  // variance sps / (Es/N0) per complex sample gives the wanted Es/N0.
  const float gain = std::sqrt(static_cast<float>(sps));
  const std::size_t n = symbols.size() * static_cast<std::size_t>(sps);
  std::vector<Complex> out(n);
  const int half = static_cast<int>(taps.size() / 2);
  for (std::size_t s = 0; s < symbols.size(); ++s) {
    const auto center = static_cast<std::ptrdiff_t>(s) * sps;
    for (int t = -half; t <= half; ++t) {
      const std::ptrdiff_t i = center + t;
      if (i >= 0 && i < static_cast<std::ptrdiff_t>(n)) {
        out[static_cast<std::size_t>(i)] +=
            symbols[s] *
            (taps[(static_cast<std::size_t>(t) + static_cast<std::size_t>(half))] * gain);
      }
    }
  }
  return out;
}

}  // namespace dvbs2rx

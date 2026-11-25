#include "dvbs2rx/demodulator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numbers>
#include <stdexcept>
#include <vector>

#include "dvbs2rx/constellation.hpp"
#include "dvbs2rx/modulator.hpp"
#include "dvbs2rx/plframe.hpp"

namespace dvbs2rx {

namespace {

constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;
constexpr std::size_t kConstellationSize = 2048;
constexpr int kSofSymbols = 26;
constexpr float kSearchAcceptMetric = 0.50F;  // header GLRT metric to acquire
constexpr float kTrackAcceptMetric = 0.42F;
constexpr float kSofAcceptMetric = 0.40F;  // coherent SOF pre-check before the header GLRT   //
                                           // header GLRT metric at the expected position
constexpr int kMaxMisses = 3;              // headers missed in a row before re-acquiring
constexpr float kMaxAgcGain = 1e6F;        // AGC gain limit (input power >= 1e-12)
constexpr std::uint64_t kSettleSymbols = 2000;  // symbols before the first header search
constexpr float kAcqOmegaVar = 2.5e-5F;         // carrier variance after acquisition (grid 0.01)
constexpr float kOmegaDrift = 1e-9F;            // carrier random walk per frame
constexpr float kPilotOmegaVar = 1e-7F;         // carrier variance after a pilot-aided frame
// (lobe spacing 2 pi / 1476 = 4.26e-3 rad/symbol; trust pilots below sigma = lobe / 8)
constexpr float kLobeTrustVar = 2.8e-7F;
constexpr float kMaxTrackedCfo = 0.05F;  // rad/symbol tracked at symbol level before re-tuning

float wrapPi(float a) {
  while (a > std::numbers::pi_v<float>) {
    a -= kTwoPi;
  }
  while (a < -std::numbers::pi_v<float>) {
    a += kTwoPi;
  }
  return a;
}

Complex expj(float a) { return {std::cos(a), std::sin(a)}; }

const std::array<Complex, 4> kRot = {Complex{1, 0}, Complex{0, 1}, Complex{-1, 0}, Complex{0, -1}};

// Known differentials s[k] * conj(s[k-1]) of the PLHEADER: SOF (k = 1..25) and inside the PLS
// code pairs (k = 27, 29, ..., 89; sign depends on b7 only).
struct HeaderPattern {
  std::array<Complex, kHeaderSymbols> sym{};  // header of PLS 0 (SOF part valid for all)
  std::array<Complex, kSofSymbols> sof_diff{};
  std::array<Complex, 32> pair_diff{};
  HeaderPattern() {
    sym = plHeaderSymbols(0);
    for (int k = 1; k < kSofSymbols; ++k) {
      sof_diff[static_cast<std::size_t>(k)] =
          sym[static_cast<std::size_t>(k)] * std::conj(sym[static_cast<std::size_t>(k - 1)]);
    }
    for (int i = 0; i < 32; ++i) {
      const int k = kSofSymbols + 2 * i + 1;
      pair_diff[static_cast<std::size_t>(i)] =
          sym[static_cast<std::size_t>(k)] * std::conj(sym[static_cast<std::size_t>(k - 1)]);
    }
  }
};

// conj() of all 256 PLHEADERs.
using HeaderBook = std::array<std::array<Complex, kHeaderSymbols>, 256>;
const HeaderBook& headerBook() {
  static const auto kBook = [] {
    auto b = std::make_unique<HeaderBook>();
    for (std::size_t v = 0; v < 256; ++v) {
      const auto h = plHeaderSymbols(static_cast<std::uint8_t>(v));
      for (std::size_t k = 0; k < kHeaderSymbols; ++k) {
        (*b)[v][k] = std::conj(h[k]);
      }
    }
    return b;
  }();
  return *kBook;
}

const HeaderPattern& headerPattern() {
  static const HeaderPattern kPattern;
  return kPattern;
}

}  // namespace

struct Demodulator::Impl {
  DemodConfig cfg;
  SoftFrameCallback on_frame;
  DemodStats stats;
  PlScrambler scrambler;

  // --- front end: NCO, matched filter, AGC ---
  std::vector<float> taps;
  std::vector<float> in_re;  // taps-1 history + current block (mixed to baseband)
  std::vector<float> in_im;
  std::vector<float> out_re;  // matched-filter output of the current block
  std::vector<float> out_im;
  double nco_phase = 0.0;
  double nco_freq = 0.0;  // rad/sample
  float agc_power = 1.0F;
  float agc_gain = 1.0F;
  std::uint64_t agc_count = 0;

  // --- timing (Gardner + cubic interpolation) ---
  std::vector<Complex> mf;  // matched-filter output not yet consumed
  double mf_pos = 1.0;      // next strobe, in mf samples
  bool next_is_symbol = true;
  Complex prev_symbol{};
  Complex mid{};
  float loop_kp = 0.0F;
  float loop_ki = 0.0F;
  float loop_integ = 0.0F;

  // --- symbols and frame sync ---
  std::vector<Complex> sym;  // symbols from sym_base on
  std::uint64_t sym_base = 0;
  std::vector<Complex> dif;  // search only: differentials from dif_base on
  std::vector<float> dif_abs;
  std::uint64_t dif_base = 0;
  bool tracking = false;
  bool confirmed = false;  // acquisition confirmed by the next header
  int lobe_streak = 0;     // consecutive frames whose best pilot lobe was the tracked one
  std::uint64_t search_pos = 1;
  std::uint64_t header_pos = 0;
  std::uint8_t header_pls = 0;
  int misses = 0;
  float omega = 0.0F;  // residual carrier, rad/symbol, applied at symbol level
  float noise_var = 0.1F;
  float omega_var = kAcqOmegaVar;  // variance of the tracked carrier, (rad/symbol)^2
  std::uint64_t frame_number = 0;

  // --- frame processing buffers ---
  std::vector<Complex> data;
  std::vector<Complex> kz;  // known-symbol products of the current frame
  bool first_frame = true;
  std::map<std::uint8_t, std::unique_ptr<ConstellationMap>> maps;
  std::vector<float> llr_frame;
  std::vector<Complex> constellation;

  Impl(const DemodConfig& c, SoftFrameCallback cb)
      : cfg(c), on_frame(std::move(cb)), scrambler(c.gold_n) {
    if (cfg.samples_per_symbol < 1.5 || cfg.rolloff <= 0.0 || cfg.rolloff > 0.5 ||
        cfg.rrc_span_symbols < 4) {
      throw std::invalid_argument("dvbs2rx::Demodulator: bad settings");
    }
    taps = rrcTaps(cfg.samples_per_symbol, cfg.rolloff, cfg.rrc_span_symbols);
    // Gardner PI loop (damping 0.707), error detector gain taken as 1.
    const float zeta = 0.7071F;
    const float bn = cfg.timing_loop_bandwidth;
    const float theta = bn / (zeta + 0.25F / zeta);
    const float d = 1.0F + 2.0F * zeta * theta + theta * theta;
    loop_kp = 4.0F * zeta * theta / d;
    loop_ki = 4.0F * theta * theta / d;
    resetState();
  }

  void resetState() {
    in_re.assign(taps.size() - 1, 0.0F);
    in_im.assign(taps.size() - 1, 0.0F);
    nco_phase = 0.0;
    nco_freq = 0.0;
    agc_power = 1.0F;
    agc_gain = 1.0F;
    agc_count = 0;
    mf.clear();
    mf_pos = 1.0;
    next_is_symbol = true;
    prev_symbol = mid = Complex{};
    loop_integ = 0.0F;
    sym.clear();
    sym_base = 0;
    goSearch(1);
    omega = 0.0F;
    noise_var = 0.1F;
    first_frame = true;
  }

  void goSearch(std::uint64_t from) {
    if (tracking) {
      ++stats.sync_losses;
    }
    tracking = false;
    confirmed = false;
    lobe_streak = 0;
    stats.locked = false;
    search_pos = std::max<std::uint64_t>(from, sym_base + 1);
    misses = 0;
  }

  // ---------------------------------------------------------------- front end
  /// Replaces non-finite input (NaN/Inf from a corrupt recording) by zero so it cannot poison
  /// the AGC and the loops; counts the samples.
  void scrubNonFinite(std::size_t first, std::size_t n) noexcept {
    for (std::size_t i = first; i < first + n; ++i) {
      if (!std::isfinite(in_re[i]) || !std::isfinite(in_im[i])) {
        in_re[i] = 0.0F;
        in_im[i] = 0.0F;
        ++stats.nonfinite_samples;
      }
    }
  }

  void frontEnd(std::span<const Complex> samples) {
    const std::size_t hist = taps.size() - 1;
    const std::size_t n = samples.size();
    // Mix to split I/Q arrays (history first), so the FIR below vectorises over outputs.
    in_re.resize(hist + n);
    in_im.resize(hist + n);
    if (nco_freq == 0.0) {
      for (std::size_t i = 0; i < n; ++i) {
        in_re[hist + i] = samples[i].real();
        in_im[hist + i] = samples[i].imag();
      }
      scrubNonFinite(hist, n);
    } else {
      // Phasor recursion, re-anchored on the exact phase once per block.
      Complex rot{static_cast<float>(std::cos(nco_phase)),
                  static_cast<float>(-std::sin(nco_phase))};
      const Complex inc{static_cast<float>(std::cos(nco_freq)),
                        static_cast<float>(-std::sin(nco_freq))};
      for (std::size_t i = 0; i < n; ++i) {
        const Complex x = samples[i] * rot;
        in_re[hist + i] = x.real();
        in_im[hist + i] = x.imag();
        rot *= inc;
      }
      nco_phase =
          std::remainder(nco_phase + nco_freq * static_cast<double>(n), 2.0 * std::numbers::pi);
    }
    out_re.assign(n, 0.0F);
    out_im.assign(n, 0.0F);
    constexpr std::size_t kChunk = 512;  // keeps the accumulators in L1
    for (std::size_t c0 = 0; c0 < n; c0 += kChunk) {
      const std::size_t len = std::min(kChunk, n - c0);
      float* yr = out_re.data() + c0;
      float* yi = out_im.data() + c0;
      for (std::size_t t = 0; t < taps.size(); ++t) {
        const float c = taps[t];
        const float* xr = in_re.data() + c0 + t;
        const float* xi = in_im.data() + c0 + t;
        for (std::size_t i = 0; i < len; ++i) {
          yr[i] += c * xr[i];
          yi[i] += c * xi[i];
        }
      }
    }
    const std::size_t old = mf.size();
    mf.resize(old + n);
    for (std::size_t i = 0; i < n; ++i) {
      Complex y{out_re[i], out_im[i]};
      // AGC: power tracked per sample, gain updated every 64 samples (no per-sample sqrt).
      ++agc_count;
      const float alpha = agc_count < 1000 ? 1.0F / static_cast<float>(agc_count) : 1e-4F;
      agc_power += alpha * (std::norm(y) - agc_power);
      if (agc_count < 1000 || (agc_count & 63U) == 0) {
        // Capped gain: after silence (zero samples) a signal must not be amplified by 1e10.
        agc_gain = std::min(1.0F / std::sqrt(std::max(agc_power, 1e-30F)), kMaxAgcGain);
      }
      mf[old + i] = y * agc_gain;
    }
    std::copy(in_re.end() - static_cast<std::ptrdiff_t>(hist), in_re.end(), in_re.begin());
    std::copy(in_im.end() - static_cast<std::ptrdiff_t>(hist), in_im.end(), in_im.begin());
    in_re.resize(hist);
    in_im.resize(hist);
  }

  /// Keeps the front-end NCO within the acquisition range (rad/sample).
  double clampNco(double f) const noexcept {
    const double limit =
        2.0 * std::numbers::pi * static_cast<double>(cfg.max_cfo) / cfg.samples_per_symbol;
    return std::clamp(f, -limit, limit);
  }

  static Complex cubic(const Complex* x, float mu) {
    // 4-point Lagrange between x[1] and x[2] (Farrow form).
    constexpr float k3 = 1.0F / 3.0F;
    constexpr float k6 = 1.0F / 6.0F;
    const Complex c0 = x[1];
    const Complex c1 = -k3 * x[0] - 0.5F * x[1] + x[2] - k6 * x[3];
    const Complex c2 = 0.5F * (x[0] + x[2]) - x[1];
    const Complex c3 = k6 * (x[3] - x[0]) + 0.5F * (x[1] - x[2]);
    return ((c3 * mu + c2) * mu + c1) * mu + c0;
  }

  void timing() {
    const double half = cfg.samples_per_symbol / 2.0;
    while (mf_pos + 2.0 < static_cast<double>(mf.size())) {
      const auto idx = static_cast<std::size_t>(mf_pos);
      const auto mu = static_cast<float>(mf_pos - static_cast<double>(idx));
      const Complex y = cubic(mf.data() + idx - 1, mu);
      double step = half;
      if (next_is_symbol) {
        float e = ((y - prev_symbol) * std::conj(mid)).real();
        e = std::isfinite(e) ? std::clamp(e, -4.0F, 4.0F) : 0.0F;
        loop_integ += loop_ki * e;
        loop_integ = std::clamp(loop_integ, -0.01F, 0.01F);  // +-1 % clock offset
        // At most +-1/4 symbol per symbol: the strobe always moves forward and stays in range.
        const float v = std::clamp(loop_kp * e + loop_integ, -0.25F, 0.25F);
        step = half - static_cast<double>(v) * cfg.samples_per_symbol;
        prev_symbol = y;
        sym.push_back(y);
        ++stats.symbols;
      } else {
        mid = y;
      }
      next_is_symbol = !next_is_symbol;
      mf_pos += step;
    }
    const auto keep_from = static_cast<std::size_t>(std::max(0.0, std::floor(mf_pos) - 1.0));
    if (keep_from > 0) {
      mf.erase(mf.begin(),
               mf.begin() + static_cast<std::ptrdiff_t>(std::min(keep_from, mf.size())));
      mf_pos -= static_cast<double>(keep_from);
    }
    stats.timing_offset = loop_integ;
  }

  // ---------------------------------------------------------------- frame sync
  std::uint64_t symEnd() const { return sym_base + sym.size(); }
  const Complex& symAt(std::uint64_t abs) const {
    return sym[static_cast<std::size_t>(abs - sym_base)];
  }
  // Differentials sym[i] * conj(sym[i-1]) and their magnitudes, kept only while searching.
  void updateDiffs() {
    if (dif_base < sym_base || dif_base > symEnd()) {
      dif.clear();
      dif_abs.clear();
      dif_base = sym_base;
    }
    for (std::uint64_t a = dif_base + dif.size(); a < symEnd(); ++a) {
      const auto i = static_cast<std::size_t>(a - sym_base);
      const Complex d = i == 0 ? Complex{} : sym[i] * std::conj(sym[i - 1]);
      dif.push_back(d);
      dif_abs.push_back(std::abs(d));
    }
  }
  Complex difAt(std::uint64_t abs) const { return dif[static_cast<std::size_t>(abs - dif_base)]; }
  float difAbsAt(std::uint64_t abs) const {
    return dif_abs[static_cast<std::size_t>(abs - dif_base)];
  }

  /// Non-coherent header metric at @p s (0..1) and the carrier estimate (rad/symbol).
  float headerMetric(std::uint64_t s, float* omega_out = nullptr) const {
    const auto& pat = headerPattern();
    Complex a{};
    Complex b{};
    float norm = 0.0F;
    for (int k = 1; k < kSofSymbols; ++k) {
      a += difAt(s + static_cast<std::uint64_t>(k)) *
           std::conj(pat.sof_diff[static_cast<std::size_t>(k)]);
      norm += difAbsAt(s + static_cast<std::uint64_t>(k));
    }
    for (int i = 0; i < 32; ++i) {
      const std::uint64_t at = s + static_cast<std::uint64_t>(kSofSymbols + 2 * i + 1);
      b += difAt(at) * std::conj(pat.pair_diff[static_cast<std::size_t>(i)]);
      norm += difAbsAt(at);
    }
    if (omega_out != nullptr) {
      // The pair differentials carry the carrier too, up to the b7 sign: fold it with b^2.
      *omega_out = std::arg(a);
      (void)b;
    }
    return norm > 0.0F ? (std::abs(a) + std::abs(b)) / norm : 0.0F;
  }

  struct HeaderFit {
    std::uint8_t pls = 0;
    float metric = 0.0F;  // |coherent header correlation| / sum |r|, 0..1
    float omega = 0.0F;   // carrier, rad/symbol
  };

  /// Phase-free GLRT over the 256 PLHEADERs and a carrier grid w_center + i * step,
  /// |i| <= half_steps, for a header starting at @p s.
  HeaderFit fitHeader(std::uint64_t s, float w_center, int half_steps, float step) const {
    const auto& book = headerBook();
    const Complex* r = &symAt(s);
    float norm = 0.0F;
    for (int k = 0; k < kHeaderSymbols; ++k) {
      norm += std::abs(r[k]);
    }
    HeaderFit best;
    float best_c = -1.0F;
    std::array<Complex, kHeaderSymbols> z{};
    for (int g = -half_steps; g <= half_steps; ++g) {
      const float w = w_center + static_cast<float>(g) * step;
      Complex rot{1.0F, 0.0F};
      const Complex inc = expj(-w);
      for (int k = 0; k < kHeaderSymbols; ++k) {
        z[static_cast<std::size_t>(k)] = r[k] * rot;
        rot *= inc;
      }
      Complex sof{};
      for (int k = 0; k < kSofSymbols; ++k) {
        sof += z[static_cast<std::size_t>(k)] * book[0][static_cast<std::size_t>(k)];
      }
      for (std::size_t v = 0; v < 256; ++v) {
        Complex c = sof;
        for (std::size_t k = kSofSymbols; k < kHeaderSymbols; ++k) {
          c += z[k] * book[v][k];
        }
        const float m = std::norm(c);
        if (m > best_c) {
          best_c = m;
          best.pls = static_cast<std::uint8_t>(v);
          best.omega = w;
        }
      }
    }
    best.metric = norm > 0.0F ? std::sqrt(best_c) / norm : 0.0F;
    return best;
  }

  /// Carrier maximising the coherent SOF correlation at @p s on the grid w_center + i * step.
  /// @param metric_out Normalised SOF correlation |sum| / sum |r| at that carrier.
  float sofCarrier(std::uint64_t s, float w_center, int half_steps, float step,
                   float* metric_out = nullptr) const {
    const auto& book = headerBook();
    const Complex* r = &symAt(s);
    float best_e = -1.0F;
    float best_w = w_center;
    for (int g = -half_steps; g <= half_steps; ++g) {
      const float w = w_center + static_cast<float>(g) * step;
      Complex rot{1.0F, 0.0F};
      const Complex inc = expj(-w);
      Complex c{};
      for (std::size_t k = 0; k < kSofSymbols; ++k) {
        c += r[k] * rot * book[0][k];
        rot *= inc;
      }
      if (std::norm(c) > best_e) {
        best_e = std::norm(c);
        best_w = w;
      }
    }
    if (metric_out != nullptr) {
      float norm = 0.0F;
      for (std::size_t k = 0; k < kSofSymbols; ++k) {
        norm += std::abs(r[k]);
      }
      *metric_out = norm > 0.0F ? std::sqrt(best_e) / norm : 0.0F;
    }
    return best_w;
  }

  static bool headerUsable(const HeaderFit& f, float min_metric) {
    return f.metric >= min_metric && plframeSymbols(f.pls) > 0;
  }

  void search() {
    // Let the AGC and the timing loop settle before deciding on headers.
    search_pos = std::max<std::uint64_t>(search_pos, kSettleSymbols);
    updateDiffs();
    while (!tracking && search_pos + kHeaderSymbols + 8 <= symEnd()) {
      const std::uint64_t s = search_pos;
      if (headerMetric(s) < cfg.sync_threshold) {
        ++search_pos;
        continue;
      }
      std::uint64_t best = s;
      float best_m = 0.0F;
      for (std::uint64_t c = s; c < s + 8; ++c) {
        const float m = headerMetric(c);
        if (m > best_m) {
          best_m = m;
          best = c;
        }
      }
      float w = 0.0F;
      headerMetric(best, &w);
      if (std::abs(w) > kTwoPi * cfg.max_cfo) {
        search_pos = best + 1;
        continue;
      }
      // Refine the noisy differential estimate: coherent SOF over +-0.15 rad/symbol (cheap),
      // then the full header GLRT on a narrow grid around it.
      float sof_m = 0.0F;
      const float w_sof = sofCarrier(best, w, 15, 0.01F, &sof_m);
      if (sof_m < kSofAcceptMetric) {
        search_pos = best + 8;  // this window holds no header
        continue;
      }
      const HeaderFit f = fitHeader(best, w_sof, 4, 0.004F);
      if (!headerUsable(f, kSearchAcceptMetric)) {
        search_pos = best + 8;
        continue;
      }
      tracking = true;
      confirmed = false;
      dif.clear();
      dif_abs.clear();
      dif_base = 0;
      header_pos = best;
      header_pls = f.pls;
      omega = f.omega;
      omega_var = kAcqOmegaVar;
      misses = 0;
    }
  }

  void track() {
    while (tracking) {
      const int len = plframeSymbols(header_pls);
      const std::uint64_t next = header_pos + static_cast<std::uint64_t>(len);
      if (next + kHeaderSymbols + 3 > symEnd()) {
        return;
      }
      // Locate and decide the next header within +-2 symbols (timing slips).
      std::uint64_t nh = next;
      float best_sof = -1.0F;
      for (std::uint64_t c = next - 2; c <= next + 2; ++c) {
        float m = 0.0F;
        sofCarrier(c, omega, 0, 0.0F, &m);
        if (m > best_sof) {
          best_sof = m;
          nh = c;
        }
      }
      const HeaderFit d = fitHeader(nh, omega, 1, 0.004F);
      const bool next_ok = headerUsable(d, confirmed ? kTrackAcceptMetric : kSearchAcceptMetric);
      if (!confirmed) {
        if (!next_ok) {
          goSearch(header_pos + 1);  // false acquisition
          return;
        }
        confirmed = true;
        stats.locked = true;
        if (std::abs(omega) > kMaxTrackedCfo) {
          // Large offset: centre the signal in the matched filter, then acquire again.
          nco_freq = clampNco(nco_freq + static_cast<double>(omega) / cfg.samples_per_symbol);
          omega = 0.0F;
          dropSymbolsBefore(symEnd());
          goSearch(symEnd() + 1);
          return;
        }
      }
      processFrame(header_pos, header_pls, next_ok ? nh : 0);
      if (next_ok) {
        header_pos = nh;
        header_pls = d.pls;
        misses = 0;
      } else if (++misses > kMaxMisses) {
        goSearch(next > 100 ? next - 100 : 1);
        return;
      } else {
        header_pos = next;  // assume a constant frame length (CCM) until the header is found
      }
      if (std::abs(omega) > kMaxTrackedCfo) {
        // Carrier drifted too far for the symbol-level correction: re-tune and re-acquire.
        nco_freq = clampNco(nco_freq + static_cast<double>(omega) / cfg.samples_per_symbol);
        omega = 0.0F;
        dropSymbolsBefore(symEnd());
        goSearch(symEnd() + 1);
        return;
      }
      dropSymbolsBefore(header_pos);
    }
  }

  void dropSymbolsBefore(std::uint64_t abs) {
    if (abs <= sym_base + 1) {
      return;
    }
    const auto n =
        static_cast<std::size_t>(std::min<std::uint64_t>(abs - 1 - sym_base, sym.size()));
    if (n < 65536 && abs < symEnd()) {
      return;  // amortise the move
    }
    sym.erase(sym.begin(), sym.begin() + static_cast<std::ptrdiff_t>(n));
    sym_base += n;
    if (dif_base < sym_base) {
      const auto dn =
          static_cast<std::size_t>(std::min<std::uint64_t>(sym_base - dif_base, dif.size()));
      dif.erase(dif.begin(), dif.begin() + static_cast<std::ptrdiff_t>(dn));
      dif_abs.erase(dif_abs.begin(), dif_abs.begin() + static_cast<std::ptrdiff_t>(dn));
      dif_base += dn;
    }
  }

  // ---------------------------------------------------------------- frame processing
  struct KnownBlock {
    int start;  // relative to the header
    int len;
    Complex c;  // coherent sum of z at the residual carrier
    float phase = 0.0F;
    float center() const { return static_cast<float>(start) + 0.5F * static_cast<float>(len - 1); }
  };

  Complex known(int rel, const std::array<Complex, kHeaderSymbols>& header, int frame_len) const {
    if (rel < kHeaderSymbols) {
      return header[static_cast<std::size_t>(rel)];
    }
    if (rel >= frame_len) {
      return headerPattern().sym[static_cast<std::size_t>(rel - frame_len)];
    }
    const int body = rel - kHeaderSymbols;
    return kPilotSymbol * kRot[scrambler.sequence()[static_cast<std::size_t>(body)]];
  }

  void processFrame(std::uint64_t s, std::uint8_t pls, std::uint64_t next_header) {
    ++frame_number;
    ++stats.frames_detected;
    stats.last_pls = pls;
    if (isDummy(pls)) {
      ++stats.dummy_frames;
      return;
    }
    const ModCod* m = findModCod(pls);
    if (m == nullptr || !m->supported) {
      ++stats.unsupported_frames;
      return;
    }
    const bool pilots = hasPilots(pls);
    const PlFrameLayout layout = PlFrameLayout::of(*m, pilots);
    const int frame_len = kHeaderSymbols + layout.body_symbols;
    const auto header = plHeaderSymbols(pls);
    const Complex* r = &sym[static_cast<std::size_t>(s - sym_base)];

    // Known blocks: header, pilot blocks, SOF of the next frame. z = r * conj(known), with the
    // tracked carrier removed.
    std::array<KnownBlock, 32> blocks{};
    int nb = 0;
    blocks[static_cast<std::size_t>(nb++)] = {0, kHeaderSymbols, {}, {}};
    for (int b = 0; b < layout.pilot_blocks && nb < 31; ++b) {
      blocks[static_cast<std::size_t>(nb++)] = {
          kHeaderSymbols + PlFrameLayout::pilotStart(b), kPilotSymbols, {}, {}};
    }
    const bool have_next = pilots && next_header == s + static_cast<std::uint64_t>(frame_len);
    if (have_next) {
      blocks[static_cast<std::size_t>(nb++)] = {frame_len, kSofSymbols, {}, {}};
    }
    kz.clear();
    for (int b = 0; b < nb; ++b) {
      const KnownBlock& kb = blocks[static_cast<std::size_t>(b)];
      Complex rot = expj(-omega * static_cast<float>(kb.start));
      const Complex step = expj(-omega);
      for (int k = kb.start; k < kb.start + kb.len; ++k) {
        kz.push_back(r[k] * rot * std::conj(known(k, header, frame_len)));
        rot *= step;
      }
    }
    // Coherent block sums at residual carrier w (phase reference at each block centre).
    const auto block_sums = [&](float w, bool store) {
      float energy = 0.0F;
      std::size_t idx = 0;
      for (int b = 0; b < nb; ++b) {
        KnownBlock& kb = blocks[static_cast<std::size_t>(b)];
        Complex rot = expj(-w * (static_cast<float>(kb.start) - kb.center()));
        const Complex step = expj(-w);
        Complex c{};
        for (int k = 0; k < kb.len; ++k) {
          c += kz[idx++] * rot;
          rot *= step;
        }
        energy += std::norm(c);
        if (store) {
          kb.c = c;
        }
      }
      return energy;
    };
    // Residual carrier: grid search of the non-coherently combined block energies, then a
    // parabolic refinement. The header (90 symbols) bounds the search to +-kMaxTrackedCfo.
    constexpr int kGrid = 50;
    const float grid_step = kMaxTrackedCfo / kGrid;
    float best_e = -1.0F;
    int best_i = 0;
    for (int i = -kGrid; i <= kGrid; ++i) {
      const float e = block_sums(static_cast<float>(i) * grid_step, false);
      if (e > best_e) {
        best_e = e;
        best_i = i;
      }
    }
    float w0 = static_cast<float>(best_i) * grid_step;
    {
      const float em = block_sums(w0 - grid_step * 0.5F, false);
      const float ep = block_sums(w0 + grid_step * 0.5F, false);
      const float den2 = em - 2.0F * best_e + ep;
      if (den2 < 0.0F) {
        w0 += 0.5F * grid_step * 0.5F * (em - ep) / den2;
      }
    }
    // Fuse with the tracked carrier (scalar Kalman filter, prediction = 0 residual): a single
    // header cannot resolve the pilot spacing at low SNR, the average over frames can.
    omega_var += kOmegaDrift;
    const float snr = 1.0F / std::max(noise_var, 1e-3F);
    const float meas_var =
        6.0F / (snr * static_cast<float>(kHeaderSymbols * kHeaderSymbols * kHeaderSymbols)) +
        grid_step * grid_step / 12.0F;
    const float gain = omega_var / (omega_var + meas_var);
    w0 *= gain;
    omega_var *= 1.0F - gain;
    block_sums(w0, true);
    // Block phases relative to a carrier ramp w_base, unwrapped along the frame; the
    // least-squares slope of the unwrapped phases refines the carrier (w1).
    float w_base = w0;
    float w1 = 0.0F;
    const auto fit_phases = [&](float wb) {
      float sw = 0.0F;
      float st = 0.0F;
      float sp = 0.0F;
      float stt = 0.0F;
      float stp = 0.0F;
      for (int b = 0; b < nb; ++b) {
        KnownBlock& kb = blocks[static_cast<std::size_t>(b)];
        float ph = wrapPi(std::arg(kb.c) - wb * kb.center());
        if (b > 0) {
          const float prev = blocks[static_cast<std::size_t>(b - 1)].phase;
          ph = prev + wrapPi(ph - prev);
        }
        kb.phase = ph;
        const auto wt = static_cast<float>(kb.len);
        const float t = kb.center();
        sw += wt;
        st += wt * t;
        sp += wt * ph;
        stt += wt * t * t;
        stp += wt * t * ph;
      }
      const float den = sw * stt - st * st;
      w_base = wb;
      w1 = (nb > 1 && den > 0.0F) ? (sw * stp - st * sp) / den : 0.0F;
    };
    fit_phases(w0);

    // Phase trajectory (on top of omega): pilots -> piecewise linear between block phases;
    // otherwise the header phase plus the fitted ramp and a decision-directed loop.
    const auto phase_at = [&](int k) {
      const float base = w_base * static_cast<float>(k);
      int b = 0;
      while (b + 1 < nb &&
             blocks[(static_cast<std::size_t>(b) + static_cast<std::size_t>(1))].center() <
                 static_cast<float>(k)) {
        ++b;
      }
      const KnownBlock& a = blocks[static_cast<std::size_t>(b)];
      if (b + 1 >= nb) {
        return base + a.phase + w1 * (static_cast<float>(k) - a.center());
      }
      const KnownBlock& c = blocks[(static_cast<std::size_t>(b) + static_cast<std::size_t>(1))];
      const float f = (static_cast<float>(k) - a.center()) / (c.center() - a.center());
      return base + a.phase + f * (c.phase - a.phase);
    };

    const ConstellationMap& map = mapFor(*m);
    constexpr int kPeriod = kPilotPeriodSlots * kSlotSymbols + kPilotSymbols;  // 1476
    float amp_known = 0.0F;
    for (int b = 0; b < nb; ++b) {
      amp_known += std::abs(blocks[static_cast<std::size_t>(b)].c);
    }
    amp_known = std::max(amp_known / static_cast<float>(kz.size()), 1e-6F);
    bool lobe_resolved = false;
    float lobe_shift = 0.0F;
    if (nb > 2 && omega_var >= kLobeTrustVar) {
      // Pilot spacing ambiguity: test the neighbouring lobes on the data (decision error of
      // every 5th symbol). A wrong lobe rotates the middle of each pilot interval by ~pi.
      int n_err = 0;
      const auto data_error = [&]() {
        float e = 0.0F;
        n_err = 0;
        for (int i = 2; i < layout.body_symbols; i += 5) {
          if (i % kPeriod >= kPilotPeriodSlots * kSlotSymbols) {
            continue;
          }
          const int k = kHeaderSymbols + i;
          Complex y = r[k] * expj(-omega * static_cast<float>(k) - phase_at(k)) / amp_known;
          y *= std::conj(kRot[scrambler.sequence()[static_cast<std::size_t>(i)]]);
          e += std::norm(y - map.points()[static_cast<std::size_t>(map.nearest(y))]);
          ++n_err;
        }
        return e;
      };
      constexpr float kLobe = kTwoPi / static_cast<float>(kPeriod);
      std::array<float, 3> errs{};
      for (int h = -1; h <= 1; ++h) {
        fit_phases(w0 + static_cast<float>(h) * kLobe);
        errs[(static_cast<std::size_t>(h) + static_cast<std::size_t>(1))] = data_error();
      }
      const auto best = static_cast<int>(std::min_element(errs.begin(), errs.end()) - errs.begin());
      fit_phases(w0 + static_cast<float>(best - 1) * kLobe);
      float second = 1e30F;
      for (int h = 0; h < 3; ++h) {
        if (h != best) {
          second = std::min(second, errs[static_cast<std::size_t>(h)]);
        }
      }
      // Significance: decision errors are roughly exponential, std(sum) ~ sum / sqrt(n).
      const float lobe_err = errs[static_cast<std::size_t>(best)];
      const float z = (second - lobe_err) /
                      std::max(lobe_err / std::sqrt(static_cast<float>(std::max(n_err, 1))), 1e-6F);
      lobe_streak = best == 1 ? lobe_streak + 1 : 0;
      lobe_resolved = z > 4.0F || lobe_streak >= 3;
      lobe_shift = static_cast<float>(best - 1) * kLobe;
    }
    const float w_res = w_base + w1;

    // Amplitude and noise from the known symbols.
    float amp = 0.0F;
    for (int b = 0; b < nb; ++b) {
      const KnownBlock& kb = blocks[static_cast<std::size_t>(b)];
      amp += std::abs(kb.c);
    }
    amp = std::max(amp / static_cast<float>(kz.size()), 1e-6F);
    float err = 0.0F;
    {
      std::size_t idx = 0;
      for (int b = 0; b < nb; ++b) {
        const KnownBlock& kb = blocks[static_cast<std::size_t>(b)];
        for (int k = kb.start; k < kb.start + kb.len; ++k) {
          err += std::norm(kz[idx++] * expj(-phase_at(k)) / amp - Complex{1.0F, 0.0F});
        }
      }
    }
    const float nv = std::max(err / static_cast<float>(kz.size()), 1e-4F);
    if (first_frame) {
      noise_var = nv;
      first_frame = false;
    } else {
      noise_var += 0.5F * (nv - noise_var);
    }

    // Data symbols: derotate, normalise, descramble, drop pilots.
    const auto n_data =
        (static_cast<std::size_t>(layout.slots) * static_cast<std::size_t>(kSlotSymbols));
    data.resize(n_data);
    std::size_t d = 0;
    float dd_freq = 0.0F;
    constexpr float kDdGain1 = 0.008F;
    constexpr float kDdGain2 = 2e-5F;
    const float inv_amp = 1.0F / amp;
    // The carrier phase omega*k + phase_at(k) is piecewise linear (breaks at block centres):
    // rotate with a phasor recursion, re-anchored exactly at each break and every 256 symbols.
    const auto theta = [&](int k) { return omega * static_cast<float>(k) + phase_at(k); };
    const auto next_break = [&](int k) {
      int limit = k + 256;
      for (int b = 0; b < nb; ++b) {
        const auto c = static_cast<int>(std::ceil(blocks[static_cast<std::size_t>(b)].center()));
        if (c > k) {
          limit = std::min(limit, c);
          break;
        }
      }
      return limit;
    };
    Complex rot{1.0F, 0.0F};
    Complex step{1.0F, 0.0F};
    int anchor_end = -1;
    Complex dd_rot{1.0F, 0.0F};
    for (int i = 0; i < layout.body_symbols; ++i) {
      const int k = kHeaderSymbols + i;
      if (k >= anchor_end) {
        rot = expj(-theta(k));
        step = expj(-(theta(k + 1) - theta(k)));
        anchor_end = next_break(k);
        rot *= inv_amp;
      } else {
        rot *= step;
      }
      if (pilots && i % kPeriod >= kPilotPeriodSlots * kSlotSymbols) {
        continue;  // pilot block
      }
      Complex y = r[k] * rot * std::conj(kRot[scrambler.sequence()[static_cast<std::size_t>(i)]]);
      if (!pilots) {
        y *= dd_rot;
        const Complex ref = map.points()[static_cast<std::size_t>(map.nearest(y))];
        // Small-angle phase error and rotation update (|delta| << 1).
        const float e = (y * std::conj(ref)).imag() / std::max(std::norm(ref), 1e-3F);
        dd_freq += kDdGain2 * e;
        const float delta = kDdGain1 * e + dd_freq;
        dd_rot *= Complex{1.0F - 0.5F * delta * delta, -delta};
        if ((i & 255) == 0) {
          dd_rot /= std::abs(dd_rot);
        }
      }
      if (d < n_data) {
        data[d++] = y;
      }
    }
    constellation.assign(
        data.begin(), data.begin() + static_cast<std::ptrdiff_t>(std::min(kConstellationSize, d)));

    // Pilot frames: the unwrapped block phases give a fine estimate (w1), but block spacing
    // makes it ambiguous by multiples of 2 pi / 1476; trust it only once the header average
    // pins the carrier well inside one ambiguity lobe.
    // Pilot frames whose lobe is known: the unwrapped block phases give the fine estimate w1.
    if (nb > 2 && (omega_var < kLobeTrustVar || lobe_resolved)) {
      omega += w_res * 0.5F + w_base * 0.5F;
      omega_var = std::min(omega_var, kPilotOmegaVar);
    } else if (nb > 2) {
      // Lobe not yet certain: follow the best hypothesis but keep testing.
      omega += w0 + lobe_shift;
      omega_var = std::max(omega_var, kLobeTrustVar);
    } else if (!pilots) {
      // The decision-directed loop measured the remaining carrier over the whole frame.
      omega += w_base + 0.5F * dd_freq;
    } else {
      omega += w0;
    }
    const float esn0_db = 10.0F * std::log10(1.0F / noise_var);
    const auto cfo =
        static_cast<float>((nco_freq * cfg.samples_per_symbol + static_cast<double>(omega)) /
                           (2.0 * std::numbers::pi));
    stats.esn0_db = esn0_db;
    stats.cfo = cfo;

    llr_frame.resize(n_data * static_cast<std::size_t>(m->bits_per_symbol));
    map.demap(data, noise_var, llr_frame);
    SoftFrame out;
    out.frame_number = frame_number;
    out.pls = pls;
    out.modcod = m;
    out.pilots = pilots;
    out.esn0_db = esn0_db;
    out.cfo = cfo;
    out.end_symbol = s + static_cast<std::uint64_t>(frame_len);
    out.llr = llr_frame;
    if (on_frame) {
      on_frame(out);
    }
  }

  const ConstellationMap& mapFor(const ModCod& m) {
    auto& c = maps[m.pls];
    if (!c) {
      c = std::make_unique<ConstellationMap>(m);
    }
    return *c;
  }

  void process(std::span<const Complex> samples) {
    stats.samples += samples.size();
    frontEnd(samples);
    timing();
    if (!tracking) {
      search();
    }
    if (tracking) {
      track();
    }
    if (!tracking) {
      search();
      if (tracking) {
        track();
      }
      if (!tracking) {
        // Keep the search buffer bounded.
        dropSymbolsBefore(search_pos > kHeaderSymbols ? search_pos - kHeaderSymbols : 0);
      }
    }
  }
};

Demodulator::Demodulator(const DemodConfig& config, SoftFrameCallback on_frame)
    : impl_(std::make_unique<Impl>(config, std::move(on_frame))) {}
Demodulator::~Demodulator() = default;

void Demodulator::process(std::span<const Complex> samples) { impl_->process(samples); }
void Demodulator::reset() { impl_->resetState(); }
const DemodStats& Demodulator::stats() const noexcept { return impl_->stats; }
std::span<const Complex> Demodulator::constellation() const noexcept {
  return impl_->constellation;
}
const DemodConfig& Demodulator::config() const noexcept { return impl_->cfg; }

}  // namespace dvbs2rx

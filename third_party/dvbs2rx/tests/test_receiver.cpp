#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

#include "dvbs2rx/modulator.hpp"
#include "dvbs2rx/receiver.hpp"

using namespace dvbs2rx;

namespace {

struct TxFrame {
  std::uint8_t pls;
  std::vector<std::uint8_t> bytes;  // expected BBFRAME bytes (descrambled)
};

struct Channel {
  float esn0_db = 100.0F;
  float cfo = 0.0F;    // cycles per symbol
  float phase = 0.3F;  // rad
  double delay = 0.0;  // samples (fractional) - applied as a sinc interpolation
  double ppm = 0.0;    // symbol clock offset
  std::uint32_t seed = 1;
};

std::vector<Complex> fractionalDelay(const std::vector<Complex>& x, double delay) {
  if (delay == 0.0) {
    return x;
  }
  const int half = 16;
  std::vector<float> h(2 * half + 1);
  for (int i = -half; i <= half; ++i) {
    const double t = i - delay;
    const double sinc =
        std::abs(t) < 1e-9 ? 1.0 : std::sin(std::numbers::pi * t) / (std::numbers::pi * t);
    const double win = 0.5 + 0.5 * std::cos(std::numbers::pi * i / (half + 1));
    h[static_cast<std::size_t>(i) + static_cast<std::size_t>(half)] =
        static_cast<float>(sinc * win);
  }
  std::vector<Complex> y(x.size());
  for (std::size_t n = 0; n < x.size(); ++n) {
    Complex acc{};
    for (int i = -half; i <= half; ++i) {
      const auto m = static_cast<std::ptrdiff_t>(n) - i;
      if (m >= 0 && m < static_cast<std::ptrdiff_t>(x.size())) {
        acc += x[static_cast<std::size_t>(m)] *
               h[static_cast<std::size_t>(i) + static_cast<std::size_t>(half)];
      }
    }
    y[n] = acc;
  }
  return y;
}

/// Builds a stream of PL frames for the listed MODCODs (cycled), applies the channel and
/// returns IQ at @p sps samples per symbol.
/// Resamples by (1 + ppm * 1e-6) with linear interpolation (symbol clock offset).
std::vector<Complex> clockOffset(const std::vector<Complex>& x, double ppm) {
  const double step = 1.0 + ppm * 1e-6;
  std::vector<Complex> y;
  for (double t = 0.0; t + 1.0 < static_cast<double>(x.size()); t += step) {
    const auto i = static_cast<std::size_t>(t);
    const auto f = static_cast<float>(t - static_cast<double>(i));
    y.push_back(x[i] * (1.0F - f) + x[i + 1] * f);
  }
  return y;
}

std::vector<Complex> transmit(const std::vector<std::pair<const ModCod*, bool>>& plan, int frames,
                              int sps, const Channel& ch, std::vector<TxFrame>& sent,
                              bool insert_dummy = false) {
  Modulator mod;
  std::mt19937 rng(ch.seed);
  std::vector<Complex> symbols;
  for (int f = 0; f < frames; ++f) {
    const auto [m, pilots] = plan[static_cast<std::size_t>(f) % plan.size()];
    FecCodec probe(*m, LdpcSettings{1, 1, false});
    const std::size_t kbch = probe.kbch();
    BbHeader h;
    h.stream = StreamType::kGenericContinuous;
    h.upl = 0;
    h.sync = 0;
    h.isi = static_cast<std::uint8_t>(f);
    std::vector<std::uint8_t> payload(kbch - 80 - 8);
    for (auto& b : payload) {
      b = static_cast<std::uint8_t>(rng() & 1U);
    }
    auto bb = makeBbFrame(h, payload, kbch);
    auto clear = bb;
    bbScramble(clear);
    sent.push_back({static_cast<std::uint8_t>(m->pls | (pilots ? 1 : 0)), packBits(clear)});
    const auto pl = mod.plframe(*m, pilots, bb);
    symbols.insert(symbols.end(), pl.begin(), pl.end());
    if (insert_dummy && f % 3 == 1) {
      const auto d = mod.dummyFrame();
      symbols.insert(symbols.end(), d.begin(), d.end());
    }
  }
  auto iq = Modulator::shape(symbols, sps, 0.2);
  iq = fractionalDelay(iq, ch.delay);
  if (ch.ppm != 0.0) {
    iq = clockOffset(iq, ch.ppm);
  }
  std::normal_distribution<float> n(
      0.0F, std::sqrt(static_cast<float>(sps) / std::pow(10.0F, ch.esn0_db / 10.0F) / 2.0F));
  for (std::size_t i = 0; i < iq.size(); ++i) {
    const double ph = 2.0 * std::numbers::pi * ch.cfo * static_cast<double>(i) / sps + ch.phase;
    iq[i] = iq[i] * Complex{static_cast<float>(std::cos(ph)), static_cast<float>(std::sin(ph))} +
            Complex{n(rng), n(rng)};
  }
  return iq;
}

struct RunResult {
  std::vector<FrameResult> frames;
  std::vector<std::vector<std::uint8_t>> bytes;
  ReceiverStats stats;
};

RunResult receive(const std::vector<Complex>& iq, ReceiverConfig cfg = {}, double sps = 2.0) {
  cfg.samples_per_symbol = sps;
  RunResult out;
  cfg.ldpc.threads = 2;
  Receiver rx(cfg, [&](const FrameResult& f) {
    out.frames.push_back(f);
    out.bytes.emplace_back(f.bbframe.begin(), f.bbframe.end());
  });
  const std::size_t block = 8192;
  for (std::size_t i = 0; i < iq.size(); i += block) {
    rx.process(std::span<const Complex>(iq).subspan(i, std::min(block, iq.size() - i)));
  }
  rx.flush();
  out.stats = rx.stats();
  return out;
}

/// Number of sent frames recovered bit-exactly (matched by the ISI field = frame index).
int matched(const RunResult& r, const std::vector<TxFrame>& sent) {
  int ok = 0;
  for (std::size_t i = 0; i < r.frames.size(); ++i) {
    const auto& header = r.frames[i].header;
    if (!header.has_value()) {
      continue;
    }
    const std::size_t idx = header->isi;
    if (idx < sent.size() && sent[idx].bytes == r.bytes[i] && sent[idx].pls == r.frames[i].pls) {
      ++ok;
    }
  }
  return ok;
}

const ModCod* mc(const char* name, FrameSize f = FrameSize::kShort) {
  const ModCod* m = findModCod(name, f);
  EXPECT_NE(m, nullptr) << name;
  return m;
}

}  // namespace

TEST(Receiver, QpskShortCleanChannel) {
  std::vector<TxFrame> sent;
  const auto iq = transmit({{mc("QPSK 1/2"), true}}, 12, 2, Channel{}, sent);
  const auto r = receive(iq);
  // Acquisition may miss the first frame.
  EXPECT_GE(matched(r, sent), 10) << "detected " << r.stats.frames_detected << " failed "
                                  << r.stats.frames_failed;
  EXPECT_GT(r.stats.esn0_db, 20.0F);
}

TEST(Receiver, QpskShortNoiseCfoTiming) {
  Channel ch;
  ch.esn0_db = 4.0F;
  ch.cfo = 0.012F;
  ch.delay = 0.37;
  std::vector<TxFrame> sent;
  const auto iq = transmit({{mc("QPSK 1/2"), true}}, 20, 2, ch, sent);
  const auto r = receive(iq);
  // Lost: settling, the confirmation + re-tune for the large offset, the last frame.
  EXPECT_GE(matched(r, sent), 15) << "detected " << r.stats.frames_detected << " failed "
                                  << r.stats.frames_failed;
  EXPECT_NEAR(r.stats.cfo, ch.cfo, 1e-3);
  EXPECT_NEAR(r.stats.esn0_db, ch.esn0_db, 1.0);
}

TEST(Receiver, EightPskNormalPilots) {
  Channel ch;
  ch.esn0_db = 9.0F;
  ch.cfo = -0.004F;
  std::vector<TxFrame> sent;
  const auto iq = transmit({{mc("8PSK 3/5", FrameSize::kNormal), true}}, 7, 2, ch, sent);
  const auto r = receive(iq);
  EXPECT_GE(matched(r, sent), 5) << "detected " << r.stats.frames_detected << " failed "
                                 << r.stats.frames_failed;
}

TEST(Receiver, AcmMixWithDummyFrames) {
  Channel ch;
  ch.esn0_db = 16.0F;
  ch.cfo = 0.002F;
  std::vector<TxFrame> sent;
  const auto iq = transmit({{mc("QPSK 3/4"), true},
                            {mc("8PSK 2/3"), false},
                            {mc("16APSK 3/4"), true},
                            {mc("32APSK 4/5"), true}},
                           16, 2, ch, sent, true);
  const auto r = receive(iq);
  EXPECT_GE(matched(r, sent), 14) << "detected " << r.stats.frames_detected << " failed "
                                  << r.stats.frames_failed;
  EXPECT_GT(r.stats.dummy_frames, 0U);
}

TEST(Receiver, S2xApskModcods) {
  Channel ch;
  ch.esn0_db = 18.0F;
  ch.cfo = -0.003F;
  std::vector<TxFrame> sent;
  std::vector<std::pair<const ModCod*, bool>> plan;
  for (const ModCod& m : modcods()) {
    if (m.supported && m.s2x && m.frame == FrameSize::kShort && m.bits_per_symbol >= 3) {
      plan.emplace_back(&m, true);
    }
  }
  ASSERT_FALSE(plan.empty());
  const auto iq = transmit(plan, static_cast<int>(plan.size()) + 1, 2, ch, sent);
  const auto r = receive(iq);
  EXPECT_GE(matched(r, sent), static_cast<int>(plan.size()) - 1)
      << "detected " << r.stats.frames_detected << " failed " << r.stats.frames_failed;
}

TEST(Receiver, ApskWithoutPilots) {
  Channel ch;
  ch.esn0_db = 14.0F;
  ch.cfo = 0.001F;
  ch.delay = 0.5;
  std::vector<TxFrame> sent;
  const auto iq = transmit({{mc("16APSK 3/4"), false}}, 12, 2, ch, sent);
  const auto r = receive(iq);
  EXPECT_GE(matched(r, sent), 8) << "detected " << r.stats.frames_detected << " failed "
                                 << r.stats.frames_failed;
}

TEST(Receiver, ThreeSamplesPerSymbolWithClockOffset) {
  Channel ch;
  ch.esn0_db = 8.0F;
  ch.cfo = -0.005F;
  ch.ppm = 80.0;
  std::vector<TxFrame> sent;
  const auto iq = transmit({{mc("8PSK 2/3"), true}}, 12, 3, ch, sent);
  const auto r = receive(iq, {}, 3.0);
  EXPECT_GE(matched(r, sent), 8) << "detected " << r.stats.frames_detected << " failed "
                                 << r.stats.frames_failed;
  EXPECT_NEAR(r.stats.timing_offset, 80e-6, 60e-6);
}

TEST(Receiver, QpskQuarterNearThreshold) {
  Channel ch;
  ch.esn0_db = -1.5F;
  ch.cfo = 0.004F;
  ch.delay = 0.2;
  std::vector<TxFrame> sent;
  const auto iq = transmit({{mc("QPSK 1/4", FrameSize::kNormal), true}}, 8, 2, ch, sent);
  const auto r = receive(iq);
  // Acquisition at this SNR can take two frames.
  EXPECT_GE(matched(r, sent), 4) << "detected " << r.stats.frames_detected << " failed "
                                 << r.stats.frames_failed;
}

TEST(Receiver, NoSignalNoFrames) {
  std::mt19937 rng(5);
  std::normal_distribution<float> n(0.0F, 1.0F);
  std::vector<Complex> iq(400000);
  for (auto& x : iq) {
    x = {n(rng), n(rng)};
  }
  const auto r = receive(iq);
  EXPECT_TRUE(r.frames.empty());
  EXPECT_FALSE(r.stats.locked);
}

TEST(Receiver, SynchronousFecPathAndResetRecovers) {
  Channel ch;
  ch.esn0_db = 10.0F;
  std::vector<TxFrame> sent;
  const auto iq = transmit({{mc("QPSK 2/3"), true}}, 10, 2, ch, sent);
  ReceiverConfig cfg;
  cfg.fec_thread = false;
  cfg.fec_batch = 1;
  const auto r = receive(iq, cfg);
  EXPECT_GE(matched(r, sent), 8);

  // reset() returns to acquisition and the receiver locks again on the same stream.
  int frames = 0;
  Receiver rx(cfg, [&](const FrameResult&) { ++frames; });
  rx.process(std::span<const Complex>(iq).first(iq.size() / 2));
  rx.reset();
  EXPECT_FALSE(rx.stats().locked);
  rx.process(std::span<const Complex>(iq).subspan(iq.size() / 2));
  rx.flush();
  EXPECT_GE(frames, 5);
}

TEST(Receiver, LeadingSilenceAndLevelJumpDoNotBreakTiming) {
  // Regression: zero samples drove the AGC gain to 1e10 and the timing step out of range.
  Channel ch;
  ch.esn0_db = 12.0F;
  std::vector<TxFrame> sent;
  auto iq = transmit({{mc("QPSK 1/2"), true}}, 10, 2, ch, sent);
  std::vector<Complex> input(16384, Complex{});             // silence
  input.insert(input.end(), 4096, Complex{1e-6F, -1e-6F});  // 120 dB below the signal
  input.insert(input.end(), iq.begin(), iq.end());
  const auto r = receive(input);
  EXPECT_GE(matched(r, sent), 7) << "detected " << r.stats.frames_detected;
}

TEST(Receiver, NonFiniteSamplesAreScrubbed) {
  // Regression: one NaN froze the timing loop and the matched-filter buffer grew forever.
  Channel ch;
  ch.esn0_db = 12.0F;
  std::vector<TxFrame> sent;
  auto iq = transmit({{mc("QPSK 1/2"), true}}, 12, 2, ch, sent);
  iq[30000] = Complex{std::numeric_limits<float>::quiet_NaN(), 0.0F};
  iq[30001] = Complex{std::numeric_limits<float>::infinity(), 1.0F};
  const auto r = receive(iq);
  EXPECT_EQ(r.stats.nonfinite_samples, 2U);
  EXPECT_GE(matched(r, sent), 8) << "detected " << r.stats.frames_detected;
  EXPECT_GT(r.stats.symbols, iq.size() / 2 - 100);  // symbols kept flowing
}

/// @file
/// @brief DVB-S2/S2X demodulator: complex baseband IQ -> soft FECFRAMEs (LLRs), no FEC and no
///        threads. Combine with FecCodec (or use Receiver) to get BBFRAMEs.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

#include "dvbs2rx/modcod.hpp"

namespace dvbs2rx {

using Complex = std::complex<float>;

/// Demodulator settings.
struct DemodConfig {
  double samples_per_symbol = 2.0;  ///< input sample rate / symbol rate (>= 1.5, may be fractional)
  double rolloff = 0.20;            ///< transmit roll-off (matched filter), 0.05 .. 0.5
  int rrc_span_symbols = 12;        ///< matched filter length in symbols
  int gold_n = 0;                   ///< PL scrambling code number (0 .. 262141)
  float timing_loop_bandwidth = 0.002F;  ///< Gardner loop Bn*T
  float sync_threshold = 0.40F;          ///< differential header metric that triggers a header test
  float max_cfo = 0.15F;  ///< |carrier offset| accepted at acquisition, cycles/symbol
};

/// One demodulated PL frame of a supported MODCOD (dummy and unsupported frames are only
/// counted).
struct SoftFrame {
  std::uint64_t frame_number = 0;  ///< PL frames detected since start (dummy frames included)
  std::uint8_t pls = 0;            ///< PLS code (MODCOD, frame size, pilots)
  const ModCod* modcod = nullptr;  ///< never null
  bool pilots = false;             ///< pilot blocks present
  float esn0_db = 0.0F;            ///< Es/N0 estimate
  float cfo = 0.0F;                ///< carrier offset, cycles per symbol
  std::uint64_t end_symbol = 0;    ///< symbol index just after the frame
  /// nldpc LLRs (log P(0)/P(1)) in transmission order (still interleaved): the input of
  /// FecCodec::decode(). Valid only during the callback.
  std::span<const float> llr;
};

/// Demodulator counters and estimates.
struct DemodStats {
  bool locked = false;                   ///< frame synchronisation established
  std::uint64_t samples = 0;             ///< input samples consumed
  std::uint64_t symbols = 0;             ///< symbols out of the timing loop
  std::uint64_t frames_detected = 0;     ///< PL headers decoded
  std::uint64_t dummy_frames = 0;        ///< dummy PL frames
  std::uint64_t unsupported_frames = 0;  ///< MODCODs this library does not decode
  std::uint64_t sync_losses = 0;         ///< tracking -> search transitions
  std::uint64_t nonfinite_samples = 0;   ///< NaN/Inf input samples replaced by zero
  std::uint8_t last_pls = 0;             ///< PLS code of the last frame
  float esn0_db = 0.0F;                  ///< last Es/N0 estimate
  float cfo = 0.0F;                      ///< carrier offset, cycles per symbol
  float timing_offset = 0.0F;            ///< symbol clock offset, relative (1e-4 = 100 ppm)
};

/// Streaming demodulator: matched filter, Gardner timing recovery, PL frame synchronisation
/// (differential SOF/PLSC detection, GLRT header decision), carrier recovery (header and
/// pilot aided with pilot-lobe resolution; decision-directed without pilots), PL
/// descrambling, Es/N0 estimation and max-log demapping.
///
/// Thread safety: not thread-safe; use from one thread. Never creates threads. Buffers are
/// reused: steady-state processing does not allocate.
class Demodulator {
 public:
  /// Called once per demodulated frame, from process().
  using SoftFrameCallback = std::function<void(const SoftFrame&)>;

  /// @param config Settings. @param on_frame Receives the frames.
  /// Throws std::invalid_argument on bad settings.
  Demodulator(const DemodConfig& config, SoftFrameCallback on_frame);
  ~Demodulator();
  Demodulator(const Demodulator&) = delete;
  Demodulator& operator=(const Demodulator&) = delete;
  Demodulator(Demodulator&&) = delete;
  Demodulator& operator=(Demodulator&&) = delete;

  /// Processes a block of samples (any length).
  void process(std::span<const Complex> samples);
  /// Drops all signal state and returns to acquisition.
  void reset();

  /// @return Counters and estimates.
  const DemodStats& stats() const noexcept;
  /// @return Up to 2048 equalised data symbols of the last frame (for a constellation display).
  std::span<const Complex> constellation() const noexcept;
  /// @return The settings.
  const DemodConfig& config() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace dvbs2rx

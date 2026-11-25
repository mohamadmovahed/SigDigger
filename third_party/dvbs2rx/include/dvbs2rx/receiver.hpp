/// @file
/// @brief DVB-S2/S2X receiver: complex baseband IQ -> BBFRAMEs.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>

#include "dvbs2rx/bbframe.hpp"
#include "dvbs2rx/demodulator.hpp"
#include "dvbs2rx/fec.hpp"
#include "dvbs2rx/modcod.hpp"

namespace dvbs2rx {

/// Receiver settings: the demodulator's plus the FEC stage's.
struct ReceiverConfig : DemodConfig {
  LdpcSettings ldpc{};                       ///< LDPC decoder settings
  std::size_t fec_batch = 0;                 ///< frames per LDPC call; 0 = FecCodec::batchSize()
  std::size_t max_latency_symbols = 400000;  ///< decode a partial batch once it is this old
  bool deliver_failed_frames = false;        ///< also call back frames whose FEC failed
  bool fec_thread = true;       ///< decode LDPC/BCH on a worker thread (overlaps demodulation)
  bool block_when_busy = true;  ///< FEC queue full: wait (replay) instead of dropping frames (live)
};

/// One decoded BBFRAME and the state of the PL frame that carried it.
struct FrameResult {
  std::uint64_t frame_number = 0;         ///< count of PL frames detected since start
  std::uint8_t pls = 0;                   ///< PLS code (MODCOD, frame size, pilots)
  const ModCod* modcod = nullptr;         ///< never null
  bool pilots = false;                    ///< pilot blocks present
  float esn0_db = 0.0F;                   ///< Es/N0 estimate
  float cfo = 0.0F;                       ///< carrier offset, cycles per symbol
  FecResult fec;                          ///< LDPC/BCH outcome
  std::optional<BbHeader> header;         ///< BBHEADER, empty when its CRC-8 fails
  std::span<const std::uint8_t> bbframe;  ///< Kbch/8 bytes, BB-descrambled, header first
};

/// Demodulator counters plus FEC counters.
struct ReceiverStats : DemodStats {
  std::uint64_t frames_ok = 0;          ///< FEC succeeded (BCH ok)
  std::uint64_t frames_failed = 0;      ///< FEC failed
  std::uint64_t header_crc_errors = 0;  ///< BBHEADER CRC-8 mismatch after a good FEC
  std::uint64_t frames_dropped = 0;     ///< frames dropped because the FEC queue was full
  float ldpc_iterations = 0.0F;         ///< mean LDPC iterations of the last batch
};

/// Streaming DVB-S2/S2X receiver (Demodulator + FecCodec). Push IQ with process(); decoded
/// BBFRAMEs are delivered to the callback in transmission order.
///
/// Threads: with ReceiverConfig::fec_thread (default) LDPC/BCH run on an internal FEC thread
/// fed through a lock-free ring, and the callback runs on that thread; otherwise everything,
/// the callback included, runs inside process()/flush(). The LDPC decoder has its own worker
/// pool (LdpcSettings::threads).
///
/// Thread safety: process(), flush() and reset() from one thread; stats() and constellation()
/// from the same thread. Buffers are reused, so steady-state processing does not allocate,
/// except when a MODCOD is seen for the first time (its LDPC matrix is built then).
class Receiver {
 public:
  /// Callback per BBFRAME; the spans are valid only during the call.
  using FrameCallback = std::function<void(const FrameResult&)>;

  /// @param config Settings. @param on_frame Receives decoded frames.
  /// Throws std::invalid_argument on bad settings.
  Receiver(const ReceiverConfig& config, FrameCallback on_frame);
  ~Receiver();
  Receiver(const Receiver&) = delete;
  Receiver& operator=(const Receiver&) = delete;
  Receiver(Receiver&&) = delete;
  Receiver& operator=(Receiver&&) = delete;

  /// Processes a block of samples (any length).
  void process(std::span<const Complex> samples);
  /// Decodes frames still waiting for a full LDPC batch and waits until all decoded frames
  /// have been delivered.
  void flush();
  /// Drops all state and returns to acquisition.
  void reset();

  /// @return A snapshot of the counters and estimates.
  ReceiverStats stats() const;
  /// @return Up to 2048 equalised data symbols of the last frame (for a constellation display).
  std::span<const Complex> constellation() const noexcept;
  /// @return The settings.
  const ReceiverConfig& config() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace dvbs2rx

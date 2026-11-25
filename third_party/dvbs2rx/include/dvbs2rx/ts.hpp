/// @file
/// @brief MPEG transport stream recovery from DVB-S2/S2X BBFRAME data fields (mode adaptation
///        of EN 302 307-1 clause 5.1, normal and high efficiency mode).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "dvbs2rx/bbframe.hpp"

namespace dvbs2rx {

/// Counters of a TsDeframer.
struct TsDeframerStats {
  std::uint64_t packets = 0;         ///< TS packets delivered (null packets re-inserted included)
  std::uint64_t null_packets = 0;    ///< null packets re-inserted (null-packet deletion)
  std::uint64_t crc_errors = 0;      ///< normal mode: user packet CRC-8 mismatches
  std::uint64_t resyncs = 0;         ///< partial packets dropped (lost frame, bad SYNCD)
  std::uint64_t skipped_frames = 0;  ///< frames of another stream type or with a bad header
};

/// Reassembles 188-byte TS packets from the data fields of consecutive BBFRAMEs of one
/// stream (one ISI). Packets that straddle BBFRAMEs are joined; the sync byte (replaced by a
/// CRC-8 in normal mode, removed in high efficiency mode) is restored to 0x47; ISSY fields are
/// dropped; deleted null packets are re-inserted.
///
/// Thread safety: not thread-safe; use from one thread. Allocates only at construction.
class TsDeframer {
 public:
  /// Receives one packet; the span is valid only during the call.
  using PacketCallback = std::function<void(std::span<const std::uint8_t, 188>)>;

  /// @param on_packet Receives the packets in order.
  explicit TsDeframer(PacketCallback on_packet);

  /// Feeds one BBFRAME.
  /// @param header Its decoded header. @param data_field The bytes after the header
  ///        (at least header.dfl / 8). @param continuous false when frames of this stream
  ///        were lost since the previous call (drops the partial packet).
  void push(const BbHeader& header, std::span<const std::uint8_t> data_field, bool continuous);
  /// Drops the partial packet.
  void reset() noexcept;
  /// @return The counters.
  const TsDeframerStats& stats() const noexcept { return stats_; }

 private:
  void emitPacket(const BbHeader& header);

  PacketCallback on_packet_;
  std::vector<std::uint8_t> up_;  // current user packet (as transmitted)
  std::size_t up_len_ = 0;        // its expected length
  bool have_prev_crc_ = false;    // normal mode: CRC-8 of the previous packet known
  std::uint8_t prev_crc_ = 0;
  bool synced_ = false;
  std::array<std::uint8_t, 188> out_{};
  TsDeframerStats stats_;
};

}  // namespace dvbs2rx

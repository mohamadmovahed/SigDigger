#include "dvbs2rx/ts.hpp"

#include <algorithm>

namespace dvbs2rx {

namespace {
constexpr std::size_t kTsPacket = 188;
}

TsDeframer::TsDeframer(PacketCallback on_packet) : on_packet_(std::move(on_packet)) {
  up_.reserve(kTsPacket + 4);
}

void TsDeframer::reset() noexcept {
  up_.clear();
  synced_ = false;
  have_prev_crc_ = false;
}

void TsDeframer::emitPacket(const BbHeader& h) {
  // up_ layout: [sync/CRC (normal mode only)] 187 payload bytes [ISSY 2/3] [DNP 1].
  const std::size_t sync = h.hem ? 0 : 1;
  const std::span<const std::uint8_t> payload(up_.data() + sync, kTsPacket - 1);
  if (!h.hem) {
    if (have_prev_crc_ && up_[0] != prev_crc_) {
      ++stats_.crc_errors;
    }
    prev_crc_ = crc8(payload);
    have_prev_crc_ = true;
  }
  if (h.npd) {
    // DNP: null packets deleted before this one; re-insert them first.
    const std::uint8_t dnp = up_.back();
    out_.fill(0xFF);
    out_[0] = 0x47;
    out_[1] = 0x1F;
    out_[2] = 0xFF;
    out_[3] = 0x10;
    for (std::uint8_t i = 0; i < dnp; ++i) {
      ++stats_.null_packets;
      ++stats_.packets;
      if (on_packet_) {
        on_packet_(out_);
      }
    }
  }
  out_[0] = 0x47;
  std::copy(payload.begin(), payload.end(), out_.begin() + 1);
  ++stats_.packets;
  if (on_packet_) {
    on_packet_(out_);
  }
}

void TsDeframer::push(const BbHeader& h, std::span<const std::uint8_t> field, bool continuous) {
  if (h.stream != StreamType::kTransport) {
    ++stats_.skipped_frames;
    return;
  }
  // Transmitted user packet length: 188 (normal) or 187 (HEM), + ISSY, + DNP.
  std::size_t len = h.hem ? kTsPacket - 1 : kTsPacket;
  if (h.issyi) {
    len += h.hem ? 0
                 : 2;  // NM: short ISSY after each packet (long ISSY not supported); HEM: in header
  }
  if (h.npd) {
    len += 1;
  }
  const std::size_t dfl = std::min<std::size_t>(h.dfl / 8U, field.size());
  field = field.first(dfl);
  if (!continuous || len != up_len_) {
    if (!up_.empty()) {
      ++stats_.resyncs;
    }
    up_.clear();
    synced_ = false;
    have_prev_crc_ = false;
  }
  up_len_ = len;
  std::size_t pos = 0;
  const bool no_start = h.syncd == 0xFFFFU;  // no packet starts in this field
  const std::size_t first = no_start ? dfl : std::min<std::size_t>(h.syncd / 8U, dfl);
  if (synced_) {
    // The bytes before SYNCD complete the packet carried over from the previous frame.
    if (up_.empty() && first == 0) {
      // The previous field ended on a packet boundary: nothing to complete.
    } else if (up_.size() + first != len && !no_start) {
      ++stats_.resyncs;  // inconsistent: drop the partial packet
      up_.clear();
    } else {
      const std::size_t take = std::min(first, len - up_.size());
      up_.insert(up_.end(), field.begin(), field.begin() + static_cast<std::ptrdiff_t>(take));
      if (up_.size() == len) {
        emitPacket(h);
        up_.clear();
      }
    }
  }
  if (no_start) {
    return;
  }
  pos = first;
  synced_ = true;
  while (pos < dfl) {
    const std::size_t take = std::min(len - up_.size(), dfl - pos);
    up_.insert(up_.end(), field.begin() + static_cast<std::ptrdiff_t>(pos),
               field.begin() + static_cast<std::ptrdiff_t>(pos + take));
    pos += take;
    if (up_.size() == len) {
      emitPacket(h);
      up_.clear();
    }
  }
}

}  // namespace dvbs2rx

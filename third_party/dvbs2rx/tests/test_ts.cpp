#include <gtest/gtest.h>

#include <random>
#include <vector>

#include "dvbs2rx/ts.hpp"

using namespace dvbs2rx;

namespace {

using Packet = std::array<std::uint8_t, 188>;

std::vector<Packet> makePackets(int n, std::uint32_t seed) {
  std::mt19937 rng(seed);
  std::vector<Packet> out(static_cast<std::size_t>(n));
  for (auto& p : out) {
    for (auto& b : p) {
      b = static_cast<std::uint8_t>(rng());
    }
    p[0] = 0x47;
    p[1] &= 0x1F;  // never the null PID by accident
  }
  return out;
}

struct Field {
  BbHeader header;
  std::vector<std::uint8_t> data;
};

/// Minimal mode adaptation: user packets (NM: CRC-8 of the previous packet in the sync byte;
/// HEM: sync byte removed; optional DNP byte) cut into data fields of @p field_bytes.
std::vector<Field> adapt(const std::vector<Packet>& packets, std::size_t field_bytes, bool hem,
                         bool npd, const std::vector<int>& deleted_nulls = {}) {
  std::vector<std::uint8_t> stream;
  std::vector<std::size_t> starts;
  std::uint8_t prev_crc = 0;
  for (std::size_t i = 0; i < packets.size(); ++i) {
    starts.push_back(stream.size());
    if (!hem) {
      stream.push_back(prev_crc);
    }
    stream.insert(stream.end(), packets[i].begin() + 1, packets[i].end());
    prev_crc = crc8(std::span<const std::uint8_t>(packets[i].data() + 1, 187));
    if (npd) {
      stream.push_back(static_cast<std::uint8_t>(i < deleted_nulls.size() ? deleted_nulls[i] : 0));
    }
  }
  std::vector<Field> out;
  for (std::size_t off = 0; off < stream.size(); off += field_bytes) {
    Field f;
    const std::size_t n = std::min(field_bytes, stream.size() - off);
    f.data.assign(stream.begin() + static_cast<std::ptrdiff_t>(off),
                  stream.begin() + static_cast<std::ptrdiff_t>(off + n));
    f.header.hem = hem;
    f.header.npd = npd;
    f.header.dfl = static_cast<std::uint16_t>(n * 8);
    f.header.syncd = 0xFFFF;
    for (const std::size_t s : starts) {
      if (s >= off && s < off + n) {
        f.header.syncd = static_cast<std::uint16_t>((s - off) * 8);
        break;
      }
    }
    out.push_back(std::move(f));
  }
  return out;
}

std::vector<Packet> run(const std::vector<Field>& fields, TsDeframer* keep = nullptr,
                        int lose = -1) {
  std::vector<Packet> got;
  TsDeframer d([&](std::span<const std::uint8_t, 188> p) {
    Packet q;
    std::copy(p.begin(), p.end(), q.begin());
    got.push_back(q);
  });
  for (std::size_t i = 0; i < fields.size(); ++i) {
    if (static_cast<int>(i) == lose) {
      continue;
    }
    d.push(fields[i].header, fields[i].data, static_cast<int>(i) != lose + 1 || lose < 0);
  }
  if (keep != nullptr) {
    *keep = d;
  }
  return got;
}

}  // namespace

TEST(TsDeframer, NormalModeAcrossFrames) {
  const auto packets = makePackets(200, 1);
  for (const std::size_t field : {7000U, 188U, 1000U, 5U * 188U}) {
    TsDeframer d(nullptr);
    const auto got = run(adapt(packets, field, false, false), &d);
    ASSERT_EQ(got.size(), packets.size()) << field;
    EXPECT_EQ(got, packets) << field;
    EXPECT_EQ(d.stats().crc_errors, 0U);
    EXPECT_EQ(d.stats().resyncs, 0U) << field;
  }
}

TEST(TsDeframer, HighEfficiencyMode) {
  const auto packets = makePackets(100, 2);
  const auto got = run(adapt(packets, 3001, true, false));
  EXPECT_EQ(got, packets);
}

TEST(TsDeframer, NullPacketDeletionReinsertsNulls) {
  const auto packets = makePackets(20, 3);
  std::vector<int> dnp(20, 0);
  dnp[5] = 2;
  dnp[11] = 1;
  const auto got = run(adapt(packets, 2000, false, true, dnp));
  ASSERT_EQ(got.size(), 23U);
  EXPECT_EQ(got[5][1] & 0x1F, 0x1F);  // nulls come before packet 5
  EXPECT_EQ(got[6][2], 0xFF);
  EXPECT_EQ(got[7], packets[5]);
}

TEST(TsDeframer, LostFrameDropsOnlyBrokenPackets) {
  const auto packets = makePackets(200, 4);
  const auto fields = adapt(packets, 4000, false, false);
  const auto got = run(fields, nullptr, 3);
  // Every delivered packet is intact and in order; about 4000/188 packets are lost.
  EXPECT_LT(got.size(), packets.size());
  EXPECT_GT(got.size(), packets.size() - 25);
  std::size_t j = 0;
  for (const auto& p : got) {
    while (j < packets.size() && packets[j] != p) {
      ++j;
    }
    ASSERT_LT(j, packets.size()) << "corrupted packet delivered";
  }
}

TEST(TsDeframer, IgnoresNonTsStreams) {
  BbHeader h;
  h.stream = StreamType::kGenericContinuous;
  h.dfl = 800;
  std::vector<std::uint8_t> field(100, 0x47);
  int n = 0;
  TsDeframer d([&](std::span<const std::uint8_t, 188>) { ++n; });
  d.push(h, field, true);
  EXPECT_EQ(n, 0);
  EXPECT_EQ(d.stats().skipped_frames, 1U);
}

TEST(BbFrame, HemCrcModeIsDetected) {
  BbHeader h;
  h.hem = true;
  h.dfl = 1234;
  const auto b = h.encode();
  const auto d = BbHeader::decode(b);
  ASSERT_TRUE(d.has_value());
  EXPECT_TRUE(d.has_value() && d->hem);
  h.hem = false;
  const auto nm = BbHeader::decode(h.encode());
  EXPECT_TRUE(nm.has_value() && !nm->hem);
}

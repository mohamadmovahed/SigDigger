// SPDX-License-Identifier: GPL-3.0-or-later
// End-to-end test of the DVB-S2 / S2X Receiver tool: a transport stream is sent with the reference modulator of
// dvbs2rx (high-efficiency mode, RRC shaping, carrier offset, noise) and must come out of the tool bit-exactly.
#include "Dvbs2Gen.h"
#include "tools/BuiltinTools.h"

#include <dvbs2rx/bbframe.hpp>
#include <dvbs2rx/fec.hpp>
#include <dvbs2rx/modcod.hpp>
#include <dvbs2rx/modulator.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>

using namespace sd;
using Catch::Approx;

namespace {

using sd::test::Packet;
using sd::test::Sent;
using sd::test::transmit;

struct Registry : ToolSink {
    std::vector<std::unique_ptr<ITool>> tools;
    void add(std::unique_ptr<ITool> t) override { tools.push_back(std::move(t)); }
};

struct Received {
    std::string report;
    BitBuffer bits;
    std::vector<Packet> packets; ///< from the .ts file
    std::uint64_t symbols = 0;
    std::map<std::string, double> measurements;
};

Received receive(const std::vector<cf>& iq, double fs, double rs, double carrier, int rolloffIndex, int bitsMode = 0) {
    Registry reg;
    registerBuiltinTools(reg);
    const ITool* tool = nullptr;
    for (const auto& t : reg.tools) {
        if (t->info().id == "demod.dvbs2") tool = t.get();
    }
    REQUIRE(tool);
    // A file of its own: ctest runs test cases in parallel processes.
    const std::string ts =
        (std::filesystem::temp_directory_path() / ("sd_dvbs2_test_" + std::to_string(std::random_device{}()) + ".ts")).string();
    std::filesystem::remove(ts);
    ParamValues v;
    v.setReal("rate", rs);
    v.setReal("carrier", carrier);
    v.set("rolloff", rolloffIndex);
    v.set("gold", 0);
    v.set("iterations", 50);
    v.set("int8", 0);
    v.set("bits", bitsMode);
    v.setText("ts", ts);
    MemorySignal src(iq);
    ToolInput in{src, {fs, 0.0, true}, 0, iq.size(), false, 0.0, 0.0, {}};
    REQUIRE(tool->validate(v, in).empty());
    SignalWriter w;
    ToolOutput out{w, in.info, {}, {}, {}, 0, {}, {}, {}};
    JobControl control;
    tool->run(in, v, out, control);
    Received r;
    r.report = out.report;
    if (std::getenv("SD_PRINT_REPORT")) std::printf("%s\n", out.report.c_str());
    r.bits = out.bits;
    r.measurements = out.measurements;
    r.symbols = w.finish("symbols")->sampleCount();
    std::ifstream f(ts, std::ios::binary);
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    for (std::size_t i = 0; i + 188 <= bytes.size(); i += 188) {
        Packet p;
        std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(i), 188, p.begin());
        r.packets.push_back(p);
    }
    f.close();
    std::filesystem::remove(ts);
    return r;
}

/// The received packets are a run of consecutive sent packets; returns how many.
std::size_t matchedRun(const std::vector<Packet>& sent, const std::vector<Packet>& got) {
    if (got.empty()) return 0;
    const auto it = std::find(sent.begin(), sent.end(), got.front());
    if (it == sent.end()) return 0;
    std::size_t n = 0;
    for (auto s = it; s != sent.end() && n < got.size() && *s == got[n]; ++s) ++n;
    return n == got.size() ? n : 0;
}

} // namespace

TEST_CASE("DVB-S2 receiver: QPSK 1/2 short frames to a bit-exact transport stream") {
    const double rs = 1e6;
    const Sent s = transmit("QPSK 1/2", dvbs2rx::FrameSize::kShort, false, 40, 4, 0.20, 0.003, 8.0);
    const Received r = receive(s.iq, 4 * rs, rs, 0.0, 2);
    INFO(r.report);
    CHECK(r.report.find("QPSK 1/2") != std::string::npos);
    CHECK(r.report.find("0 FEC failures") != std::string::npos);
    // Nearly all packets, in order and bit-exact (the first frame can be missed while acquiring).
    REQUIRE(r.packets.size() > s.packets.size() * 8 / 10);
    CHECK(matchedRun(s.packets, r.packets) == r.packets.size());
    // The same packets as bits for BitDigger.
    REQUIRE(r.bits.size() == r.packets.size() * 188 * 8);
    for (std::size_t i = 0; i < 188 * 8; ++i) CHECK(r.bits.bit(i) == ((r.packets[0][i / 8] >> (7 - i % 8)) & 1));
    CHECK(r.symbols > 10000);
    // The carrier found by the receiver: 0.003 cycles/sample at 4 MS/s = 12 kHz.
    CHECK(r.measurements.at("carrier") == Approx(12e3).margin(300));
}

TEST_CASE("DVB-S2 receiver: 16APSK 3/4 with pilots, oversampled input and a given carrier offset") {
    const double rs = 500e3;
    // 10 samples per symbol (resampled inside the tool), carrier at +150 kHz given to the tool.
    const Sent s = transmit("16APSK 3/4", dvbs2rx::FrameSize::kShort, true, 30, 10, 0.20, 150e3 / 5e6, 16.0);
    const Received r = receive(s.iq, 5e6, rs, 150e3, 2, 1);
    INFO(r.report);
    CHECK(r.report.find("16APSK 3/4, pilots") != std::string::npos);
    REQUIRE(r.packets.size() > s.packets.size() * 7 / 10);
    CHECK(matchedRun(s.packets, r.packets) == r.packets.size());
    // Bits = BBFRAME data fields: a whole number of bytes per frame, at least what the packets carry.
    CHECK(r.bits.size() % 8 == 0);
    CHECK(r.bits.size() >= r.packets.size() * 187 * 8);
}

TEST_CASE("DVB-S2 receiver: noise only finds nothing") {
    std::vector<cf> x(200000);
    std::mt19937 rng(3);
    std::normal_distribution<float> n(0.0f, 0.5f);
    for (cf& v : x) v = cf(n(rng), n(rng));
    const Received r = receive(x, 2e6, 1e6, 0.0, 2);
    CHECK(r.report.find("No frame found") != std::string::npos);
    CHECK(r.packets.empty());
    CHECK(r.bits.empty());
}

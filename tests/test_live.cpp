// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/SignalFile.h"
#include "dsp/Fft.h"
#include "sdr/LiveCapture.h"
#include "sdr/SdrDevice.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <functional>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <thread>

using namespace sd;

namespace {

bool waitFor(const std::function<bool()>& done, int timeoutMs = 10000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!done()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

std::unique_ptr<SdrDevice> simulated(double rate, double freq, bool realTime = false) {
    auto backend = makeSimulatedBackend(realTime);
    std::string error;
    auto dev = backend->open("", &error);
    REQUIRE(dev);
    SdrSettings s;
    s.sampleRate = rate;
    s.centerFrequency = freq;
    REQUIRE(dev->configure(s, &error));
    return dev;
}

} // namespace

TEST_CASE("the live signal keeps the newest samples at fixed positions", "[live]") {
    LiveSignal sig(100, "ring");
    std::vector<cf> x(250);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = cf(static_cast<float>(i), 0.0f);
    sig.append(x.data(), 30);
    CHECK(sig.sampleCount() == 30);
    CHECK(sig.firstKept() == 0);
    sig.append(x.data() + 30, 90); // wraps
    CHECK(sig.sampleCount() == 120);
    CHECK(sig.firstKept() == 20);
    cf out[40];
    CHECK(sig.read(0, out, 40) == 40);
    CHECK(out[0] == cf(0.0f, 0.0f)); // dropped
    CHECK(out[19] == cf(0.0f, 0.0f));
    CHECK(out[20] == cf(20.0f, 0.0f));
    CHECK(out[39] == cf(39.0f, 0.0f));
    CHECK(sig.read(110, out, 40) == 10); // only up to the newest sample
    CHECK(out[9] == cf(119.0f, 0.0f));
    sig.append(x.data() + 120, 130); // more than the capacity at once
    CHECK(sig.sampleCount() == 250);
    CHECK(sig.read(150, out, 1) == 1);
    CHECK(out[0] == cf(150.0f, 0.0f));
    CHECK(sig.read(149, out, 1) == 1);
    CHECK(out[0] == cf(0.0f, 0.0f));
}

TEST_CASE("the live signal can be read while it is written", "[live]") {
    LiveSignal sig(4096, "ring");
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        std::vector<cf> block(333);
        std::uint64_t n = 0;
        while (!stop) {
            for (auto& v : block) v = cf(static_cast<float>(n++ % 1000000), 1.0f);
            sig.append(block.data(), block.size());
        }
    });
    bool consistent = true;
    std::vector<cf> out(1000);
    for (int i = 0; i < 2000 && consistent; ++i) {
        const std::uint64_t end = sig.sampleCount();
        if (end < 1000) continue;
        const std::uint64_t pos = end - 1000;
        sig.read(pos, out.data(), out.size());
        for (std::size_t k = 0; k < out.size(); ++k) {
            // Either the right value or zero (overwritten meanwhile), never another sample's value.
            if (out[k] != cf{} && out[k].real() != static_cast<float>((pos + k) % 1000000)) consistent = false;
        }
    }
    stop = true;
    writer.join();
    CHECK(consistent);
}

TEST_CASE("a live capture receives, tunes and records to SigMF", "[live]") {
    LiveCapture cap(simulated(1e6, 100e6), 1 << 20, "live");
    std::string error;
    REQUIRE(cap.start(&error));
    CHECK(cap.running());
    CHECK(cap.info().sampleRate == 1e6);
    REQUIRE(waitFor([&] { return cap.signal()->sampleCount() > 300000; }));

    // The simulated 100 MHz carrier is at 0 Hz: the strongest FFT bin.
    {
        std::vector<cf> x(4096);
        cap.signal()->read(cap.signal()->sampleCount() - 8192, x.data(), x.size());
        Fft fft(x.size());
        std::vector<cf> spectrum(x.size());
        fft.forward(x.data(), spectrum.data());
        x = spectrum;
        std::size_t peak = 0;
        for (std::size_t i = 1; i < x.size(); ++i) {
            if (std::abs(x[i]) > std::abs(x[peak])) peak = i;
        }
        CHECK(peak == 0);
    }
    REQUIRE(cap.tune(100.1e6, &error));
    CHECK(cap.info().centerFrequency == 100.1e6);

    const auto dir = std::filesystem::temp_directory_path() / "sigdigger_live_test";
    std::filesystem::create_directories(dir);
    const std::string base = (dir / "rec").string();
    REQUIRE(cap.startRecording(base + ".sigmf-meta", &error));
    CHECK(cap.stats().recording);
    const std::uint64_t from = cap.stats().samples;
    REQUIRE(waitFor([&] { return cap.stats().recorded > 200000; }));
    const std::string meta = cap.stopRecording();
    CHECK(meta == base + ".sigmf-meta");
    CHECK_FALSE(cap.stats().recording);
    const std::uint64_t recorded = cap.stats().recorded;
    CHECK(std::filesystem::file_size(base + ".sigmf-data") == recorded * 8);

    SignalFile f;
    REQUIRE(probeSignalFile(meta, f, &error));
    CHECK(f.info.sampleRate == 1e6);
    CHECK(f.info.centerFrequency == 100.1e6);
    auto src = openSignalFile(f, &error);
    REQUIRE(src);
    CHECK(src->sampleCount() == recorded);
    // The recording starts where startRecording was called (give or take one block of the capture thread).
    cf a[16], b[16];
    src->read(0, a, 16);
    bool found = false;
    for (std::uint64_t p = from > 20000 ? from - 20000 : 0; p < from + 20000 && !found; ++p) {
        cap.signal()->read(p, b, 16);
        found = std::equal(a, a + 16, b);
    }
    CHECK(found);

    cap.stop();
    CHECK_FALSE(cap.running());
    std::filesystem::remove_all(dir);
}

TEST_CASE("the simulated receiver runs in real time", "[live]") {
    LiveCapture cap(simulated(250e3, 433.92e6, true), 1 << 20, "live");
    std::string error;
    REQUIRE(cap.start(&error));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    const auto n = static_cast<double>(cap.signal()->sampleCount());
    cap.stop();
    CHECK(n > 0.2 * 250e3);
    CHECK(n < 0.8 * 250e3);
}

TEST_CASE("hardware backends are built in and fail cleanly without hardware", "[live]") {
    auto backends = makeSdrBackends();
    std::vector<std::string> names;
    for (const auto& b : backends) names.push_back(b->name());
    CHECK(names.back() == "Simulated");
    for (const auto& b : backends) {
        std::string error;
        if (b->name() == "SoapySDR") {
            CHECK_FALSE(b->open("driver=no_such_driver", &error));
            CHECK_FALSE(error.empty());
        } else if (b->name() == "IIO") {
            CHECK_FALSE(b->open("ip:127.0.0.1:1", &error));
            CHECK_FALSE(error.empty());
        }
    }
#ifdef SIGDIGGER_HAVE_SOAPY
    CHECK(std::find(names.begin(), names.end(), "SoapySDR") != names.end());
#endif
#ifdef SIGDIGGER_HAVE_IIO
    CHECK(std::find(names.begin(), names.end(), "IIO") != names.end());
#endif
}

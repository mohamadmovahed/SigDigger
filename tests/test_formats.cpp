// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Json.h"
#include "core/SampleFormat.h"
#include "core/SignalFile.h"
#include "core/SignalSource.h"
#include "core/Units.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace sd;
using Catch::Approx;

namespace {
std::string tempPath(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
}
} // namespace

TEST_CASE("sample formats round trip") {
    const std::vector<cf> in{cf(0.5f, -0.25f), cf(-1.0f, 0.75f), cf(0.0f, 0.1f)};
    for (const SampleFormat& f0 : standardFormats()) {
        for (bool be : {false, true}) {
            SampleFormat f = f0;
            f.bigEndian = be;
            std::vector<std::uint8_t> bytes(in.size() * f.sampleBytes());
            encodeSamples(in.data(), in.size(), f, bytes.data());
            std::vector<cf> out(in.size());
            convertSamples(bytes.data(), in.size(), f, out.data());
            const double tol = f.componentBytes() == 1 ? 0.01 : 1e-4;
            for (std::size_t i = 0; i < in.size(); ++i) {
                INFO(f.name());
                CHECK(out[i].real() == Approx(in[i].real()).margin(tol));
                if (f.complex) CHECK(out[i].imag() == Approx(in[i].imag()).margin(tol));
                else CHECK(out[i].imag() == 0.0f);
            }
            SampleFormat parsed;
            REQUIRE(SampleFormat::parse(f.name(), parsed));
            CHECK(parsed == SampleFormat{f.type, f.complex, f.componentBytes() > 1 && be, false});
        }
    }
}

TEST_CASE("format aliases and swap") {
    SampleFormat f;
    REQUIRE(SampleFormat::parse("cs16", f));
    CHECK(f.type == SampleType::I16);
    CHECK(f.complex);
    REQUIRE(SampleFormat::parse("cu8", f));
    CHECK(f.type == SampleType::U8);
    REQUIRE(SampleFormat::parse("ri8", f));
    CHECK(!f.complex);
    CHECK_FALSE(SampleFormat::parse("xyz", f));

    SampleFormat s{SampleType::F32, true, false, true};
    const cf v(1.0f, 2.0f);
    std::uint8_t b[8];
    encodeSamples(&v, 1, s, b);
    cf o;
    convertSamples(b, 1, SampleFormat{SampleType::F32, true}, &o);
    CHECK(o == cf(2.0f, 1.0f));
}

TEST_CASE("file name hints") {
    NameHints h = hintsFromName("gqrx_20240101_101010_433920000_2000000_fc.raw");
    CHECK(h.hasRate);
    CHECK(h.rate == 2000000.0);
    CHECK(h.frequency == 433920000.0);
    CHECK(h.hasFormat);
    h = hintsFromName("capture_433.92MHz_2.4Msps.cu8");
    CHECK(h.rate == Approx(2.4e6));
    CHECK(h.frequency == Approx(433.92e6));
    h = hintsFromName("/x/y/test_250ksps.cs16");
    CHECK(h.rate == Approx(250e3));
    CHECK_FALSE(h.hasFrequency);
    SampleFormat f;
    CHECK(formatFromExtension("a/b.cs8", f));
    CHECK(f.type == SampleType::I8);
    CHECK_FALSE(formatFromExtension("a/b.raw", f));
}

TEST_CASE("units") {
    double v = 0;
    REQUIRE(parseSI("2.4M", v));
    CHECK(v == Approx(2.4e6));
    REQUIRE(parseSI("433.92 MHz", v));
    CHECK(v == Approx(433.92e6));
    REQUIRE(parseSI("12 ms", v));
    CHECK(v == Approx(0.012));
    REQUIRE(parseSI("250k", v));
    CHECK(v == Approx(250e3));
    REQUIRE(parseSI("-1.5e3", v));
    CHECK(v == Approx(-1500));
    CHECK_FALSE(parseSI("abc", v));
    CHECK(formatFrequency(433.92e6) == "433.92 MHz");
    CHECK(formatRate(2.4e6) == "2.4 MS/s");
}

TEST_CASE("json parse and dump") {
    std::string err;
    const Json j = Json::parse(R"({"a": [1, 2.5, "x\né"], "b": {"c": true, "d": null}})", &err);
    REQUIRE(err.empty());
    CHECK(j["a"].array().size() == 3);
    CHECK(j["a"].array()[1].toNumber() == 2.5);
    CHECK(j["a"].array()[2].toString() == "x\n\xC3\xA9");
    CHECK(j["b"]["c"].toBool());
    CHECK(j["b"]["d"].isNull());
    const Json again = Json::parse(j.dump());
    CHECK(again.dump() == j.dump());
    CHECK(Json::parse("{bad", &err).isNull());
    CHECK_FALSE(err.empty());
}

TEST_CASE("SigMF export and probe") {
    std::vector<cf> s(1000);
    for (std::size_t i = 0; i < s.size(); ++i) s[i] = cf(static_cast<float>(i) / 1000.0f, -0.5f);
    MemorySignal src(s);
    SignalInfo info{48000.0, 433.92e6, true};
    std::vector<Annotation> anns{{100, 200, -1000.0, 1000.0, "burst", "test"}};
    const std::string base = tempPath("sd_test_sigmf");
    std::string err;
    REQUIRE(exportSignal(src, 50, 950, info, anns, base, ExportContainer::SigMF, SampleFormat{SampleType::I16, true},
                         nullptr, &err));
    SignalFile f;
    REQUIRE(probeSignalFile(base + ".sigmf-meta", f, &err));
    CHECK(f.container == Container::SigMF);
    CHECK(f.format.type == SampleType::I16);
    CHECK(f.info.sampleRate == 48000.0);
    CHECK(f.info.centerFrequency == Approx(433.92e6));
    REQUIRE(f.annotations.size() == 1);
    CHECK(f.annotations[0].start == 50);
    CHECK(f.annotations[0].length == 200);
    CHECK(f.annotations[0].freqLow == Approx(-1000.0));
    CHECK(f.annotations[0].label == "burst");
    auto sig = openSignalFile(f, &err);
    REQUIRE(sig);
    REQUIRE(sig->sampleCount() == 900);
    const auto v = sig->readVector(10, 1);
    CHECK(v[0].real() == Approx(0.06f).margin(1e-3));
    CHECK(v[0].imag() == Approx(-0.5f).margin(1e-3));
}

TEST_CASE("WAV export and probe") {
    std::vector<cf> s(500, cf(0.25f, -0.25f));
    MemorySignal src(s);
    SignalInfo info{96000.0, 7.1e6, true};
    const std::string path = tempPath("sd_test.wav");
    std::string err;
    REQUIRE(exportSignal(src, 0, 500, info, {}, path, ExportContainer::Wav, SampleFormat{SampleType::I16, true}, nullptr, &err));
    SignalFile f;
    REQUIRE(probeSignalFile(path, f, &err));
    CHECK(f.container == Container::Wav);
    CHECK(f.format.type == SampleType::I16);
    CHECK(f.format.complex);
    CHECK(f.info.sampleRate == 96000.0);
    CHECK(f.info.centerFrequency == 7.1e6);
    auto sig = openSignalFile(f, &err);
    REQUIRE(sig);
    CHECK(sig->sampleCount() == 500);
    CHECK(sig->readVector(499, 1)[0].real() == Approx(0.25f).margin(1e-3));
}

TEST_CASE("raw file probe and open") {
    const std::string path = tempPath("sd_test_1Msps.cu8");
    {
        std::ofstream f(path, std::ios::binary);
        for (int i = 0; i < 100; ++i) {
            const unsigned char iq[2] = {255, 0};
            f.write(reinterpret_cast<const char*>(iq), 2);
        }
    }
    SignalFile f;
    std::string err;
    REQUIRE(probeSignalFile(path, f, &err));
    CHECK(f.container == Container::Raw);
    CHECK(f.format.type == SampleType::U8);
    CHECK(f.rateGuessed);
    CHECK(f.info.sampleRate == Approx(1e6));
    auto sig = openSignalFile(f, &err);
    REQUIRE(sig);
    CHECK(sig->sampleCount() == 100);
    const cf v = sig->readVector(5, 1)[0];
    CHECK(v.real() == Approx(0.996f).margin(0.01));
    CHECK(v.imag() == Approx(-0.996f).margin(0.01));
}

TEST_CASE("signal writer spills to a temporary file") {
    SignalWriter w(64 * 1024); // small limit
    std::vector<cf> block(10000);
    for (int b = 0; b < 5; ++b) {
        for (std::size_t i = 0; i < block.size(); ++i) block[i] = cf(static_cast<float>(b), static_cast<float>(i));
        w.write(block);
    }
    auto s = w.finish("out");
    REQUIRE(s->sampleCount() == 50000);
    CHECK(s->readVector(30005, 1)[0] == cf(3.0f, 5.0f));
    CHECK(s->displayName() == "out");
}

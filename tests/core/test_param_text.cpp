#include "core/param_text.hpp"
#include "plugins/plugin_scanner.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdio>
#include <string>

using namespace baccan::core;
using Catch::Approx;

TEST_CASE("param_text_number understands units, percentages, pan and infinity", "[m23][paramtext]") {
    double v = 0.0;
    REQUIRE(param_text_number("3200 Hz", v));
    CHECK(v == Approx(3200.0));
    REQUIRE(param_text_number("1.2 kHz", v));
    CHECK(v == Approx(1200.0));
    REQUIRE(param_text_number("500 ms", v));
    CHECK(v == Approx(0.5));
    REQUIRE(param_text_number("0.5 s", v));
    CHECK(v == Approx(0.5));
    REQUIRE(param_text_number("-6.0 dB", v));
    CHECK(v == Approx(-6.0));
    REQUIRE(param_text_number("+4 ct", v));
    CHECK(v == Approx(4.0));
    REQUIRE(param_text_number("72 %", v));
    CHECK(v == Approx(72.0));
    REQUIRE(param_text_number("4.0:1", v));
    CHECK(v == Approx(4.0));
    REQUIRE(param_text_number("L30", v));
    CHECK(v == Approx(-30.0));
    REQUIRE(param_text_number("30 R", v));
    CHECK(v == Approx(30.0));
    REQUIRE(param_text_number("C", v));
    CHECK(v == Approx(0.0));
    REQUIRE(param_text_number("-inf dB", v));
    CHECK(v < -1000.0);
    REQUIRE(param_text_number("2,5 s", v));          // decimal comma
    CHECK(v == Approx(2.5));
    CHECK_FALSE(param_text_number("Saw", v));
    CHECK_FALSE(param_text_number("", v));
}

TEST_CASE("parse_param_text inverts a formatter (units, ranges, enums, switches)", "[m23][paramtext]") {
    // frequency with a unit switch: 20 Hz .. 20 kHz, exponential, shown in Hz below 1 kHz and kHz above
    const ParamFormatFn freq = [](float n, char* b, std::size_t s) {
        const double hz = 20.0 * std::pow(1000.0, static_cast<double>(n));
        if (hz < 1000.0) {
            std::snprintf(b, s, "%.0f Hz", hz);
        } else {
            std::snprintf(b, s, "%.2f kHz", hz / 1000.0);
        }
    };
    float n = 0.0F;
    REQUIRE(parse_param_text(freq, "440", n));
    char buf[64];
    freq(n, buf, sizeof buf);
    CHECK(std::string(buf) == "440 Hz");
    REQUIRE(parse_param_text(freq, "1.2 kHz", n));
    freq(n, buf, sizeof buf);
    CHECK(std::string(buf) == "1.20 kHz");
    REQUIRE(parse_param_text(freq, "1200 hz", n));   // typed in the other unit
    freq(n, buf, sizeof buf);
    CHECK(std::string(buf) == "1.20 kHz");
    REQUIRE(parse_param_text(freq, "99999", n));     // beyond the range: clamps to the maximum
    CHECK(n == Approx(1.0F));
    REQUIRE(parse_param_text(freq, "1", n));          // below the range: clamps to the minimum
    CHECK(n == Approx(0.0F));

    const ParamFormatFn db = [](float v, char* b, std::size_t s) {
        if (v <= 0.0F) {
            std::snprintf(b, s, "-inf dB");
        } else {
            std::snprintf(b, s, "%.1f dB", -60.0 + 66.0 * static_cast<double>(v));
        }
    };
    REQUIRE(parse_param_text(db, "-6", n));
    db(n, buf, sizeof buf);
    CHECK(std::string(buf) == "-6.0 dB");
    REQUIRE(parse_param_text(db, "-inf", n));
    CHECK(n == Approx(0.0F));

    const ParamFormatFn pan = [](float v, char* b, std::size_t s) {
        const int p = static_cast<int>(std::lround((static_cast<double>(v) * 2.0 - 1.0) * 100.0));
        if (p == 0) {
            std::snprintf(b, s, "C");
        } else {
            std::snprintf(b, s, "%c%d", p < 0 ? 'L' : 'R', std::abs(p));
        }
    };
    REQUIRE(parse_param_text(pan, "L30", n));
    pan(n, buf, sizeof buf);
    CHECK(std::string(buf) == "L30");
    REQUIRE(parse_param_text(pan, "r 100", n));
    pan(n, buf, sizeof buf);
    CHECK(std::string(buf) == "R100");
    REQUIRE(parse_param_text(pan, "c", n));
    CHECK(n == Approx(0.5F).margin(0.01F));

    const ParamFormatFn wave = [](float v, char* b, std::size_t s) {
        static const char* names[] = {"Sine", "Saw", "Square", "Triangle"};
        std::snprintf(b, s, "%s", names[std::min(3, static_cast<int>(v * 4.0F))]);
    };
    REQUIRE(parse_param_text(wave, "square", n));
    wave(n, buf, sizeof buf);
    CHECK(std::string(buf) == "Square");
    REQUIRE(parse_param_text(wave, "tri", n));       // unique prefix
    wave(n, buf, sizeof buf);
    CHECK(std::string(buf) == "Triangle");
    CHECK_FALSE(parse_param_text(wave, "banjo", n));
    CHECK_FALSE(parse_param_text(wave, "440", n));   // a number for an enum

    const ParamFormatFn sw = [](float v, char* b, std::size_t s) { std::snprintf(b, s, "%s", v >= 0.5F ? "On" : "Off"); };
    REQUIRE(parse_param_text(sw, "on", n));
    CHECK(n >= 0.5F);
    REQUIRE(parse_param_text(sw, "off", n));
    CHECK(n < 0.5F);
}

TEST_CASE("Every built-in parameter round-trips: format -> type -> same display", "[m23][paramtext]") {
    auto& scanner = baccan::plugins::PluginScanner::global();
    for (const char* id : {"builtin.basic_synth", "builtin.reverb", "builtin.delay", "baccan.synth",
                           "baccan.reverb", "baccan.chorus", "baccan.vocoder", "baccan.livetune", "baccan.delay", "baccan.eq3",
                           "baccan.compressor", "baccan.limiter", "baccan.drums", "baccan.voice"}) {
        auto dev = scanner.create_device(id, false);
        if (dev == nullptr) {
            WARN("device not available: " << id);
            continue;
        }
        for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
            const auto info = dev->param_info(i);
            const ParamFormatFn fmt = [&](float v, char* b, std::size_t s) { dev->format_param(info.id, v, b, s); };
            for (const float norm : {0.0F, 0.13F, 0.37F, 0.5F, 0.74F, 0.9F, 1.0F}) {
                char shown[96] = {};
                fmt(norm, shown, sizeof shown);
                float back = -1.0F;
                INFO(id << " / " << info.name << " @ " << norm << " shows '" << shown << "'");
                REQUIRE(parse_param_text(fmt, shown, back));
                char again[96] = {};
                fmt(back, again, sizeof again);
                CHECK(std::string(again) == std::string(shown));
            }
        }
    }
}

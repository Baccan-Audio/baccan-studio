// M26: Baccan Spectrum and Baccan Scope (pass-through analyzers).
#include "audio/devices/device.hpp"
#include "baccan_fx/analyzers.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <numbers>
#include <vector>

using namespace baccan;
using Catch::Approx;

namespace {

std::vector<float> sine(double hz, double sr, std::size_t n, float amp = 1.0F, double phase = 0.0) {
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; ++i) {
        v[i] = amp * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / sr + phase));
    }
    return v;
}

} // namespace

TEST_CASE("Analyzers: the audio passes through unchanged, in place or not", "[m26][analyzer]") {
    fx::BaccanSpectrum spectrum;
    fx::BaccanScope scope;
    spectrum.activate(48000.0, 512);
    scope.activate(48000.0, 512);
    for (audio::AudioDevice* dev : {static_cast<audio::AudioDevice*>(&spectrum), static_cast<audio::AudioDevice*>(&scope)}) {
        const auto in_l = sine(440.0, 48000.0, 512, 0.7F);
        const auto in_r = sine(660.0, 48000.0, 512, 0.5F);
        // in place
        auto l = in_l;
        auto r = in_r;
        audio::ProcessContext ctx{};
        ctx.out_l = l.data();
        ctx.out_r = r.data();
        ctx.in_l = l.data();
        ctx.in_r = r.data();
        ctx.nframes = 512;
        dev->process(ctx);
        CHECK(l == in_l);
        CHECK(r == in_r);
        // separate buffers
        std::vector<float> out_l(512, 9.0F);
        std::vector<float> out_r(512, 9.0F);
        ctx.in_l = in_l.data();
        ctx.in_r = in_r.data();
        ctx.out_l = out_l.data();
        ctx.out_r = out_r.data();
        dev->process(ctx);
        CHECK(out_l == in_l);
        CHECK(out_r == in_r);
    }
}

TEST_CASE("SignalTap: returns the newest frames in order, also after the ring wrapped", "[m26][analyzer]") {
    fx::SignalTap tap;
    std::vector<float> a(1000);
    std::vector<float> b(1000);
    std::uint64_t counter = 0;
    for (int block = 0; block < 200; ++block) { // 200000 frames: the 65536-frame ring wraps
        for (std::size_t i = 0; i < a.size(); ++i, ++counter) {
            a[i] = static_cast<float>(counter);
            b[i] = -static_cast<float>(counter);
        }
        tap.push(a.data(), b.data(), 1000);
    }
    std::vector<float> l(4096);
    std::vector<float> r(4096);
    REQUIRE(tap.read_latest(l.data(), r.data(), 4096) == 4096);
    for (std::size_t i = 0; i < 4096; ++i) {
        CHECK(l[i] == static_cast<float>(counter - 4096 + i));
        CHECK(r[i] == -static_cast<float>(counter - 4096 + i));
    }
    fx::SignalTap empty;
    CHECK(empty.read_latest(l.data(), r.data(), 128) == 0);
}

TEST_CASE("SpectrumAnalyzer: a full-scale sine reads about 0 dB at its frequency", "[m26][analyzer]") {
    const double sr = 48000.0;
    fx::SignalTap tap;
    const auto s = sine(1000.0, sr, 8192);
    tap.push(s.data(), s.data(), 8192);
    fx::SpectrumAnalyzer an;
    fx::SpectrumAnalyzer::Settings st;
    st.fft_size = 4096;
    REQUIRE(an.update(tap, sr, st, 0.016F));
    const auto& db = an.smoothed();
    const double bin_hz = sr / 4096.0;
    const std::size_t k = static_cast<std::size_t>(std::lround(1000.0 / bin_hz));
    float peak = -200.0F;
    std::size_t peak_bin = 0;
    for (std::size_t i = 0; i < db.size(); ++i) {
        if (db[i] > peak) {
            peak = db[i];
            peak_bin = i;
        }
    }
    CHECK(peak_bin == k);
    CHECK(peak > -1.6F); // Hann scalloping costs at most 1.42 dB between bins
    CHECK(peak < 0.2F);
    for (std::size_t i = 0; i < db.size(); ++i) {
        if (i + 16 < k || i > k + 16) {
            CHECK(db[i] < -78.0F); // the Hann window's sidelobes fall by 18 dB per octave
        }
    }
    // not enough audio yet: no update
    fx::SignalTap young;
    young.push(s.data(), s.data(), 1000);
    fx::SpectrumAnalyzer an2;
    CHECK_FALSE(an2.update(young, sr, st, 0.016F));
}

TEST_CASE("SpectrumAnalyzer: channel modes, release and peak hold", "[m26][analyzer]") {
    const double sr = 48000.0;
    fx::SignalTap tap;
    const auto s = sine(2000.0, sr, 8192);
    tap.push(s.data(), s.data(), 8192); // L == R: all Mid, no Side
    fx::SpectrumAnalyzer mid;
    fx::SpectrumAnalyzer side;
    fx::SpectrumAnalyzer::Settings st;
    st.fft_size = 4096;
    st.channel = fx::SpectrumChannel::Mid;
    REQUIRE(mid.update(tap, sr, st, 0.016F));
    st.channel = fx::SpectrumChannel::Side;
    REQUIRE(side.update(tap, sr, st, 0.016F));
    const auto k = static_cast<std::size_t>(std::lround(2000.0 / (sr / 4096.0)));
    CHECK(mid.smoothed()[k] > -1.6F);
    CHECK(side.smoothed()[k] < -150.0F);

    // release: after silence the curve falls by `release_db_per_s * dt`, the peak holds
    fx::SpectrumAnalyzer an;
    st.channel = fx::SpectrumChannel::Mono;
    st.release_db_per_s = 60.0F;
    st.hold_seconds = 1.0F;
    REQUIRE(an.update(tap, sr, st, 0.016F));
    const float before = an.smoothed()[k];
    fx::SignalTap silence;
    const std::vector<float> zeros(8192, 0.0F);
    silence.push(zeros.data(), zeros.data(), 8192);
    REQUIRE(an.update(silence, sr, st, 0.5F));
    CHECK(an.smoothed()[k] == Approx(before - 30.0F).margin(0.01F)); // 60 dB/s * 0.5 s
    CHECK(an.peaks()[k] == Approx(before).margin(0.01F));            // still held
    REQUIRE(an.update(silence, sr, st, 2.0F));                         // held for longer than 1 s
    CHECK(an.peaks()[k] < before - 10.0F);
}

TEST_CASE("Scope: trigger search finds rising and falling crossings", "[m26][analyzer]") {
    const auto s = sine(100.0, 48000.0, 4800, 1.0F, 0.5); // starts positive-going? phase 0.5 rad
    const std::size_t rise = fx::BaccanScope::find_trigger(s.data(), 0, 2000, fx::ScopeTrigger::Rising, 0.0F);
    REQUIRE(rise > 0);
    CHECK(s[rise - 1] < 0.0F);
    CHECK(s[rise] >= 0.0F);
    const std::size_t fall = fx::BaccanScope::find_trigger(s.data(), 0, 2000, fx::ScopeTrigger::Falling, 0.0F);
    REQUIRE(fall > 0);
    CHECK(s[fall - 1] > 0.0F);
    CHECK(s[fall] <= 0.0F);
    CHECK(rise != fall);
    CHECK(fx::BaccanScope::find_trigger(s.data(), 7, 2000, fx::ScopeTrigger::Off, 0.0F) == 7);
    CHECK(fx::BaccanScope::find_trigger(s.data(), 0, 2000, fx::ScopeTrigger::Rising, 5.0F) == 0); // never fires
}

TEST_CASE("Analyzers follow the first-party plugin contract", "[m26][analyzer]") {
    for (const char* id : {"baccan.spectrum", "baccan.scope"}) {
        const auto dev = audio::create_builtin_device(id);
        REQUIRE(dev != nullptr);
        CHECK(dev->has_imgui_editor());
        CHECK(dev->param_count() == 8); // "more analyzers" appended two each
        CHECK(dev->preset_count() >= 4);
        for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
            const auto info = dev->param_info(i);
            CHECK(info.id == i);
            CHECK(std::string(info.name).size() > 0);
            CHECK(std::string(info.group).size() > 0);
            CHECK(dev->get_param_normalized(i) == Approx(info.default_normalized));
            char text[64];
            dev->format_param(i, info.default_normalized, text, sizeof(text));
            CHECK(std::string(text).size() > 0);
        }
        for (std::uint32_t p = 0; p < dev->preset_count(); ++p) {
            CHECK(std::string(dev->preset_name(p)).size() > 0);
            CHECK(dev->load_preset(p));
        }
        CHECK_FALSE(dev->load_preset(dev->preset_count()));
    }
    // parameter mappings
    CHECK(fx::BaccanSpectrum::fft_size_for(0.5F) == 4096);
    CHECK(fx::BaccanSpectrum::fft_size_for(1.0F) == 16384);
    CHECK(fx::BaccanSpectrum::floor_db_for(0.5F) == Approx(-90.0F));
    CHECK(fx::BaccanSpectrum::slope_for(0.75F) == Approx(4.5F));
    CHECK(fx::BaccanSpectrum::hold_for(0.0F) == 0.0F);
    CHECK(fx::BaccanScope::time_ms_for(0.0F) == Approx(1.0F));
    CHECK(fx::BaccanScope::time_ms_for(1.0F) == Approx(200.0F));
    CHECK(fx::BaccanScope::gain_db_for(0.5F) == Approx(0.0F));
}

// M26 "more analyzers": Baccan Vectorscope, Baccan Meter, the spectrogram view of Baccan Spectrum
// and the zoom / freeze of Baccan Scope - measured values on known signals, bit-exact pass-through,
// real-time safety.
#include "audio/audio_engine.hpp"
#include "audio/devices/device.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "baccan_fx/analyzers.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstring>
#include <memory>
#include <numbers>
#include <random>
#include <vector>

using namespace baccan;
using Catch::Approx;

namespace {

constexpr double kRate = 48000.0;
constexpr std::array<const char*, 4> kAnalyzers{"baccan.spectrum", "baccan.scope", "baccan.vectorscope",
                                                "baccan.meter"};

std::vector<float> sine(double hz, std::size_t n, float amp = 1.0F, double phase = 0.0) {
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; ++i) {
        v[i] = amp * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / kRate + phase));
    }
    return v;
}

std::vector<float> noise(std::size_t n, float amp, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> d(-amp, amp);
    std::vector<float> v(n);
    for (float& x : v) {
        x = d(rng);
    }
    return v;
}

/// Runs stereo audio through a device in blocks of `block` frames.
void feed(audio::AudioDevice& dev, const std::vector<float>& l, const std::vector<float>& r, std::size_t block = 256) {
    std::vector<float> out_l(block);
    std::vector<float> out_r(block);
    for (std::size_t at = 0; at < l.size(); at += block) {
        audio::ProcessContext ctx{};
        ctx.nframes = static_cast<std::uint32_t>(std::min(block, l.size() - at));
        ctx.sample_rate = kRate;
        ctx.in_l = l.data() + at;
        ctx.in_r = r.data() + at;
        ctx.out_l = out_l.data();
        ctx.out_r = out_r.data();
        dev.process(ctx);
    }
}

void push(fx::SignalTap& tap, const std::vector<float>& l, const std::vector<float>& r) {
    for (std::size_t at = 0; at < l.size(); at += 512) {
        tap.push(l.data() + at, r.data() + at, static_cast<std::uint32_t>(std::min<std::size_t>(512, l.size() - at)));
    }
}

bool same_bits(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

float db(double linear) { return static_cast<float>(20.0 * std::log10(linear)); }

} // namespace

// ============================================================================================
// Pass-through and real-time safety
// ============================================================================================
TEST_CASE("Analyzers: pass-through is bit identical for every sample value", "[m26][analyzer]") {
    for (const char* id : kAnalyzers) {
        INFO(id);
        const auto dev = audio::create_builtin_device(id);
        REQUIRE(dev != nullptr);
        dev->activate(kRate, 512);
        auto in_l = noise(512, 1.5F, 1); // louder than full scale too
        auto in_r = noise(512, 1.5F, 2);
        in_l[3] = -0.0F;
        in_l[4] = 1e-42F; // denormal
        in_r[5] = 8.0F;
        for (const bool in_place : {true, false}) {
            auto l = in_l;
            auto r = in_r;
            std::vector<float> out_l(512, 9.0F);
            std::vector<float> out_r(512, 9.0F);
            audio::ProcessContext ctx{};
            ctx.nframes = 512;
            ctx.in_l = in_place ? l.data() : in_l.data();
            ctx.in_r = in_place ? r.data() : in_r.data();
            ctx.out_l = in_place ? l.data() : out_l.data();
            ctx.out_r = in_place ? r.data() : out_r.data();
            for (std::uint32_t p = 0; p < dev->param_count(); ++p) { // whatever the settings
                dev->set_param_normalized(p, in_place ? 1.0F : 0.0F);
            }
            dev->process(ctx);
            CHECK(same_bits(in_place ? l : out_l, in_l));
            CHECK(same_bits(in_place ? r : out_r, in_r));
        }
    }
}

TEST_CASE("Analyzers: a mix with all four in a chain renders the same samples", "[m26][analyzer]") {
    const auto render = [](bool with_analyzers) {
        audio::AudioEngine engine;
        engine.setup_default_m2_session();
        engine.graph().prepare(kRate, 256);
        core::CommandBus bus{core::make_empty_project()};
        engine.sync_from_project(bus.model());
        const std::uint32_t track = bus.model().tracks.front().track_id;
        if (with_analyzers) {
            int slot = 0;
            for (const char* id : kAnalyzers) {
                REQUIRE(bus.load_device(track, slot++, id));
            }
            engine.sync_from_project(bus.model());
            for (std::size_t s = 0; s < kAnalyzers.size(); ++s) {
                const auto* strip = engine.graph().find_strip(track);
                REQUIRE(strip != nullptr);
                REQUIRE(strip->insert(s) != nullptr);
                REQUIRE(std::string_view(strip->insert(s)->id()) == kAnalyzers[s]);
            }
        }
        std::vector<float> all;
        std::vector<float> l(256);
        std::vector<float> r(256);
        engine.process_block(l.data(), r.data(), 256);
        engine.submit_command(audio::EngineCommand::make_note_on(track, 57, 0.9F));
        engine.submit_command(audio::EngineCommand::make_note_on(track, 64, 0.7F));
        for (int block = 0; block < 100; ++block) {
            engine.process_block(l.data(), r.data(), 256);
            all.insert(all.end(), l.begin(), l.end());
            all.insert(all.end(), r.begin(), r.end());
        }
        return all;
    };
    const auto plain = render(false);
    const auto analysed = render(true);
    float peak = 0.0F;
    for (const float x : plain) {
        peak = std::max(peak, std::fabs(x));
    }
    REQUIRE(peak > 0.01F); // there is something to compare
    CHECK(same_bits(plain, analysed));
}

TEST_CASE("Analyzers: processing and parameter writes never allocate", "[m26][analyzer][rt]") {
    // The guard is only meaningful if it sees allocations. The sanitizers replace operator new, so
    // the hook is compiled out there (see rt_alloc_guard.cpp) and this test proves nothing.
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__) && !defined(__clang__)
    audio::reset_rt_alloc_violations();
    {
        const audio::ScopedRtAudioGuard guard;
        const auto probe = std::make_unique<std::vector<float>>(64);
        CHECK(probe->size() == 64);
    }
    REQUIRE(audio::rt_alloc_violations() > 0);
#endif

    const auto l = noise(4096, 0.8F, 3);
    const auto r = noise(4096, 0.8F, 4);
    std::vector<float> out_l(4096);
    std::vector<float> out_r(4096);
    for (const char* id : kAnalyzers) {
        INFO(id);
        const auto dev = audio::create_builtin_device(id);
        REQUIRE(dev != nullptr);
        dev->activate(kRate, 4096);
        audio::ProcessContext ctx{};
        ctx.nframes = 4096;
        ctx.sample_rate = kRate;
        ctx.in_l = l.data();
        ctx.in_r = r.data();
        ctx.out_l = out_l.data();
        ctx.out_r = out_r.data();
        audio::reset_rt_alloc_violations();
        {
            const audio::ScopedRtAudioGuard guard;
            for (int block = 0; block < 64; ++block) { // wraps the tap several times
                for (std::uint32_t p = 0; p < dev->param_count(); ++p) {
                    dev->set_param_normalized(p, (block % 2) != 0 ? 1.0F : 0.0F);
                }
                dev->process(ctx);
            }
            dev->reset();
        }
        CHECK(audio::rt_alloc_violations() == 0);
    }
    audio::reset_rt_alloc_violations();
}

// ============================================================================================
// The tap
// ============================================================================================
TEST_CASE("SignalTap: a cursor reader gets every frame once, and is told what it missed", "[m26][analyzer]") {
    auto tap = std::make_unique<fx::SignalTap>();
    std::uint64_t cursor = 0;
    std::uint64_t missed = 0;
    std::uint64_t written = 0;
    std::uint64_t seen = 0;
    std::vector<float> a(300);
    std::vector<float> l(1000);
    std::vector<float> r(1000);
    for (int round = 0; round < 700; ++round) { // 210000 frames: the ring wraps three times
        for (float& x : a) {
            x = static_cast<float>(written++);
        }
        tap->push(a.data(), a.data(), 300);
        if (round % 37 == 0 || round == 699) { // irregular reads
            for (;;) {
                const std::size_t n = tap->read_from(cursor, l.data(), r.data(), l.size(), &missed);
                if (n == 0) {
                    break;
                }
                for (std::size_t i = 0; i < n; ++i, ++seen) {
                    REQUIRE(l[i] == static_cast<float>(seen));
                }
            }
        }
    }
    CHECK(seen == written);
    CHECK(missed == 0);

    // fall behind by more than the readable part: the oldest frames are skipped and counted
    const std::uint64_t behind = fx::SignalTap::kReadable + 5000;
    std::vector<float> b(behind);
    for (float& x : b) {
        x = static_cast<float>(written++);
    }
    for (std::size_t at = 0; at < b.size(); at += 512) {
        tap->push(b.data() + at, b.data() + at, static_cast<std::uint32_t>(std::min<std::size_t>(512, b.size() - at)));
    }
    REQUIRE(tap->read_from(cursor, l.data(), r.data(), 1, &missed) == 1);
    CHECK(missed == 5000);
    CHECK(l[0] == static_cast<float>(written - fx::SignalTap::kReadable));
}

// ============================================================================================
// Vectorscope: correlation, balance, width, picture
// ============================================================================================
TEST_CASE("Vectorscope: correlation of known stereo signals is +1, 0 and -1", "[m26][analyzer][correlation]") {
    constexpr std::size_t kN = 48000;
    const auto s = sine(1000.0, kN, 0.5F);
    auto inverted = s;
    for (float& x : inverted) {
        x = -x;
    }
    const auto quadrature = sine(1000.0, kN, 0.5F, std::numbers::pi / 2.0);
    const auto run = [](const std::vector<float>& l, const std::vector<float>& r) {
        auto tap = std::make_unique<fx::SignalTap>();
        auto an = std::make_unique<fx::StereoAnalyzer>();
        an->pump(*tap, kRate, 0.3F);
        for (std::size_t at = 0; at < l.size(); at += 2048) {
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(2048, l.size() - at));
            tap->push(l.data() + at, r.data() + at, n);
            an->pump(*tap, kRate, 0.3F);
        }
        return an;
    };
    {
        const auto an = run(s, s);
        REQUIRE(an->correlation_valid());
        CHECK(an->correlation() == Approx(1.0F).margin(1e-5));
        CHECK(an->sums().width() == Approx(0.0F).margin(1e-6));
        CHECK(an->balance_db() == Approx(0.0F).margin(1e-4));
        CHECK(an->history_size() == 20); // one point per 50 ms of audio
        CHECK(an->history(0) == Approx(1.0F).margin(1e-5));
    }
    {
        const auto an = run(s, inverted);
        CHECK(an->correlation() == Approx(-1.0F).margin(1e-5));
        CHECK(an->sums().width() == Approx(1.0F).margin(1e-6));
        CHECK(an->lowest_correlation() == Approx(-1.0F).margin(1e-5));
    }
    {
        const auto an = run(s, quadrature);
        REQUIRE(an->correlation_valid());
        CHECK(an->correlation() == Approx(0.0F).margin(1e-3));
        CHECK(an->sums().width() == Approx(0.5F).margin(1e-3));
    }
    { // independent noise
        const auto an = run(noise(kN, 0.5F, 11), noise(kN, 0.5F, 12));
        CHECK(std::fabs(an->correlation()) < 0.05F);
    }
    { // the right channel at half level: 6.02 dB to the left, still fully correlated
        auto quiet = s;
        for (float& x : quiet) {
            x *= 0.5F;
        }
        const auto an = run(s, quiet);
        CHECK(an->balance_db() == Approx(-6.0206F).margin(0.01F));
        CHECK(an->correlation() == Approx(1.0F).margin(1e-5));
    }
    { // silence and a silent channel have no correlation
        const std::vector<float> zero(kN, 0.0F);
        const auto an = run(zero, zero);
        CHECK_FALSE(an->correlation_valid());
        CHECK(an->correlation() == 0.0F);
        CHECK(an->history(0) == fx::StereoAnalyzer::kNoCorrelation);
        CHECK(an->lowest_correlation() == 1.0F);
        CHECK_FALSE(run(s, zero)->correlation_valid());
    }
}

TEST_CASE("Vectorscope: the integration window forgets older audio", "[m26][analyzer][correlation]") {
    fx::BaccanVectorscope dev;
    dev.activate(kRate, 512);
    const auto s = sine(500.0, 24000, 0.5F);
    auto inverted = s;
    for (float& x : inverted) {
        x = -x;
    }
    feed(dev, s, s);
    dev.update_analysis();
    CHECK(dev.analyzer().correlation() == Approx(1.0F).margin(1e-5));
    // 150 ms of anti-phase inside a 300 ms window: half and half
    feed(dev, std::vector<float>(s.begin(), s.begin() + 7200), std::vector<float>(inverted.begin(), inverted.begin() + 7200));
    dev.update_analysis();
    CHECK(dev.analyzer().correlation() == Approx(0.0F).margin(0.02F));
    feed(dev, s, inverted);
    dev.update_analysis();
    CHECK(dev.analyzer().correlation() == Approx(-1.0F).margin(1e-5));
}

TEST_CASE("Vectorscope: the host keeps a watched history complete", "[m26][analyzer][correlation]") {
    fx::BaccanVectorscope dev;
    dev.activate(kRate, 512);
    const auto s = sine(500.0, 24000, 0.5F);
    feed(dev, s, s);
    dev.pump_analysis(); // never shown: nothing is computed
    CHECK(dev.analyzer().history_size() == 0);
    dev.update_analysis(); // the editor draws it once
    const std::size_t first = dev.analyzer().history_size();
    CHECK(first == 10);
    for (int i = 0; i < 4; ++i) { // hidden for 2 s, the host pumps
        feed(dev, s, s);
        dev.pump_analysis();
    }
    CHECK(dev.analyzer().history_size() == first + 40);
}

TEST_CASE("Vectorscope: left is drawn to the left, mono upright, anti-phase flat", "[m26][analyzer]") {
    const auto left = fx::goniometer_point(1.0F, 0.0F);
    CHECK(left[0] < -0.7F);
    CHECK(left[1] > 0.7F);
    const auto right = fx::goniometer_point(0.0F, 1.0F);
    CHECK(right[0] > 0.7F);
    CHECK(right[1] > 0.7F);
    const auto mono = fx::goniometer_point(0.5F, 0.5F);
    CHECK(mono[0] == Approx(0.0F).margin(1e-7));
    CHECK(mono[1] > 0.7F);
    const auto anti = fx::goniometer_point(0.5F, -0.5F);
    CHECK(anti[1] == Approx(0.0F).margin(1e-7));
    // polar: folded into the upper half, the side keeps its meaning
    const auto up = fx::polar_point(1.0F, 0.0F);
    const auto down = fx::polar_point(-1.0F, 0.0F);
    CHECK(down[0] == Approx(up[0]));
    CHECK(down[1] == Approx(up[1]));
    CHECK(down[1] > 0.0F);
    fx::StereoAnalyzer an; // auto gain: immediate down, slow up
    CHECK(an.auto_gain(0.1F, 0.016F) == Approx(9.2F));
    CHECK(an.auto_gain(1.0F, 0.016F) == Approx(0.92F));
    CHECK(an.auto_gain(0.1F, 0.016F) < 1.0F);
}

// ============================================================================================
// Meter
// ============================================================================================
TEST_CASE("Meter: sample peak, RMS and true peak of sines", "[m26][analyzer][meter]") {
    fx::BaccanMeter meter;
    meter.activate(kRate, 512);
    meter.update_analysis();
    const auto l = sine(997.0, 48000, 0.5F);   // -6.02 dBFS peak, -9.03 dBFS RMS
    const auto r = sine(997.0, 48000, 0.125F); // 12.04 dB lower
    for (std::size_t at = 0; at < l.size(); at += 4800) {
        feed(meter, std::vector<float>(l.begin() + static_cast<std::ptrdiff_t>(at), l.begin() + static_cast<std::ptrdiff_t>(at) + 4800),
             std::vector<float>(r.begin() + static_cast<std::ptrdiff_t>(at), r.begin() + static_cast<std::ptrdiff_t>(at) + 4800));
        meter.update_analysis();
    }
    const auto& left = meter.analyzer().channel(0);
    const auto& right = meter.analyzer().channel(1);
    CHECK(left.max_peak_db() == Approx(-6.0206F).margin(0.01F));
    CHECK(left.peak_db == Approx(-6.0206F).margin(0.05F));
    CHECK(left.hold_db == Approx(-6.0206F).margin(0.01F));
    CHECK(left.rms_db == Approx(-9.0309F).margin(0.01F));
    CHECK(left.max_true_peak_db() == Approx(-6.0206F).margin(0.05F));
    CHECK(right.max_peak_db() == Approx(-18.0618F).margin(0.01F));
    CHECK(right.rms_db == Approx(-21.0721F).margin(0.01F));
    CHECK(left.overs == 0);
    CHECK(meter.analyzer().dropped_frames() == 0);
}

TEST_CASE("Meter: the true peak between samples and the over counter", "[m26][analyzer][meter]") {
    fx::BaccanMeter meter;
    meter.activate(kRate, 512);
    // a sine at a quarter of the sample rate, sampled 45 degrees off its crests
    const auto s = sine(12000.0, 9600, 1.0F, std::numbers::pi / 4.0);
    std::vector<float> over(9600, 0.0F);
    over[100] = 1.0F;
    over[101] = -1.2F;
    over[102] = 0.999F;
    feed(meter, s, over);
    meter.update_analysis();
    const auto& left = meter.analyzer().channel(0);
    CHECK(left.max_peak_db() == Approx(-3.0103F).margin(0.01F));
    CHECK(left.max_true_peak_db() == Approx(0.0F).margin(0.2F));
    CHECK(left.max_true_peak_db() > left.max_peak_db() + 2.5F);
    CHECK(left.overs == 0);
    const auto& right = meter.analyzer().channel(1);
    CHECK(right.overs == 2); // 1.0 and -1.2
    CHECK(right.max_peak_db() == Approx(db(1.2F)).margin(0.001F));
    CHECK(right.max_true_peak_db() >= right.max_peak_db());
}

TEST_CASE("Meter: a peak in one block is not lost, however irregularly it is read", "[m26][analyzer][meter]") {
    fx::BaccanMeter meter;
    meter.activate(kRate, 256);
    meter.set_param_normalized(fx::BaccanMeter::PeakHold, 1.0F); // infinite
    const std::vector<float> quiet = noise(256, 0.05F, 5);
    for (int block = 0; block < 400; ++block) {
        auto l = quiet;
        if (block == 123) {
            l[17] = -0.9F; // one sample
        }
        feed(meter, l, quiet);
        if (block % 61 == 60 || block == 399) { // the editor draws now and then (or the host pumps)
            meter.pump_analysis();
        }
    }
    const auto& left = meter.analyzer().channel(0);
    CHECK(left.max_peak == Approx(0.9).margin(1e-7));
    CHECK(left.hold_db == Approx(db(0.9)).margin(0.001F));
    CHECK(left.peak_db < -20.0F); // the bar fell back
    CHECK(meter.analyzer().channel(1).max_peak < 0.051);
    CHECK(meter.analyzer().dropped_frames() == 0);

    // two seconds without a read: more than the tap holds, and the meter says so
    feed(meter, std::vector<float>(96000, 0.0F), std::vector<float>(96000, 0.0F));
    meter.pump_analysis();
    CHECK(meter.analyzer().dropped_frames() == 96000 - fx::SignalTap::kReadable);
}

TEST_CASE("Meter: ballistics, hold time and reset", "[m26][analyzer][meter]") {
    fx::BaccanMeter meter;
    meter.activate(kRate, 480);
    const std::vector<float> loud(480, 0.5F);
    const std::vector<float> silence(24000, 0.0F);
    const auto half_second = [&] {
        feed(meter, silence, silence, 480);
        meter.pump_analysis();
    };
    CHECK(meter.analyzer_settings().hold_seconds == Approx(1.5F).margin(0.01F));
    CHECK(meter.analyzer_settings().fall_db_per_s == Approx(20.0F));
    feed(meter, loud, loud, 480);
    meter.pump_analysis();
    const float top = db(0.5);
    CHECK(meter.analyzer().channel(0).peak_db == Approx(top).margin(0.001F));
    half_second();
    CHECK(meter.analyzer().channel(0).peak_db == Approx(top - 10.0F).margin(0.05F)); // 20 dB/s
    CHECK(meter.analyzer().channel(0).hold_db == Approx(top).margin(0.001F));         // held
    half_second(); // 1.0 s: still held
    CHECK(meter.analyzer().channel(0).hold_db == Approx(top).margin(0.001F));
    half_second();
    half_second(); // 2.0 s: held for 1.5 s, then half a second of falling
    CHECK(meter.analyzer().channel(0).hold_db == Approx(top - 10.0F).margin(0.5F));
    CHECK(meter.analyzer().channel(0).max_peak_db() == Approx(top).margin(0.001F)); // maxima stay

    // reset: the editor's button
    meter.request_reset();
    half_second();
    CHECK(meter.analyzer().channel(0).max_peak == 0.0);
    CHECK(meter.analyzer().channel(0).max_true_peak == 0.0);
    CHECK(meter.analyzer().channel(0).overs == 0);

    // reset: every flip of the parameter (MCP, CLI, automation), and only a flip
    const auto hit = [&] {
        feed(meter, loud, loud, 480);
        meter.pump_analysis();
        REQUIRE(meter.analyzer().channel(0).max_peak > 0.4);
    };
    const auto cleared = [&] {
        half_second();
        return meter.analyzer().channel(0).max_peak == 0.0;
    };
    hit();
    meter.set_param_normalized(fx::BaccanMeter::Reset, 1.0F);
    CHECK(cleared());
    hit();
    meter.set_param_normalized(fx::BaccanMeter::Reset, 1.0F); // the same value again
    meter.set_param_normalized(fx::BaccanMeter::Reset, 0.7F); // the same half
    CHECK_FALSE(cleared());
    meter.set_param_normalized(fx::BaccanMeter::Reset, 0.0F);
    CHECK(cleared());
    hit();
    meter.set_param_normalized(fx::BaccanMeter::Reset, 1.0F); // flipped twice between two reads
    meter.set_param_normalized(fx::BaccanMeter::Reset, 0.0F);
    CHECK(cleared());

    // a preset leaves the trigger alone
    meter.set_param_normalized(fx::BaccanMeter::Reset, 1.0F);
    meter.pump_analysis();
    hit();
    REQUIRE(meter.load_preset(0));
    CHECK(meter.get_param_normalized(fx::BaccanMeter::Reset) == 1.0F);
    CHECK_FALSE(cleared());

    // infinite hold and no hold
    meter.set_param_normalized(fx::BaccanMeter::PeakHold, 1.0F);
    hit();
    for (int i = 0; i < 20; ++i) {
        half_second();
    }
    CHECK(meter.analyzer().channel(0).hold_db == Approx(top).margin(0.001F));
    meter.set_param_normalized(fx::BaccanMeter::PeakHold, 0.0F);
    half_second();
    CHECK(meter.analyzer().channel(0).hold_db == fx::MeterAnalyzer::kSilenceDb);
}

// ============================================================================================
// Spectrogram
// ============================================================================================
namespace {

std::size_t loudest_row(const float* column) {
    std::size_t best = 0;
    for (std::size_t i = 1; i < fx::SpectrogramAnalyzer::kRows; ++i) {
        if (column[i] > column[best]) {
            best = i;
        }
    }
    return best;
}

} // namespace

TEST_CASE("Spectrogram: a known frequency lands in its band, at its level", "[m26][analyzer][spectrogram]") {
    fx::SpectrogramAnalyzer::Settings st;
    st.fft_size = 4096;
    st.history_seconds = 2.0F;
    const double bin_hz = kRate / 4096.0;
    for (const double hz : {100.0, 1000.0, 5000.0, 12000.0}) {
        INFO(hz);
        auto tap = std::make_unique<fx::SignalTap>();
        auto sg = std::make_unique<fx::SpectrogramAnalyzer>();
        const auto s = sine(hz, 24000);
        push(*tap, s, s);
        const std::size_t made = sg->update(*tap, kRate, st);
        // hop = round(2 s * 48 kHz / 512) = 188 frames, the first column after a full window
        CHECK(sg->column_seconds() == Approx(188.0 / kRate));
        CHECK(made == (24000 - 4096) / 188 + 1);
        CHECK(sg->columns() == made);
        const std::size_t row = loudest_row(sg->column(0));
        const double width = fx::SpectrogramAnalyzer::row_low_hz(static_cast<float>(row + 1)) -
                             fx::SpectrogramAnalyzer::row_low_hz(static_cast<float>(row));
        CHECK(std::fabs(fx::SpectrogramAnalyzer::row_centre_hz(row) - hz) <= std::max(bin_hz, width));
        CHECK(sg->column(0)[row] > -4.0F);
        CHECK(sg->column(0)[row] < 0.2F);
        if (hz >= 1000.0) { // exactly the band of the nearest bin
            const auto bin = static_cast<float>(std::lround(hz / bin_hz) * bin_hz);
            CHECK(row == fx::SpectrogramAnalyzer::row_for_hz(bin));
        }
        // far from the tone there is nothing
        CHECK(sg->column(0)[fx::SpectrogramAnalyzer::row_for_hz(hz < 2000.0 ? 15000.0F : 60.0F)] < -80.0F);
    }
}

TEST_CASE("Spectrogram: columns follow audio time, not the frame rate", "[m26][analyzer][spectrogram]") {
    fx::SpectrogramAnalyzer::Settings st;
    st.fft_size = 2048;
    st.history_seconds = 4.0F;
    auto signal = sine(500.0, 48000, 0.8F);
    const auto high = sine(4000.0, 24000, 0.8F);
    signal.insert(signal.end(), high.begin(), high.end());

    auto at_once_tap = std::make_unique<fx::SignalTap>();
    auto in_pieces_tap = std::make_unique<fx::SignalTap>();
    auto at_once = std::make_unique<fx::SpectrogramAnalyzer>();
    auto in_pieces = std::make_unique<fx::SpectrogramAnalyzer>();
    std::size_t made = 0;
    std::size_t step = 1;
    for (std::size_t at = 0; at < signal.size();) { // reads at irregular intervals
        step = (step * 7919 + 13) % 9000 + 1;
        const std::size_t n = std::min(step, signal.size() - at);
        const std::vector<float> piece(signal.begin() + static_cast<std::ptrdiff_t>(at),
                                       signal.begin() + static_cast<std::ptrdiff_t>(at + n));
        push(*in_pieces_tap, piece, piece);
        made += in_pieces->update(*in_pieces_tap, kRate, st);
        at += n;
    }
    // the same audio read in two big pieces (it is longer than the tap holds)
    for (std::size_t at = 0; at < signal.size(); at += 36000) {
        const std::vector<float> piece(signal.begin() + static_cast<std::ptrdiff_t>(at),
                                       signal.begin() + static_cast<std::ptrdiff_t>(at + 36000));
        push(*at_once_tap, piece, piece);
        (void)at_once->update(*at_once_tap, kRate, st);
    }
    const std::size_t hop = 375; // 4 s * 48 kHz / 512
    CHECK(made == (signal.size() - 2048) / hop + 1);
    REQUIRE(in_pieces->columns() == made);
    REQUIRE(at_once->columns() == made);
    bool equal = true;
    for (std::size_t age = 0; age < made; ++age) {
        equal = equal && std::memcmp(in_pieces->column(age), at_once->column(age),
                                     fx::SpectrogramAnalyzer::kRows * sizeof(float)) == 0;
    }
    CHECK(equal);
    // newest at age 0: the high tone; the oldest columns hold the low one
    CHECK(fx::SpectrogramAnalyzer::row_centre_hz(loudest_row(in_pieces->column(0))) == Approx(4000.0F).margin(110.0F));
    CHECK(fx::SpectrogramAnalyzer::row_centre_hz(loudest_row(in_pieces->column(made - 1))) == Approx(500.0F).margin(30.0F));

    // another FFT size starts a new history
    st.fft_size = 1024;
    CHECK(in_pieces->update(*in_pieces_tap, kRate, st) > 0); // from what the tap still holds
    CHECK(in_pieces->total_columns() < made * 2);
    CHECK(in_pieces->columns() <= fx::SpectrogramAnalyzer::kColumns);
}

TEST_CASE("Spectrogram: missed audio starts a new history; the host keeps a watched one complete",
          "[m26][analyzer][spectrogram]") {
    fx::BaccanSpectrum dev;
    dev.activate(kRate, 512);
    dev.set_param_normalized(fx::BaccanSpectrum::View, 0.5F);
    dev.set_param_normalized(fx::BaccanSpectrum::History, 1.0F); // 20 s: a column every 1875 frames
    const auto s = sine(1000.0, 24000, 0.5F);
    feed(dev, s, s);
    dev.pump_analysis(); // never shown: nothing is computed
    CHECK(dev.spectrogram().columns() == 0);
    dev.update_spectrogram(); // the editor draws it once
    const std::size_t first = dev.spectrogram().columns();
    CHECK(first > 0);
    for (int i = 0; i < 4; ++i) { // hidden, the host pumps
        feed(dev, s, s);
        dev.pump_analysis();
    }
    CHECK(dev.spectrogram().columns() > first + 45);
    // nobody read for 4 s: only what the tap still holds, as a new history
    for (int i = 0; i < 8; ++i) {
        feed(dev, s, s);
    }
    dev.pump_analysis();
    CHECK(dev.spectrogram().total_columns() <= fx::SignalTap::kReadable / 1875 + 1);
    // once the editor is closed (not merely hidden) the pump stops computing
    dev.editor_closed();
    const auto closed_at = dev.spectrogram().total_columns();
    feed(dev, s, s);
    dev.pump_analysis();
    CHECK(dev.spectrogram().total_columns() == closed_at);
    dev.update_spectrogram(); // opened again
    // in the curve view the pump does nothing
    dev.set_param_normalized(fx::BaccanSpectrum::View, 0.0F);
    const auto before = dev.spectrogram().total_columns();
    feed(dev, s, s);
    dev.pump_analysis();
    CHECK(dev.spectrogram().total_columns() == before);
}

// ============================================================================================
// Scope: zoom and freeze
// ============================================================================================
TEST_CASE("Scope: freeze holds the picture that was on screen", "[m26][analyzer][scope]") {
    fx::BaccanScope scope;
    scope.activate(kRate, 256);
    const auto a = sine(173.0, 48000, 0.5F, 0.3);
    scope.pump_analysis(); // live
    feed(scope, a, a);
    scope.pump_analysis();
    CHECK_FALSE(scope.capture().valid());

    // what the live view shows (the editor's rule)
    const std::size_t window = fx::BaccanScope::window_frames(kRate, scope.get_param_normalized(fx::BaccanScope::Time));
    std::vector<float> l(window * 2);
    std::vector<float> r(window * 2);
    REQUIRE(scope.tap().read_latest(l.data(), r.data(), window * 2) == window * 2);
    const std::size_t start = fx::BaccanScope::find_trigger(l.data(), 0, window, fx::ScopeTrigger::Rising,
                                                            scope.trigger_threshold());

    scope.set_param_normalized(fx::BaccanScope::Freeze, 1.0F);
    scope.pump_analysis(); // no editor needed
    REQUIRE(scope.capture().valid());
    const std::size_t size = scope.capture().size();
    CHECK(size > 48000 - window - 1); // everything up to one window after the trigger
    const std::size_t shown = fx::BaccanScope::view_start(size, window, 1.0F);
    for (std::size_t i = 0; i < window; ++i) {
        REQUIRE(scope.capture().left[shown + i] == l[start + i]);
    }
    CHECK(scope.capture().left[shown] >= 0.0F); // starts at the rising crossing
    CHECK(scope.capture().left[shown - 1] < 0.0F);

    // new audio does not change a frozen capture
    const auto held = scope.capture().left;
    const auto b = noise(48000, 0.9F, 21);
    feed(scope, b, b);
    scope.pump_analysis();
    CHECK(scope.capture().left == held);

    // live again, then a new freeze takes the new signal
    scope.set_param_normalized(fx::BaccanScope::Freeze, 0.0F);
    scope.pump_analysis();
    CHECK_FALSE(scope.capture().valid());
    scope.set_param_normalized(fx::BaccanScope::Freeze, 1.0F);
    scope.pump_analysis();
    REQUIRE(scope.capture().valid());
    CHECK(scope.capture().left != held);
}

TEST_CASE("Scope: a scope reopened frozen holds the first sound", "[m26][analyzer][scope]") {
    fx::BaccanScope scope;
    scope.activate(kRate, 256);
    scope.set_param_normalized(fx::BaccanScope::Freeze, 1.0F); // restored from the project
    scope.pump_analysis();
    CHECK_FALSE(scope.capture().valid());
    const std::vector<float> silence(48000, 0.0F);
    feed(scope, silence, silence);
    scope.pump_analysis();
    CHECK_FALSE(scope.capture().valid());
    const auto s = sine(200.0, 4800, 0.5F);
    feed(scope, s, s);
    scope.pump_analysis();
    CHECK(scope.capture().valid());
}

TEST_CASE("Scope: zoom and pan stay inside the capture", "[m26][analyzer][scope]") {
    using S = fx::BaccanScope;
    constexpr std::size_t kSize = 40000;
    // position 1 shows the newest samples at any zoom, 0 the oldest
    for (const std::size_t window : {std::size_t{48}, std::size_t{960}, std::size_t{9600}}) {
        CHECK(S::view_start(kSize, window, 1.0F) == kSize - window);
        CHECK(S::view_start(kSize, window, 0.0F) == 0);
        CHECK(S::view_start(kSize, window, 0.5F) == 20000 - window / 2);
    }
    CHECK(S::view_start(100, 960, 0.5F) == 0); // zoomed out further than the capture
    CHECK(S::position_for_start(100, 960, 5.0) == 1.0F);
    // dragging: the position found for a start shows that start
    for (const double start : {0.0, 1.0, 777.0, 12345.0, 39039.0, 39040.0}) {
        const float p = S::position_for_start(kSize, 960, start);
        CHECK(S::view_start(kSize, 960, p) == static_cast<std::size_t>(start));
    }
    CHECK(S::view_start(kSize, 960, S::position_for_start(kSize, 960, -500.0)) == 0);
    CHECK(S::view_start(kSize, 960, S::position_for_start(kSize, 960, 1e9)) == kSize - 960);
    // zooming keeps the middle of the view
    const std::size_t wide = S::view_start(kSize, 9600, 0.4F);
    const std::size_t close = S::view_start(kSize, 480, 0.4F);
    CHECK(wide + 4800 == close + 240);
    // the time mapping inverts
    for (const float ms : {1.0F, 4.0F, 14.14F, 200.0F}) {
        CHECK(S::time_ms_for(S::time_normalized_for_ms(ms)) == Approx(ms));
    }
}

// ============================================================================================
// First-party contract
// ============================================================================================
TEST_CASE("Analyzers: parameters and presets are self-describing", "[m26][analyzer]") {
    const std::array<std::uint32_t, 4> counts{8, 8, 6, 5};
    for (std::size_t d = 0; d < kAnalyzers.size(); ++d) {
        INFO(kAnalyzers[d]);
        const auto dev = audio::create_builtin_device(kAnalyzers[d]);
        REQUIRE(dev != nullptr);
        CHECK(std::string_view(dev->id()) == kAnalyzers[d]);
        CHECK(dev->kind() == audio::DeviceKind::AudioEffect);
        CHECK(dev->has_imgui_editor());
        CHECK(dev->latency_samples() == 0);
        REQUIRE(dev->param_count() == counts[d]);
        CHECK(dev->preset_count() >= 4);
        std::vector<std::string> names;
        for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
            const auto info = dev->param_info(i);
            CHECK(info.id == i);
            CHECK(std::string(info.name).size() > 0);
            CHECK(std::string(info.group).size() > 0);
            CHECK(std::find(names.begin(), names.end(), info.name) == names.end());
            names.emplace_back(info.name);
            CHECK(dev->get_param_normalized(i) == info.default_normalized);
            for (const float n : {0.0F, info.default_normalized, 1.0F}) {
                char text[64]{};
                dev->format_param(i, n, text, sizeof(text));
                CHECK(std::string(text).size() > 0);
            }
        }
        std::vector<std::string> presets;
        for (std::uint32_t p = 0; p < dev->preset_count(); ++p) {
            CHECK(std::find(presets.begin(), presets.end(), dev->preset_name(p)) == presets.end());
            presets.emplace_back(dev->preset_name(p));
            CHECK(dev->load_preset(p));
            for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
                CHECK(dev->get_param_normalized(i) >= 0.0F);
                CHECK(dev->get_param_normalized(i) <= 1.0F);
            }
        }
        CHECK_FALSE(dev->load_preset(dev->preset_count()));
    }
    // defaults and mappings of the new parameters
    CHECK(fx::BaccanSpectrum::view_for(0.0F) == fx::SpectrumView::Curve);
    CHECK(fx::BaccanSpectrum::view_for(0.5F) == fx::SpectrumView::Spectrogram);
    CHECK(fx::BaccanSpectrum::view_for(1.0F) == fx::SpectrumView::Both);
    CHECK(fx::BaccanSpectrum::history_seconds_for(0.60206F) == Approx(8.0F).margin(0.001F));
    CHECK(fx::BaccanVectorscope::window_seconds_for(0.43759F) == Approx(0.3F).margin(0.001F));
    CHECK(fx::BaccanVectorscope::gain_db_for(0.25F) == Approx(0.0F));
    CHECK(fx::BaccanMeter::floor_db_for(0.5F) == Approx(-60.0F));
    CHECK(fx::BaccanMeter::rms_seconds_for(0.43759F) == Approx(0.3F).margin(0.001F));
    CHECK(fx::BaccanMeter::hold_seconds_for(0.0F) == 0.0F);
    CHECK(std::isinf(fx::BaccanMeter::hold_seconds_for(1.0F)));
    CHECK(fx::BaccanScope::freeze_for(0.0F) == false);
    // the spectrogram presets switch the view
    fx::BaccanSpectrum spectrum;
    REQUIRE(spectrum.load_preset(4));
    CHECK(std::string(spectrum.preset_name(4)) == "Spectrogram (8 s)");
    CHECK(fx::BaccanSpectrum::view_for(spectrum.get_param_normalized(fx::BaccanSpectrum::View)) ==
          fx::SpectrumView::Spectrogram);
}

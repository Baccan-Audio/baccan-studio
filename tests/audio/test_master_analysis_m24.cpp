// M24 stage 5: the Master analysis ring, spectrum and engine hookup.
#include "audio/audio_engine.hpp"
#include "audio/master_analysis.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <numbers>
#include <thread>
#include <vector>

using namespace baccan;
using Catch::Approx;

TEST_CASE("MasterAnalysis: pump reads what push_rt published, in order", "[audio][m24][loudness]") {
    audio::MasterAnalysis a(48000.0);
    std::vector<float> l(48000 * 5), r(48000 * 5);
    for (std::size_t i = 0; i < l.size(); ++i) {
        l[i] = r[i] = static_cast<float>(0.07 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / 48000.0));
    }
    for (std::size_t i = 0, blocks = 0; i < l.size(); i += 480, ++blocks) {
        a.push_rt(l.data() + i, r.data() + i, 480);
        if (blocks % 10 == 9) {
            a.pump();
        }
    }
    a.pump();
    CHECK(a.dropped_frames() == 0);
    CHECK(a.loudness().short_term() == Approx(20.0 * std::log10(0.07)).margin(0.15));
    a.reset_loudness();
    CHECK(std::isinf(a.loudness().integrated()));
}

TEST_CASE("MasterAnalysis: a slow reader loses the oldest audio, not the newest", "[audio][m24][loudness]") {
    audio::MasterAnalysis a(48000.0);
    std::vector<float> quiet(480, 0.0F), loud(480, 0.5F);
    for (int i = 0; i < 400; ++i) {
        a.push_rt(quiet.data(), quiet.data(), 480);
    }
    for (int i = 0; i < 100; ++i) {
        a.push_rt(loud.data(), loud.data(), 480);
    }
    a.pump();
    CHECK(a.dropped_frames() > 0);
    CHECK(a.loudness().sample_peak_db() == Approx(-6.02).margin(0.05));
}

TEST_CASE("MasterAnalysis: the spectrum shows a 1 kHz tone at its level and nothing elsewhere",
          "[audio][m24][loudness]") {
    audio::MasterAnalysis a(48000.0);
    std::vector<float> s(8192);
    for (std::size_t i = 0; i < s.size(); ++i) {
        s[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / 48000.0));
    }
    a.push_rt(s.data(), s.data(), static_cast<std::uint32_t>(s.size()));
    a.pump();
    const auto& sp = a.spectrum_db();
    std::size_t best = 0;
    for (std::size_t b = 1; b < sp.size(); ++b) {
        if (sp[b] > sp[best]) {
            best = b;
        }
    }
    CHECK(audio::MasterAnalysis::band_frequency(best) == Approx(1000.0).epsilon(0.08));
    CHECK(sp[best] == Approx(-6.0).margin(1.0));
    CHECK(sp[2] < -60.0F);
    CHECK(sp[60] < -60.0F);
}

TEST_CASE("AudioEngine feeds the Master output into the analysis", "[audio][m24][loudness]") {
    audio::AudioEngine engine;
    engine.transport().set_sample_rate(48000.0);
    engine.graph().prepare(48000.0, 256);
    engine.sync_from_project(core::make_first_playable_demo_project());
    engine.transport().set_playing(true);
    std::vector<float> l(256), r(256);
    for (int i = 0; i < 300; ++i) {
        engine.process_block(l.data(), r.data(), 256);
        if (i % 50 == 49) {
            engine.pump_master_analysis();
        }
    }
    engine.pump_master_analysis();
    CHECK(std::isfinite(engine.master_analysis().loudness().momentary()));
    CHECK(engine.master_analysis().loudness().sample_peak_db() > -40.0);
    CHECK(engine.master_analysis().loudness().sample_peak_db() < 6.0);
}

TEST_CASE("MasterAnalysis: the worker analyses off the caller's thread and publishes results",
          "[audio][m24][loudness]") {
    audio::MasterAnalysis a(48000.0);
    a.start_worker();
    REQUIRE(a.worker_running());
    std::vector<float> s(48000);
    for (std::size_t i = 0; i < s.size(); ++i) {
        s[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / 48000.0));
    }
    a.push_rt(s.data(), s.data(), static_cast<std::uint32_t>(s.size()));
    a.pump(); // a no-op while the worker runs
    audio::MasterAnalysis::Results r;
    for (int tries = 0; tries < 200; ++tries) { // the worker pumps ~30 times a second
        r = a.results();
        if (r.sample_peak_db > -7.0) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(r.sample_peak_db == Approx(-6.02).margin(0.1));
    CHECK(std::isfinite(r.momentary));
    std::size_t best = 0;
    for (std::size_t b = 1; b < r.spectrum_db.size(); ++b) {
        best = r.spectrum_db[b] > r.spectrum_db[best] ? b : best;
    }
    CHECK(audio::MasterAnalysis::band_frequency(best) == Approx(1000.0).epsilon(0.08));

    a.reset_loudness(); // applied by the worker
    for (int tries = 0; tries < 200 && !std::isinf(a.results().integrated); ++tries) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(std::isinf(a.results().integrated));
    a.stop_worker();
    CHECK_FALSE(a.worker_running());
}

TEST_CASE("MasterAnalysis: silence keeps the spectrum at the floor", "[audio][m24][loudness]") {
    audio::MasterAnalysis a(48000.0);
    std::vector<float> zero(8192, 0.0F);
    a.push_rt(zero.data(), zero.data(), static_cast<std::uint32_t>(zero.size()));
    a.pump();
    for (const float db : a.results().spectrum_db) {
        CHECK(db == -120.0F);
    }
}

// Baccan Tune stage 2: the background analysis service (progress, cancel, memory and disk cache).
#include "audio/tune_service.hpp"
#include "core/audio_stretch.hpp"
#include "core/pitch_edit.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <semaphore>
#include <thread>

using baccan::audio::TuneService;
using baccan::audio::TuneState;
using baccan::audio::TuneStatus;
using baccan::core::AudioClipBuffer;
using Catch::Approx;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

/// Notes of 220 Hz (0.3-1.0 s) and 330 Hz (1.3-2.2 s), repeated every 2.5 s.
std::shared_ptr<AudioClipBuffer> melody(double seconds = 2.5, std::uint32_t rate = 48000) {
    auto b = std::make_shared<AudioClipBuffer>();
    b->sample_rate = rate;
    b->samples_l.assign(static_cast<std::size_t>(seconds * rate), 0.0F);
    for (std::size_t i = 0; i < b->samples_l.size(); ++i) {
        const double t = std::fmod(static_cast<double>(i) / rate, 2.5);
        const double hz = t < 1.15 ? 220.0 : 330.0;
        if ((t > 0.3 && t < 1.0) || (t > 1.3 && t < 2.2)) {
            b->samples_l[i] = static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
        }
    }
    b->samples_r = b->samples_l;
    return b;
}

struct TempDir {
    fs::path path;
    explicit TempDir(const char* name) : path(fs::temp_directory_path() / name) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

TuneService::Options options(const fs::path& dir, bool disk = true) {
    TuneService::Options o;
    o.cache_dir = dir;
    o.disk_cache = disk;
    return o;
}

std::size_t file_count(const fs::path& dir) {
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(dir), fs::directory_iterator{}));
}

} // namespace

TEST_CASE("tune service analyses in the background and caches", "[tune][service]") {
    TempDir dir("baccan_tune_service_test");
    const auto buf = melody();
    {
        std::atomic<int> woken{0};
        std::binary_semaphore first_wake{0};
        TuneService service(options(dir.path));
        service.set_wake_callback([&] { if (++woken == 1) { first_wake.release(); } });
        CHECK(service.status(buf, 1.0).state == TuneState::None);

        const TuneStatus first = service.request(buf, 1.0);
        CHECK((first.state == TuneState::Queued || first.state == TuneState::Running || first.state == TuneState::Ready));
        REQUIRE(service.wait_idle(20s));
        const TuneStatus done = service.status(buf, 1.0);
        REQUIRE(done.state == TuneState::Ready);
        REQUIRE(done.result != nullptr);
        CHECK_FALSE(done.from_disk_cache);
        CHECK(done.progress == 1.0F);
        // The worker publishes the result and signals idle just before invoking the wake callback.
        REQUIRE(first_wake.try_acquire_for(5s));
        CHECK(woken.load() == 1);
        const auto& edit = *done.result->seed;
        REQUIRE(edit.notes.size() == 2);
        CHECK(edit.notes[0].detected_midi == Approx(57.0).margin(0.05));
        CHECK(edit.notes[1].detected_midi == Approx(64.02).margin(0.05));
        CHECK(edit.source_duration_s == Approx(2.5));
        CHECK(done.result->contour.hop_s == Approx(0.005).margin(1e-4));
        CHECK(edit.is_identity());

        // Asking again returns the same result at once, without analysing.
        const TuneStatus again = service.request(buf, 1.0);
        CHECK(again.state == TuneState::Ready);
        CHECK(again.result == done.result);
        CHECK(file_count(dir.path) == 1);
    }
    {
        // A new session (new service, new buffer object, same audio) reads the disk cache.
        TuneService service(options(dir.path));
        const auto copy = std::make_shared<AudioClipBuffer>(*buf);
        (void)service.request(copy, 1.0);
        REQUIRE(service.wait_idle(20s));
        const TuneStatus s = service.status(copy, 1.0);
        REQUIRE(s.state == TuneState::Ready);
        CHECK(s.from_disk_cache);
        REQUIRE(s.result->seed->notes.size() == 2);

        // The cached curve equals a fresh analysis.
        (void)service.request(copy, 1.0, true);
        REQUIRE(service.wait_idle(20s));
        const TuneStatus fresh = service.status(copy, 1.0);
        REQUIRE(fresh.state == TuneState::Ready);
        CHECK_FALSE(fresh.from_disk_cache);
        CHECK(*fresh.result->seed == *s.result->seed);
        REQUIRE(fresh.result->contour.frames.size() == s.result->contour.frames.size());
        for (std::size_t i = 0; i < fresh.result->contour.frames.size(); i += 37) {
            CHECK(fresh.result->contour.frames[i].midi == s.result->contour.frames[i].midi);
            CHECK(fresh.result->contour.frames[i].voiced == s.result->contour.frames[i].voiced);
        }
    }
    {
        // A damaged cache file is ignored and rewritten.
        for (const auto& entry : fs::directory_iterator(dir.path)) {
            std::ofstream(entry.path(), std::ios::binary | std::ios::trunc) << "BACTUNE1 garbage";
        }
        TuneService service(options(dir.path));
        (void)service.request(buf, 1.0);
        REQUIRE(service.wait_idle(20s));
        const TuneStatus s = service.status(buf, 1.0);
        REQUIRE(s.state == TuneState::Ready);
        CHECK_FALSE(s.from_disk_cache);
        CHECK(s.result->seed->notes.size() == 2);
    }
}

TEST_CASE("tune service reports source time for a stretched buffer", "[tune][service]") {
    TempDir dir("baccan_tune_scale_test");
    const auto source = melody();
    // The clip plays at half speed keeping pitch: the analysed buffer is twice as long.
    baccan::core::ClipModel clip;
    clip.kind = baccan::core::ClipKind::Audio;
    clip.playback_rate = 0.5;
    clip.preserve_pitch = true;
    baccan::core::prepare_clip_audio(clip, source);
    const auto map = baccan::core::clip_tune_map(clip, baccan::core::TempoMap(120.0));
    REQUIRE(map.buffer_scale == 0.5);
    CHECK(map.source_duration_s == Approx(2.5).margin(0.001));

    TuneService service(options(dir.path, false));
    (void)service.request(clip.audio_buffer, map.buffer_scale);
    REQUIRE(service.wait_idle(30s));
    const TuneStatus s = service.status(clip.audio_buffer, map.buffer_scale);
    REQUIRE(s.state == TuneState::Ready);
    const auto& e = *s.result->seed;
    CHECK(e.source_duration_s == Approx(2.5).margin(0.001));
    REQUIRE(e.notes.size() == 2);
    CHECK(e.notes[0].detected_midi == Approx(57.0).margin(0.1));
    CHECK(e.notes[0].source_start_s == Approx(0.3).margin(0.04));
    CHECK(e.notes[1].source_end_s == Approx(2.2).margin(0.04));
    CHECK(s.result->contour.hop_s == Approx(0.0025).margin(1e-4));
    CHECK(file_count(dir.path) == 0); // disk cache off
}

TEST_CASE("tune service cancels running and queued analyses", "[tune][service]") {
    TempDir dir("baccan_tune_cancel_test");
    TuneService service(options(dir.path));
    const auto long_one = melody(600.0); // ten minutes: far longer than the test waits
    const auto queued = melody(300.0);
    (void)service.request(long_one, 1.0);
    (void)service.request(queued, 1.0);
    const auto start = std::chrono::steady_clock::now();
    while (service.status(long_one, 1.0).state != TuneState::Running &&
           std::chrono::steady_clock::now() - start < 10s) {
        std::this_thread::sleep_for(2ms);
    }
    REQUIRE(service.status(long_one, 1.0).state == TuneState::Running);
    CHECK(service.status(queued, 1.0).state == TuneState::Queued);

    CHECK(service.cancel(queued, 1.0));
    CHECK(service.status(queued, 1.0).state == TuneState::Cancelled);
    CHECK_FALSE(service.cancel(queued, 1.0));

    const auto cancel_at = std::chrono::steady_clock::now();
    CHECK(service.cancel(long_one, 1.0));
    CHECK(service.status(long_one, 1.0).state == TuneState::Cancelled);
    REQUIRE(service.wait_idle(20s));
    CHECK(std::chrono::steady_clock::now() - cancel_at < 10s);
    CHECK(service.status(long_one, 1.0).state == TuneState::Cancelled);
    CHECK(service.status(long_one, 1.0).result == nullptr);
    CHECK((!fs::exists(dir.path) || file_count(dir.path) == 0));

    // A cancelled analysis starts again when asked.
    const auto short_one = melody();
    (void)service.request(short_one, 1.0);
    service.cancel_all();
    (void)service.request(short_one, 1.0);
    REQUIRE(service.wait_idle(30s));
    CHECK(service.status(short_one, 1.0).state == TuneState::Ready);
}

TEST_CASE("tune service: destruction while analysing, and bad input", "[tune][service]") {
    TempDir dir("baccan_tune_destroy_test");
    {
        TuneService service(options(dir.path));
        (void)service.request(melody(600.0), 1.0);
        (void)service.request(melody(600.0), 1.0);
    } // must cancel and join quickly
    TuneService service(options(dir.path));
    CHECK(service.request(nullptr, 1.0).state == TuneState::Failed);
    CHECK(service.request(std::make_shared<AudioClipBuffer>(), 1.0).state == TuneState::Failed);
    CHECK(service.request(melody(), 0.0).state == TuneState::Failed);
    CHECK_FALSE(service.cancel(nullptr, 1.0));
    CHECK(service.wait_idle(1s));
}

TEST_CASE("tune service keeps one analysis per detection setting, in memory and on disk", "[tune][service]") {
    TempDir dir("baccan_tune_service_detection_test");
    const auto buf = melody();
    baccan::tune::DetectionSettings strict = baccan::tune::detection_preset(baccan::tune::DetectionPreset::Strict);
    baccan::tune::DetectionSettings custom;
    custom.min_note_seconds = 0.8F; // longer than the first note (0.7 s)
    {
        TuneService service(options(dir.path));
        (void)service.request(buf, 1.0);
        REQUIRE(service.wait_idle(20s));
        CHECK(service.status(buf, 1.0, strict).state == TuneState::None); // not mixed up with Normal
        (void)service.request(buf, 1.0, false, strict);
        (void)service.request(buf, 1.0, false, custom);
        REQUIRE(service.wait_idle(20s));
        const TuneStatus normal = service.status(buf, 1.0);
        const TuneStatus s = service.status(buf, 1.0, strict);
        const TuneStatus c = service.status(buf, 1.0, custom);
        REQUIRE(normal.state == TuneState::Ready);
        REQUIRE(s.state == TuneState::Ready);
        REQUIRE(c.state == TuneState::Ready);
        CHECK(normal.result != s.result);
        CHECK(normal.result->seed->detection.is_default());
        CHECK(s.result->seed->detection == strict);
        CHECK(c.result->seed->detection == custom);
        // The setting reached the analysis: the 0.7 s note is too short for it.
        CHECK(normal.result->seed->notes.size() == 2);
        CHECK(c.result->seed->notes.size() == 1);
        CHECK(file_count(dir.path) == 3);
        // Normal is exactly the analysis without settings.
        CHECK(TuneService::effective_settings(TuneService::Options{}.settings, {}).notes.edge_extend_seconds ==
              TuneService::Options{}.settings.notes.edge_extend_seconds);
    }
    {
        TuneService service(options(dir.path));
        const auto copy = std::make_shared<AudioClipBuffer>(*buf);
        (void)service.request(copy, 1.0, false, strict);
        REQUIRE(service.wait_idle(20s));
        const TuneStatus s = service.status(copy, 1.0, strict);
        REQUIRE(s.state == TuneState::Ready);
        CHECK(s.from_disk_cache);
        CHECK(s.result->seed->detection == strict);
        CHECK(service.status(copy, 1.0).state == TuneState::None);
    }
}

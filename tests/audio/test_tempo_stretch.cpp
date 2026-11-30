// D-022: how clips that follow the tempo sound - offline renders (export, freeze, bounce, Save as
// sample), the live stretcher and its stand-ins, recording, Baccan Tune edits and real-time safety.
// Nothing here opens an audio device.
#include "audio/audio_engine.hpp"
#include "audio/recording_session.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "audio/tempo_stretch.hpp"
#include "audio/track_render.hpp"
#include "audio/tune_render.hpp"
#include "core/clip_tempo.hpp"
#include "core/audio_stretch.hpp"
#include "core/command_bus.hpp"
#include "core/pitch_edit.hpp"
#include "core/project_io.hpp"
#include "core/sample_library.hpp"
#include "core/wav_io.hpp"
#include "tune/render_metrics.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <numbers>
#include <thread>
#include <vector>

#include <unistd.h>

using namespace baccan;
using namespace std::chrono_literals;
using Catch::Approx;
namespace fs = std::filesystem;
namespace tt = baccan::tune::testing;

namespace {

constexpr double kSr = 48000.0;
constexpr std::uint32_t kBlock = 256;

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kSlowBuild = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kSlowBuild = true;
#else
constexpr bool kSlowBuild = false;
#endif
#else
constexpr bool kSlowBuild = false;
#endif

struct TempDir {
    fs::path path;
    explicit TempDir(const char* name)
        : path(fs::temp_directory_path() / (std::string(name) + "_" + std::to_string(::getpid()))) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    TempDir(TempDir&&) = delete;
    TempDir& operator=(TempDir&&) = delete;
};

std::shared_ptr<core::AudioClipBuffer> to_buffer(std::vector<float> mono) {
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = static_cast<std::uint32_t>(kSr);
    b->samples_r = mono;
    b->samples_l = std::move(mono);
    return b;
}

std::shared_ptr<core::AudioClipBuffer> sine(double seconds, double hz = 440.0, float level = 0.5F) {
    std::vector<float> out(static_cast<std::size_t>(seconds * kSr));
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = level * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / kSr));
    }
    return to_buffer(std::move(out));
}

/// A 4 ms burst of 2 kHz at every `period_s`, starting at 0.
std::shared_ptr<core::AudioClipBuffer> clicks(double seconds, double period_s = 0.5) {
    std::vector<float> out(static_cast<std::size_t>(seconds * kSr), 0.0F);
    const auto length = static_cast<std::size_t>(0.004 * kSr);
    for (double at = 0.0; at < seconds - 0.01; at += period_s) {
        const auto first = static_cast<std::size_t>(std::llround(at * kSr));
        for (std::size_t i = 0; i < length; ++i) {
            const double phase = static_cast<double>(i) / static_cast<double>(length);
            out[first + i] = static_cast<float>(0.9 * std::sin(std::numbers::pi * phase) *
                                                std::cos(2.0 * std::numbers::pi * 2000.0 * static_cast<double>(i) / kSr));
        }
    }
    return to_buffer(std::move(out));
}

/// Frequency of a steady tone in [from_s, to_s), from its rising zero crossings.
double frequency(const std::vector<float>& x, double from_s, double to_s) {
    double first = -1.0;
    double last = -1.0;
    int periods = -1;
    for (auto i = static_cast<std::size_t>(from_s * kSr) + 1; i < static_cast<std::size_t>(to_s * kSr) && i < x.size(); ++i) {
        if (x[i - 1] < 0.0F && x[i] >= 0.0F) {
            const double at = static_cast<double>(i - 1) +
                              static_cast<double>(-x[i - 1]) / static_cast<double>(x[i] - x[i - 1]);
            if (first < 0.0) {
                first = at;
            }
            last = at;
            ++periods;
        }
    }
    return periods > 0 ? static_cast<double>(periods) * kSr / (last - first) : 0.0;
}

double cents(double hz, double reference) { return 1200.0 * std::log2(hz / reference); }

/// Fundamental of a harmonic sound in [from_s, to_s): the strongest autocorrelation lag (80-600 Hz).
double fundamental(const std::vector<float>& x, double from_s, double to_s) {
    const auto first = static_cast<std::size_t>(from_s * kSr);
    const auto end = std::min(x.size(), static_cast<std::size_t>(to_s * kSr));
    const auto lo = static_cast<std::size_t>(kSr / 600.0);
    const auto hi = static_cast<std::size_t>(kSr / 80.0);
    REQUIRE(end > first + 2 * hi);
    std::vector<double> score(hi + 2, 0.0);
    for (std::size_t lag = lo - 1; lag <= hi + 1; ++lag) {
        double sum = 0.0;
        for (std::size_t i = first; i + hi + 1 < end; ++i) {
            sum += static_cast<double>(x[i]) * static_cast<double>(x[i + lag]);
        }
        score[lag] = sum;
    }
    const double best = *std::max_element(score.begin() + static_cast<long>(lo), score.begin() + static_cast<long>(hi));
    for (std::size_t lag = lo; lag <= hi; ++lag) { // the shortest period that explains the sound
        if (score[lag] > 0.9 * best && score[lag] >= score[lag - 1] && score[lag] >= score[lag + 1]) {
            const double d = score[lag - 1] - 2.0 * score[lag] + score[lag + 1];
            const double shift = d != 0.0 ? 0.5 * (score[lag - 1] - score[lag + 1]) / d : 0.0;
            return kSr / (static_cast<double>(lag) + shift);
        }
    }
    return 0.0;
}

/// Where the sound starts (first sample above `threshold` after silence of 40 ms), in seconds.
std::vector<double> onsets(const std::vector<float>& x, float threshold = 0.2F) {
    std::vector<double> out;
    std::size_t quiet_since = 0;
    bool armed = true;
    for (std::size_t i = 0; i < x.size(); ++i) {
        if (std::fabs(x[i]) > threshold) {
            if (armed) {
                out.push_back(static_cast<double>(i) / kSr);
                armed = false;
            }
            quiet_since = i;
        } else if (!armed && i - quiet_since > static_cast<std::size_t>(0.04 * kSr)) {
            armed = true;
        }
    }
    return out;
}

/// The largest distance (seconds) of the onsets from the timeline seconds of beats 0, 1, 2 ...
double worst_beat_error(const std::vector<float>& audio, const core::TempoMap& tempo, int beats) {
    const std::vector<double> found = onsets(audio);
    REQUIRE(found.size() == static_cast<std::size_t>(beats)); // no beat lost, none doubled
    double worst = 0.0;
    for (std::size_t i = 0; i < found.size(); ++i) {
        worst = std::max(worst, std::fabs(found[i] - tempo.seconds_at(static_cast<double>(i))));
    }
    return worst;
}

double largest_difference(const std::vector<float>& a, const std::vector<float>& b) {
    double worst = a.size() == b.size() ? 0.0 : 1e9;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        worst = std::max(worst, static_cast<double>(std::fabs(a[i] - b[i])));
    }
    return worst;
}

/// A project with one audio track holding a take "recorded" at 120 BPM from beat 0.
struct Song {
    core::CommandBus bus;
    std::uint32_t track = bus.create_track(core::TrackCategory::Audio, "Take", 0xE0A030FFU, "");
    std::uint32_t clip = 0;

    explicit Song(const std::shared_ptr<core::AudioClipBuffer>& audio, bool follow = true) {
        const double beats = static_cast<double>(audio->frame_count()) / kSr * 2.0;
        clip = bus.create_audio_clip(track, "take", 0.0, beats, "", audio, 0.0, 1.0, true,
                                     core::SourceTempo{120.0, {}}, follow);
    }
    [[nodiscard]] const core::ClipModel& model() const { return *bus.model().find_clip(track, clip); }
    [[nodiscard]] core::TempoMap tempo() const { return bus.model().transport.tempo_map(); }
    void bpm(double v) { REQUIRE(bus.set_transport_bpm(v)); }
    /// What export / freeze / stems hear: the track before its fader over [0, end_beat).
    [[nodiscard]] std::vector<float> render(double end_beat) const {
        const auto out = audio::capture_tracks(bus.model(), {track}, audio::TapPoint::PreFader, 0.0, end_beat,
                                               static_cast<std::uint32_t>(kSr));
        REQUIRE(out.size() == 1);
        return out.front().buffer->samples_l;
    }
};

struct Live {
    audio::TempoStretchService stretcher{audio::TempoStretchService::Options{5ms}};
    audio::AudioEngine engine;

    Live() {
        engine.transport().set_sample_rate(kSr);
        engine.graph().prepare(kSr, kBlock);
        engine.transport().set_metronome_enabled(false);
        engine.set_stretch_service(&stretcher);
    }
    ~Live() { engine.set_stretch_service(nullptr); }
    Live(const Live&) = delete;
    Live& operator=(const Live&) = delete;
    Live(Live&&) = delete;
    Live& operator=(Live&&) = delete;

    void sync(const core::CommandBus& bus) { engine.sync_from_project(bus.model()); }
    void idle() { REQUIRE(stretcher.wait_idle(120s)); }
    void settle(int count = 12) { // swaps a plan in and finishes any crossfade
        std::array<float, kBlock> l{};
        std::array<float, kBlock> r{};
        for (int i = 0; i < count; ++i) {
            engine.process_block(l.data(), r.data(), kBlock);
            engine.graveyard().drain();
        }
    }
    /// `seconds` of the master output from the start of the timeline (left channel).
    std::vector<float> play(double seconds) {
        engine.transport().set_loop(false, 0.0, 16.0);
        engine.transport().set_sample_position(0);
        engine.transport().set_playing(true);
        const auto frames = static_cast<std::size_t>(seconds * kSr);
        std::vector<float> out;
        out.reserve(frames + kBlock);
        std::array<float, kBlock> l{};
        std::array<float, kBlock> r{};
        while (out.size() < frames) {
            engine.process_block(l.data(), r.data(), kBlock);
            out.insert(out.end(), l.begin(), l.end());
        }
        engine.transport().set_playing(false);
        engine.graveyard().drain();
        out.resize(frames);
        return out;
    }
};

/// The same project through a fresh engine without a live stretcher (it stretches while loading).
std::vector<float> play_offline(const core::CommandBus& bus, double seconds) {
    Live offline;
    offline.engine.set_stretch_service(nullptr);
    offline.sync(bus);
    offline.settle();
    return offline.play(seconds);
}

/// Holds the stretch worker at its next progress report until opened.
class Gate {
public:
    explicit Gate(audio::TempoStretchService& service) : state_(std::make_shared<State>()) {
        service.set_progress_hook_for_tests([state = state_] {
            std::unique_lock lock(state->mutex);
            state->cv.wait(lock, [&] { return state->open; });
        });
    }
    Gate(const Gate&) = delete;
    Gate& operator=(const Gate&) = delete;
    Gate(Gate&&) = delete;
    Gate& operator=(Gate&&) = delete;
    ~Gate() { open(); }
    void open() {
        {
            const std::scoped_lock lock(state_->mutex);
            state_->open = true;
        }
        state_->cv.notify_all();
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable cv;
        bool open = false;
    };
    std::shared_ptr<State> state_;
};

} // namespace

TEST_CASE("At the tempo it was recorded at, a followed take plays bit for bit", "[tempo-follow][engine]") {
    const auto audio = sine(2.0);
    Song song(audio);
    const std::vector<float> out = song.render(4.0);
    REQUIRE(out.size() == audio->frame_count());
    CHECK(largest_difference(out, audio->samples_l) < 1e-6);
}

TEST_CASE("A followed take is played faster or slower in time and at its own pitch", "[tempo-follow][engine]") {
    Song tone(sine(8.0));
    Song beat(clicks(8.0)); // a click on each of the 16 beats at 120
    for (const double bpm : {60.0, 90.0, 126.0, 144.0, 180.0, 240.0}) {
        INFO(bpm << " BPM");
        tone.bpm(bpm);
        beat.bpm(bpm);
        CHECK(tone.model().length_beats == 16.0);
        const double seconds = 16.0 * 60.0 / bpm;
        const std::vector<float> t = tone.render(16.0);
        CHECK(static_cast<double>(t.size()) / kSr == Approx(seconds).margin(0.001));
        CHECK(std::fabs(cents(frequency(t, 0.2, seconds - 0.2), 440.0)) < 5.0);
        CHECK(*std::max_element(t.end() - 9600, t.end() - 4800) > 0.4F); // still playing at the end
        // attacks are copied where they belong
        CHECK(worst_beat_error(beat.render(16.0), beat.tempo(), 16) < 0.002);
    }
}

TEST_CASE("Pitch follows speed: a followed clip played like tape", "[tempo-follow][engine]") {
    Song tone(sine(4.0));
    Song beat(clicks(4.0));
    for (Song* song : {&tone, &beat}) {
        REQUIRE(song->bus.set_clips_tempo({{song->track, song->clip, 0.0}}, {.preserve_pitch = false}) == 1);
        song->bpm(144.0);
    }
    const std::vector<float> t = tone.render(8.0);
    CHECK(std::fabs(cents(frequency(t, 0.2, 3.0), 440.0 * 1.2)) < 1.0);
    CHECK(worst_beat_error(beat.render(8.0), beat.tempo(), 8) < 0.001); // no stretching: to the sample
}

TEST_CASE("A clip that keeps its speed is not touched by the tempo", "[tempo-follow][engine]") {
    const auto audio = sine(4.0);
    Song song(audio, false);
    song.bpm(144.0);
    const std::vector<float> out = song.render(8.0); // 8 beats at 144: the first 3.33 s of the file
    CHECK(std::fabs(cents(frequency(out, 0.2, 3.0), 440.0)) < 0.5);
    CHECK(largest_difference(out, {audio->samples_l.begin(), audio->samples_l.begin() + static_cast<long>(out.size())}) <
          1e-6);
}

TEST_CASE("A followed take stays on the beats across tempo steps and ramps", "[tempo-follow][engine]") {
    Song beat(clicks(8.0));
    Song tone(sine(8.0));
    for (Song* song : {&beat, &tone}) {
        REQUIRE(song->bus.set_tempo_point(4.0, 160.0, false));
        REQUIRE(song->bus.set_tempo_point(8.0, 100.0, true));
        REQUIRE(song->bus.set_tempo_point(14.0, 150.0, false));
    }
    CHECK(worst_beat_error(beat.render(16.0), beat.tempo(), 16) < 0.002);
    const std::vector<float> t = tone.render(16.0);
    const core::TempoMap map = tone.tempo();
    CHECK(std::fabs(cents(frequency(t, 0.2, map.seconds_at(4.0)), 440.0)) < 5.0);
    CHECK(std::fabs(cents(frequency(t, map.seconds_at(8.5), map.seconds_at(13.5)), 440.0)) < 8.0);
}

TEST_CASE("Pieces of a split followed clip play exactly like the whole", "[tempo-follow][engine]") {
    Song song(sine(8.0, 330.0));
    for (const bool ramps : {false, true}) {
        INFO("with a tempo map: " << ramps);
        song.bpm(150.0);
        if (ramps) {
            REQUIRE(song.bus.set_tempo_point(6.0, 90.0, true));
            REQUIRE(song.bus.set_tempo_point(12.0, 170.0, false));
        }
        const std::vector<float> whole = song.render(16.0);
        const auto right = song.bus.split_clip(song.track, song.clip, 7.0);
        REQUIRE(right != 0);
        CHECK(largest_difference(song.render(16.0), whole) < 1e-5);
        REQUIRE(song.bus.undo());
    }
}

TEST_CASE("Save as sample writes what a followed clip plays", "[tempo-follow][engine]") {
    Song song(clicks(4.0));
    REQUIRE(song.bus.trim_clip_start(song.track, song.clip, 2.0));
    song.bpm(150.0);
    for (const bool keep_pitch : {true, false}) {
        INFO("keep pitch " << keep_pitch);
        if (!keep_pitch) {
            REQUIRE(song.bus.set_clips_tempo({{song.track, song.clip, 0.0}}, {.preserve_pitch = false}) == 1);
        }
        CHECK(core::render_clip_sample(song.model(), song.bus.model().transport) == nullptr);
        const auto heard = audio::tuned_clip(song.model(), song.tempo());
        REQUIRE(heard.has_value());
        const auto sample = core::render_clip_sample(*heard, song.bus.model().transport);
        REQUIRE(sample != nullptr);
        const std::vector<float> track = song.render(8.0);
        const auto first = static_cast<std::size_t>(std::llround(song.tempo().seconds_at(2.0) * kSr));
        const std::vector<float> part(track.begin() + static_cast<long>(first), track.end());
        CHECK(static_cast<double>(sample->frame_count()) == Approx(static_cast<double>(part.size())).margin(2));
        std::vector<float> saved = sample->samples_l;
        saved.resize(part.size());
        CHECK(largest_difference(saved, part) < 2e-3);
    }
}

TEST_CASE("Freeze and bounce renders follow later tempo changes", "[tempo-follow][engine]") {
    TempDir dir("baccan_tempo_freeze");
    Song song(clicks(4.0));
    REQUIRE(audio::freeze_track(song.bus, song.track, dir.path, static_cast<std::uint32_t>(kSr), 0.0));
    const core::TrackModel* track = song.bus.model().find_track(song.track);
    REQUIRE(track->frozen_clips.size() == 1);
    CHECK(track->frozen_clips.front().follow_tempo);
    CHECK(track->frozen_clips.front().source_tempo.bpm == Approx(120.0));
    song.bpm(144.0);
    CHECK(worst_beat_error(song.render(8.0), song.tempo(), 8) < 0.002); // stretched once
    REQUIRE(song.bus.unfreeze_track(song.track));

    // bounced at 144 (already stretched), then back to 120
    const std::uint32_t copy = audio::bounce_track(song.bus, song.track, dir.path, static_cast<std::uint32_t>(kSr), 0.0);
    REQUIRE(copy != 0);
    const core::ClipModel& bounced = song.bus.model().find_track(copy)->clips.front();
    CHECK(bounced.follow_tempo);
    CHECK(bounced.source_tempo.bpm == Approx(144.0));
    CHECK(bounced.length_beats == Approx(8.0));
    song.bpm(120.0);
    song.track = copy;
    CHECK(worst_beat_error(song.render(8.0), song.tempo(), 8) < 0.004); // stretched twice

    // saved and loaded again, the frozen / bounced audio still follows
    const fs::path file = dir.path / "song.baccan";
    std::string error;
    REQUIRE(core::save_project_file(song.bus.model(), file, &error));
    auto loaded = core::load_project_file(file, &error);
    REQUIRE(loaded.has_value());
    CHECK(loaded->find_track(copy)->clips.front().follow_tempo);
    CHECK(loaded->find_track(copy)->clips.front().source_tempo == bounced.source_tempo);
}

TEST_CASE("A saved and reopened project plays its followed clips the same", "[tempo-follow][engine]") {
    TempDir dir("baccan_tempo_reopen");
    Song song(sine(4.0));
    const fs::path wav = dir.path / "take.wav";
    const auto audio = sine(4.0);
    REQUIRE(core::write_wav_file(wav, audio->samples_l.data(), audio->samples_r.data(), audio->frame_count(),
                                 audio->sample_rate, core::WavBitDepth::Float32));
    core::CommandBus bus;
    const auto track = bus.create_track(core::TrackCategory::Audio, "Take", 0xE0A030FFU, "");
    REQUIRE(bus.create_audio_clip(track, "take", 0.0, 8.0, wav.string(), audio, 0.0, 1.0, true,
                                  core::SourceTempo{120.0, {}}, true) != 0);
    REQUIRE(bus.set_transport_bpm(144.0));
    const auto render = [track](const core::ProjectModel& p) {
        return audio::capture_tracks(p, {track}, audio::TapPoint::PreFader, 0.0, 8.0, 48000).front().buffer->samples_l;
    };
    const std::vector<float> before = render(bus.model());
    for (const char* name : {"song.baccan", "song.baccan.json"}) {
        INFO(name);
        std::string error;
        REQUIRE(core::save_project_file(bus.model(), dir.path / name, &error));
        const auto loaded = core::load_project_file(dir.path / name, &error);
        REQUIRE(loaded.has_value());
        CHECK(largest_difference(render(*loaded), before) < 1e-6);
    }
}

TEST_CASE("Recording remembers its tempo and follows the project", "[tempo-follow][recording]") {
    TempDir dir("baccan_tempo_record");
    audio::AudioEngine engine;
    engine.transport().set_sample_rate(kSr);
    engine.graph().prepare(kSr, kBlock);
    engine.transport().set_metronome_enabled(false);
    core::CommandBus bus;
    const auto track = bus.create_track(core::TrackCategory::Audio, "Voice", 0xE0A030FFU, "");
    REQUIRE(bus.set_track_armed(track, true));
    const auto record = [&](int blocks, double new_bpm_midway) {
        engine.sync_from_project(bus.model());
        std::array<float, kBlock> out_l{};
        std::array<float, kBlock> out_r{};
        std::array<float, kBlock> in{};
        in.fill(0.25F);
        const std::array<const float*, 2> inputs{in.data(), in.data()};
        engine.transport().set_sample_position(0);
        engine.process_block_inputs(out_l.data(), out_r.data(), kBlock, inputs.data(), 2);
        audio::RecordingSession session;
        REQUIRE(audio::start_recording(engine, bus, session, {}) == 1);
        for (int i = 0; i < blocks; ++i) {
            engine.process_block_inputs(out_l.data(), out_r.data(), kBlock, inputs.data(), 2);
            if (i == blocks / 2 && new_bpm_midway > 0.0) {
                REQUIRE(bus.set_transport_bpm(new_bpm_midway));
                engine.sync_from_project(bus.model());
            }
        }
        REQUIRE(audio::stop_recording_and_commit(engine, bus, session, dir.path) == 1);
        engine.process_block_inputs(out_l.data(), out_r.data(), kBlock, inputs.data(), 2);
        return bus.model().find_track(track)->clips.back();
    };

    const core::ClipModel take = record(375, 0.0); // 2 s at 120
    CHECK(take.follow_tempo);
    CHECK(take.preserve_pitch);
    CHECK(take.source_tempo.bpm == Approx(120.0));
    CHECK(take.source_tempo.points.empty());
    CHECK(take.length_beats == Approx(4.0).epsilon(0.02));
    CHECK(core::ClipWarp(take, bus.model().transport.tempo_map(), 2.0).identity());
    REQUIRE(bus.set_transport_bpm(144.0));
    CHECK(bus.model().find_clip(track, take.clip_id)->length_beats == take.length_beats);
    REQUIRE(bus.undo()); // the tempo
    REQUIRE(bus.undo()); // the take, one step
    CHECK(bus.model().find_track(track)->clips.empty());

    // recorded over a tempo step: the take knows both tempi and plays as recorded
    REQUIRE(bus.set_tempo_point(2.0, 90.0));
    const core::ClipModel across = record(750, 0.0);
    CHECK(across.follow_tempo);
    CHECK_FALSE(across.source_tempo.points.empty());
    const double seconds = static_cast<double>(across.audio_buffer->frame_count()) / kSr;
    CHECK(core::ClipWarp(across, bus.model().transport.tempo_map(), seconds).identity());
    CHECK(bus.model().transport.tempo_map().seconds_at(across.start_beat + across.length_beats) ==
          Approx(bus.model().transport.tempo_map().seconds_at(across.start_beat) + seconds).margin(1e-4));

    // the tempo edited during the take: no single description, so it keeps its own speed
    const core::ClipModel edited = record(375, 133.0);
    CHECK_FALSE(edited.follow_tempo);
    CHECK(edited.source_tempo.known());
}

TEST_CASE("A tempo change never waits for the stretch and the clip stays in time meanwhile",
          "[tempo-follow][live]") {
    Song beat(clicks(8.0));
    Live live;
    live.sync(beat.bus);
    live.idle(); // 120: nothing to stretch
    CHECK(live.stretcher.status(beat.track, beat.clip).state == audio::StretchState::NotStretched);

    Gate gate(live.stretcher);
    beat.bpm(144.0);
    live.sync(beat.bus);
    CHECK(live.stretcher.pending() == 1);
    CHECK(live.stretcher.status(beat.track, beat.clip).state == audio::StretchState::Rendering);
    live.settle();
    audio::reset_rt_alloc_violations();
    const double seconds = beat.tempo().seconds_at(16.0);
    // the stand-in: the file read at the new speed, on the beats to the sample
    CHECK(worst_beat_error(live.play(seconds), beat.tempo(), 16) < 0.001);
    CHECK(audio::rt_alloc_violations() == 0);

    gate.open();
    live.idle();
    CHECK(live.stretcher.status(beat.track, beat.clip).state == audio::StretchState::Ready);
    live.settle();
    audio::reset_rt_alloc_violations();
    const std::vector<float> after = live.play(seconds);
    CHECK(audio::rt_alloc_violations() == 0);
    CHECK(largest_difference(after, play_offline(beat.bus, seconds)) < 1e-6); // what is heard is exported

    // and an earlier rendering stays in time under a newer tempo
    Gate hold(live.stretcher);
    beat.bpm(100.0);
    live.sync(beat.bus);
    live.settle();
    CHECK(worst_beat_error(live.play(beat.tempo().seconds_at(16.0)), beat.tempo(), 16) < 0.005);
    hold.open();
    live.idle();
    live.settle();
    CHECK(largest_difference(live.play(beat.tempo().seconds_at(16.0)),
                             play_offline(beat.bus, beat.tempo().seconds_at(16.0))) < 1e-6);
}

TEST_CASE("The pitch stand-in follows the speed and is replaced during playback without a jump",
          "[tempo-follow][live]") {
    Song tone(sine(8.0, 220.0));
    tone.bpm(144.0);
    Live live;
    Gate gate(live.stretcher);
    live.sync(tone.bus);
    live.settle();
    live.engine.transport().set_sample_position(0);
    live.engine.transport().set_playing(true);
    std::vector<float> out;
    std::array<float, kBlock> l{};
    std::array<float, kBlock> r{};
    audio::reset_rt_alloc_violations();
    const auto run = [&](double seconds) {
        for (std::size_t n = 0; n < static_cast<std::size_t>(seconds * kSr / kBlock); ++n) {
            live.engine.process_block(l.data(), r.data(), kBlock);
            out.insert(out.end(), l.begin(), l.end());
        }
    };
    run(1.0);
    gate.open();
    REQUIRE(live.stretcher.wait_idle(60s));
    run(1.0);
    live.engine.transport().set_playing(false);
    CHECK(audio::rt_alloc_violations() == 0);
    CHECK(std::fabs(cents(frequency(out, 0.2, 0.9), 220.0 * 1.2)) < 3.0);
    CHECK(std::fabs(cents(frequency(out, 1.2, 1.9), 220.0)) < 5.0);
    float peak = 0.0F;
    float step = 0.0F;
    for (std::size_t i = 4800; i < out.size(); ++i) {
        peak = std::max(peak, std::fabs(out[i]));
        step = std::max(step, std::fabs(out[i] - out[i - 1]));
    }
    // no click: no sample-to-sample step larger than the tone itself makes
    CHECK(step < peak * static_cast<float>(2.0 * std::numbers::pi * 270.0 / kSr) * 1.5F);
}

TEST_CASE("Dragging the tempo of long takes returns at once and ends up right", "[tempo-follow][live]") {
    // five minutes on each of two tracks
    Song song(sine(300.0, 220.0, 0.2F));
    const auto second = song.bus.create_track(core::TrackCategory::Audio, "Two", 0xE0A030FFU, "");
    REQUIRE(song.bus.create_audio_clip(second, "two", 0.0, 600.0, "", clicks(300.0), 0.0, 1.0, true,
                                       core::SourceTempo{120.0, {}}, true) != 0);
    Live live;
    live.sync(song.bus);
    double slowest_ms = 0.0;
    for (int bpm = 121; bpm <= 144; ++bpm) {
        const auto before = std::chrono::steady_clock::now();
        REQUIRE(song.bus.set_transport_bpm(bpm, true)); // the BPM field being dragged
        live.sync(song.bus);
        slowest_ms = std::max(slowest_ms, std::chrono::duration<double, std::milli>(
                                              std::chrono::steady_clock::now() - before).count());
        std::this_thread::sleep_for(8ms);
    }
    song.bus.break_coalescing();
    INFO("slowest tempo step: " << slowest_ms << " ms");
    CHECK(slowest_ms < (kSlowBuild ? 200.0 : 20.0));
    live.idle();
    CHECK(live.stretcher.status(song.track, song.clip).state == audio::StretchState::Ready);
    live.settle();
    const std::vector<float> heard = live.play(3.0);
    CHECK(largest_difference(heard, play_offline(song.bus, 3.0)) < 1e-6);
    // one undo step takes the whole drag back
    REQUIRE(song.bus.undo());
    CHECK(song.bus.model().transport.bpm == 120.0);
}

TEST_CASE("Pitch edits of a followed clip are heard at the same beats after a tempo change",
          "[tempo-follow][tune]") {
    TempDir dir("baccan_tempo_tune");
    audio::TuneService::Options options;
    options.cache_dir = dir.path;
    audio::set_offline_tune_options(options);
    // two sung notes: A3 on beats 0-3, C4 on beats 4-7 (at 120)
    const auto f0 = [](double t) { return t < 2.0 ? 220.0 : tt::hz_of_midi(60.0); };
    Song song(to_buffer(tt::voice(kSr, 4.0, f0, tt::note_env({{0.05, 1.9}, {2.05, 3.9}}))));
    const auto analysis = audio::TuneService::analyze_now(*song.model().audio_buffer, 1.0, options);
    REQUIRE(analysis != nullptr);
    REQUIRE(analysis->seed->notes.size() == 2);
    tune::EditNote second = analysis->seed->notes[1];
    second.offset_cents = 300.0F; // C4 -> D#4
    REQUIRE(song.bus.update_pitch_notes(song.track, song.clip, analysis->seed, {second}));
    const auto edit = song.model().pitch_edit;

    song.bpm(150.0);
    CHECK(song.model().pitch_edit == edit); // edits belong to the source: nothing to redo
    const std::vector<float> out = song.render(8.0);
    const auto hz = [&](double from_beat, double to_beat) {
        return fundamental(out, song.tempo().seconds_at(from_beat), song.tempo().seconds_at(to_beat));
    };
    CHECK(std::fabs(cents(hz(1.0, 3.0), 220.0)) < 15.0);
    CHECK(std::fabs(cents(hz(5.0, 7.0), tt::hz_of_midi(63.0))) < 15.0);

    // live, with both renderers: what is heard is what is exported
    audio::TuneService service(options);
    audio::TuneRenderService renderer(service);
    Live live;
    live.engine.set_tune_renderer(&renderer);
    live.sync(song.bus);
    REQUIRE(renderer.wait_idle(60s));
    live.idle();
    live.settle(40);
    audio::reset_rt_alloc_violations();
    const std::vector<float> heard = live.play(3.0);
    CHECK(audio::rt_alloc_violations() == 0);
    CHECK(largest_difference(heard, play_offline(song.bus, 3.0)) < 1e-4);

    // a new edit reaches the stretched audio
    second.offset_cents = -200.0F;
    REQUIRE(song.bus.update_pitch_notes(song.track, song.clip, analysis->seed, {second}));
    live.sync(song.bus);
    REQUIRE(renderer.wait_idle(60s));
    live.idle();
    live.settle(40);
    const std::vector<float> again = live.play(3.0);
    CHECK(std::fabs(cents(fundamental(again, song.tempo().seconds_at(5.0), song.tempo().seconds_at(7.0)),
                          tt::hz_of_midi(58.0))) < 15.0);
    live.engine.set_tune_renderer(nullptr);
}

TEST_CASE("An audition of a followed clip sounds like the timeline, not like tape", "[tempo-follow][live]") {
    Song tone(sine(8.0, 220.0));
    tone.bpm(144.0);
    Live live;
    live.sync(tone.bus);
    live.idle();
    live.settle();
    // what the pitch editor's Solo asks for: frames of the clip's audio at the clip's speed
    live.engine.start_clip_audition(tone.model().audio_buffer, nullptr, 48000, 4 * 48000, 1.2, 1.0F);
    std::vector<float> out;
    std::array<float, kBlock> l{};
    std::array<float, kBlock> r{};
    while (live.engine.is_auditioning() && out.size() < 5 * 48000) {
        live.engine.process_block(l.data(), r.data(), kBlock);
        out.insert(out.end(), l.begin(), l.end());
    }
    CHECK(std::fabs(cents(frequency(out, 0.2, 2.0), 220.0)) < 5.0);
    CHECK(static_cast<double>(out.size()) / kSr == Approx(3.0 / 1.2).margin(0.05)); // as long as on the timeline
}

TEST_CASE("While a stretch is pending an audition keeps the pitch", "[tempo-follow][live]") {
    Song tone(sine(8.0, 220.0));
    tone.bpm(144.0);
    Live live;
    Gate gate(live.stretcher);
    live.sync(tone.bus);
    live.settle();
    live.engine.start_clip_audition(tone.model().audio_buffer, nullptr, 48000, 2 * 48000, 1.2, 1.0F);
    std::vector<float> out;
    std::array<float, kBlock> l{};
    std::array<float, kBlock> r{};
    while (live.engine.is_auditioning() && out.size() < 3 * 48000) {
        live.engine.process_block(l.data(), r.data(), kBlock);
        out.insert(out.end(), l.begin(), l.end());
    }
    CHECK(std::fabs(cents(frequency(out, 0.1, 0.9), 220.0)) < 1.0);
}

TEST_CASE("Two clips of one take share a rendering and removed clips are forgotten", "[tempo-follow][live]") {
    Song song(sine(4.0));
    song.bpm(144.0);
    const auto right = song.bus.split_clip(song.track, song.clip, 4.0);
    REQUIRE(right != 0);
    Live live;
    live.sync(song.bus);
    live.idle();
    const auto first = live.stretcher.current_rendering(song.model().audio_buffer.get());
    REQUIRE(first != nullptr);
    CHECK(live.stretcher.status(song.track, right).state == audio::StretchState::Ready);
    CHECK(audio::render_stretched_audio(song.model(), song.tempo()) == first); // export reuses it
    // keep the pitch off: no rendering wanted any more
    REQUIRE(song.bus.set_clips_tempo({{song.track, song.clip, 0.0}, {song.track, right, 0.0}},
                                     {.preserve_pitch = false}) == 2);
    live.sync(song.bus);
    CHECK(live.stretcher.current_rendering(song.model().audio_buffer.get()) == nullptr);
    CHECK(live.stretcher.pending() == 0);
    REQUIRE(song.bus.undo()); // back at once, from the cache
    live.sync(song.bus);
    CHECK(live.stretcher.pending() == 0);
    CHECK(live.stretcher.status(song.track, right).state == audio::StretchState::Ready);
}

// Not part of the suite: `baccan_tests "[.tempo-measure]"` prints what was measured for the report.
TEST_CASE("Measurements of the stretch", "[.tempo-measure]") {
    Song tone(sine(8.0));
    Song beat(clicks(8.0));
    std::printf("\n%8s %14s %14s %16s %14s\n", "BPM", "pitch cents", "level dB", "worst beat ms", "ripple dB");
    for (const double bpm : {60.0, 90.0, 110.0, 126.0, 132.0, 144.0, 180.0, 240.0}) {
        tone.bpm(bpm);
        beat.bpm(bpm);
        const double seconds = 16.0 * 60.0 / bpm;
        const std::vector<float> t = tone.render(16.0);
        double sum = 0.0;
        double low = 1e9;
        double high = 0.0;
        for (std::size_t at = 9600; at + 960 < t.size() - 9600; at += 960) { // 20 ms windows
            double e = 0.0;
            for (std::size_t i = at; i < at + 960; ++i) {
                e += static_cast<double>(t[i]) * static_cast<double>(t[i]);
            }
            e = std::sqrt(e / 960.0);
            sum += e;
            low = std::min(low, e);
            high = std::max(high, e);
        }
        const double mean = sum / std::floor(static_cast<double>(t.size() - 19200 - 1) / 960.0);
        std::printf("%8.0f %14.2f %14.2f %16.1f %14.2f\n", bpm, cents(frequency(t, 0.2, seconds - 0.2), 440.0),
                    20.0 * std::log10(mean / (0.5 / std::numbers::sqrt2)),
                    1000.0 * worst_beat_error(beat.render(16.0), beat.tempo(), 16), 20.0 * std::log10(high / low));
    }
    // Steady tones: what is left of the stretched audio once the original partials (free phase,
    // fitted over 100 ms) are taken away.
    const std::vector<std::pair<const char*, std::vector<std::pair<double, double>>>> sounds{
        {"bass 55 Hz", {{55.0, 0.4}, {110.0, 0.2}}},
        {"voice-like 196 Hz", {{196.0, 0.3}, {392.0, 0.2}, {588.0, 0.12}, {784.0, 0.08}}},
        {"three-note chord", {{220.0, 0.2}, {277.18, 0.2}, {329.63, 0.2}}},
    };
    std::printf("%20s %8s %14s\n", "sound", "ratio", "clean (dB)");
    for (const auto& [name, partials] : sounds) {
        std::vector<float> x(static_cast<std::size_t>(6.0 * kSr), 0.0F);
        for (std::size_t i = 0; i < x.size(); ++i) {
            for (const auto& [hz, level] : partials) {
                x[i] += static_cast<float>(level * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / kSr));
            }
        }
        const auto audio = to_buffer(std::move(x));
        for (const double ratio : {0.5, 0.75, 0.9, 1.1, 1.2, 1.5, 2.0}) {
            const auto out = core::time_warp(*audio, 6.0 / ratio, [ratio](double u) { return u * ratio; });
            double whole = 0.0;
            double left = 0.0;
            for (std::size_t at = 9600; at + 4800 + 9600 < out->frame_count(); at += 4800) {
                std::vector<double> rest(out->samples_l.begin() + static_cast<long>(at),
                                         out->samples_l.begin() + static_cast<long>(at + 4800));
                for (const double v : rest) {
                    whole += v * v;
                }
                for (const auto& partial : partials) {
                    const double step = 2.0 * std::numbers::pi * partial.first / kSr;
                    double a = 0.0;
                    double b = 0.0;
                    for (std::size_t i = 0; i < rest.size(); ++i) {
                        a += rest[i] * std::cos(step * static_cast<double>(i));
                        b += rest[i] * std::sin(step * static_cast<double>(i));
                    }
                    a *= 2.0 / 4800.0;
                    b *= 2.0 / 4800.0;
                    for (std::size_t i = 0; i < rest.size(); ++i) {
                        rest[i] -= a * std::cos(step * static_cast<double>(i)) + b * std::sin(step * static_cast<double>(i));
                    }
                }
                for (const double v : rest) {
                    left += v * v;
                }
            }
            std::printf("%20s %8.2f %14.1f\n", name, ratio, 10.0 * std::log10(whole / (left + 1e-12)));
        }
    }
    for (const double length : {30.0, 180.0, 300.0}) {
        const auto audio = sine(length, 220.0);
        const auto before = std::chrono::steady_clock::now();
        const auto out = core::time_warp(*audio, length / 1.2, [](double u) { return u * 1.2; });
        std::printf("stretching %.0f s of stereo audio: %.2f s\n", length,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - before).count());
    }
}

TEST_CASE("A stretch longer than two hours is refused, not made (AUDIT_2 M6)", "[tempo-follow]") {
    core::AudioClipBuffer in;
    in.sample_rate = 48000;
    in.samples_l.assign(48000, 0.25F);
    in.samples_r = in.samples_l;
    // A received project at tempo 20 with a take marked 999 BPM asks for about 50 times its length.
    const double seconds = 2.0 * 3600.0 + 1.0;
    CHECK(core::time_warp(in, seconds, [seconds](double u) { return u / seconds; }) == nullptr);
    // Up to the limit it is made as before.
    const auto fine = core::time_warp(in, 4.0, [](double u) { return u / 4.0; });
    REQUIRE(fine != nullptr);
    CHECK(fine->frame_count() == 4U * 48000U);
}

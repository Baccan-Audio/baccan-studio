// Baccan Tune stages 3 and 4: the live preview (slot, worker, crossfades, cancellation, real-time
// safety, latency) and the clip integration (timeline playback, export, freeze, bounce, stems, Save
// as sample, undo, clip editing, project reload). Nothing here opens an audio device.
#include "audio/audio_engine.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "audio/track_render.hpp"
#include "audio/tune_render.hpp"
#include "core/audio_codecs.hpp"
#include "core/audio_stretch.hpp"
#include "core/command_bus.hpp"
#include "core/pitch_edit.hpp"
#include "core/project_io.hpp"
#include "core/sample_library.hpp"
#include "tune/render_metrics.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>

#include <unistd.h>

using namespace baccan;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
namespace tt = baccan::tune::testing;

namespace {

constexpr double kSr = 48000.0;
constexpr std::uint32_t kBlock = 256;

// AddressSanitizer / ThreadSanitizer slow the renderer several times over: limits on speed are
// only meaningful in a normal build.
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
    explicit TempDir(const char* name) // per process: two test runs at once must not share it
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
};

std::shared_ptr<core::AudioClipBuffer> to_buffer(const std::vector<float>& mono) {
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = static_cast<std::uint32_t>(kSr);
    b->samples_l = mono;
    b->samples_r = mono;
    return b;
}

/// Three touching sung notes (A3, C4, B3), 2.4 s.
std::shared_ptr<core::AudioClipBuffer> phrase() {
    const auto f0 = [](double t) {
        const double midi = t < 0.8 ? 57.0 : (t < 1.5 ? 60.0 : 59.0);
        return tt::vibrato_hz(tt::hz_of_midi(midi), t, 5.5, 30.0);
    };
    return to_buffer(tt::voice(kSr, 2.4, f0, tt::note_env({{0.1, 2.3}})));
}

/// One steady A3 for the whole length.
std::shared_ptr<core::AudioClipBuffer> long_note(double seconds) {
    return to_buffer(tt::voice(kSr, seconds, [](double) { return 220.0; },
                               tt::note_env({{0.05, seconds - 0.05}})));
}

/// A project with one audio track and one clip of `buffer` at beat 0 (120 bpm), and the analysis.
struct Session {
    TempDir dir;
    audio::TuneService analysis;
    core::CommandBus bus;
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    std::shared_ptr<const audio::PitchAnalysis> found;

    static audio::TuneService::Options options(const fs::path& d) {
        audio::TuneService::Options o;
        o.cache_dir = d;
        return o;
    }

    Session(const char* name, std::shared_ptr<core::AudioClipBuffer> buffer, double rate = 1.0, bool preserve = true)
        : dir(name), analysis(options(dir.path)) {
        audio::set_offline_tune_options(options(dir.path));
        track = bus.create_track(core::TrackCategory::Audio, "Voice", 0xE0A030FFU);
        const double beats = static_cast<double>(buffer->frame_count()) / kSr / rate * 2.0;
        clip = bus.create_audio_clip(track, "take", 0.0, beats, "", buffer, 0.0, rate, preserve);
        const core::ClipTuneMap map = core::clip_tune_map(model(), bus.model().transport.tempo_map());
        found = audio::TuneService::analyze_now(*model().audio_buffer, map.buffer_scale, options(dir.path));
        REQUIRE(found != nullptr);
        REQUIRE_FALSE(found->seed->notes.empty());
    }

    [[nodiscard]] const core::ClipModel& model() const { return *bus.model().find_clip(track, clip); }
    [[nodiscard]] const tune::PitchEdit& edit() const {
        return model().pitch_edit != nullptr ? *model().pitch_edit : *found->seed;
    }
    /// Shifts note `index` to `cents` from where it was sung (one undo step unless `drag`).
    void shift(std::size_t index, float cents, bool drag = false) {
        tune::EditNote n = edit().notes.at(index);
        n.offset_cents = cents;
        REQUIRE(bus.update_pitch_notes(track, clip, found->seed, {n}, drag));
    }
};

/// A live engine with a background renderer (nothing starts an audio device).
struct Live {
    audio::TuneRenderService renderer;
    audio::AudioEngine engine;
    std::uint64_t clock_blocks = 0;

    explicit Live(Session& s, const audio::TuneRenderService::Options& o = {}) : renderer(s.analysis, o) {
        engine.transport().set_sample_rate(kSr);
        engine.graph().prepare(kSr, kBlock);
        engine.transport().set_metronome_enabled(false);
        engine.set_tune_renderer(&renderer);
    }
    ~Live() { engine.set_tune_renderer(nullptr); }
    Live(const Live&) = delete;
    Live& operator=(const Live&) = delete;

    void sync(const Session& s) { engine.sync_from_project(s.bus.model()); }
    void idle() { REQUIRE(renderer.wait_idle(60s)); }
    void blocks(int count) {
        std::array<float, kBlock> l{};
        std::array<float, kBlock> r{};
        for (int i = 0; i < count; ++i) {
            engine.process_block(l.data(), r.data(), kBlock);
            engine.graveyard().drain();
        }
    }
};

/// Holds the render worker at its next chunk until opened (and opens when the test ends, however
/// it ends, so a failing check cannot leave the worker stuck).
class Gate {
public:
    explicit Gate(audio::TuneRenderService& renderer) : state_(std::make_shared<State>()) {
        renderer.set_chunk_hook_for_tests([state = state_] {
            ++state->chunks;
            std::unique_lock lock(state->mutex);
            state->waiting.store(true);
            state->cv.wait(lock, [&] { return state->open; });
        });
    }
    Gate(const Gate&) = delete;
    Gate& operator=(const Gate&) = delete;
    Gate(Gate&&) = delete;
    Gate& operator=(Gate&&) = delete;
    ~Gate() { open(); }
    [[nodiscard]] bool wait_for_worker() const {
        for (int i = 0; i < 2000 && !state_->waiting.load(); ++i) {
            std::this_thread::sleep_for(5ms);
        }
        return state_->waiting.load();
    }
    void open() {
        {
            const std::scoped_lock lock(state_->mutex);
            state_->open = true;
        }
        state_->cv.notify_all();
    }
    [[nodiscard]] int chunks() const { return state_->chunks.load(); }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable cv;
        bool open = false;
        std::atomic<int> chunks{0};
        std::atomic<bool> waiting{false};
    };
    std::shared_ptr<State> state_;
};

/// Plays `frames` frames from timeline frame `from` (left channel).
std::vector<float> play(audio::AudioEngine& engine, std::size_t frames, std::uint64_t from = 0) {
    engine.transport().set_sample_position(from);
    engine.transport().set_playing(true);
    std::vector<float> out;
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

/// The same project through a fresh engine that renders edits itself, after the same idle blocks.
std::vector<float> play_offline(const Session& s, std::size_t frames, int idle_blocks) {
    audio::AudioEngine engine;
    engine.transport().set_sample_rate(kSr);
    engine.graph().prepare(kSr, kBlock);
    engine.transport().set_metronome_enabled(false);
    engine.sync_from_project(s.bus.model());
    std::array<float, kBlock> l{};
    std::array<float, kBlock> r{};
    for (int i = 0; i < idle_blocks; ++i) {
        engine.process_block(l.data(), r.data(), kBlock);
    }
    return play(engine, frames);
}

double largest_difference(const std::vector<float>& a, const std::vector<float>& b, std::size_t from = 0,
                          std::size_t to = static_cast<std::size_t>(-1)) {
    double worst = 0.0;
    for (std::size_t i = from; i < std::min({a.size(), b.size(), to}); ++i) {
        worst = std::max(worst, std::fabs(static_cast<double>(a[i]) - b[i]));
    }
    return worst;
}

double max_bend(const std::vector<float>& x) {
    double worst = 0.0;
    for (std::size_t i = 1; i + 1 < x.size(); ++i) {
        worst = std::max(worst, std::fabs(static_cast<double>(x[i + 1]) - 2.0 * x[i] + x[i - 1]));
    }
    return worst;
}

constexpr std::size_t kPlay = 118000; // 2.46 s: the whole phrase
constexpr int kSettle = 8;            // idle blocks: the swap and its 12 ms crossfade

} // namespace

// ---- The slot ------------------------------------------------------------------------------------------

TEST_CASE("a tune slot crossfades between renders and never frees on the audio thread", "[tune][render][rt]") {
    auto source = std::make_shared<core::AudioClipBuffer>();
    source->samples_l.assign(4000, 0.1F);
    source->samples_r.assign(4000, -0.1F);
    audio::Graveyard graveyard;
    audio::TuneSlot slot(source);
    const auto version = [](float value) {
        auto piece = std::make_shared<audio::TunePiece>();
        piece->first = 1000;
        piece->left.assign(2000, value);
        piece->right.assign(2000, -value);
        auto v = std::make_unique<audio::TuneVersion>();
        v->pieces.push_back(piece);
        return v;
    };
    constexpr std::uint32_t kFade = 100;
    std::uint64_t clock = 0;
    std::vector<float> heard;
    const auto block = [&](std::size_t frame) {
        const audio::ScopedRtAudioGuard guard;
        slot.begin_block_rt(clock, kFade, graveyard);
        std::size_t a = 0;
        std::size_t b = 0;
        std::array<float, 64> out{};
        for (std::uint32_t i = 0; i < 64; ++i) {
            float r = 0.0F;
            slot.read_rt(frame, i, a, b, out[i], r);
        }
        clock += 64;
        return out;
    };
    audio::reset_rt_alloc_violations();

    CHECK(block(1500)[0] == 0.1F); // nothing published: the source
    slot.publish(version(0.5F));
    slot.publish(version(0.9F)); // the audio thread never saw the first one: it is dropped
    std::array<float, 64> out = block(1500);
    CHECK(out[0] > 0.1F);
    CHECK(out[0] < 0.12F); // starts at the old sound
    for (std::size_t i = 1; i < out.size(); ++i) {
        REQUIRE(out[i] > out[i - 1]); // and moves smoothly
        REQUIRE(out[i] - out[i - 1] < 0.01F);
    }
    slot.publish(version(0.3F)); // waits for the crossfade to end
    out = block(1500);
    CHECK(out[63] == 0.9F);
    CHECK(slot.current_rt()->pieces.front()->left.front() == 0.9F);
    out = block(500); // outside the processed piece both sides are the source, bit for bit
    for (const float v : out) {
        REQUIRE(std::bit_cast<std::uint32_t>(v) == std::bit_cast<std::uint32_t>(0.1F));
    }
    CHECK(slot.current_rt()->pieces.front()->left.front() == 0.3F);

    // A full graveyard keeps the old version until there is room again.
    while (graveyard.retire(new int(0))) { // NOLINT: freed by drain()
        if (graveyard.pending_count() >= audio::Graveyard::kCapacity - 1) {
            break;
        }
    }
    int* extra = new int(0); // NOLINT
    while (graveyard.retire(extra)) {
        extra = new int(0); // NOLINT
    }
    delete extra; // NOLINT
    audio::reset_rt_alloc_violations();
    block(1500);
    block(1500);
    CHECK(slot.fading_rt()); // still holding the old version
    slot.publish(version(0.7F));
    CHECK(block(1500)[63] == 0.3F);
    graveyard.drain();
    block(1500);
    block(1500);
    block(1500);
    CHECK(block(1500)[63] == 0.7F);
    CHECK(audio::rt_alloc_violations() == 0);
    graveyard.drain();
}

// ---- Timeline playback and export ------------------------------------------------------------------------

TEST_CASE("a pitch-edited clip plays from the timeline exactly as it is exported", "[tune][render][engine]") {
    Session s("baccan_tune_render_play", phrase());
    Live live(s);
    live.sync(s);
    const std::vector<float> original = play(live.engine, kPlay);

    s.shift(1, 400.0F);
    live.sync(s);
    live.idle();
    CHECK(live.renderer.status(s.track, s.clip).state == audio::TuneRenderState::Ready);
    live.blocks(kSettle);
    const std::vector<float> edited = play(live.engine, kPlay);
    CHECK(largest_difference(edited, original) > 0.05);

    // The same through a fresh engine without a worker (what export, freeze and stems use).
    const std::vector<float> offline = play_offline(s, kPlay, kSettle);
    CHECK(largest_difference(edited, offline) < 1e-6);

    // And through the exported file.
    const fs::path wav = s.dir.path / "mix.wav";
    audio::AudioEngine::ExportOptions options;
    options.format = core::AudioExportFormat::WavFloat32;
    options.tail_beats = 0.0;
    REQUIRE(audio::AudioEngine::render_to_wav(s.bus.model(), wav, options));
    const auto file = core::load_audio_file(wav);
    REQUIRE(file != nullptr);
    CHECK(largest_difference(edited, file->samples_l, 4000) < 1e-5);

    // The edited note is heard at its new pitch, the others at theirs.
    const auto& n = s.edit().notes[1];
    const auto pitch = [&](const std::vector<float>& x, double from, double to) {
        return tt::pitch_stat(x, kSr, [](double) { return 440.0; }, from, to).median_cents;
    };
    CHECK(std::fabs(pitch(edited, n.start_s + 0.1, n.end_s - 0.1) -
                    pitch(original, n.start_s + 0.1, n.end_s - 0.1) - 400.0) < 8.0);
    CHECK(std::fabs(pitch(edited, 0.25, 0.7) - pitch(original, 0.25, 0.7)) < 1.0);
}

TEST_CASE("undo returns the timeline to the original audio, redo to the edit", "[tune][render][engine]") {
    Session s("baccan_tune_render_undo", phrase());
    Live live(s);
    live.sync(s);
    live.blocks(kSettle);
    const std::vector<float> original = play(live.engine, kPlay);
    s.shift(0, -300.0F);
    live.sync(s);
    live.idle();
    live.blocks(kSettle);
    const std::vector<float> edited = play(live.engine, kPlay);
    REQUIRE(largest_difference(edited, original) > 0.05);

    REQUIRE(s.bus.undo());
    CHECK(s.model().pitch_edit == nullptr);
    live.sync(s);
    live.idle();
    live.blocks(kSettle);
    const std::vector<float> undone = play(live.engine, kPlay);
    CHECK(largest_difference(undone, original) == 0.0);

    REQUIRE(s.bus.redo());
    live.sync(s);
    live.idle();
    live.blocks(kSettle);
    CHECK(largest_difference(play(live.engine, kPlay), edited) < 1e-6);
}

TEST_CASE("freeze, bounce, stems and Save as sample hear the pitch edit", "[tune][render][engine]") {
    Session s("baccan_tune_render_offline", phrase());
    s.shift(1, 500.0F);
    const auto expected = audio::render_tuned_audio(s.model(), s.bus.model().transport.tempo_map());
    REQUIRE(expected != nullptr);
    REQUIRE(expected->frame_count() == s.model().audio_buffer->frame_count());
    CHECK(largest_difference(expected->samples_l, s.model().audio_buffer->samples_l) > 0.05);

    // Save as sample: refused for the unrendered clip, the edited audio through `tuned_clip`.
    CHECK(core::render_clip_sample(s.model(), s.bus.model().transport) == nullptr);
    const auto tuned = audio::tuned_clip(s.model(), s.bus.model().transport.tempo_map());
    REQUIRE(tuned.has_value());
    const auto sample = core::render_clip_sample(*tuned, s.bus.model().transport);
    REQUIRE(sample != nullptr);
    CHECK(largest_difference(sample->samples_l, expected->samples_l) < 1e-6);

    // Freeze renders the track before the fader: the edited audio itself.
    core::CommandBus frozen;
    frozen.reset_model(s.bus.model());
    REQUIRE(audio::freeze_track(frozen, s.track, s.dir.path, static_cast<std::uint32_t>(kSr), 0.0));
    const core::TrackModel* track = frozen.model().find_track(s.track);
    REQUIRE(track != nullptr);
    REQUIRE(track->frozen_clips.size() == 1);
    CHECK(track->frozen_clips.front().pitch_edit == nullptr);
    CHECK(largest_difference(track->frozen_clips.front().audio_buffer->samples_l, expected->samples_l) < 1e-4);

    core::CommandBus bounced;
    bounced.reset_model(s.bus.model());
    const std::uint32_t copy = audio::bounce_track(bounced, s.track, s.dir.path, static_cast<std::uint32_t>(kSr), 0.0);
    REQUIRE(copy != 0);
    CHECK(largest_difference(bounced.model().find_track(copy)->clips.front().audio_buffer->samples_l,
                             expected->samples_l) < 1e-4);

    audio::StemOptions stems;
    stems.format = core::AudioExportFormat::WavFloat32;
    stems.include_master = false;
    stems.tail_beats = 0.0;
    const auto files = audio::export_stems(s.bus.model(), s.dir.path / "stems", stems);
    REQUIRE(files.size() == 1);
    const auto stem = core::load_audio_file(files.front());
    REQUIRE(stem != nullptr);
    core::ProjectModel untouched = s.bus.model();
    untouched.find_clip(s.track, s.clip)->pitch_edit.reset();
    const auto plain_files = audio::export_stems(untouched, s.dir.path / "plain", stems);
    REQUIRE(plain_files.size() == 1);
    CHECK(largest_difference(stem->samples_l, core::load_audio_file(plain_files.front())->samples_l) > 0.03);
}

TEST_CASE("split, trim and merge keep an edited clip sounding the same", "[tune][render][engine]") {
    Session s("baccan_tune_render_edit", phrase());
    s.shift(1, 300.0F);
    const std::vector<float> whole = play_offline(s, kPlay, 0);

    Live live(s);
    const auto settled = [&] {
        live.sync(s);
        live.idle();
        live.blocks(kSettle);
        return play(live.engine, kPlay);
    };
    CHECK(largest_difference(settled(), whole) < 1e-6);

    // Split in the middle of the edited note.
    const std::uint32_t right = s.bus.split_clip(s.track, s.clip, 2.3);
    REQUIRE(right != 0);
    CHECK(largest_difference(settled(), whole) < 1e-5);
    CHECK(live.renderer.slot(s.track, right) != nullptr);

    REQUIRE(s.bus.merge_clips(s.track, {s.clip, right}) != 0);
    CHECK(largest_difference(settled(), whole) < 1e-5);
    CHECK(live.renderer.slot(s.track, right) == nullptr); // the clip that went away is forgotten

    // Trim the start: what is left plays as before.
    REQUIRE(s.bus.trim_clip_start(s.track, s.clip, 1.0));
    CHECK(largest_difference(settled(), whole, 24100) < 1e-5);
}

TEST_CASE("a split, an undone delete and an unfreeze play the edit at once", "[tune][render][engine]") {
    Session s("baccan_tune_render_takeover", phrase());
    s.shift(1, 300.0F);
    const std::vector<float> whole = play_offline(s, kPlay, kSettle);
    Live live(s);
    live.sync(s);
    live.idle();
    live.blocks(kSettle);
    Gate gate(live.renderer); // from here on nothing long can be rendered
    // No waiting for the renderer and no idle blocks: the very first block has the edit.
    constexpr std::uint64_t kMidNote = 54000; // in the middle of the edited note, so a late
    const auto at_once = [&] {                 // swap or a fade from the old audio would show
        live.sync(s);
        return play(live.engine, 12000, kMidNote);
    };
    const std::vector<float> wanted = play(live.engine, 12000, kMidNote);
    REQUIRE(largest_difference(wanted, std::vector<float>(whole.begin() + kMidNote, whole.begin() + kMidNote + 12000)) <
            1e-5);
    const std::uint32_t right = s.bus.split_clip(s.track, s.clip, 2.3);
    REQUIRE(right != 0);
    CHECK(largest_difference(at_once(), wanted) < 1e-5);
    CHECK(live.renderer.pending() == 0);
    REQUIRE(s.bus.delete_clip(s.track, right));
    live.sync(s);
    live.blocks(1);
    REQUIRE(s.bus.undo());
    CHECK(largest_difference(at_once(), wanted) < 1e-5);
    CHECK(live.renderer.pending() == 0);
    REQUIRE(audio::freeze_track(s.bus, s.track, s.dir.path, static_cast<std::uint32_t>(kSr), 0.0));
    live.sync(s);
    live.blocks(1);
    REQUIRE(s.bus.unfreeze_track(s.track));
    CHECK(largest_difference(at_once(), wanted) < 1e-5);
    CHECK(live.renderer.pending() == 0);
}

TEST_CASE("a saved project plays its pitch edits again after loading", "[tune][render][project]") {
    Session s("baccan_tune_render_reload", phrase());
    // Loading extracts the project's audio: into the test's folder, not the user's cache.
    REQUIRE(::setenv("BACCAN_CACHE_DIR", (s.dir.path / "assets-cache").c_str(), 1) == 0);
    const struct Unset {
        ~Unset() { (void)::unsetenv("BACCAN_CACHE_DIR"); }
    } unset_afterwards;
    s.shift(2, -200.0F);
    const std::vector<float> before = play_offline(s, kPlay, kSettle);
    const fs::path file = s.dir.path / "song.baccan";
    REQUIRE(core::save_project_file(s.bus.model(), file));
    auto loaded = core::load_project_file(file);
    REQUIRE(loaded.has_value());

    Session fresh("baccan_tune_render_reload_cache", phrase()); // empty caches
    fresh.bus.reset_model(std::move(*loaded));
    Live live(fresh);
    live.sync(fresh);
    const std::uint32_t track = s.track;
    const auto first = live.renderer.status(track, s.clip).state;
    CHECK((first == audio::TuneRenderState::Analysing || first == audio::TuneRenderState::Rendering ||
           first == audio::TuneRenderState::Ready));
    live.idle();
    CHECK(live.renderer.status(track, s.clip).state == audio::TuneRenderState::Ready);
    live.blocks(kSettle);
    CHECK(largest_difference(play(live.engine, kPlay), before) < 1e-5);
}

TEST_CASE("time-stretched and varispeed clips are edited in what they play", "[tune][render][engine]") {
    for (const bool preserve : {true, false}) {
        INFO((preserve ? "keep pitch" : "varispeed"));
        const double rate = 0.8;
        Session s("baccan_tune_render_rate", long_note(1.5), rate, preserve);
        const std::vector<float> plain = play_offline(s, 80000, 0);
        s.shift(0, 300.0F);
        const std::vector<float> out = play_offline(s, 80000, 0);
        const double base = preserve ? 220.0 : 220.0 * rate;
        const auto before = tt::pitch_stat(plain, kSr, [&](double) { return base; }, 0.4, 1.2);
        const auto after = tt::pitch_stat(out, kSr, [&](double) { return base * std::exp2(0.25); }, 0.4, 1.2);
        INFO("before " << before.median_cents << ", after " << after.median_cents);
        CHECK(std::fabs(before.median_cents) < 5.0);
        CHECK(std::fabs(after.median_cents - before.median_cents) < 2.0);

        Live live(s);
        live.sync(s);
        live.idle();
        live.blocks(kSettle);
        CHECK(largest_difference(play(live.engine, 80000), out) < 1e-6);
    }
}

TEST_CASE("the editor's solo preview hears the live render", "[tune][render][engine]") {
    Session s("baccan_tune_render_solo", phrase());
    Live live(s);
    s.shift(1, 400.0F);
    live.sync(s);
    live.idle();
    const auto expected = audio::render_tuned_audio(s.model(), s.bus.model().transport.tempo_map());
    REQUIRE(expected != nullptr);
    const auto slot = live.renderer.slot(s.track, s.clip);
    REQUIRE(slot != nullptr);
    const std::size_t first = 40000;
    const std::size_t end = 70000;
    live.blocks(kSettle);
    live.engine.start_clip_audition(s.model().audio_buffer, slot, first, end, 1.0, 1.0F);
    std::vector<float> out;
    std::array<float, kBlock> l{};
    std::array<float, kBlock> r{};
    while (out.size() < end - first) {
        live.engine.process_block(l.data(), r.data(), kBlock);
        out.insert(out.end(), l.begin(), l.end());
    }
    for (std::size_t i = 500; i + 500 < end - first; ++i) {
        REQUIRE(std::fabs(out[i] - expected->samples_l[first + i]) < 1e-6F);
    }
    CHECK_FALSE(live.engine.is_auditioning());
    live.engine.graveyard().drain();
}

// ---- Real time ------------------------------------------------------------------------------------------

TEST_CASE("dragging a note while it plays never allocates on the audio thread and never clicks",
          "[tune][render][rt]") {
    Session s("baccan_tune_render_drag", phrase());
    Live live(s);
    live.sync(s);

    // What the material itself does, at rest and at the ends of the drag.
    double calm = max_bend(play(live.engine, kPlay));
    for (const float cents : {-500.0F, 500.0F}) {
        s.shift(1, cents);
        calm = std::max(calm, max_bend(play_offline(s, kPlay, 0)));
    }
    live.sync(s);
    live.idle();
    live.blocks(kSettle);

    const auto first_publications = live.renderer.status(s.track, s.clip).publications;
    std::vector<float> heard(static_cast<std::size_t>(kSr) * 60, 0.0F);
    std::atomic<bool> stop{false};
    std::atomic<std::size_t> written{0};
    live.engine.transport().set_loop(true, 0.0, 4.8);
    live.engine.transport().set_sample_position(0);
    live.engine.transport().set_playing(true);
    audio::reset_rt_alloc_violations();
    std::thread audio_thread([&] {
        std::array<float, kBlock> l{};
        std::array<float, kBlock> r{};
        std::size_t at = 0;
        while (!stop.load() && at + kBlock <= heard.size()) {
            live.engine.process_block(l.data(), r.data(), kBlock);
            std::copy(l.begin(), l.end(), heard.begin() + static_cast<std::ptrdiff_t>(at));
            at += kBlock;
            written.store(at);
            std::this_thread::sleep_for(1ms);
        }
    });
    for (int step = 0; step < 150; ++step) { // a drag up and down, one change every few blocks
        s.shift(1, static_cast<float>(500.0 * std::sin(step * 0.21)), true);
        live.sync(s);
        live.engine.graveyard().drain();
        std::this_thread::sleep_for(4ms);
    }
    s.shift(1, 200.0F, true);
    live.sync(s);
    live.idle();
    std::this_thread::sleep_for(200ms);
    stop.store(true);
    audio_thread.join();
    live.engine.graveyard().drain();
    heard.resize(written.load());

    const auto status = live.renderer.status(s.track, s.clip);
    INFO(heard.size() << " frames played, " << status.publications - first_publications << " renders heard");
    CHECK(audio::rt_alloc_violations() == 0);
    // the drag was followed while it went on
    CHECK(status.publications - first_publications > (kSlowBuild ? 0U : 40U));
    CHECK(max_bend(heard) < 1.6 * calm);                  // no click at any swap
    CHECK(heard.size() > 20000);
    // After all that, what plays is exactly the last edit.
    live.engine.transport().set_playing(false);
    live.engine.transport().set_loop(false, 0.0, 4.8);
    live.blocks(kSettle);
    CHECK(largest_difference(play(live.engine, kPlay), play_offline(s, kPlay, kSettle)) < 1e-6);
}

TEST_CASE("a long render makes way for a newer change", "[tune][render][preview]") {
    Session s("baccan_tune_render_cancel", long_note(12.0));
    audio::TuneRenderService::Options options;
    options.direct_seconds = 0.5;
    Live live(s, options);
    Gate gate(live.renderer);
    s.shift(0, 100.0F);
    live.sync(s);
    REQUIRE(gate.wait_for_worker()); // the preview is out, the full render is at its first chunk
    CHECK(live.renderer.status(s.track, s.clip).publications == 1);
    CHECK(live.renderer.status(s.track, s.clip).state == audio::TuneRenderState::Rendering);
    CHECK(live.renderer.pending() == 1);
    for (const float cents : {200.0F, 300.0F, 400.0F, 500.0F}) {
        s.shift(0, cents);
        live.sync(s);
    }
    gate.open();
    live.idle();
    // One abandoned chunk for the first edit, then only the last edit was rendered.
    const int per_render = static_cast<int>(12.0 * kSr / 8192.0) + 1;
    INFO(gate.chunks() << " chunks, a full render has about " << per_render);
    CHECK(gate.chunks() <= per_render + 2);
    const auto status = live.renderer.status(s.track, s.clip);
    CHECK(status.state == audio::TuneRenderState::Ready);
    CHECK(status.publications == 3); // two previews and one finished render

    live.blocks(kSettle);
    CHECK(largest_difference(play(live.engine, 576000), play_offline(s, 576000, kSettle)) < 1e-6);
}

TEST_CASE("a long change is previewed around the playhead first", "[tune][render][preview]") {
    Session s("baccan_tune_render_preview", long_note(10.0));
    audio::TuneRenderService::Options options;
    options.direct_seconds = 0.5;
    Live live(s, options);
    Gate gate(live.renderer);
    live.engine.transport().set_sample_position(static_cast<std::uint64_t>(6.0 * kSr));
    live.engine.transport().set_playing(true);
    s.shift(0, 700.0F);
    live.sync(s);
    REQUIRE(gate.wait_for_worker());
    live.engine.transport().set_playing(false);
    live.blocks(1);
    const auto slot = live.renderer.slot(s.track, s.clip);
    REQUIRE(slot != nullptr);
    const audio::TuneVersion* version = slot->current_rt();
    REQUIRE(version != nullptr);
    REQUIRE(version->patch != nullptr);
    const std::size_t at = static_cast<std::size_t>(6.0 * kSr);
    CHECK(version->patch->first < at);
    CHECK(version->patch->end() > at + static_cast<std::size_t>(0.7 * kSr));
    CHECK(version->patch->left.size() <= static_cast<std::size_t>(1.0 * kSr));
    // The preview is the final audio already (outside its fades).
    const auto expected = audio::render_tuned_audio(s.model(), s.bus.model().transport.tempo_map());
    REQUIRE(expected != nullptr);
    for (std::size_t i = 1000; i + 1000 < version->patch->left.size(); ++i) {
        REQUIRE(std::bit_cast<std::uint32_t>(version->patch->left[i]) ==
                std::bit_cast<std::uint32_t>(expected->samples_l[version->patch->first + i]));
    }
    gate.open();
    live.idle();
    live.blocks(kSettle);
    CHECK(slot->current_rt()->patch == nullptr);
}

TEST_CASE("the preview follows an edit within milliseconds", "[tune][render][latency]") {
    // A minute of sung notes with breaths.
    std::vector<std::pair<double, double>> spans;
    for (double t = 0.2; t + 0.6 < 60.0;) {
        for (int i = 0; i < 4 && t + 0.6 < 60.0; ++i, t += 0.55) {
            spans.emplace_back(t, t + 0.55);
        }
        t += 0.2;
    }
    const auto f0 = [](double t) {
        static constexpr int kSteps[] = {0, 2, 4, 5, 7, 5, 4, 2};
        return tt::hz_of_midi(55.0 + kSteps[static_cast<std::size_t>(t / 0.55) % 8]);
    };
    Session s("baccan_tune_render_latency", to_buffer(tt::voice(kSr, 60.0, f0, tt::note_env(spans))));
    Live live(s);
    s.shift(0, 10.0F);
    live.sync(s);
    live.idle(); // the analysis is in memory from here on
    const std::size_t note = s.edit().notes.size() / 2;
    double worst_first = 0.0;
    double worst_ready = 0.0;
    double worst_sync = 0.0;
    for (int step = 1; step <= 25; ++step) {
        s.shift(note, static_cast<float>(step * 15), true);
        const auto t0 = std::chrono::steady_clock::now();
        live.sync(s);
        worst_sync = std::max(
            worst_sync, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        live.idle();
        live.blocks(kSettle);
        const auto status = live.renderer.status(s.track, s.clip);
        worst_first = std::max(worst_first, status.first_ms);
        worst_ready = std::max(worst_ready, status.ready_ms);
    }
    // Every note at once (the "correct all" case): preview first.
    std::vector<tune::EditNote> all = s.edit().notes;
    for (tune::EditNote& n : all) {
        n.offset_cents = 150.0F;
    }
    REQUIRE(s.bus.update_pitch_notes(s.track, s.clip, s.found->seed, all));
    live.sync(s);
    live.idle();
    const auto big = live.renderer.status(s.track, s.clip);
    std::printf("[tune latency] 60 s clip, %zu notes: one note dragged: first audio %.1f ms, finished %.1f ms, "
                "engine sync %.2f ms; every note at once: preview %.1f ms, finished %.1f ms\n",
                s.edit().notes.size(), worst_first, worst_ready, worst_sync, big.first_ms, big.ready_ms);
    // Generous limits (a loaded machine); see docs/PITCH_EDITOR.md for measured values.
    if (!kSlowBuild) {
        CHECK(worst_first < 250.0);
        CHECK(big.first_ms < 2500.0);
    }
    CHECK(big.first_ms <= big.ready_ms);

    // The worst case for a drag: a minute held as one single note (one long segment).
    Session held("baccan_tune_render_latency_held", long_note(60.0));
    Live second(held);
    held.shift(0, 10.0F);
    second.sync(held);
    second.idle();
    double held_first = 0.0;
    double held_ready = 0.0;
    for (int step = 1; step <= 10; ++step) {
        held.shift(0, static_cast<float>(step * 40), true);
        second.sync(held);
        second.idle();
        second.blocks(kSettle);
        const auto status = second.renderer.status(held.track, held.clip);
        held_first = std::max(held_first, status.first_ms);
        held_ready = std::max(held_ready, status.ready_ms);
    }
    std::printf("[tune latency] a single 60 s note dragged: preview %.1f ms, finished %.1f ms\n", held_first,
                held_ready);
    if (!kSlowBuild) {
        CHECK(held_first < 1000.0);
    }
    CHECK(held_first < held_ready);
}

// Audio Editor: the background service (apply on poll, one job at a time, clipboard, samples, views,
// printing pitch edits), the engine's looping range preview and a null test of split and trim.
#include "audio/audio_edit_service.hpp"
#include "audio/audio_engine.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "audio/tune_render.hpp"
#include "audio/tune_service.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <unistd.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

using Catch::Approx;
using namespace std::chrono_literals;
namespace core = baccan::core;
namespace audio = baccan::audio;
namespace fs = std::filesystem;
using Op = core::AudioEditOp;

namespace {

constexpr std::uint32_t kRate = 48000;

std::shared_ptr<core::AudioClipBuffer> ramp(std::size_t frames) {
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = kRate;
    b->samples_l.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        b->samples_l[i] = static_cast<float>(i % 1009U) / 4000.0F;
    }
    b->samples_r = b->samples_l;
    return b;
}

struct Session {
    fs::path dir = fs::temp_directory_path() / ("baccan-edit-service-" + std::to_string(::getpid()));
    core::CommandBus bus{core::make_empty_project()};
    audio::AudioEditService service{bus};
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    int saved = 0;

    explicit Session(std::shared_ptr<core::AudioClipBuffer> buffer = ramp(2 * kRate)) {
        fs::remove_all(dir);
        fs::create_directories(dir);
        service.set_output_directory([this] { return dir / "edits"; });
        service.set_sample_directory([this] { return dir / "samples"; }, [this] { ++saved; });
        track = bus.create_track(core::TrackCategory::Audio, "Voice");
        const double beats = static_cast<double>(buffer->frame_count()) / 24000.0;
        clip = bus.create_audio_clip(track, "take", 0.0, beats, "", std::move(buffer));
        REQUIRE(clip != 0U);
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() { fs::remove_all(dir); }
    [[nodiscard]] const core::ClipModel& model() const { return *bus.model().find_clip(track, clip); }
};

} // namespace

TEST_CASE("Audio Editor service: edits are computed aside and applied by poll", "[audio-edit]") {
    Session s;
    const auto revision = s.bus.revision();
    const audio::AudioEditStatus started = s.service.start(s.track, s.clip, Op::Silence, {10, 20});
    CHECK(started.state == audio::AudioEditState::Running);
    REQUIRE(started.job != 0U);
    CHECK(s.service.busy());
    CHECK(s.bus.revision() == revision); // nothing before poll
    // One edit at a time; the running one keeps its status.
    const audio::AudioEditStatus second = s.service.start(s.track, s.clip, Op::Reverse, {});
    CHECK(second.job == 0U);
    CHECK_FALSE(second.error.empty());
    CHECK(s.service.status().job == started.job);
    REQUIRE(s.service.wait(30s));
    CHECK(s.service.status().state == audio::AudioEditState::Done);
    CHECK(s.service.status().changed);
    CHECK(s.service.status().selection == core::FrameRange{10, 20});
    CHECK(s.bus.revision() == revision + 1);
    CHECK(s.model().audio_buffer->samples_l[15] == 0.0F);
    CHECK(fs::exists(s.service.status().file));
    CHECK_FALSE(s.service.busy());

    // A geometry edit is done at once.
    const audio::AudioEditStatus split = s.service.start(s.track, s.clip, Op::Split, {500, 500});
    CHECK(split.state == audio::AudioEditState::Done);
    CHECK(split.clip_id != s.clip);

    // Cut fills the clipboard once it is applied; copy leaves the project alone.
    CHECK(s.service.clipboard() == nullptr);
    CHECK(s.service.start(s.track, s.clip, Op::Cut, {100, 300}).job != 0U);
    REQUIRE(s.service.wait(30s));
    REQUIRE(s.service.clipboard() != nullptr);
    CHECK(s.service.clipboard()->frame_count() == 200);
    const auto now = s.bus.revision();
    CHECK(s.service.start(s.track, s.clip, Op::Copy, {0, 50}).job != 0U);
    REQUIRE(s.service.wait(30s));
    CHECK_FALSE(s.service.status().changed);
    CHECK(s.bus.revision() == now);
    CHECK(s.service.clipboard()->frame_count() == 50);

    // A refusal.
    const audio::AudioEditStatus refused = s.service.start(s.track, s.clip, Op::Delete, {});
    CHECK(refused.job == 0U);
    CHECK(refused.error.find("Select") != std::string::npos);

    // The clip changes while an edit runs: dropped, reported.
    CHECK(s.service.start(s.track, s.clip, Op::Reverse, {}).job != 0U);
    REQUIRE(s.bus.delete_clip(s.track, s.clip));
    REQUIRE(s.service.wait(30s));
    CHECK(s.service.status().state == audio::AudioEditState::Failed);
}

TEST_CASE("Audio Editor service: saving a selection as a sample", "[audio-edit]") {
    Session s;
    REQUIRE(s.bus.set_clip_audio_params(s.track, s.clip, -6.0F, 0.0, 0.0));
    const auto revision = s.bus.revision();
    REQUIRE(s.service.save_selection(s.track, s.clip, {1000, 5000}).job != 0U);
    REQUIRE(s.service.wait(30s));
    REQUIRE(s.service.status().state == audio::AudioEditState::Done);
    const auto sample = core::load_audio_file(s.service.status().file);
    REQUIRE(sample != nullptr);
    CHECK(sample->frame_count() == 4000);
    CHECK(sample->samples_l[0] == Approx(s.model().audio_buffer->samples_l[1000] * std::pow(10.0F, -0.3F)));
    CHECK(s.saved == 1);
    CHECK(s.bus.revision() == revision);
}

TEST_CASE("Audio Editor service: a followed clip is saved as the timeline plays it",
          "[audio-edit][tempo-follow]") {
    Session s;
    REQUIRE(s.bus.set_transport_bpm(150.0));
    REQUIRE(s.bus.delete_clip(s.track, s.clip));
    // Two seconds of a take at 120 BPM: four beats, which at 150 last 1.6 s.
    s.clip = s.bus.create_audio_clip(s.track, "take", 0.0, 4.0, "", ramp(2 * kRate), 0.0, 1.0, true,
                                     core::SourceTempo{120.0, {}}, true);
    REQUIRE(s.clip != 0U);
    const auto revision = s.bus.revision();
    REQUIRE(s.service.save_selection(s.track, s.clip, {24000, 72000}).job != 0U); // two source beats
    REQUIRE(s.service.wait(30s));
    REQUIRE(s.service.status().state == audio::AudioEditState::Done);
    auto sample = core::load_audio_file(s.service.status().file);
    REQUIRE(sample != nullptr);
    CHECK(static_cast<double>(sample->frame_count()) == Approx(38400.0).margin(2.0)); // 0.8 s
    REQUIRE(s.service.save_selection(s.track, s.clip, {}).job != 0U);
    REQUIRE(s.service.wait(30s));
    sample = core::load_audio_file(s.service.status().file);
    REQUIRE(sample != nullptr);
    CHECK(static_cast<double>(sample->frame_count()) == Approx(76800.0).margin(2.0));
    CHECK(s.bus.revision() == revision);
}

TEST_CASE("Audio Editor service: audio to draw and measurements come in the background", "[audio-edit]") {
    Session s;
    audio::AudioEditView view = s.service.view(s.model());
    REQUIRE(s.service.wait_analysis(30s));
    view = s.service.view(s.model());
    REQUIRE(view.peaks != nullptr);
    CHECK(view.peaks->buffer() == s.model().audio_buffer);
    CHECK(view.peaks->dual_mono());
    auto stats = s.service.stats(view.peaks->buffer(), {0, kRate});
    REQUIRE(s.service.wait_analysis(30s));
    stats = s.service.stats(view.peaks->buffer(), {0, kRate});
    REQUIRE(stats.has_value());
    CHECK(stats->frames == kRate);
    CHECK(stats->peak_db == Approx(20.0 * std::log10(1008.0 / 4000.0)).margin(0.01));
    // Many requests in a row (a selection being typed) end with the last one answered.
    for (std::size_t n = 1000; n < 1200; ++n) {
        (void)s.service.stats(view.peaks->buffer(), {0, n});
    }
    REQUIRE(s.service.wait_analysis(30s));
    CHECK(s.service.stats(view.peaks->buffer(), {0, 1199}).has_value());

    // A stretched clip is drawn at its own speed, from the audio it holds, else from its file;
    // without either there is a reason.
    core::AudioClipBuffer source = *ramp(kRate);
    const fs::path file = s.dir / "source.wav";
    REQUIRE(core::write_wav_file(file, source.samples_l.data(), source.samples_r.data(), kRate));
    const auto stretched = s.bus.create_audio_clip(s.track, "slow", 8.0, 4.0, file.string(),
                                                   core::load_audio_file(file), 0.0, 0.5, true);
    const core::ClipModel clip = *s.bus.model().find_clip(s.track, stretched);
    (void)s.service.view(clip);
    REQUIRE(s.service.wait_analysis(30s));
    const audio::AudioEditView of_source = s.service.view(clip);
    REQUIRE(of_source.peaks != nullptr);
    CHECK(of_source.peaks->buffer() == clip.unstretched_audio);
    CHECK(of_source.peaks->buffer()->frame_count() == kRate);
    core::ClipModel from_file = clip;
    from_file.unstretched_audio.reset();
    core::ClipModel lost = from_file;
    lost.audio_path = (s.dir / "gone.wav").string();
    (void)s.service.view(lost);
    REQUIRE(s.service.wait_analysis(30s));
    CHECK(s.service.view(lost).peaks == nullptr);
    CHECK_FALSE(s.service.view(lost).error.empty());
}

TEST_CASE("Audio Editor service: another project lets the cached audio go", "[audio-edit]") {
    Session s;
    std::weak_ptr<const core::AudioClipBuffer> audio = s.model().audio_buffer;
    (void)s.service.view(s.model());
    (void)s.service.stats(s.model().audio_buffer, {0, 1000});
    REQUIRE(s.service.wait_analysis(30s));
    s.bus.reset_model(core::make_empty_project());
    CHECK_FALSE(audio.expired()); // still cached
    s.service.poll();
    CHECK(audio.expired());
}

TEST_CASE("Audio Editor service: printing pitch edits renders them into the audio", "[audio-edit][tune]") {
    const auto cache = fs::temp_directory_path() / ("baccan-edit-bake-" + std::to_string(::getpid()));
    fs::remove_all(cache);
    audio::TuneService::Options options;
    options.cache_dir = cache;
    audio::set_offline_tune_options(options);
    // A held A3 (220 Hz).
    auto tone = std::make_shared<core::AudioClipBuffer>();
    tone->sample_rate = kRate;
    tone->samples_l.assign(2 * kRate, 0.0F);
    for (std::size_t i = kRate / 5; i < 9 * kRate / 5; ++i) {
        const double p = 2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / kRate;
        tone->samples_l[i] = static_cast<float>(0.4 * std::sin(p) + 0.15 * std::sin(2.0 * p));
    }
    tone->samples_r = tone->samples_l;
    Session s(tone);
    const bool follows = GENERATE(false, true);
    if (follows) { // a 120 BPM take in a 150 BPM project (D-022)
        REQUIRE(s.bus.set_transport_bpm(150.0));
        REQUIRE(s.bus.delete_clip(s.track, s.clip));
        s.clip = s.bus.create_audio_clip(s.track, "take", 0.0, 4.0, "", tone, 0.0, 1.0, true,
                                         core::SourceTempo{120.0, {}}, true);
        REQUIRE(s.clip != 0U);
    }
    const auto analysis = audio::TuneService::analyze_now(*tone, 1.0, options);
    REQUIRE(analysis != nullptr);
    REQUIRE_FALSE(analysis->seed->notes.empty());
    REQUIRE(s.bus.edit_pitch(s.track, s.clip, analysis->seed, "Octave up", [](baccan::tune::PitchEdit& e) {
        for (auto& n : e.notes) {
            n.offset_cents = 1200.0F;
        }
        return true;
    }));
    const auto heard = audio::render_tuned_audio(s.model(), s.bus.model().transport.tempo_map());
    REQUIRE(heard != nullptr);

    CHECK(s.service.start(s.track, s.clip, Op::Delete, {0, 100}).error.find("pitch edits") != std::string::npos);
    REQUIRE(s.service.start(s.track, s.clip, Op::BakePitch, {}).job != 0U);
    REQUIRE(s.service.wait(60s));
    REQUIRE(s.service.status().state == audio::AudioEditState::Done);
    CHECK(s.model().pitch_edit == nullptr);
    const auto& printed = s.model().audio_buffer->samples_l;
    REQUIRE(printed.size() == heard->samples_l.size());
    CHECK(printed == heard->samples_l); // exactly what playback was
    CHECK(s.model().follow_tempo == follows);
    CHECK(s.model().length_beats == Approx(4.0));
    CHECK(s.model().source_offset_beats == Approx(0.0));
    int crossings = 0;
    for (std::size_t i = kRate / 2 + 1; i < 3 * kRate / 2; ++i) {
        crossings += printed[i - 1] <= 0.0F && printed[i] > 0.0F ? 1 : 0;
    }
    CHECK(crossings == Approx(440).margin(12));
    CHECK(s.service.start(s.track, s.clip, Op::Delete, {0, 100}).job != 0U);
    REQUIRE(s.service.wait(30s));
    fs::remove_all(cache);
}

TEST_CASE("Audio Editor preview: a range plays once or loops, from the audio thread", "[audio-edit]") {
    audio::AudioEngine engine;
    auto buffer = ramp(10000);
    constexpr std::uint32_t kBlock = 256;
    std::vector<float> l(kBlock);
    std::vector<float> r(kBlock);
    engine.process_block(l.data(), r.data(), kBlock);

    const std::uint32_t serial = engine.start_range_audition(buffer, nullptr, 2000, 3000, 1.0, 2.0F, true);
    REQUIRE(serial != 0U);
    CHECK(engine.is_range_auditioning(serial));
    std::vector<float> played;
    played.reserve(12 * kBlock);
    audio::reset_rt_alloc_violations();
    for (int block = 0; block < 12; ++block) { // 3072 samples: three passes and a bit
        engine.process_block(l.data(), r.data(), kBlock);
        played.insert(played.end(), l.begin(), l.end());
    }
    CHECK(audio::rt_alloc_violations() == 0);
    const double step = static_cast<double>(kRate) / engine.transport().sample_rate();
    REQUIRE(step == Approx(1.0));
    CHECK(engine.is_range_auditioning(serial));
    // Away from the 2 ms fades: the range at twice the level, repeating every 1000 samples.
    for (const std::size_t i : {200U, 500U, 800U}) {
        CHECK(played[i] == Approx(2.0F * buffer->samples_l[2000 + i]));
        CHECK(played[1000 + i] == Approx(played[i]));
        CHECK(played[2000 + i] == Approx(played[i]));
    }
    CHECK(std::fabs(played[1000]) < 1e-6F); // the seam is faded
    const auto position = engine.audition_position(serial);
    REQUIRE(position.has_value());
    CHECK(*position == Approx(2000 + 3072 % 1000).margin(1.0));

    // Loop off while it plays: it finishes the pass and stops.
    engine.set_audition_loop(false);
    for (int block = 0; block < 6; ++block) {
        engine.process_block(l.data(), r.data(), kBlock);
    }
    CHECK(audio::rt_alloc_violations() == 0); // wrapping, ending and retiring included
    CHECK_FALSE(engine.is_range_auditioning(serial));
    CHECK(l[100] == 0.0F);

    // Another preview replaces it; the old serial is not it.
    const std::uint32_t next = engine.start_range_audition(buffer, nullptr, 0, 500, 1.0, 1.0F, false);
    CHECK(next != serial);
    CHECK(engine.is_range_auditioning(next));
    CHECK_FALSE(engine.is_range_auditioning(serial));
    CHECK_FALSE(engine.audition_position(serial).has_value());
    engine.stop_audition();
    CHECK_FALSE(engine.is_range_auditioning(next));
    CHECK(engine.start_range_audition(nullptr, nullptr, 0, 10, 1.0, 1.0F, false) == 0U);
}

TEST_CASE("Audio Editor: split and trim null against the untouched clip in the engine", "[audio-edit]") {
    const auto render = [](core::CommandBus& bus) {
        audio::AudioEngine engine;
        engine.sync_from_project(bus.model());
        engine.submit_command(audio::EngineCommand::make_play(true));
        std::vector<float> out;
        std::vector<float> l(256);
        std::vector<float> r(256);
        for (int block = 0; block < 400; ++block) { // a little over 2 s
            engine.process_block(l.data(), r.data(), 256);
            out.insert(out.end(), l.begin(), l.end());
        }
        return out;
    };
    Session s;
    const std::vector<float> whole = render(s.bus);
    REQUIRE(s.service.start(s.track, s.clip, Op::Split, {12347, 12347}).state == audio::AudioEditState::Done);
    const std::vector<float> split = render(s.bus);
    std::size_t different = 0;
    for (std::size_t i = 0; i < whole.size(); ++i) {
        different += std::fabs(whole[i] - split[i]) > 1e-5F ? 1U : 0U;
    }
    CHECK(different == 0);

    // Trim the left piece: what remains sounds at the same moment, the rest is silent.
    REQUIRE(s.service.start(s.track, s.clip, Op::Trim, {5000, 9000}).state == audio::AudioEditState::Done);
    const std::vector<float> trimmed = render(s.bus);
    different = 0;
    for (std::size_t i = 0; i < 12000; ++i) {
        const float want = i >= 5001 && i < 8999 ? whole[i] : (i < 4999 || i > 9001 ? 0.0F : trimmed[i]);
        different += std::fabs(trimmed[i] - want) > 1e-5F ? 1U : 0U;
    }
    CHECK(different == 0);
}

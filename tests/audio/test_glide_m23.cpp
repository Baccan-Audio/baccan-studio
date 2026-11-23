#include "audio/audio_engine.hpp"
#include "audio/devices/basic_synth.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <vector>

using namespace baccan;
using Catch::Approx;

namespace {

double estimate_hz(const float* x, std::size_t n, double sr) {
    int crossings = 0;
    for (std::size_t i = 1; i < n; ++i) {
        if (x[i - 1] <= 0.0F && x[i] > 0.0F) {
            ++crossings;
        }
    }
    return static_cast<double>(crossings) * sr / static_cast<double>(n);
}

} // namespace

TEST_CASE("Synth: per-note tuning moves that note only, first tuning has no scoop", "[m23][glide]") {
    audio::BasicSynth synth;
    synth.activate(48000.0, 512);
    constexpr std::uint32_t kFrames = 9600;
    std::vector<float> l(kFrames), r(kFrames);
    std::vector<audio::NoteEvent> ev(3);
    ev[0].type = audio::NoteEventType::NoteOn;
    ev[0].key = 57; // A3 = 220 Hz
    ev[0].velocity = 0.8F;
    ev[1].type = audio::NoteEventType::NoteTuning;
    ev[1].key = 57;
    ev[1].velocity = 12.0F; // one octave up, straight away
    ev[2] = ev[1];
    ev[2].sample_offset = 4000;
    audio::ProcessContext ctx{};
    ctx.out_l = l.data();
    ctx.out_r = r.data();
    ctx.nframes = kFrames;
    ctx.sample_rate = 48000.0;
    ctx.note_events = ev.data();
    ctx.note_event_count = 3;
    synth.process(ctx);
    // The very first tuning is the starting pitch: 440 Hz from the first samples on.
    const double hz = estimate_hz(l.data() + 1000, 8000, 48000.0);
    CHECK(hz == Approx(440.0).margin(15.0));
}

TEST_CASE("Glide note renders a rising pitch (offline export)", "[m23][glide]") {
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t inst = bus.model().tracks.front().track_id;
    core::MidiNote n{1, 57, 100, 0.0, 4.0};
    n.bend_start = 0.0F;
    n.bend_end = 12.0F;
    const auto clip = bus.create_midi_clip(inst, "glide", 0.0, 4.0, {n});
    REQUIRE(clip != 0);
    REQUIRE(bus.model().find_clip(inst, clip)->notes[0].bend_end == Approx(12.0F));

    const auto dir = std::filesystem::temp_directory_path() / "baccan_glide_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto wav = dir / "glide.wav";
    REQUIRE(audio::AudioEngine::render_offline_to_wav(bus.model(), wav, 4.0, 48000));
    const auto buf = core::load_wav_file(wav);
    REQUIRE(buf != nullptr);
    // 120 BPM: the 4-beat note lasts 2 s. Early window ~ +1.8 st, late window ~ +10.2 st.
    const auto sr = static_cast<double>(buf->sample_rate);
    const auto early = estimate_hz(buf->samples_l.data() + static_cast<std::size_t>(0.2 * sr),
                                   static_cast<std::size_t>(0.2 * sr), sr);
    const auto late = estimate_hz(buf->samples_l.data() + static_cast<std::size_t>(1.6 * sr),
                                  static_cast<std::size_t>(0.2 * sr), sr);
    REQUIRE(early > 150.0);
    const double ratio = late / early;
    CHECK(ratio > 1.45);
    CHECK(ratio < 1.80);
    std::filesystem::remove_all(dir);
}

TEST_CASE("Glide survives save/load, split, trim and merge", "[m23][glide]") {
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t inst = bus.model().tracks.front().track_id;
    core::MidiNote n{1, 60, 100, 0.0, 4.0};
    n.bend_start = -2.0F;
    n.bend_end = 6.0F;
    const auto clip = bus.create_midi_clip(inst, "g", 0.0, 4.0, {n});
    REQUIRE(clip != 0);

    // JSON round trip
    const auto json_text = core::project_to_json_string(bus.model());
    const auto back = core::project_from_json_string(json_text);
    REQUIRE(back.has_value());
    CHECK(*back == bus.model());

    // Split at beat 1: the left part covers the first quarter of the curve, the right the rest.
    const auto right = bus.split_clip(inst, clip, 1.0);
    REQUIRE(right != 0);
    const auto& ln = bus.model().find_clip(inst, clip)->notes.at(0);
    const auto& rn = bus.model().find_clip(inst, right)->notes.at(0);
    CHECK(ln.bend_start == Approx(-2.0F));
    CHECK(ln.bend_end == Approx(0.0F)); // -2 + 8 * 0.25
    CHECK(rn.bend_start == Approx(0.0F));
    CHECK(rn.bend_end == Approx(6.0F));

    // Merge puts the note back together with the original curve.
    REQUIRE(bus.merge_clips(inst, {clip, right}) == clip);
    const auto& m = bus.model().find_clip(inst, clip)->notes.at(0);
    CHECK(bus.model().find_clip(inst, clip)->notes.size() == 1);
    CHECK(m.bend_start == Approx(-2.0F));
    CHECK(m.bend_end == Approx(6.0F));
    CHECK(m.length_beats == Approx(4.0));

    // Trimming the clip start keeps the slope: at beat 2 of 4 the curve is at +2.
    REQUIRE(bus.trim_clip_start(inst, clip, 2.0));
    const auto& t = bus.model().find_clip(inst, clip)->notes.at(0);
    CHECK(t.bend_start == Approx(2.0F));
    CHECK(t.bend_end == Approx(6.0F));
}

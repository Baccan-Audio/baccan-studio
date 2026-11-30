// Render in place (part of a track or all of it) and muted clips.
#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "audio/track_render.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

using namespace baccan;
using Catch::Approx;
using nlohmann::json;

namespace {

std::shared_ptr<core::AudioClipBuffer> impulse(float level) {
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = 48000;
    b->samples_l.assign(4800, 0.0F);
    b->samples_r.assign(4800, 0.0F);
    b->samples_l[0] = level;
    b->samples_r[0] = level;
    return b;
}

std::size_t count_hits(const core::AudioClipBuffer& buffer) {
    return static_cast<std::size_t>(
        std::ranges::count_if(buffer.samples_l, [](float v) { return std::fabs(v) > 1e-4F; }));
}

struct Dir {
    std::filesystem::path path;
    explicit Dir(const char* name)
        : path(std::filesystem::temp_directory_path() / (std::string(name) + std::to_string(::getpid()))) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    Dir(const Dir&) = delete;
    Dir& operator=(const Dir&) = delete;
    ~Dir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

/// An audio track with three clips: A at beat 0, C overlapping it half a beat later, B at beat 4.
struct Part {
    core::CommandBus bus{core::make_empty_project()};
    std::uint32_t track = bus.create_track(core::TrackCategory::Audio, "voice", 0xFF0000FF, "");
    std::uint32_t a = bus.create_audio_clip(track, "a", 0.0, 1.0, "", impulse(0.5F));
    std::uint32_t c = bus.create_audio_clip(track, "c", 0.5, 1.0, "", impulse(0.25F));
    std::uint32_t b = bus.create_audio_clip(track, "b", 4.0, 1.0, "", impulse(0.125F));
    const core::ClipModel& clip(std::uint32_t id) const { return *bus.model().find_clip(track, id); }
};

} // namespace

TEST_CASE("Rendering part of a track puts it on a new track below and mutes only that part",
          "[audio][render-in-place]") {
    Part p;
    Dir dir("baccan-render-part-");
    REQUIRE(p.bus.set_automation_lane_points(p.track, core::AutomationTargetKind::StripGain, -1, 0U,
                                             {{0.0, 0.5F}, {4.0, 0.9F}}, true) != 0U);
    REQUIRE(p.bus.set_automation_lane_points(p.track, core::AutomationTargetKind::DeviceParam, 0, 0U,
                                             {{0.0, 0.5F}}, true) != 0U);
    const core::ProjectModel before = p.bus.model();

    const std::uint32_t made = audio::bounce_track(p.bus, p.track, dir.path, 48000, 1.0, {p.a});
    REQUIRE(made != 0U);
    const core::TrackModel& copy = *p.bus.model().find_track(made);
    const core::TrackModel& source = *p.bus.model().find_track(p.track);
    CHECK(copy.name == "voice (render)");
    REQUIRE(copy.clips.size() == 1U);
    CHECK(copy.clips[0].start_beat == Approx(0.0));
    CHECK(copy.clips[0].length_beats == Approx(2.0)); // one beat of clip, one of tail
    CHECK(count_hits(*copy.clips[0].audio_buffer) == 1U); // the overlapping clip stayed out
    CHECK_FALSE(source.strip.mute);
    CHECK(p.clip(p.a).muted);
    CHECK_FALSE(p.clip(p.b).muted);
    CHECK_FALSE(p.clip(p.c).muted);
    for (const core::TrackModel& t : p.bus.model().tracks) { // right below the source
        if (t.track_id == p.track) {
            CHECK((&t + 1)->track_id == made);
        }
    }
    // Fader automation moves with the audio; effect automation is already in it.
    REQUIRE(copy.automation_lanes.size() == 1U);
    CHECK(copy.automation_lanes[0].target_kind == core::AutomationTargetKind::StripGain);
    CHECK(copy.automation_lanes[0].points.size() == 2U);
    CHECK(copy.automation_lanes[0].lane_id != source.automation_lanes[0].lane_id);

    REQUIRE(p.bus.undo()); // one step
    CHECK(p.bus.model() == before);
}

TEST_CASE("Muted clips are silent, are saved and are not merged with playing ones", "[audio][render-in-place]") {
    Part p;
    CHECK(p.bus.set_clips_muted({{p.track, p.a, 0.0}, {p.track, p.c, 0.0}, {p.track, p.b, 0.0}}, true) == 3U);
    CHECK(p.bus.set_clips_muted({{p.track, p.a, 0.0}}, true) == 0U); // no change: no undo step
    const auto silent = audio::capture_tracks(p.bus.model(), {p.track}, audio::TapPoint::PreFader, 0.0, 6.0, 48000);
    REQUIRE(silent.size() == 1U);
    CHECK(count_hits(*silent[0].buffer) == 0U);
    Dir dir("baccan-render-muted-");
    CHECK(audio::bounce_track(p.bus, p.track, dir.path, 48000) == 0U); // nothing left to render
    CHECK(audio::bounce_track(p.bus, p.track, dir.path, 48000, 1.0, {p.a}) == 0U);

    const std::string saved = core::project_to_json_string(p.bus.model());
    const auto loaded = core::project_from_json_string(saved);
    REQUIRE(loaded.has_value());
    CHECK(loaded->find_clip(p.track, p.a)->muted);

    core::CommandBus midi{core::make_empty_project()};
    const std::uint32_t keys = midi.create_track(core::TrackCategory::Instrument, "keys", 0xFF0000FF, "baccan.synth");
    const std::uint32_t first = midi.create_midi_clip(keys, "1", 0.0, 4.0);
    const std::uint32_t second = midi.create_midi_clip(keys, "2", 4.0, 4.0);
    REQUIRE(midi.set_clips_muted({{keys, second, 0.0}}, true) == 1U);
    CHECK(midi.merge_clips(keys, {first, second}) == 0U);
    CHECK(midi.merge_track_clips(keys) == 0);
}

TEST_CASE("Muting a clip while it plays releases its held note", "[audio][render-in-place]") {
    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t keys = bus.create_track(core::TrackCategory::Instrument, "keys", 0xFF0000FF, "baccan.synth");
    core::MidiNote note;
    note.pitch = 57;
    note.start_beat = 0.0;
    note.length_beats = 64.0;
    const std::uint32_t clip = bus.create_midi_clip(keys, "pad", 0.0, 64.0, {note});
    audio::AudioEngine engine;
    engine.transport().set_sample_rate(48000.0);
    engine.graph().prepare(48000.0, 256);
    engine.sync_from_project(bus.model());
    engine.transport().set_metronome_enabled(false);
    engine.transport().set_playing(true);
    std::vector<float> l(256);
    std::vector<float> r(256);
    const auto peak_over = [&](int blocks) {
        float peak = 0.0F;
        for (int i = 0; i < blocks; ++i) {
            engine.process_block(l.data(), r.data(), 256);
            for (const float v : l) {
                peak = std::max(peak, std::fabs(v));
            }
        }
        return peak;
    };
    CHECK(peak_over(100) > 0.01F);
    REQUIRE(bus.set_clips_muted({{keys, clip, 0.0}}, true) == 1U);
    engine.sync_from_project(bus.model());
    engine.sync_from_project(bus.model()); // a second sync before the audio thread looks must not lose it
    (void)peak_over(750);                  // four seconds: any release has ended
    CHECK(peak_over(50) < 1e-4F);
    engine.graveyard().drain();
}

TEST_CASE("Renders made in the same second keep their own files", "[audio][render-in-place]") {
    Part p;
    Dir dir("baccan-render-names-");
    const std::uint32_t first = audio::bounce_track(p.bus, p.track, dir.path, 48000, 1.0, {p.a});
    const std::uint32_t second = audio::bounce_track(p.bus, p.track, dir.path, 48000, 1.0, {p.b});
    REQUIRE(first != 0U);
    REQUIRE(second != 0U);
    const core::ClipModel& one = p.bus.model().find_track(first)->clips[0];
    const core::ClipModel& two = p.bus.model().find_track(second)->clips[0];
    CHECK(one.audio_path != two.audio_path);
    const auto reread = core::load_audio_file(one.audio_path);
    REQUIRE(reread != nullptr);
    CHECK(reread->samples_l[0] == Approx(0.5F)); // still clip a's audio
}

TEST_CASE("Muting a clip away from the playhead leaves held notes alone", "[audio][render-in-place]") {
    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t keys = bus.create_track(core::TrackCategory::Instrument, "keys", 0xFF0000FF, "baccan.synth");
    core::MidiNote note;
    note.pitch = 57;
    note.start_beat = 0.0;
    note.length_beats = 64.0;
    REQUIRE(bus.create_midi_clip(keys, "pad", 0.0, 64.0, {note}) != 0U);
    const std::uint32_t later = bus.create_midi_clip(keys, "later", 80.0, 4.0);
    audio::AudioEngine engine;
    engine.transport().set_sample_rate(48000.0);
    engine.graph().prepare(48000.0, 256);
    engine.sync_from_project(bus.model());
    engine.transport().set_metronome_enabled(false);
    engine.transport().set_playing(true);
    std::vector<float> l(256);
    std::vector<float> r(256);
    const auto peak_over = [&](int blocks) {
        float peak = 0.0F;
        for (int i = 0; i < blocks; ++i) {
            engine.process_block(l.data(), r.data(), 256);
            for (const float v : l) {
                peak = std::max(peak, std::fabs(v));
            }
        }
        return peak;
    };
    CHECK(peak_over(100) > 0.01F);
    REQUIRE(bus.set_clips_muted({{keys, later, 0.0}}, true) == 1U);
    engine.sync_from_project(bus.model());
    (void)peak_over(750);
    CHECK(peak_over(50) > 0.01F);
    engine.graveyard().drain();
}

TEST_CASE("MCP: clip_set_muted and render in place of selected clips", "[mcp][render-in-place]") {
    audio::AudioEngine engine;
    Part p;
    p.bus.set_change_listener([&engine](const core::ProjectModel& m) { engine.sync_from_project(m); });
    engine.sync_from_project(p.bus.model());
    ai::McpServer mcp(p.bus, engine);
    Dir dir("baccan-render-mcp-");
    mcp.set_recording_context(nullptr, [&dir]() { return dir.path; });
    const auto call = [&mcp](const std::string& tool, const json& args) {
        const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                       {"params", {{"name", tool}, {"arguments", args}}}};
        return json::parse(mcp.handle_jsonrpc_message(req.dump()))["result"]["structuredContent"];
    };
    const json ref = json::array({{{"track_id", p.track}, {"clip_id", p.b}}});
    CHECK(call("clip_set_muted", {{"clips", ref}, {"muted", true}})["changed"] == 1);
    CHECK(p.clip(p.b).muted);
    CHECK(call("clip_set_muted", {{"clips", ref}})["ok"] == false);
    CHECK(call("clip_set_muted", {{"clips", json::array({{{"track_id", p.track}, {"clip_id", 999}}})},
                                  {"muted", true}})["ok"] == false);
    CHECK(call("track_bounce", {{"track_id", p.track}, {"clip_ids", json::array()}})["ok"] == false);
    CHECK(call("track_bounce", {{"track_id", p.track}, {"clip_ids", json::array({999})}})["ok"] == false);
    const auto done = call("track_bounce", {{"track_id", p.track}, {"clip_ids", json::array({p.a})}});
    REQUIRE(done["ok"] == true);
    CHECK(p.clip(p.a).muted);
    CHECK_FALSE(p.clip(p.c).muted);
}

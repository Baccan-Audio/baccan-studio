// Project harmony: key and chords of the project's MIDI, and the MCP resource that serves them.

#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_harmony.hpp"
#include "core/project_io.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

using namespace baccan;
using core::HarmonySelection;
using core::ProjectHarmony;
using nlohmann::json;

namespace {

/// A project built by hand, ids allocated as the CommandBus would.
struct Song {
    core::ProjectModel project;

    std::uint32_t track(const std::string& name, const std::string& plugin = "baccan.synth",
                        core::TrackCategory kind = core::TrackCategory::Instrument) {
        core::TrackModel t;
        t.track_id = project.next_track_id++;
        t.name = name;
        t.kind = kind;
        if (kind == core::TrackCategory::Instrument) {
            t.instrument = core::DeviceInstanceModel{project.next_instance_id++, plugin, {}, "", 0};
        }
        project.tracks.push_back(std::move(t));
        return project.tracks.back().track_id;
    }

    std::uint32_t clip(std::uint32_t track_id, const std::string& name, double start, double length,
                       core::ClipKind kind = core::ClipKind::Midi) {
        core::ClipModel c;
        c.clip_id = project.next_clip_id++;
        c.kind = kind;
        c.name = name;
        c.start_beat = start;
        c.length_beats = length;
        project.find_track(track_id)->clips.push_back(std::move(c));
        return project.next_clip_id - 1;
    }

    void note(std::uint32_t track_id, std::uint32_t clip_id, int pitch, double start, double length) {
        core::MidiNote n;
        n.note_id = project.next_note_id++;
        n.pitch = static_cast<std::uint8_t>(pitch);
        n.start_beat = start;
        n.length_beats = length;
        project.find_clip(track_id, clip_id)->notes.push_back(n);
    }

    /// One bar per chord (block chords), `bar_beats` long.
    void chords(std::uint32_t track_id, std::uint32_t clip_id, const std::vector<std::vector<int>>& bars,
                double bar_beats = 4.0, double offset = 0.0) {
        for (std::size_t i = 0; i < bars.size(); ++i) {
            for (const int pitch : bars[i]) {
                note(track_id, clip_id, pitch, offset + static_cast<double>(i) * bar_beats, bar_beats);
            }
        }
    }
};

const std::vector<std::vector<int>> kDmDmBbF{{38, 50, 53, 57}, {38, 50, 53, 57}, {34, 46, 50, 53}, {41, 53, 57, 60}};
const std::vector<std::vector<int>> kGCDG{{43, 55, 59, 62}, {48, 52, 55, 60}, {50, 54, 57, 62}, {43, 55, 59, 62}};

/// 132 BPM: chords (Dm Dm Bb F), a melody, and a drum track full of F# / C# hits.
struct BandSong : Song {
    std::uint32_t chords_track, melody_track, drum_track;
    std::uint32_t chords_clip, melody_clip, drum_clip;

    BandSong() {
        project.transport.bpm = 132.0;
        chords_track = track("Keys");
        melody_track = track("Lead");
        drum_track = track("Drums", "baccan.drums");
        chords_clip = clip(chords_track, "Chords", 0.0, 16.0);
        melody_clip = clip(melody_track, "Melody", 0.0, 16.0);
        drum_clip = clip(drum_track, "Beat", 0.0, 16.0);
        chords(chords_track, chords_clip, kDmDmBbF);
        const std::vector<int> line{74, 77, 81, 77, 74, 76, 77, 74, 74, 70, 77, 74, 72, 69, 72, 77};
        for (std::size_t i = 0; i < line.size(); ++i) {
            note(melody_track, melody_clip, line[i], static_cast<double>(i), 1.0);
        }
        for (int i = 0; i < 64; ++i) {
            for (const int pad : {42, 44, 49}) { // F#, G#, C#
                note(drum_track, drum_clip, pad, i * 0.25, 0.5);
            }
        }
    }
};

bool warned(const ProjectHarmony& c, const std::string& text) {
    return std::ranges::any_of(c.warnings, [&](const std::string& w) { return w.find(text) != std::string::npos; });
}

} // namespace

TEST_CASE("Whole project: key and progression", "[harmony][project]") {
    BandSong song;
    const ProjectHarmony c = core::analyze_project_harmony(song.project);
    CHECK(c.key == "D minor");
    CHECK(c.key_confidence > 0.5);
    CHECK(c.progression == "Dm | Dm | Bb | F");
    CHECK(c.roman_progression == "i | i | VI | III");
    CHECK(c.selection_bars == 4);
    CHECK(c.first_bar == 1);
    CHECK(c.start_beat == 0.0);
    CHECK(c.end_beat == 16.0);
    CHECK(c.instruments == std::vector<std::string>{"Keys", "Lead"});
    CHECK(warned(c, "drum track 'Drums'"));
    CHECK(c.note_count == 32);
    CHECK_FALSE(c.monophonic);
    REQUIRE(c.chords.size() == 3); // Dm spans two bars
    CHECK(c.chords[0].length_beats == 8.0);

    const json j = c.to_json();
    CHECK(j.at("chords").at(0).at("symbol") == "Dm");
    CHECK(j.at("chords").at(0).at("quality") == "min");
    CHECK(j.at("chords").at(0).at("bar") == 1);
    CHECK(j.at("sources").size() == 3);
}

TEST_CASE("Drum notes never reach the key detection", "[harmony][project]") {
    BandSong song;
    const ProjectHarmony c = core::analyze_project_harmony(song.project);
    const auto drums = std::ranges::find_if(c.sources, [](const core::HarmonySource& s) { return s.track == "Drums"; });
    REQUIRE(drums != c.sources.end());
    CHECK(drums->excluded == "drums");
    CHECK_FALSE(drums->used);
    CHECK(drums->notes == 192);

    // The same notes on a pitched track do change the answer, so the exclusion matters.
    song.project.find_track(song.drum_track)->name = "Counter";
    song.project.find_track(song.drum_track)->instrument->plugin_id = "baccan.synth";
    const ProjectHarmony polluted = core::analyze_project_harmony(song.project);
    CHECK(polluted.note_count == 224);
    CHECK(polluted.key != c.key);

    // A selection of drums alone has nothing to say about harmony.
    BandSong again;
    const ProjectHarmony only = core::analyze_project_harmony(again.project, {{again.drum_track}, {}});
    CHECK(only.key.empty());
    CHECK(only.note_count == 0);
    CHECK(warned(only, "no pitched MIDI notes"));
}

TEST_CASE("Drum tracks are recognised by instrument or name", "[harmony][project]") {
    const auto drum = [](const std::string& name, const std::string& plugin) {
        core::TrackModel t;
        t.name = name;
        t.instrument = core::DeviceInstanceModel{1, plugin, {}, "", 0};
        return core::is_drum_track(t);
    };
    CHECK(drum("Track 1", "baccan.drums"));
    CHECK(drum("Track 1", "com.vendor.DrumSampler"));
    CHECK(drum("Channel 10", "builtin.basic_synth"));
    CHECK(drum("Drums", "builtin.basic_synth"));
    CHECK(drum("Hi-Hat", "baccan.synth"));
    CHECK(drum("Kick 2", "baccan.synth"));
    CHECK(drum("Percussion", "baccan.synth"));
    CHECK_FALSE(drum("Lead", "baccan.synth"));
    CHECK_FALSE(drum("Steel Drum", "baccan.synth"));
    CHECK_FALSE(drum("Drum and Bass Lead", "baccan.synth"));
    CHECK_FALSE(drum("Sidekick Pad", "baccan.synth"));
    CHECK_FALSE(drum("Channel 1", "builtin.basic_synth"));
}

TEST_CASE("Selection by track id and by clip id", "[harmony][project]") {
    BandSong song;
    // a second chord clip later on the same track, in G major
    const std::uint32_t later = song.clip(song.chords_track, "Bridge", 32.0, 16.0);
    song.chords(song.chords_track, later, kGCDG);

    const ProjectHarmony melody = core::analyze_project_harmony(song.project, {{song.melody_track}, {}});
    CHECK(melody.key == "D minor");
    CHECK(melody.monophonic);
    CHECK(melody.note_count == 16);
    CHECK(melody.selection_bars == 4);
    CHECK(melody.instruments == std::vector<std::string>{"Lead"});
    CHECK(warned(melody, "single melody"));

    const ProjectHarmony by_clip = core::analyze_project_harmony(song.project, {{}, {later}});
    CHECK(by_clip.key == "G major");
    CHECK(by_clip.progression == "G | C | D | G");
    CHECK(by_clip.first_bar == 9);
    CHECK(by_clip.start_beat == 32.0);
    REQUIRE(by_clip.sources.size() == 1);
    CHECK(by_clip.sources[0].clip == "Bridge");
    CHECK(by_clip.chords.front().start_beat == 32.0);

    // the whole track covers both clips and the silence between them
    const ProjectHarmony by_track = core::analyze_project_harmony(song.project, {{song.chords_track}, {}});
    CHECK(by_track.sources.size() == 2);
    CHECK(by_track.selection_bars == 12);
    CHECK(by_track.note_count == 32);
    CHECK(by_track.progression.find("N.C.") != std::string::npos);

    // union: a clip plus a track
    const ProjectHarmony both =
        core::analyze_project_harmony(song.project, {{song.melody_track}, {song.chords_clip}});
    CHECK(both.sources.size() == 2);
    CHECK(both.progression == "Dm | Dm | Bb | F");
}

TEST_CASE("Empty projects, empty selections and unknown ids", "[harmony][project]") {
    core::ProjectModel empty;
    const ProjectHarmony none = core::analyze_project_harmony(empty);
    CHECK(none.key.empty());
    CHECK(none.key_confidence == 0.0);
    CHECK(none.progression.empty());
    CHECK(none.selection_bars == 0);
    CHECK(warned(none, "the project has no clips"));

    BandSong song;
    const ProjectHarmony wrong = core::analyze_project_harmony(song.project, {{99}, {123}});
    CHECK(wrong.explicit_selection);
    CHECK(wrong.sources.empty()); // never the whole project instead
    CHECK(wrong.key.empty());
    CHECK(warned(wrong, "track 99 does not exist"));
    CHECK(warned(wrong, "clip 123 does not exist"));
    CHECK(warned(wrong, "nothing in the selection"));

    const std::uint32_t bare = song.track("Empty");
    CHECK(warned(core::analyze_project_harmony(song.project, {{bare}, {}}), "'Empty' has no clips"));

    // absurd positions (broken files, hostile arguments) stay bounded
    const std::uint32_t far = song.clip(bare, "Far", 1e18, 4.0);
    CHECK(core::analyze_project_harmony(song.project, {{}, {far}}).selection_bars == 0);
    const std::uint32_t endless = song.clip(bare, "Endless", 0.0, 1e18);
    const ProjectHarmony capped = core::analyze_project_harmony(song.project, {{}, {endless}});
    CHECK(capped.selection_bars == 4096);
    CHECK(warned(capped, "only the first 4096 bars"));
}

TEST_CASE("Audio clips and muted tracks are reported", "[harmony][project]") {
    BandSong song;
    const std::uint32_t vocals = song.track("Vocals", "", core::TrackCategory::Audio);
    song.clip(vocals, "Take 1", 0.0, 32.0, core::ClipKind::Audio);
    const ProjectHarmony c = core::analyze_project_harmony(song.project);
    CHECK(warned(c, "1 audio clip is not analysed yet"));
    CHECK(c.selection_bars == 8); // the audio still counts for the analysed range
    CHECK(c.key == "D minor");

    const ProjectHarmony only = core::analyze_project_harmony(song.project, {{vocals}, {}});
    CHECK(only.key.empty());
    CHECK(warned(only, "audio clip"));

    song.project.find_track(song.melody_track)->strip.mute = true;
    const ProjectHarmony muted = core::analyze_project_harmony(song.project);
    CHECK(warned(muted, "muted track 'Lead'"));
    CHECK(muted.note_count == 16);
    // pointing at a muted track analyses it
    CHECK(core::analyze_project_harmony(song.project, {{song.melody_track}, {}}).note_count == 16);
    for (core::TrackModel& track : song.project.tracks) {
        track.strip.mute = true;
    }
    CHECK(warned(core::analyze_project_harmony(song.project), "every clip is muted"));
}

TEST_CASE("Notes outside their clip are not heard; overlapping clips are all analysed", "[harmony][project]") {
    Song song;
    const std::uint32_t t = song.track("Keys");
    const std::uint32_t c = song.clip(t, "A", 4.0, 8.0);
    song.chords(t, c, kDmDmBbF); // bars 3 and 4 lie beyond the clip end
    ProjectHarmony ctx = core::analyze_project_harmony(song.project);
    CHECK(ctx.note_count == 8);
    CHECK(ctx.progression == "Dm | Dm");
    CHECK(ctx.first_bar == 2);

    const std::uint32_t d = song.clip(t, "B", 8.0, 4.0);
    song.chords(t, d, {kDmDmBbF[0]});
    ctx = core::analyze_project_harmony(song.project);
    CHECK(ctx.note_count == 12);
    CHECK(warned(ctx, "overlapping clips on 'Keys'"));
}

TEST_CASE("Too few notes are flagged, not turned into a key", "[harmony][project]") {
    Song song;
    const std::uint32_t t = song.track("Lead");
    const std::uint32_t c = song.clip(t, "Idea", 0.0, 4.0);
    song.note(t, c, 62, 0.0, 1.0);
    song.note(t, c, 65, 1.0, 1.0);
    ProjectHarmony ctx = core::analyze_project_harmony(song.project);
    CHECK(ctx.key.empty());
    CHECK(ctx.alternative_key.empty());
    CHECK(warned(ctx, "only 2 notes"));

    // between the minimum and a comfortable amount: a key, called a guess
    const std::vector<int> more{69, 67, 65, 64, 62, 62};
    for (std::size_t i = 0; i < more.size(); ++i) {
        song.note(t, c, more[i], 2.0 + static_cast<double>(i) * 0.25, 0.25);
    }
    ctx = core::analyze_project_harmony(song.project);
    CHECK_FALSE(ctx.key.empty());
    CHECK(warned(ctx, "the key is a guess"));
    CHECK(ctx.key_confidence <= 0.5);
}

TEST_CASE("Bars follow the signature map", "[harmony][project]") {
    Song waltz;
    waltz.project.transport.time_sig_num = 3;
    const std::uint32_t t = waltz.track("Keys");
    const std::uint32_t c = waltz.clip(t, "Waltz", 0.0, 24.0);
    waltz.chords(t, c, kGCDG, 3.0);
    waltz.chords(t, c, kGCDG, 3.0, 12.0);
    ProjectHarmony ctx = core::analyze_project_harmony(waltz.project);
    CHECK(ctx.selection_bars == 8);
    CHECK(ctx.key == "G major");
    CHECK(ctx.progression == "G | C | D | G | G | C | D | G");

    Song jig;
    jig.project.transport.signature_points = {{16.0, 6, 8}};
    const std::uint32_t u = jig.track("Keys");
    const std::uint32_t d = jig.clip(u, "Jig", 16.0, 12.0);
    jig.chords(u, d, kGCDG, 3.0);
    ctx = core::analyze_project_harmony(jig.project, {{u}, {}});
    CHECK(ctx.first_bar == 5);
    CHECK(ctx.selection_bars == 4);
    CHECK(ctx.progression == "G | C | D | G");
}

TEST_CASE("Scrapyard Orbit demo: D minor, Dm Bb C A, drums excluded", "[harmony][project][demo]") {
    const std::filesystem::path file =
        std::filesystem::path(__FILE__).parent_path() / ".." / ".." / "assets" / "demo" / "scrapyard_orbit.baccan";
    std::string error;
    const auto project = core::load_project_file(file, &error);
    INFO(error);
    REQUIRE(project.has_value());
    const ProjectHarmony c = core::analyze_project_harmony(*project);
    CHECK(c.key == "D minor"); // composed in D Dorian over Dm9 | Bbmaj7 | C6 | A7sus4 -> A7
    CHECK(warned(c, "drum track 'Drums'"));
    CHECK(c.selection_bars == 32);

    // Ground truth from tools/demo_songs/scrapyard_orbit.py: the chord root of each bar repeats D, Bb, C, A.
    const int roots[4] = {2, 10, 0, 9};
    int right = 0;
    for (const core::ChordSpan& span : c.chords) {
        const int from = static_cast<int>(std::llround(span.start_beat * 2.0));
        const int to = static_cast<int>(std::llround((span.start_beat + span.length_beats) * 2.0));
        for (int half = from; half < to; ++half) {
            right += !span.no_chord && span.root_pc == roots[(half / 8) % 4] ? 1 : 0;
        }
    }
    WARN("scrapyard_orbit: key " << c.key << " (confidence " << c.key_confidence << ", alternative "
                                 << c.alternative_key << "), chord roots right on " << right << "/256 half-beats; "
                                 << c.progression);
    CHECK(right >= 230); // 90 %

    // One track at a time shows less of the song. A different key may then be read (rootless
    // stabs really do spell A minor chords), but never as a confident answer.
    for (const core::TrackModel& track : project->tracks) {
        const ProjectHarmony one = core::analyze_project_harmony(*project, {{track.track_id}, {}});
        if (one.key.empty()) {
            continue;
        }
        WARN("  " << track.name << " alone: " << one.key << " " << one.key_confidence << " (alternative "
                  << one.alternative_key << ")");
        if (one.key != "D minor") {
            CHECK(one.key_confidence <= 0.6);
        }
    }

    // Cost of one call, for the UI (reported, not asserted).
    const auto begin = std::chrono::steady_clock::now();
    constexpr int kCalls = 20;
    for (int i = 0; i < kCalls; ++i) {
        CHECK(core::analyze_project_harmony(*project).selection_bars == 32);
    }
    const std::chrono::duration<double, std::milli> spent = std::chrono::steady_clock::now() - begin;
    WARN("analyze_project_harmony on the whole demo (" << c.note_count << " pitched notes): "
                                                        << spent.count() / kCalls << " ms per call");
}

// ---- MCP surface --------------------------------------------------------------------------------

namespace {

struct McpSong {
    audio::AudioEngine engine;
    core::CommandBus bus;
    ai::McpServer mcp{bus, engine};
    std::uint32_t keys = 0;
    std::uint32_t clip = 0;

    McpSong() {
        keys = bus.create_track(core::TrackCategory::Instrument, "Harmony Keys", 0xE0A030FFU);
        clip = bus.create_midi_clip(keys, "Verse", 0.0, 16.0);
        for (std::size_t bar = 0; bar < kGCDG.size(); ++bar) {
            for (const int pitch : kGCDG[bar]) {
                bus.add_midi_note(keys, clip, static_cast<std::uint8_t>(pitch), 100, static_cast<double>(bar) * 4.0,
                                  4.0);
            }
        }
    }

    json request(const std::string& method, const json& params) {
        const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return json::parse(mcp.handle_jsonrpc_message(req.dump()));
    }
    json tool(const std::string& name, const json& args) {
        return request("tools/call", {{"name", name}, {"arguments", args}}).at("result");
    }
    std::optional<json> read(const std::string& uri) {
        const json res = request("resources/read", {{"uri", uri}});
        if (!res.contains("result")) {
            return std::nullopt;
        }
        return json::parse(res.at("result").at("contents").at(0).at("text").get<std::string>());
    }
};

} // namespace

TEST_CASE("MCP: baccan://analysis/harmony is read-only", "[harmony][project][mcp]") {
    McpSong s;
    const std::uint64_t revision_before = s.bus.revision();
    const core::ProjectModel before = s.bus.model();

    const json resources = s.request("resources/list", json::object()).at("result").at("resources");
    CHECK(std::ranges::any_of(resources,
                              [](const json& r) { return r.at("uri") == "baccan://analysis/harmony"; }));
    const auto whole = s.read("baccan://analysis/harmony");
    REQUIRE(whole.has_value());
    CHECK(whole->at("key") == "G major");
    CHECK(whole->at("chords").size() == 4);
    CHECK_FALSE(whole->contains("params")); // the harmony part only
    const auto picked = s.read("baccan://analysis/harmony?tracks=" + std::to_string(s.keys) +
                               "&clips=" + std::to_string(s.clip));
    REQUIRE(picked.has_value());
    CHECK(picked->at("sources").size() == 1);
    const auto missing = s.read("baccan://analysis/harmony?tracks=77,78");
    REQUIRE(missing.has_value());
    CHECK(missing->at("sources").empty());
    CHECK_FALSE(s.read("baccan://analysis/harmony?tracks=abc").has_value());
    CHECK_FALSE(s.read("baccan://analysis/harmony?tracks=").has_value());
    CHECK_FALSE(s.read("baccan://analysis/harmony?nope=1").has_value());
    CHECK_FALSE(s.read("baccan://analysis/harmonyx").has_value());

    CHECK(s.bus.revision() == revision_before);
    CHECK(s.bus.model() == before);
}

#include "core/app_settings.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"

#include <nlohmann/json.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>

#include <unistd.h>

using namespace baccan::core;

namespace {
std::filesystem::path temp_dir(const char* name) {
    const auto dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("Project file names", "[m20]") {
    CHECK(with_project_extension("song").string() == "song.baccan");
    CHECK(with_project_extension("song.json").string() == "song.baccan");
    CHECK(with_project_extension("song.baccan").string() == "song.baccan");
    CHECK(with_project_extension("SONG.BACCAN").string() == "SONG.BACCAN");
    // Legacy extension is migrated to the new one when a name is normalized.
    CHECK(with_project_extension("song.baccan.json").string() == "song.baccan");
    CHECK(with_project_extension("/music/My Song.baccan.json").string() == "/music/My Song.baccan");
    CHECK(with_project_extension("").empty());
    CHECK(project_display_name("/tmp/My Song.baccan") == "My Song");
    CHECK(project_display_name("/tmp/My Song.baccan.json") == "My Song");
    CHECK(project_display_name("/tmp/odd.json") == "odd");
    CHECK(project_display_name("") == "Untitled");
    CHECK(is_legacy_project_file("/a/b.baccan.json"));
    CHECK(is_legacy_project_file("/a/B.BACCAN.JSON"));
    CHECK_FALSE(is_legacy_project_file("/a/b.baccan"));
}

TEST_CASE("Project files carry a format marker; legacy files still open", "[m21]") {
    const auto dir = temp_dir("baccan_format_test");
    const ProjectModel project = make_first_playable_demo_project();
    const std::string text = project_to_json_string(project);
    CHECK(text.find("\"format\": \"baccan-project\"") != std::string::npos);

    std::string err;
    REQUIRE(project_from_json_string(text, {}, &err).has_value());

    // A file written before the marker existed (no "format" member) loads unchanged.
    auto doc = nlohmann::json::parse(text);
    doc.erase("format");
    auto legacy = project_from_json_string(doc.dump(), {}, &err);
    REQUIRE(legacy.has_value());
    CHECK(legacy->tracks.size() == project.tracks.size());

    // Another application's JSON is rejected with a clear message.
    doc["format"] = "something-else";
    CHECK_FALSE(project_from_json_string(doc.dump(), {}, &err).has_value());
    CHECK(err == "Not a Baccan project file");

    // Save/load through files with both extensions.
    for (const char* name : {"new.baccan", "old.baccan.json"}) {
        REQUIRE(save_project_file(project, dir / name, &err));
        auto loaded = load_project_file(dir / name, &err);
        REQUIRE(loaded.has_value());
        CHECK(loaded->tracks.size() == project.tracks.size());
    }
}

TEST_CASE("Recent projects keep order, uniqueness and the limit", "[m20]") {
    std::vector<std::string> recent;
    for (int i = 0; i < 14; ++i) {
        push_recent_project(recent, "/tmp/p" + std::to_string(i) + ".baccan.json",
                            AppSettings::kMaxRecentProjects);
    }
    REQUIRE(recent.size() == AppSettings::kMaxRecentProjects);
    CHECK(recent.front() == "/tmp/p13.baccan.json");
    push_recent_project(recent, "/tmp/p10.baccan.json", AppSettings::kMaxRecentProjects);
    CHECK(recent.front() == "/tmp/p10.baccan.json");
    CHECK(recent.size() == AppSettings::kMaxRecentProjects);
    CHECK(std::count(recent.begin(), recent.end(), "/tmp/p10.baccan.json") == 1);
}

TEST_CASE("Missing recent projects are pruned", "[m20]") {
    const auto dir = temp_dir("baccan_recent_test");
    std::ofstream(dir / "a.baccan.json") << "{}";
    std::vector<std::string> recent{(dir / "a.baccan.json").string(), (dir / "gone.baccan.json").string()};
    CHECK(prune_missing_recent_projects(recent));
    REQUIRE(recent.size() == 1);
    CHECK(recent[0] == (dir / "a.baccan.json").string());
    CHECK_FALSE(prune_missing_recent_projects(recent));
}

TEST_CASE("Settings round-trip the M20 fields", "[m20]") {
    AppSettings s;
    s.recent_projects = {"/a.baccan.json", "/b.baccan.json"};
    s.last_project_dir = "/projects";
    s.last_export_dir = "/exports";
    s.autosave_enabled = false;
    s.autosave_interval_s = 45;
    const AppSettings back = settings_from_json(to_json(s));
    CHECK(back.recent_projects == s.recent_projects);
    CHECK(back.last_project_dir == "/projects");
    CHECK(back.last_export_dir == "/exports");
    CHECK_FALSE(back.autosave_enabled);
    CHECK(back.autosave_interval_s == 45);

    AppSettings bad;
    bad.autosave_interval_s = 1;
    sanitize(bad);
    CHECK(bad.autosave_interval_s == 15);
}

TEST_CASE("CommandBus revision changes on every model change", "[m20]") {
    CommandBus bus{make_first_playable_demo_project()};
    const auto r0 = bus.revision();
    bus.create_track(TrackCategory::Instrument, "X");
    const auto r1 = bus.revision();
    CHECK(r1 > r0);
    REQUIRE(bus.undo());
    CHECK(bus.revision() > r1);
    const auto r2 = bus.revision();
    bus.reset_model(make_first_playable_demo_project());
    CHECK(bus.revision() > r2);
}

TEST_CASE("Autosave write, discovery of dead owners, removal", "[m20]") {
    const auto dir = temp_dir("baccan_autosave_test");
    const ProjectModel project = make_first_playable_demo_project();
    std::string err;
    REQUIRE(write_autosave(dir, 4242, project, "/home/u/song.baccan.json", &err));
    REQUIRE(write_autosave(dir, 4343, project, "", &err));

    // Both owners alive -> nothing to recover.
    CHECK(find_recoverable_autosaves(dir, [](long) { return true; }).empty());
    // Only 4242 is dead.
    auto found = find_recoverable_autosaves(dir, [](long pid) { return pid == 4343; });
    REQUIRE(found.size() == 1);
    CHECK(found[0].pid == 4242);
    CHECK(found[0].original_path == "/home/u/song.baccan.json");
    auto loaded = load_project_file(found[0].project_file, &err);
    REQUIRE(loaded.has_value());
    CHECK(loaded->tracks.size() == project.tracks.size());

    remove_autosave(dir, 4242);
    CHECK(find_recoverable_autosaves(dir, [](long) { return false; }).size() == 1);
    remove_autosave(dir, 4343);
    CHECK(find_recoverable_autosaves(dir, [](long) { return false; }).empty());
    CHECK(process_is_alive(static_cast<long>(::getpid())));
}

#include "audio/audio_engine.hpp"
#include "core/audio_codecs.hpp"
#include "core/wav_io.hpp"

TEST_CASE("Export WAV honours range, sample rate and bit depth", "[m20]") {
    using baccan::audio::AudioEngine;
    const auto dir = temp_dir("baccan_export_test");
    ProjectModel project = make_first_playable_demo_project();

    AudioEngine::ExportOptions whole;
    whole.sample_rate = 44100;
    whole.format = AudioExportFormat::Wav24;
    REQUIRE(AudioEngine::render_to_wav(project, dir / "whole.wav", whole));
    // 24-bit stereo: 6 bytes per frame; header is 44 bytes.
    const auto whole_bytes = std::filesystem::file_size(dir / "whole.wav");
    CHECK((whole_bytes - 44) % 6 == 0);
    CHECK(whole_bytes > 44 + 44100ULL * 6);

    // Float32 files decode back through the project's own loader.
    whole.format = AudioExportFormat::WavFloat32;
    REQUIRE(AudioEngine::render_to_wav(project, dir / "float.wav", whole));
    auto decoded = load_audio_file(dir / "float.wav");
    REQUIRE(decoded != nullptr);
    CHECK(decoded->frame_count() > 0);

    // Loop region: exactly 2 beats at 120 BPM = 1 s.
    AudioEngine::ExportOptions loop;
    loop.range = AudioEngine::ExportOptions::Range::LoopRegion;
    loop.sample_rate = 48000;
    project.transport.loop_enabled = false;
    CHECK_FALSE(AudioEngine::render_to_wav(project, dir / "noloop.wav", loop)); // loop disabled
    project.transport.bpm = 120.0;
    project.transport.loop_enabled = true;
    project.transport.loop_start_beats = 4.0;
    project.transport.loop_end_beats = 6.0;
    REQUIRE(AudioEngine::render_to_wav(project, dir / "loop.wav", loop));
    CHECK(std::filesystem::file_size(dir / "loop.wav") == 44 + 48000ULL * 4); // 16-bit stereo
}

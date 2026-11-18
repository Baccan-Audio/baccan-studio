#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_model.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <vector>

using namespace baccan::core;
using Catch::Approx;

TEST_CASE("CommandBus undo and redo restore exact ProjectModel across all editing operations",
          "[core][command_bus][m3]") {
    const ProjectModel initial = make_first_playable_demo_project();
    CommandBus bus(initial);

    std::vector<ProjectModel> snapshots;
    snapshots.push_back(bus.model());

    // 1. Create a new Instrument track
    const std::uint32_t bass_id =
        bus.create_track(TrackCategory::Instrument, "Bass Synth", 0x35B880FF);
    REQUIRE(bass_id != 0);
    snapshots.push_back(bus.model());

    // 2. Rename track
    REQUIRE(bus.rename_track(bass_id, "Sub Bass"));
    snapshots.push_back(bus.model());

    // 3. Fader gain with drag coalescing (multiple steps coalesce into 1 undo entry)
    REQUIRE(bus.set_strip_gain_db(bass_id, -4.0F, true));
    REQUIRE(bus.set_strip_gain_db(bass_id, -3.0F, true));
    REQUIRE(bus.set_strip_gain_db(bass_id, -2.5F, true));
    bus.break_coalescing();
    snapshots.push_back(bus.model());
    REQUIRE(bus.undo_count() == snapshots.size() - 1);

    // 4. Pan, Mute, Solo
    REQUIRE(bus.set_strip_pan(bass_id, 0.25F, false));
    snapshots.push_back(bus.model());
    REQUIRE(bus.set_strip_mute(bass_id, true));
    snapshots.push_back(bus.model());
    REQUIRE(bus.set_strip_solo(bass_id, true));
    snapshots.push_back(bus.model());

    // 5. Aux Send configuration
    REQUIRE(bus.configure_send(bass_id, 0, 3, -8.0F, true, true, false));
    snapshots.push_back(bus.model());

    // 6. Device loading and parameter edit
    REQUIRE(bus.load_device(bass_id, 0, "builtin.delay"));
    snapshots.push_back(bus.model());
    REQUIRE(bus.set_device_param(bass_id, -1, 3, 0.42F, false));
    snapshots.push_back(bus.model());

    // 7. Transport BPM and Loop region
    REQUIRE(bus.set_transport_bpm(128.0, false));
    snapshots.push_back(bus.model());
    REQUIRE(bus.set_transport_loop(true, 4.0, 12.0, false));
    snapshots.push_back(bus.model());

    // 8. MIDI Clip creation, move/resize
    const std::uint32_t clip_id = bus.create_midi_clip(bass_id, "Bassline", 0.0, 4.0);
    REQUIRE(clip_id != 0);
    snapshots.push_back(bus.model());

    REQUIRE(bus.move_resize_clip(bass_id, clip_id, 4.0, 8.0, false));
    snapshots.push_back(bus.model());

    // 9. Piano Roll note insert, edit (pitch/velocity/start/len) and delete
    const std::uint32_t note_id = bus.add_midi_note(bass_id, clip_id, 36, 110, 0.0, 1.0);
    REQUIRE(note_id != 0);
    snapshots.push_back(bus.model());

    REQUIRE(bus.update_midi_note(bass_id, clip_id, note_id, 38, 120, 0.5, 1.5, false));
    snapshots.push_back(bus.model());

    REQUIRE(bus.delete_midi_note(bass_id, clip_id, note_id));
    snapshots.push_back(bus.model());

    // 10. Delete clip and remove track
    REQUIRE(bus.delete_clip(bass_id, clip_id));
    snapshots.push_back(bus.model());

    REQUIRE(bus.remove_track(bass_id));
    snapshots.push_back(bus.model());

    // Step Undo all the way back to the initial state, verifying every intermediate snapshot.
    for (std::size_t idx = snapshots.size() - 1; idx > 0; --idx) {
        REQUIRE(bus.can_undo());
        REQUIRE(bus.undo());
        REQUIRE(bus.model() == snapshots[idx - 1]);
    }
    REQUIRE_FALSE(bus.can_undo());
    REQUIRE(bus.model() == initial);

    // Step Redo all the way forward, verifying every intermediate snapshot.
    for (std::size_t idx = 1; idx < snapshots.size(); ++idx) {
        REQUIRE(bus.can_redo());
        REQUIRE(bus.redo());
        REQUIRE(bus.model() == snapshots[idx]);
    }
    REQUIRE_FALSE(bus.can_redo());
}

TEST_CASE("Project save and reload (.baccan.json) round-trip is lossless (SPEC PS-1, PS-2, QA-4)",
          "[core][project_io][m3]") {
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / "baccan_m3_roundtrip_test";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);

    // Write a short stereo WAV file to test external Audio Clip path resolution (SPEC PS-3).
    const std::filesystem::path wav_file = tmp_dir / "sample.wav";
    std::vector<float> left(480, 0.25F);
    std::vector<float> right(480, -0.25F);
    REQUIRE(write_wav_file(wav_file, left.data(), right.data(), left.size(), 48000));

    auto decoded_wav = load_wav_file(wav_file);
    REQUIRE(decoded_wav != nullptr);
    REQUIRE(decoded_wav->frame_count() == 480);
    REQUIRE(decoded_wav->samples_l[10] == Approx(0.25F).margin(1e-3F));
    REQUIRE(decoded_wav->samples_r[10] == Approx(-0.25F).margin(1e-3F));

    CommandBus bus(make_first_playable_demo_project());
    const std::uint32_t audio_trk =
        bus.create_track(TrackCategory::Audio, "Drum Loop", 0x50B060FF, "");
    REQUIRE(bus.create_audio_clip(audio_trk, "Sample Clip", 0.0, 2.0, "sample.wav", decoded_wav) !=
            0);

    const std::filesystem::path proj_file = tmp_dir / "song.baccan.json";
    std::string err;
    REQUIRE(save_project_file(bus.model(), proj_file, &err));
    REQUIRE(err.empty());

    const auto reloaded = load_project_file(proj_file, &err);
    if (!reloaded.has_value()) {
        FAIL("Failed to reload project file");
        return;
    }
    REQUIRE(*reloaded == bus.model());
    REQUIRE(project_to_json_string(*reloaded) == project_to_json_string(bus.model()));

    // Verify that the Audio Clip's WAV file was preloaded into RAM on project reload.
    const TrackModel* reloaded_audio = reloaded->find_track(audio_trk);
    REQUIRE(reloaded_audio != nullptr);
    REQUIRE(reloaded_audio->clips.size() == 1);
    REQUIRE(reloaded_audio->clips[0].audio_buffer != nullptr);
    REQUIRE(reloaded_audio->clips[0].audio_buffer->frame_count() == 480);

    std::filesystem::remove_all(tmp_dir);
}

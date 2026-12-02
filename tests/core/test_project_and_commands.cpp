#include "core/audio_stretch.hpp"
#include "core/audio_codecs.hpp"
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

TEST_CASE("CommandBus batch note and clip edits for multi-selection are single undo steps",
          "[core][command_bus][selection]") {
    CommandBus bus(make_first_playable_demo_project());
    const std::uint32_t tid = bus.create_track(TrackCategory::Instrument, "Keys", 0x5A9BD4FF);
    REQUIRE(tid != 0);
    const std::uint32_t cid = bus.create_midi_clip(tid, "Chords", 0.0, 8.0);
    REQUIRE(cid != 0);

    // Paste three notes in one undo step
    const std::vector<MidiNote> chord{{0, 60, 100, 0.0, 1.0}, {0, 64, 90, 0.0, 1.0},
                                      {0, 67, 80, 0.0, 1.0}};
    const std::size_t undo_before = bus.undo_count();
    const std::vector<std::uint32_t> ids = bus.add_midi_notes(tid, cid, chord);
    REQUIRE(ids.size() == 3);
    REQUIRE(bus.undo_count() == undo_before + 1);

    // Group drag (transpose + move) coalesces into a single undo entry
    for (int step = 1; step <= 3; ++step) {
        std::vector<MidiNote> moved = bus.model().find_clip(tid, cid)->notes;
        for (MidiNote& n : moved) {
            n.pitch = static_cast<std::uint8_t>(chord[0].pitch + 12);
            n.start_beat = static_cast<double>(step);
        }
        REQUIRE(bus.update_midi_notes(tid, cid, moved, true));
    }
    bus.break_coalescing();
    REQUIRE(bus.undo_count() == undo_before + 2);
    for (const MidiNote& n : bus.model().find_clip(tid, cid)->notes) {
        CHECK(n.start_beat == Approx(3.0));
    }

    // Delete the whole selection at once, then undo restores all three notes
    REQUIRE(bus.delete_midi_notes(tid, cid, ids));
    CHECK(bus.model().find_clip(tid, cid)->notes.empty());
    REQUIRE(bus.undo());
    CHECK(bus.model().find_clip(tid, cid)->notes.size() == 3);

    // Clip batch move + delete
    const std::uint32_t cid2 = bus.create_midi_clip(tid, "Lead", 8.0, 4.0);
    REQUIRE(cid2 != 0);
    REQUIRE(bus.move_clips({{tid, cid, 4.0}, {tid, cid2, 12.0}}));
    CHECK(bus.model().find_clip(tid, cid)->start_beat == Approx(4.0));
    CHECK(bus.model().find_clip(tid, cid2)->start_beat == Approx(12.0));
    const std::size_t undo_mid = bus.undo_count();
    REQUIRE(bus.delete_clips({{tid, cid, 0.0}, {tid, cid2, 0.0}}));
    REQUIRE(bus.undo_count() == undo_mid + 1);
    CHECK(bus.model().find_clip(tid, cid) == nullptr);
    CHECK(bus.model().find_clip(tid, cid2) == nullptr);
    REQUIRE(bus.undo());
    CHECK(bus.model().find_clip(tid, cid) != nullptr);
    CHECK(bus.model().find_clip(tid, cid2) != nullptr);
}

TEST_CASE("M14 markers: add / move / rename / delete are undoable and stay sorted",
          "[markers][m14]") {
    baccan::core::CommandBus bus(baccan::core::make_first_playable_demo_project());
    const auto a = bus.add_marker(16.0, "Chorus", 0xFF0000FFU);
    const auto b = bus.add_marker(0.0, "Intro");
    const auto c = bus.add_marker(8.0, "");
    REQUIRE(a != 0U);
    REQUIRE(bus.model().markers.size() == 3U);
    CHECK(bus.model().markers[0].marker_id == b);
    CHECK(bus.model().markers[1].marker_id == c);
    CHECK(bus.model().markers[1].name == "Marker " + std::to_string(c)); // default name
    CHECK(bus.model().markers[2].name == "Chorus");

    // Drag (coalesced) past the chorus → reorders, one undo step
    REQUIRE(bus.update_marker(c, 20.0, "", 0xE0A030FFU, true));
    REQUIRE(bus.update_marker(c, 24.0, "", 0xE0A030FFU, true));
    bus.break_coalescing();
    CHECK(bus.model().markers.back().marker_id == c);
    CHECK(bus.model().markers.back().beat == Catch::Approx(24.0));
    REQUIRE(bus.undo());
    CHECK(bus.model().find_marker(c)->beat == Catch::Approx(8.0));

    REQUIRE(bus.update_marker(a, 16.0, "Drop", 0x00FF00FFU));
    CHECK(bus.model().find_marker(a)->name == "Drop");
    CHECK(bus.model().find_marker(a)->color_rgba == 0x00FF00FFU);

    REQUIRE(bus.delete_marker(b));
    CHECK(bus.model().find_marker(b) == nullptr);
    CHECK_FALSE(bus.delete_marker(9999));
    REQUIRE(bus.undo());
    CHECK(bus.model().find_marker(b) != nullptr);
}

TEST_CASE("M14 markers and loop survive save/load", "[markers][m14]") {
    baccan::core::CommandBus bus(baccan::core::make_first_playable_demo_project());
    (void)bus.add_marker(4.0, "Verse", 0x3A7BD5FFU);
    (void)bus.add_marker(12.5, "Bridge");
    REQUIRE(bus.set_transport_loop(true, 4.0, 12.0));

    const auto json_text = baccan::core::project_to_json_string(bus.model());
    const auto loaded = baccan::core::project_from_json_string(json_text, {});
    REQUIRE(loaded.has_value());
    CHECK(*loaded == bus.model());
    CHECK(loaded->markers.size() == 2U);
    CHECK(loaded->markers[1].beat == Catch::Approx(12.5));
    CHECK(loaded->transport.loop_enabled);
    CHECK(loaded->transport.loop_end_beats == Catch::Approx(12.0));
    CHECK(loaded->next_marker_id > loaded->markers[1].marker_id);
}

namespace {
std::filesystem::path test_data_dir() {
#if defined(BACCAN_TEST_DATA_DIR)
    return {BACCAN_TEST_DATA_DIR};
#else
    return std::filesystem::current_path() / "tests" / "data";
#endif
}
} // namespace

TEST_CASE("M16: MP3, FLAC and Ogg Vorbis samples decode to stereo buffers", "[audio_io][m16]") {
    using baccan::core::is_supported_audio_file;
    using baccan::core::load_audio_file;
    CHECK(is_supported_audio_file("a.WAV"));
    CHECK(is_supported_audio_file("a.Mp3"));
    CHECK(is_supported_audio_file("a.flac"));
    CHECK(is_supported_audio_file("a.ogg"));
    CHECK_FALSE(is_supported_audio_file("a.xyz"));
    CHECK(is_supported_audio_file("a.aiff") == baccan::core::ffmpeg_available()); // M21: via FFmpeg

    struct Case {
        const char* file;
        std::uint32_t rate;
    };
    for (const Case c : {Case{"sine440.mp3", 44100}, Case{"sine440_mono.flac", 44100},
                         Case{"sine440.ogg", 48000}}) {
        INFO(c.file);
        const auto buf = load_audio_file(test_data_dir() / c.file);
        REQUIRE(buf != nullptr);
        CHECK(buf->sample_rate == c.rate);
        // 0.25 s (MP3 adds encoder padding)
        CHECK(buf->frame_count() >= static_cast<std::size_t>(c.rate / 4) - 64U);
        CHECK(buf->frame_count() <= static_cast<std::size_t>(c.rate / 4) + 2400U);
        float peak = 0.0F;
        for (std::size_t i = 0; i < buf->frame_count(); ++i) {
            peak = std::max(peak, std::fabs(buf->samples_r[i]));
        }
        CHECK(peak > 0.05F); // mono FLAC is duplicated to the right channel
        CHECK(peak <= 1.01F);
    }
    CHECK(load_audio_file(test_data_dir() / "missing.mp3") == nullptr);
}

namespace {
double zero_crossing_hz(const std::vector<float>& x, std::uint32_t sr, std::size_t from,
                        std::size_t to) {
    std::size_t crossings = 0;
    for (std::size_t i = from + 1; i < to && i < x.size(); ++i) {
        if ((x[i - 1] < 0.0F) != (x[i] < 0.0F)) {
            ++crossings;
        }
    }
    return static_cast<double>(crossings) / 2.0 /
           (static_cast<double>(to - from) / static_cast<double>(sr));
}
} // namespace

TEST_CASE("M16: WSOLA time-stretch keeps the pitch and scales the duration", "[stretch][m16]") {
    baccan::core::AudioClipBuffer in;
    in.sample_rate = 48000;
    in.samples_l.resize(48000);
    for (std::size_t i = 0; i < in.samples_l.size(); ++i) {
        in.samples_l[i] = 0.5F * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 440.0 *
                                                              static_cast<double>(i) / 48000.0));
    }
    in.samples_r = in.samples_l;
    for (const double rate : {0.5, 1.6, 2.0}) {
        INFO("rate " << rate);
        const auto out = baccan::core::time_stretch(in, rate);
        CHECK(out->frame_count() == static_cast<std::size_t>(48000.0 / rate));
        const std::size_t n = out->frame_count();
        CHECK(zero_crossing_hz(out->samples_l, 48000, n / 4, 3 * n / 4) ==
              Catch::Approx(440.0).margin(8.0));
    }
}

TEST_CASE("M16: clip read parameters (time-stretch vs varispeed) and persistence",
          "[stretch][m16]") {
    baccan::core::ClipModel c;
    c.kind = baccan::core::ClipKind::Audio;
    c.source_offset_beats = 2.0;
    c.playback_rate = 2.0;
    c.preserve_pitch = true;
    auto p = baccan::core::clip_read_params(c);
    CHECK(p.read_rate == Catch::Approx(1.0));
    CHECK(p.offset_beats_in_buffer == Catch::Approx(1.0)); // buffer is twice as short
    c.preserve_pitch = false;
    p = baccan::core::clip_read_params(c);
    CHECK(p.read_rate == Catch::Approx(2.0));
    CHECK(p.offset_beats_in_buffer == Catch::Approx(2.0));

    baccan::core::CommandBus bus(baccan::core::make_first_playable_demo_project());
    const auto tid = bus.create_track(baccan::core::TrackCategory::Audio, "Loops");
    auto src = std::make_shared<baccan::core::AudioClipBuffer>();
    src->sample_rate = 48000;
    src->samples_l.assign(48000, 0.1F);
    src->samples_r.assign(48000, 0.1F);
    const auto cid = bus.create_audio_clip(tid, "loop", 0.0, 4.0, "/nonexistent/loop.wav", src,
                                           0.0, 1.5, true);
    const auto* clip = bus.model().find_clip(tid, cid);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->audio_buffer != nullptr);
    CHECK(clip->audio_buffer->frame_count() == 32000U); // pre-stretched (48000 / 1.5)
    const auto loaded = baccan::core::project_from_json_string(
        baccan::core::project_to_json_string(bus.model()), {});
    REQUIRE(loaded.has_value());
    const auto* lc = loaded->find_clip(tid, cid);
    REQUIRE(lc != nullptr);
    CHECK(lc->playback_rate == Catch::Approx(1.5));
    CHECK(lc->preserve_pitch);
}

TEST_CASE("CommandBus: a coalesced drag keeps exact undo / redo states while it shares the model",
          "[core][command_bus]") {
    CommandBus bus(make_first_playable_demo_project());
    const std::uint32_t track = bus.model().tracks.front().track_id;
    const float start = bus.model().tracks.front().strip.gain_db;
    const float start_pan = bus.model().tracks.front().strip.pan;

    // A drag (coalesced) right after a plain edit, then undo / redo chains.
    REQUIRE(bus.set_strip_pan(track, 0.5F, false));
    const float pan_gain = bus.model().tracks.front().strip.gain_db;
    REQUIRE(bus.set_strip_gain_db(track, -4.0F, true));
    REQUIRE(bus.coalescing());
    REQUIRE(bus.set_strip_gain_db(track, -5.0F, true));
    REQUIRE(bus.set_strip_gain_db(track, -6.0F, true));
    CHECK(bus.undo_count() == 2);

    const auto gain = [&] { return bus.model().tracks.front().strip.gain_db; };
    const auto pan = [&] { return bus.model().tracks.front().strip.pan; };
    REQUIRE(bus.undo());
    CHECK(gain() == pan_gain);
    CHECK(pan() == 0.5F);
    REQUIRE(bus.redo());
    CHECK(gain() == -6.0F);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(gain() == start);
    CHECK(pan() == start_pan);
    REQUIRE(bus.redo());
    REQUIRE(bus.redo());
    CHECK(gain() == -6.0F);
    CHECK(pan() == 0.5F);

    // A new step after a drag still leaves the drag's end state in the history.
    REQUIRE(bus.set_strip_gain_db(track, -7.0F, true));
    REQUIRE(bus.set_strip_gain_db(track, -8.0F, true));
    bus.break_coalescing();
    CHECK_FALSE(bus.coalescing());
    REQUIRE(bus.set_strip_mute(track, true));
    REQUIRE(bus.undo());
    CHECK(gain() == -8.0F);
    CHECK_FALSE(bus.model().tracks.front().strip.mute);
    REQUIRE(bus.undo());
    CHECK(gain() == -6.0F);
    REQUIRE(bus.redo());
    REQUIRE(bus.redo());
    CHECK(bus.model().tracks.front().strip.mute);
}

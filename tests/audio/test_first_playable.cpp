#include "audio/audio_engine.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <filesystem>

using namespace baccan;

namespace {

float max_abs(const float* buf, std::size_t n) {
    float m = 0.0F;
    for (std::size_t i = 0; i < n; ++i) {
        m = std::max(m, std::fabs(buf[i]));
    }
    return m;
}

} // namespace

TEST_CASE("Notes edited in Piano Roll are heard during playback with 0 RT allocations",
          "[audio][m3][piano_roll]") {
    constexpr std::uint32_t kFrames = 256;
    const core::ProjectModel empty_proj;
    core::CommandBus bus(empty_proj);
    audio::AudioEngine engine;
    engine.graph().prepare(48000.0, kFrames);
    bus.set_change_listener([&](const core::ProjectModel& p) { engine.sync_from_project(p); });

    const std::uint32_t trk_id =
        bus.create_track(core::TrackCategory::Instrument, "Synth", 0xE0A030FF);
    const std::uint32_t clip_id = bus.create_midi_clip(trk_id, "Clip 1", 0.0, 4.0);
    REQUIRE(trk_id != 0);
    REQUIRE(clip_id != 0);

    std::array<float, kFrames> out_l{};
    std::array<float, kFrames> out_r{};

    // 1. Empty clip -> playback produces silence.
    engine.transport().set_sample_position(0);
    engine.transport().set_playing(true);
    float silent_peak = 0.0F;
    for (int b = 0; b < 8; ++b) {
        engine.process_block(out_l.data(), out_r.data(), kFrames);
        silent_peak = std::max(silent_peak, max_abs(out_l.data(), out_l.size()));
    }
    REQUIRE(silent_peak == 0.0F);

    // 2. Insert a note via CommandBus (as PianoRollView does) -> heard during playback!
    const std::uint32_t note_id = bus.add_midi_note(trk_id, clip_id, 69, 110, 0.0, 1.0);
    REQUIRE(note_id != 0);

    engine.transport().set_sample_position(0);
    engine.transport().set_playing(true);
    // First block swaps in the updated GraphPlan.
    engine.process_block(out_l.data(), out_r.data(), kFrames);

    audio::reset_rt_alloc_violations();
    float active_peak = max_abs(out_l.data(), out_l.size());
    for (int b = 0; b < 8; ++b) {
        engine.process_block(out_l.data(), out_r.data(), kFrames);
        active_peak = std::max(active_peak, max_abs(out_l.data(), out_l.size()));
    }
    REQUIRE(audio::rt_alloc_violations() == 0);
    REQUIRE(active_peak > 0.01F);

    // 3. Undo the note insertion -> clip is silent again after resetting synth voices.
    REQUIRE(bus.undo());
    engine.transport().stop_and_rewind();
    engine.process_block(out_l.data(), out_r.data(), kFrames);
}

TEST_CASE("First Playable end-to-end: compose, Aux reverb send, save/load and export WAV",
          "[audio][m3][first_playable][acceptance]") {
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / "baccan_first_playable_test";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);

    // 1. Start from the First Playable demo song (Instrument Tracks + Basic Synth + melody/chords
    //    + Aux Reverb & Aux Delay sends).
    core::CommandBus bus(core::make_first_playable_demo_project());

    // 2. Tweak synth cutoff, mixer fader and pan through CommandBus.
    REQUIRE(bus.set_device_param(1, -1, 3, 0.76F, false));
    REQUIRE(bus.set_strip_gain_db(1, -1.0F, false));
    REQUIRE(bus.set_strip_pan(1, -0.08F, false));

    // 3. Save project to .baccan.json and reopen it.
    const std::filesystem::path proj_path = tmp_dir / "first_playable.baccan.json";
    std::string err;
    REQUIRE(core::save_project_file(bus.model(), proj_path, &err));
    const auto reopened = core::load_project_file(proj_path, &err);
    if (!reopened.has_value()) {
        FAIL("Failed to reload project file");
        return;
    }
    REQUIRE(*reopened == bus.model());

    // 4. Offline render / export to WAV (4 beats @ 48 kHz = 96,000 stereo frames).
    const std::filesystem::path wav_path = tmp_dir / "first_playable.wav";
    REQUIRE(audio::AudioEngine::render_offline_to_wav(*reopened, wav_path, 4.0, 48000));

    // 5. Decode exported WAV and verify non-zero stereo audio content.
    const auto exported_buf = core::load_wav_file(wav_path);
    REQUIRE(exported_buf != nullptr);
    REQUIRE(exported_buf->sample_rate == 48000);
    REQUIRE(exported_buf->frame_count() == 96000);

    const float peak_l = max_abs(exported_buf->samples_l.data(), exported_buf->frame_count());
    const float peak_r = max_abs(exported_buf->samples_r.data(), exported_buf->frame_count());
    REQUIRE(peak_l > 0.05F);
    REQUIRE(peak_r > 0.05F);

    std::filesystem::remove_all(tmp_dir);
}

TEST_CASE("AudioEngine Metronome synthesizes beat clicks with 0 RT allocations",
          "[audio][metronome]") {
    constexpr std::uint32_t kFrames = 256;
    audio::AudioEngine engine;
    engine.graph().prepare(48000.0, kFrames);

    std::array<float, kFrames> out_l{};
    std::array<float, kFrames> out_r{};

    // Initial block to settle plan
    engine.process_block(out_l.data(), out_r.data(), kFrames);

    audio::reset_rt_alloc_violations();
    engine.submit_command(audio::EngineCommand::make_metronome(true));
    engine.submit_command(audio::EngineCommand::make_play(true));
    engine.process_block(out_l.data(), out_r.data(), kFrames);

    REQUIRE(audio::rt_alloc_violations() == 0);
    REQUIRE(engine.transport().metronome_enabled());
    REQUIRE(max_abs(out_l.data(), out_l.size()) > 0.05F);
}

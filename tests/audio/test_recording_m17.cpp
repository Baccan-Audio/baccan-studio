#include "audio/audio_engine.hpp"
#include "audio/recording_session.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "core/command_bus.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <thread>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using baccan::audio::AudioEngine;
using baccan::audio::EngineCommand;

namespace {

constexpr std::uint32_t kBlock = 256;

/// Feeds `blocks` blocks where input c carries the constant value (c + 1) * 0.1.
void run_blocks(AudioEngine& engine, int blocks) {
    std::array<float, kBlock> out_l{};
    std::array<float, kBlock> out_r{};
    std::array<std::array<float, kBlock>, AudioEngine::kMaxInputs> in{};
    for (std::size_t c = 0; c < in.size(); ++c) {
        in[c].fill(static_cast<float>(c + 1) * 0.1F);
    }
    std::array<const float*, AudioEngine::kMaxInputs> ptrs{};
    for (std::size_t c = 0; c < in.size(); ++c) {
        ptrs[c] = in[c].data();
    }
    for (int b = 0; b < blocks; ++b) {
        engine.process_block_inputs(out_l.data(), out_r.data(), kBlock, ptrs.data(),
                                    static_cast<std::uint32_t>(ptrs.size()));
    }
}

} // namespace

TEST_CASE("M17: several armed tracks record simultaneously from their own inputs",
          "[audio][recording][m17]") {
    AudioEngine engine;
    engine.graph().prepare(48000.0, kBlock);
    run_blocks(engine, 1); // install the initial plan

    REQUIRE(engine.begin_recording({{10, 0, false}, {11, 2, true}}, 4.0));
    baccan::audio::reset_rt_alloc_violations();
    run_blocks(engine, 8);
    CHECK(baccan::audio::rt_alloc_violations() == 0);
    CHECK(engine.input_peak(0) > 0.09F);
    CHECK(engine.input_peak(7) > 0.79F);

    const auto takes = engine.stop_recording();
    REQUIRE(takes.size() == 2U);
    CHECK(takes[0].track_id == 10U);
    CHECK(takes[0].start_beat == Catch::Approx(4.0)); // transport stopped: requested beat
    REQUIRE(takes[0].buffer->frame_count() == 8U * kBlock);
    CHECK(takes[0].buffer->samples_l[100] == Catch::Approx(0.1F)); // input 1, mono → L and R
    CHECK(takes[0].buffer->samples_r[100] == Catch::Approx(0.1F));
    CHECK(takes[1].track_id == 11U);
    CHECK(takes[1].buffer->samples_l[100] == Catch::Approx(0.3F)); // inputs 3 + 4
    CHECK(takes[1].buffer->samples_r[100] == Catch::Approx(0.4F));
    CHECK(engine.stop_recording().empty()); // nothing left
}

TEST_CASE("M17: count-in clicks without recording, then starts transport and capture",
          "[audio][recording][m17]") {
    AudioEngine engine;
    engine.graph().prepare(48000.0, kBlock);
    engine.transport().set_bpm(120.0);
    run_blocks(engine, 1);

    REQUIRE(engine.begin_recording({{1, 0, true}}, 0.0));
    engine.submit_command(EngineCommand::make_count_in(4.0F, true)); // 4 beats = 2 s
    run_blocks(engine, 2);
    CHECK(engine.is_counting_in());
    CHECK_FALSE(engine.transport().is_playing());

    run_blocks(engine, 380); // 380 * 256 = 97280 frames > 96000 (2 s)
    CHECK_FALSE(engine.is_counting_in());
    CHECK(engine.transport().is_playing());
    CHECK(engine.transport().is_recording());

    const auto takes = engine.stop_recording();
    REQUIRE(takes.size() == 1U);
    // Only the blocks after the count-in were captured (count-in ends on a block boundary).
    CHECK(takes[0].buffer->frame_count() < 2000U);
    CHECK(takes[0].buffer->frame_count() > 0U);
    CHECK(takes[0].start_beat == Catch::Approx(0.0).margin(0.02));
}

TEST_CASE("M17: input monitoring routes an input through its Audio track to the master",
          "[audio][recording][m17]") {
    baccan::core::CommandBus bus;
    const auto tid = bus.create_track(baccan::core::TrackCategory::Audio, "Mic", 0xD45555FF, "");
    AudioEngine engine;
    engine.graph().prepare(48000.0, kBlock);
    engine.sync_from_project(bus.model());
    run_blocks(engine, 20);
    CHECK(engine.graph().master_strip()->meter_snapshot().peak_l < 1e-6F);

    REQUIRE(bus.set_track_input(tid, 4, false, true)); // input 5, mono, monitor on
    engine.sync_from_project(bus.model());
    run_blocks(engine, 20);
    CHECK(engine.graph().master_strip()->meter_snapshot().peak_l > 0.1F);

    const auto loaded = bus.model().find_track(tid)->input;
    CHECK(loaded.first_channel == 4);
    CHECK_FALSE(loaded.stereo);
    CHECK(loaded.monitor);
}

TEST_CASE("M17: recording session commits one WAV + clip per armed track, with punch",
          "[audio][recording][m17]") {
    namespace fs = std::filesystem;
    baccan::core::CommandBus bus;
    const auto a = bus.create_track(baccan::core::TrackCategory::Audio, "Vocals", 0xD45555FF, "");
    const auto b = bus.create_track(baccan::core::TrackCategory::Audio, "Guitar", 0x55D455FF, "");
    REQUIRE(bus.set_track_armed(a, true));
    REQUIRE(bus.set_track_armed(b, true));
    REQUIRE(bus.set_track_input(a, 0, false, false)); // mic on input 1
    REQUIRE(bus.set_track_input(b, 2, true, false));  // stereo pair 3+4
    REQUIRE(bus.set_transport_loop(false, 1.0, 3.0)); // punch range 1..3 beats

    AudioEngine engine;
    engine.graph().prepare(48000.0, kBlock);
    engine.transport().set_bpm(120.0);
    engine.sync_from_project(bus.model());
    run_blocks(engine, 1);

    baccan::audio::RecordingSession session;
    REQUIRE(baccan::audio::start_recording(engine, bus, session, {false, true}) == 2U);
    for (int i = 0; i < 40; ++i) { // ~2.13 s = 4.27 beats at 120 BPM, roughly real-time paced
        run_blocks(engine, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    const fs::path dir = fs::temp_directory_path() / "baccan_m17_session";
    fs::remove_all(dir);
    REQUIRE(baccan::audio::stop_recording_and_commit(engine, bus, session, dir) == 2U);
    CHECK_FALSE(session.active);
    CHECK(session.dropped_frames == 0U);

    std::size_t wavs = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        wavs += e.path().extension() == ".wav" ? 1U : 0U;
    }
    CHECK(wavs == 2U);
    for (const auto tid : {a, b}) {
        const auto* t = bus.model().find_track(tid);
        REQUIRE(t->clips.size() == 1U);
        const auto& c = t->clips[0];
        CHECK(c.kind == baccan::core::ClipKind::Audio);
        CHECK(c.start_beat == Catch::Approx(1.0).margin(0.01));   // punched in
        CHECK(c.length_beats == Catch::Approx(2.0).margin(0.01)); // punched out at 3
        REQUIRE(c.audio_buffer != nullptr);
    }
    CHECK(bus.model().find_track(a)->clips[0].audio_buffer->samples_r[10] ==
          Catch::Approx(0.1F)); // mono input 1 duplicated
    CHECK(bus.model().find_track(b)->clips[0].audio_buffer->samples_r[10] == Catch::Approx(0.4F));
    // A mono input is stored as a one-channel file and comes back on both channels; stereo keeps two.
    const auto channels = [](const std::string& file) {
        std::ifstream in(file, std::ios::binary);
        std::array<char, 24> header{};
        in.read(header.data(), header.size());
        return static_cast<int>(static_cast<unsigned char>(header[22]));
    };
    const std::string mono_file = bus.model().find_track(a)->clips[0].audio_path;
    CHECK(channels(mono_file) == 1);
    CHECK(channels(bus.model().find_track(b)->clips[0].audio_path) == 2);
    const auto reloaded = baccan::core::load_audio_file(mono_file);
    REQUIRE(reloaded != nullptr);
    CHECK(reloaded->samples_l == reloaded->samples_r);
    CHECK(reloaded->frame_count() == bus.model().find_track(a)->clips[0].audio_buffer->frame_count());
    fs::remove_all(dir);

    CHECK(baccan::audio::recordings_directory("/music/Song.baccan.json", "/cfg") ==
          fs::path("/music/Song Recordings"));
    // Container projects record into a per-project working directory (embedded at save time).
    const auto work = baccan::audio::recordings_directory("/music/Song.baccan", "/cfg");
    CHECK(work.filename() == "Recordings");
    CHECK(work.string().find("/work/") != std::string::npos);
    CHECK(work != baccan::audio::recordings_directory("/music/Other.baccan", "/cfg"));
    CHECK(baccan::audio::recordings_directory("", "/cfg") == fs::path("/cfg/recordings"));
}

#include "audio/alsa_backend.hpp"

TEST_CASE("M18: ALSA device enumeration and direct ALSA backend (0 RT allocations)",
          "[audio][alsa][m18]") {
    const auto outs = baccan::audio::AlsaBackend::list_pcm_devices(false);
    // On headless CI without ALSA devices this may be empty — just verify it does not crash.
    (void)baccan::audio::AlsaBackend::list_pcm_devices(true);
    (void)baccan::audio::AlsaBackend::list_midi_sources();

    AudioEngine engine;
    engine.setup_default_m2_session();
    AudioEngine::BackendConfig cfg;
    cfg.backend = AudioEngine::Backend::Alsa;
    cfg.alsa_playback = "default"; // nothing is played: the engine only runs silent blocks
    cfg.requested_buffer_size = 512;
    cfg.requested_sample_rate = 48000;
    engine.set_backend_config(cfg);

    baccan::audio::reset_rt_alloc_violations();
    if (!engine.start(false)) {
        SUCCEED("No ALSA 'default' device available in this environment: " << engine.backend_name());
        return;
    }
    REQUIRE(engine.is_alsa());
    REQUIRE(engine.telemetry().backend_running.load());
    for (int i = 0; i < 200 && engine.telemetry().callbacks_processed.load() < 4; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const std::uint64_t cb = engine.telemetry().callbacks_processed.load();
    engine.stop();
    CHECK(cb >= 4U);
    CHECK(baccan::audio::rt_alloc_violations() == 0U);
    CHECK_FALSE(outs.empty());
}

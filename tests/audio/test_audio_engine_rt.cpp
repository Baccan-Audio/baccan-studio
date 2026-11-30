#include "audio/audio_engine.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "core/command_bus.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <thread>

using namespace baccan::audio;

TEST_CASE("AudioEngine M2 acceptance: Basic Synth + Aux Reverb parallel routing with 0 RT allocs",
          "[audio][engine][acceptance]") {
    constexpr std::uint32_t kFrames = 256;
    AudioEngine engine;
    engine.setup_default_m2_session();
    engine.graph().prepare(48000.0, kFrames);

    const ChannelStrip* lead = engine.graph().find_strip(1);
    const ChannelStrip* aux_rev = engine.graph().find_strip(3);
    const ChannelStrip* master = engine.graph().master_strip();
    REQUIRE(lead != nullptr);
    REQUIRE(aux_rev != nullptr);
    REQUIRE(master != nullptr);

    std::array<float, kFrames> out_l{};
    std::array<float, kFrames> out_r{};

    // Perform an initial block to swap in the prepared plan, then test steady-state RT processing
    // with commands, note events, synth modulation and reverb send routing.
    engine.process_block(out_l.data(), out_r.data(), kFrames);

    reset_rt_alloc_violations();
    engine.submit_command(EngineCommand::make_play(true));
    engine.submit_command(EngineCommand::make_bpm(128.0F));
    engine.submit_command(EngineCommand::make_note_on(1, 60, 0.9F));
    engine.submit_command(EngineCommand::make_note_on(1, 64, 0.85F));
    engine.submit_command(EngineCommand::make_note_on(1, 67, 0.85F));
    engine.submit_command(EngineCommand::make_device_param(1, -1, 3, 0.8F)); // Cutoff
    engine.submit_command(EngineCommand::make_send_gain_db(1, 0, -3.0F));

    float total_peak = 0.0F;
    for (int block = 0; block < 32; ++block) {
        if (block == 24) {
            engine.submit_command(EngineCommand::make_note_off(1, 60));
            engine.submit_command(EngineCommand::make_note_off(1, 64));
            engine.submit_command(EngineCommand::make_note_off(1, 67));
        }
        engine.process_block(out_l.data(), out_r.data(), kFrames);
        for (const float s : out_l) {
            total_peak = std::max(total_peak, std::fabs(s));
        }
    }

    // M2 Acceptance criteria:
    // 1. 0 allocations on the RT thread.
    REQUIRE(rt_alloc_violations() == 0);
    // 2. Audible output on Lead Synth, Aux Reverb and Master Bus.
    REQUIRE(total_peak > 0.01F);
    REQUIRE(lead->meter_snapshot().peak_l > 0.01F);
    REQUIRE(aux_rev->meter_snapshot().peak_l > 0.001F);
    REQUIRE(master->meter_snapshot().peak_l > 0.01F);
    REQUIRE(engine.transport().sample_position() == 32ULL * kFrames);
}

TEST_CASE("AudioEngine live PipeWire/JACK thread runs callbacks with 0 RT allocations",
          "[audio][engine][jack]") {
    AudioEngine engine;
    engine.setup_default_m2_session();
    // Tests must never be heard: name playback ports that do not exist, so the JACK client runs
    // its callbacks without being connected to the speakers (ALSA fallback: the null device).
    AudioEngine::BackendConfig silent;
    silent.output_ports = {"baccan-tests:silent_l", "baccan-tests:silent_r"};
    silent.auto_connect_inputs = false;
    silent.alsa_playback = "null";
    engine.set_backend_config(silent);
    reset_rt_alloc_violations();

    REQUIRE(engine.start(true));
    REQUIRE(engine.telemetry().backend_running.load());

    engine.submit_command(EngineCommand::make_play(true));
    engine.submit_command(EngineCommand::make_note_on(1, 60, 0.9F));
    engine.submit_command(EngineCommand::make_note_on(1, 64, 0.85F));
    engine.submit_command(EngineCommand::make_note_on(1, 67, 0.85F));

    // Wait (up to 2 s) for at least 4 callbacks AND audible output: with PipeWire the quantum
    // depends on other clients (it can be 64 frames), so a fixed callback count may end before
    // the synth attack — and the server can be slow to schedule a new client under load.
    float peak = 0.0F;
    for (int attempt = 0; attempt < 400; ++attempt) {
        peak = std::max(peak, engine.graph().master_strip()->meter_snapshot().peak_l);
        if (engine.telemetry().callbacks_processed.load() >= 4 && peak > 0.001F) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const std::uint64_t callbacks = engine.telemetry().callbacks_processed.load();
    engine.stop();

    REQUIRE(callbacks >= 4);
    REQUIRE(rt_alloc_violations() == 0);
    REQUIRE(peak > 0.001F);
}

TEST_CASE("AudioEngine Browser sample audition plays and retires with 0 RT allocations",
          "[audio][engine][browser][m7]") {
    AudioEngine engine;
    engine.graph().prepare(48000.0, 256);

    auto buf = std::make_shared<baccan::core::AudioClipBuffer>();
    buf->sample_rate = 48000;
    buf->samples_l.assign(512, 0.5F);
    buf->samples_r.assign(512, -0.5F);

    engine.start_audition(buf, 0.8F);
    REQUIRE(engine.is_auditioning());

    std::array<float, 256> out_l{};
    std::array<float, 256> out_r{};

    reset_rt_alloc_violations();
    // Block 1 & 2 play the 512-sample buffer
    engine.process_block(out_l.data(), out_r.data(), 256);
    CHECK(out_l[10] == Catch::Approx(0.4F));
    CHECK(out_r[10] == Catch::Approx(-0.4F));

    engine.process_block(out_l.data(), out_r.data(), 256);
    CHECK(out_l[10] == Catch::Approx(0.4F));

    // Block 3 reaches end of buffer and retires cleanly via Graveyard
    engine.process_block(out_l.data(), out_r.data(), 256);
    CHECK(rt_alloc_violations() == 0);
    CHECK(!engine.is_auditioning());
    CHECK(out_l[0] == Catch::Approx(0.0F));

    engine.graveyard().drain();
}

TEST_CASE("AudioEngine live audio recording captures stereo input with 0 RT allocations and commits undoable WAV clip",
          "[audio][engine][recording][m8]") {
    constexpr std::uint32_t kBlockFrames = 256;
    constexpr std::uint32_t kBlocks = 4;
    constexpr double kSampleRate = 48000.0;

    AudioEngine engine;
    engine.graph().prepare(kSampleRate, kBlockFrames);

    baccan::core::CommandBus bus;
    const std::uint32_t audio_tid =
        bus.create_track(baccan::core::TrackCategory::Audio, "Rec Audio", 0xD45555FF, "");
    REQUIRE(audio_tid != 0);
    REQUIRE(bus.set_track_armed(audio_tid, true));
    engine.sync_from_project(bus.model());

    std::array<float, kBlockFrames> out_l{};
    std::array<float, kBlockFrames> out_r{};
    std::array<float, kBlockFrames> in_l{};
    std::array<float, kBlockFrames> in_r{};

    // Swap in the initial execution plan before measuring RT allocations.
    engine.process_block(out_l.data(), out_r.data(), kBlockFrames);

    REQUIRE(engine.begin_recording_capture(audio_tid, 0.0));
    REQUIRE(engine.is_capturing_audio());
    REQUIRE(engine.capture_target_track_id() == audio_tid);

    reset_rt_alloc_violations();
    for (std::uint32_t b = 0; b < kBlocks; ++b) {
        for (std::uint32_t i = 0; i < kBlockFrames; ++i) {
            const std::uint32_t frame_idx = b * kBlockFrames + i;
            const double t = static_cast<double>(frame_idx) / kSampleRate;
            const float sample =
                0.6F * static_cast<float>(std::sin(2.0 * std::numbers::pi_v<double> * 440.0 * t));
            in_l[i] = sample;
            in_r[i] = -sample;
        }
        engine.process_block(out_l.data(), out_r.data(), kBlockFrames, in_l.data(), in_r.data());
    }
    REQUIRE(rt_alloc_violations() == 0);

    auto take = engine.stop_recording_capture();
    REQUIRE(take.has_value());
    REQUIRE(take->track_id == audio_tid);
    REQUIRE(take->buffer != nullptr);
    REQUIRE(take->buffer->frame_count() == 1024U);

    double sum_sq_l = 0.0;
    double sum_sq_r = 0.0;
    for (std::size_t i = 0; i < take->buffer->frame_count(); ++i) {
        const double l = static_cast<double>(take->buffer->samples_l[i]);
        const double r = static_cast<double>(take->buffer->samples_r[i]);
        sum_sq_l += l * l;
        sum_sq_r += r * r;
    }
    const float rms_l = static_cast<float>(
        std::sqrt(sum_sq_l / static_cast<double>(take->buffer->frame_count())));
    const float rms_r = static_cast<float>(
        std::sqrt(sum_sq_r / static_cast<double>(take->buffer->frame_count())));
    REQUIRE(rms_l > 0.2F);
    REQUIRE(rms_r > 0.2F);

    const std::filesystem::path wav_path =
        std::filesystem::temp_directory_path() / "baccan_m8_live_rec_test.wav";
    std::error_code ec;
    std::filesystem::remove(wav_path, ec);

    REQUIRE(baccan::core::write_wav_file(wav_path, take->buffer->samples_l.data(),
                                         take->buffer->samples_r.data(),
                                         take->buffer->frame_count(), take->buffer->sample_rate));
    REQUIRE(std::filesystem::exists(wav_path));

    const double dur_sec =
        static_cast<double>(take->buffer->frame_count()) /
        static_cast<double>(take->buffer->sample_rate);
    const double dur_beats = std::max(0.25, dur_sec * (bus.model().transport.bpm / 60.0));
    const std::uint32_t clip_id = bus.create_audio_clip(
        take->track_id, wav_path.stem().string(), take->start_beat, dur_beats, wav_path.string(),
        take->buffer);
    REQUIRE(clip_id != 0);

    const auto* trk_after_create = bus.model().find_track(audio_tid);
    REQUIRE(trk_after_create != nullptr);
    REQUIRE(trk_after_create->clips.size() == 1U);
    REQUIRE(trk_after_create->clips.front().clip_id == clip_id);

    REQUIRE(bus.undo());
    const auto* trk_after_undo = bus.model().find_track(audio_tid);
    REQUIRE(trk_after_undo != nullptr);
    REQUIRE(trk_after_undo->clips.empty());

    std::filesystem::remove(wav_path, ec);
    engine.graveyard().drain();
}

#include "audio/audio_engine.hpp"
#include "audio/rt_alloc_guard.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cmath>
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
    reset_rt_alloc_violations();

    REQUIRE(engine.start(true));
    REQUIRE(engine.telemetry().backend_running.load());

    engine.submit_command(EngineCommand::make_play(true));
    engine.submit_command(EngineCommand::make_note_on(1, 60, 0.9F));
    engine.submit_command(EngineCommand::make_note_on(1, 64, 0.85F));
    engine.submit_command(EngineCommand::make_note_on(1, 67, 0.85F));

    // Wait up to 400 ms for at least 4 real-time audio callbacks to complete.
    for (int attempt = 0; attempt < 80 && engine.telemetry().callbacks_processed.load() < 4;
         ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const std::uint64_t callbacks = engine.telemetry().callbacks_processed.load();
    engine.stop();

    REQUIRE(callbacks >= 4);
    REQUIRE(rt_alloc_violations() == 0);
    REQUIRE(engine.graph().master_strip()->meter_snapshot().peak_l > 0.001F);
}

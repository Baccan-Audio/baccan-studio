// A note that ends exactly at the loop end must stop when the loop wraps, also when the wrap falls
// exactly on a block boundary (AUDIT_2 H1: the release then had an offset equal to the block length,
// and the sampler and the preset player, which only read offsets below it, dropped it). The strip now
// keeps every event inside the block; the built-in synth also handles events left at the block end.

#include "pad_sample_test_utils.hpp"
#include "player_test_utils.hpp"

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/sampler_zones.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

using namespace baccan;
using baccan::test::TempDir;

namespace {

constexpr std::uint32_t kBlock = 256;
constexpr double kRate = 48000.0;

/// Plays the loop 0..16 beats (at 120 BPM: 384000 frames, a whole number of blocks) once and then
/// beats 0..8 again, and returns the loudest sample of that second pass after a short release.
float level_after_wrap(core::CommandBus& bus, std::uint32_t track) {
    // The note covers the second half of the loop and ends exactly at its end.
    REQUIRE(bus.create_midi_clip(track, "held", 0.0, 16.0, {{0, 60, 100, 8.0, 8.0}}) != 0);
    audio::AudioEngine engine; // never started: this thread plays the blocks
    engine.graph().prepare(kRate, kBlock);
    engine.sync_from_project(bus.model());
    engine.transport().set_loop(true, 0.0, 16.0);
    engine.transport().set_sample_position(0);
    engine.transport().set_playing(true);

    const std::size_t loop_frames = 384000;
    REQUIRE(loop_frames % kBlock == 0U);
    std::array<float, kBlock> l{};
    std::array<float, kBlock> r{};
    float during_note = 0.0F;
    float after_wrap = 0.0F;
    const std::size_t total = loop_frames + loop_frames / 2;
    for (std::size_t at = 0; at < total; at += kBlock) {
        engine.process_block(l.data(), r.data(), kBlock);
        for (std::uint32_t i = 0; i < kBlock; ++i) {
            const float v = std::fabs(l[i]);
            if (at > loop_frames * 3 / 4 && at < loop_frames) {
                during_note = std::max(during_note, v);
            } else if (at >= loop_frames + 48000) { // 1 s after the wrap: any release is over
                after_wrap = std::max(after_wrap, v);
            }
        }
    }
    engine.transport().set_playing(false);
    engine.graveyard().drain();
    REQUIRE(during_note > 0.01F); // the note did sound
    return after_wrap;
}

} // namespace

TEST_CASE("Loop wrap on a block boundary: the built-in synth stops a note ending at the loop end",
          "[audio][loop]") {
    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t track = bus.model().tracks.front().track_id;
    CHECK(level_after_wrap(bus, track) == 0.0F);
}

TEST_CASE("Loop wrap on a block boundary: a looping sampler zone stops at the loop end",
          "[audio][loop][sampler]") {
    TempDir dir("loop-wrap-zone");
    const auto wav = dir.path / "tone.wav";
    test::write_level(wav, 0.25F, 48000);
    core::SampleSlotModel zone = core::make_sampler_zone(wav);
    zone.zone.loop = core::ZoneLoop::Forward; // sounds for as long as the key is held
    zone.zone.loop_start = 1000;
    zone.zone.loop_end = 40000;
    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t track = bus.create_sampler_track("looped", {zone});
    REQUIRE(track != 0U);
    CHECK(level_after_wrap(bus, track) == 0.0F);
}

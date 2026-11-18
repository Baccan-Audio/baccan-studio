#include "audio/transport.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>

using baccan::audio::Transport;
using Catch::Approx;

TEST_CASE("Transport BPM clamping and sample/beat conversion", "[audio][transport]") {
    Transport tp;
    tp.set_sample_rate(48000.0);
    tp.set_bpm(120.0);

    // At 120 BPM (2 beats/sec) and 48 kHz, 1 beat = 24000 samples.
    REQUIRE(tp.beats_to_samples(1.0) == 24000);
    REQUIRE(tp.samples_to_beats(48000) == Approx(2.0));

    tp.set_bpm(5.0);
    REQUIRE(tp.bpm() == Approx(Transport::kMinBpm));
    tp.set_bpm(5000.0);
    REQUIRE(tp.bpm() == Approx(Transport::kMaxBpm));
}

TEST_CASE("Transport advance, looping and bar.beat.tick formatting", "[audio][transport]") {
    Transport tp;
    tp.set_sample_rate(48000.0);
    tp.set_bpm(120.0);
    tp.set_time_signature(4, 4);

    char bbt[32]{};
    tp.format_bar_beat_tick(bbt, sizeof(bbt));
    REQUIRE(std::string(bbt) == "1.1.000");

    // Advancing while stopped must not move playhead.
    tp.advance(24000);
    REQUIRE(tp.sample_position() == 0);

    tp.set_playing(true);
    tp.advance(24000); // +1 beat -> 1.2.000
    tp.format_bar_beat_tick(bbt, sizeof(bbt));
    REQUIRE(std::string(bbt) == "1.2.000");

    tp.advance(12000); // +0.5 beat -> 1.2.480
    tp.format_bar_beat_tick(bbt, sizeof(bbt));
    REQUIRE(std::string(bbt) == "1.2.480");

    // Loop between beat 0 and beat 4 (one bar = 96000 samples).
    tp.set_loop(true, 0.0, 4.0);
    tp.set_sample_position(90000);
    tp.advance(10000); // 100000 wraps to 4000 samples
    REQUIRE(tp.sample_position() == 4000);

    tp.stop_and_rewind();
    REQUIRE_FALSE(tp.is_playing());
    REQUIRE(tp.sample_position() == 0);
}

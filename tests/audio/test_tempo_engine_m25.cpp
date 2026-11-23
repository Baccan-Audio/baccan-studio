// M25 stage 1: the engine follows the tempo map (D-017): playback, export, clip edits, bars.
#include "audio/audio_engine.hpp"
#include "audio/track_render.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <vector>

using namespace baccan;
using Catch::Approx;

namespace {

std::shared_ptr<core::AudioClipBuffer> impulses(std::initializer_list<std::size_t> at, std::size_t frames) {
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = 48000;
    b->samples_l.assign(frames, 0.0F);
    b->samples_r.assign(frames, 0.0F);
    for (const std::size_t i : at) {
        b->samples_l[i] = 0.5F;
        b->samples_r[i] = 0.5F;
    }
    return b;
}

struct Song {
    core::CommandBus bus{core::make_empty_project()};
    std::uint32_t audio = 0;
    Song() {
        for (const core::TrackModel& t : bus.model().tracks) {
            (void)bus.set_strip_mute(t.track_id, true);
        }
        audio = bus.create_track(core::TrackCategory::Audio, "A", 0xFF0000FF, "");
    }
    [[nodiscard]] std::vector<std::size_t> hits(double end_beat) const {
        const auto cap = audio::capture_tracks(bus.model(), {0U}, audio::TapPoint::PostFader, 0.0, end_beat, 48000);
        REQUIRE(cap.size() == 1);
        std::vector<std::size_t> out;
        for (std::size_t i = 0; i < cap[0].buffer->samples_l.size(); ++i) {
            if (std::fabs(cap[0].buffer->samples_l[i]) > 1e-4F) {
                out.push_back(i);
            }
        }
        return out;
    }
};

} // namespace

TEST_CASE("Tempo map: an audio clip starts where the map puts its beat", "[audio][m25][tempo]") {
    Song s;
    REQUIRE(s.bus.set_tempo_point(2.0, 60.0));           // 120 BPM for 2 beats (1 s), then 60 BPM
    REQUIRE(s.bus.create_audio_clip(s.audio, "i", 4.0, 1.0, "", impulses({0}, 4800)) != 0);
    const auto h = s.hits(8.0);
    REQUIRE(h.size() == 1);
    CHECK(h[0] == 1 * 48000 + 2 * 48000); // beat 4 = 1 s + 2 s
}

TEST_CASE("Tempo map: audio plays in real time across a tempo change", "[audio][m25][tempo]") {
    Song s;
    REQUIRE(s.bus.set_tempo_point(1.0, 240.0));          // 0.5 s for the first beat, then twice as fast
    REQUIRE(s.bus.set_tempo_point(2.0, 30.0));
    // clip from beat 0 with impulses at source 0.1 s and 1.0 s: they must land at 0.1 s and 1.0 s
    REQUIRE(s.bus.create_audio_clip(s.audio, "i", 0.0, 6.0, "", impulses({4800, 48000}, 96000)) != 0);
    const auto h = s.hits(6.0);
    REQUIRE(h.size() == 2);
    CHECK(h[0] == 4800);
    CHECK(h[1] == 48000);
}

TEST_CASE("Tempo map: ramps play the clip at the right position", "[audio][m25][tempo]") {
    Song s;
    REQUIRE(s.bus.set_tempo_point(0.001, 60.0, true));
    REQUIRE(s.bus.set_tempo_point(4.0, 120.0));
    REQUIRE(s.bus.create_audio_clip(s.audio, "i", 4.0, 1.0, "", impulses({0}, 4800)) != 0);
    const auto h = s.hits(8.0);
    REQUIRE(h.size() == 1);
    const auto expected = s.bus.model().transport.tempo_map().samples_at(4.0, 48000.0);
    CHECK(std::llabs(static_cast<long long>(h[0]) - static_cast<long long>(expected)) <= 1);
}

TEST_CASE("Tempo map: splitting an audio clip across a tempo change is seamless and mergeable",
          "[audio][m25][tempo]") {
    Song s;
    REQUIRE(s.bus.set_tempo_point(5.0, 90.0));
    REQUIRE(s.bus.set_tempo_point(9.0, 160.0, true));
    REQUIRE(s.bus.set_tempo_point(12.0, 70.0));
    // a 6 s source with impulses scattered through it, placed from beat 1
    auto src = impulses({1000, 24000, 60000, 100000, 150000, 200000, 250000}, 288000);
    const std::uint32_t cid = s.bus.create_audio_clip(s.audio, "i", 1.0, 14.0, "/x.wav", src);
    REQUIRE(cid != 0);
    const auto whole = s.hits(16.0);
    REQUIRE(whole.size() >= 5);

    const std::uint32_t right = s.bus.split_clip(s.audio, cid, 10.5); // inside the ramp
    REQUIRE(right != 0);
    const auto split = s.hits(16.0);
    CHECK(split == whole);

    // trimming the right piece's left edge keeps the picture too
    REQUIRE(s.bus.trim_clip_start(s.audio, right, 11.25));
    const auto trimmed = s.hits(16.0);
    std::vector<std::size_t> expected;
    const auto cut = s.bus.model().transport.tempo_map().samples_at(11.25, 48000.0);
    const auto left_end = s.bus.model().transport.tempo_map().samples_at(10.5, 48000.0);
    for (const std::size_t h : whole) {
        if (h < left_end || h >= cut) {
            expected.push_back(h); // the part between the split and the trim is gone
        }
    }
    CHECK(trimmed == expected);
    REQUIRE(s.bus.undo()); // undo the trim, then the pieces rejoin
    CHECK(s.bus.merge_clips(s.audio, {cid, right}) == cid);
    CHECK(s.hits(16.0) == whole);
}

TEST_CASE("Tempo map: MIDI notes keep their place in time", "[audio][m25][tempo]") {
    // A note at beat 3 after a step 120 -> 60 at beat 2 starts at T(3) = 1.0 + 1.0 = 2.0 s: the same
    // moment as beat 4 at a constant 120 BPM.
    const auto render = [](bool stepped) {
        core::CommandBus bus{core::make_empty_project()};
        const std::uint32_t inst = bus.model().tracks.front().track_id;
        if (stepped) {
            REQUIRE(bus.set_tempo_point(2.0, 60.0));
            REQUIRE(bus.create_midi_clip(inst, "n", 0.0, 8.0, {{0, 60, 100, 3.0, 0.5}}) != 0);
        } else {
            REQUIRE(bus.create_midi_clip(inst, "n", 0.0, 8.0, {{0, 60, 100, 4.0, 1.0}}) != 0);
        }
        // 0.5 beat at 60 BPM and 1 beat at 120 BPM are both 0.5 s long
        const auto cap = audio::capture_tracks(bus.model(), {0U}, audio::TapPoint::PostFader, 0.0, stepped ? 6.0 : 10.0, 48000);
        REQUIRE(cap.size() == 1);
        return cap[0].buffer;
    };
    const auto a = render(true);
    const auto b = render(false);
    const std::size_t n = std::min(a->samples_l.size(), b->samples_l.size());
    std::size_t first = n;
    for (std::size_t i = 0; i < n; ++i) {
        if (std::fabs(a->samples_l[i]) > 1e-6F) {
            first = i;
            break;
        }
    }
    REQUIRE(first < n);
    CHECK(first >= 96000);
    CHECK(first < 96000 + 2000);
    for (std::size_t i = 0; i < n; ++i) {
        REQUIRE(a->samples_l[i] == Approx(b->samples_l[i]).margin(1e-6F));
    }
}

TEST_CASE("Tempo map: model, file and CommandBus", "[core][m25][tempo]") {
    core::CommandBus bus{core::make_empty_project()};
    const auto& tp = [&]() -> const core::TransportModel& { return bus.model().transport; };

    CHECK(bus.set_tempo_point(8.0, 90.0, true));
    CHECK(bus.set_tempo_point(4.0, 140.0));
    CHECK(bus.set_tempo_point(16.0, 100.0));
    REQUIRE(tp().tempo_points.size() == 3);
    CHECK(tp().tempo_points[0].beat == Approx(4.0)); // kept sorted
    CHECK_FALSE(bus.set_tempo_point(4.0, 140.0));    // unchanged: no undo step
    CHECK(bus.set_tempo_point(0.0, 100.0));          // beat 0 is the base tempo
    CHECK(tp().bpm == Approx(100.0));
    CHECK(bus.set_tempo_point(4.0, 5000.0));         // clamped
    CHECK(tp().tempo_points[0].bpm == Approx(999.0));

    CHECK(bus.move_tempo_point(16.0, 12.0));
    CHECK(tp().tempo_points.back().beat == Approx(12.0));
    CHECK_FALSE(bus.move_tempo_point(12.0, 8.0));    // occupied
    CHECK(bus.delete_tempo_point(12.0));
    CHECK_FALSE(bus.delete_tempo_point(12.0));

    // signatures snap to bar starts and are listed in order
    CHECK(bus.set_signature_point(6.0, 3, 4));       // bar 2 starts at beat 4
    REQUIRE(tp().signature_points.size() == 1);
    CHECK(tp().signature_points[0].beat == Approx(4.0));
    CHECK(bus.set_signature_point(0.0, 6, 8));
    CHECK(tp().time_sig_num == 6);
    CHECK_FALSE(bus.set_signature_point(4.0, 0, 4));  // invalid numerator
    CHECK_FALSE(bus.set_signature_point(4.0, 4, 5));  // invalid denominator
    // changing the first signature re-snaps later changes to bar starts (6/8 bars are 3 beats)
    REQUIRE(tp().signature_points.size() == 1);
    CHECK(tp().signature_points[0].beat == Approx(3.0));
    CHECK(bus.delete_signature_point(3.0));

    // file round trip; ordinary projects carry none of the keys
    const std::string text = core::project_to_json_string(bus.model());
    const auto loaded = core::project_from_json_string(text, {}, nullptr);
    REQUIRE(loaded.has_value());
    CHECK(loaded->transport == bus.model().transport);
    core::CommandBus plain{core::make_empty_project()};
    const std::string plain_text = core::project_to_json_string(plain.model());
    CHECK(plain_text.find("tempo_points") == std::string::npos);
    CHECK(plain_text.find("signature_points") == std::string::npos);

    // undo walks back through the edits
    while (bus.undo()) {
    }
    CHECK(bus.model().transport.tempo_points.empty());
}

TEST_CASE("Tempo map: the position display follows signature changes", "[audio][m25][tempo]") {
    audio::Transport t;
    t.set_tempo_map(core::TempoMap(120.0, {}, 4, 4, {{8.0, 3, 4}}));
    char buf[24];
    t.set_sample_position(t.beats_to_samples(8.0));
    t.format_bar_beat_tick(buf, sizeof buf);
    CHECK(std::string(buf) == "3.1.000"); // bar 3 starts at beat 8
    t.set_sample_position(t.beats_to_samples(9.5));
    t.format_bar_beat_tick(buf, sizeof buf);
    CHECK(std::string(buf) == "3.2.480");
    t.set_sample_position(t.beats_to_samples(11.0));
    t.format_bar_beat_tick(buf, sizeof buf);
    CHECK(std::string(buf) == "4.1.000"); // 3/4 bars are 3 beats long
}

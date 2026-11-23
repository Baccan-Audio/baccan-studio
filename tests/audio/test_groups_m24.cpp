// M24 stage 1: Group tracks and output routing in the audio graph (D-016).
#include "audio/audio_graph.hpp"
#include "core/project_model.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <map>

using namespace baccan;
using Catch::Approx;

namespace {

constexpr std::uint32_t kFrames = 128;

core::TrackModel make_track(std::uint32_t id, core::TrackCategory kind, std::uint32_t output = 0) {
    core::TrackModel t;
    t.track_id = id;
    t.kind = kind;
    t.name = "T" + std::to_string(id);
    t.output_track_id = output;
    return t;
}

/// Drives constant DC inputs through the graph and returns the master's last output sample.
struct Rig {
    audio::AudioGraph graph;
    audio::Graveyard graveyard;
    std::array<float, kFrames> out_l{};
    std::array<float, kFrames> out_r{};

    explicit Rig(const core::ProjectModel& project, bool multicore = false) {
        graph.prepare(48000.0, kFrames);
        graph.set_multicore_enabled(multicore, 3U);
        graph.sync_from_project(project);
        // Install the plan.
        graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
    }
    ~Rig() { graph.set_multicore_enabled(false); }

    /// One block with `inputs` (track id -> DC level); returns the master's last sample.
    float run(const std::map<std::uint32_t, float>& inputs, int blocks = 1) {
        std::array<float, kFrames> dc{};
        for (int b = 0; b < blocks; ++b) {
            for (const auto& [tid, level] : inputs) {
                dc.fill(level);
                graph.find_strip(tid)->accumulate_input(dc.data(), dc.data(), kFrames, 1.0F);
            }
            graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
        }
        return out_l[kFrames - 1];
    }
};

} // namespace

TEST_CASE("Group sums its children, applies its own fader and feeds the Master",
          "[audio][graph][m24][group]") {
    core::ProjectModel p;
    p.tracks.push_back(make_track(1, core::TrackCategory::Audio, 3));
    p.tracks.push_back(make_track(2, core::TrackCategory::Audio, 3));
    p.tracks.push_back(make_track(3, core::TrackCategory::Group));
    p.tracks.push_back(make_track(4, core::TrackCategory::Audio)); // straight to the Master

    Rig rig(p);
    CHECK(rig.run({{1, 0.25F}, {2, 0.25F}, {4, 0.1F}}) == Approx(0.6F).margin(1e-4F));

    // The Group's fader scales only what goes through it.
    rig.graph.apply_command_rt(audio::EngineCommand::make_strip_gain_db(3, -6.0F));
    const float settled = rig.run({{1, 0.25F}, {2, 0.25F}, {4, 0.1F}}, 200);
    CHECK(settled == Approx(0.5F * audio::ChannelStrip::db_to_linear(-6.0F) + 0.1F).margin(1e-3F));
}

TEST_CASE("Groups nest: Source -> Group -> Group -> Master", "[audio][graph][m24][group]") {
    core::ProjectModel p;
    p.tracks.push_back(make_track(1, core::TrackCategory::Audio, 2));
    p.tracks.push_back(make_track(2, core::TrackCategory::Group, 3));
    p.tracks.push_back(make_track(3, core::TrackCategory::Group));
    Rig rig(p);
    CHECK(rig.run({{1, 0.4F}}) == Approx(0.4F).margin(1e-4F));

    // Declaration order must not matter: the outer Group listed first still runs last.
    core::ProjectModel q;
    q.tracks.push_back(make_track(3, core::TrackCategory::Group));
    q.tracks.push_back(make_track(2, core::TrackCategory::Group, 3));
    q.tracks.push_back(make_track(1, core::TrackCategory::Audio, 2));
    Rig rig2(q);
    CHECK(rig2.run({{1, 0.4F}}) == Approx(0.4F).margin(1e-4F));
}

TEST_CASE("Muting a Group silences its children, including their sends",
          "[audio][graph][m24][group]") {
    core::ProjectModel p;
    core::TrackModel a = make_track(1, core::TrackCategory::Audio, 3);
    a.sends.push_back({4, true, 0.0F, false});
    p.tracks.push_back(a);
    p.tracks.push_back(make_track(3, core::TrackCategory::Group));
    p.tracks.push_back(make_track(4, core::TrackCategory::Aux));
    Rig rig(p);
    CHECK(rig.run({{1, 0.3F}}) == Approx(0.6F).margin(1e-4F)); // direct via Group + send return

    rig.graph.apply_command_rt(audio::EngineCommand::make_strip_mute(3, true));
    CHECK(rig.run({{1, 0.3F}}, 4) == Approx(0.0F).margin(1e-4F));
}

TEST_CASE("Solo through Groups: descendants and ancestors of a soloed strip stay audible",
          "[audio][graph][m24][group]") {
    core::ProjectModel p;
    p.tracks.push_back(make_track(1, core::TrackCategory::Audio, 3)); // A in G
    p.tracks.push_back(make_track(2, core::TrackCategory::Audio, 3)); // B in G
    p.tracks.push_back(make_track(3, core::TrackCategory::Group));    // G
    p.tracks.push_back(make_track(4, core::TrackCategory::Audio));    // C outside
    Rig rig(p);
    const std::map<std::uint32_t, float> in{{1, 0.1F}, {2, 0.2F}, {4, 0.4F}};
    CHECK(rig.run(in) == Approx(0.7F).margin(1e-4F));

    SECTION("soloing a child keeps its Group in the chain and silences the rest") {
        rig.graph.apply_command_rt(audio::EngineCommand::make_strip_solo(1, true));
        CHECK(rig.run(in) == Approx(0.1F).margin(1e-4F));
    }
    SECTION("soloing a Group makes all its children audible") {
        rig.graph.apply_command_rt(audio::EngineCommand::make_strip_solo(3, true));
        CHECK(rig.run(in) == Approx(0.3F).margin(1e-4F));
    }
    SECTION("a muted child stays silent even inside a soloed Group") {
        rig.graph.apply_command_rt(audio::EngineCommand::make_strip_solo(3, true));
        rig.graph.apply_command_rt(audio::EngineCommand::make_strip_mute(2, true));
        CHECK(rig.run(in) == Approx(0.1F).margin(1e-4F));
    }
}

TEST_CASE("Groups can send to an Aux", "[audio][graph][m24][group]") {
    core::ProjectModel p;
    p.tracks.push_back(make_track(1, core::TrackCategory::Audio, 2));
    core::TrackModel g = make_track(2, core::TrackCategory::Group);
    g.sends.push_back({3, true, 0.0F, false});
    p.tracks.push_back(g);
    p.tracks.push_back(make_track(3, core::TrackCategory::Aux));
    Rig rig(p);
    CHECK(rig.run({{1, 0.25F}}) == Approx(0.5F).margin(1e-4F)); // group out + aux return
    CHECK(rig.graph.find_strip(3)->meter_snapshot().peak_l == Approx(0.25F).margin(1e-4F));
}

TEST_CASE("A stale routing loop falls back to the Master instead of hanging",
          "[audio][graph][m24][group]") {
    core::ProjectModel p;
    p.tracks.push_back(make_track(1, core::TrackCategory::Audio, 2));
    p.tracks.push_back(make_track(2, core::TrackCategory::Group, 3));
    p.tracks.push_back(make_track(3, core::TrackCategory::Group, 2)); // loop, not sanitized here
    Rig rig(p);
    CHECK(rig.run({{1, 0.4F}}) == Approx(0.4F).margin(1e-4F));
}

TEST_CASE("Multi-core Stage 1 stays bit-identical with Groups", "[audio][graph][m24][group]") {
    const auto render = [](bool multicore) {
        core::ProjectModel p;
        for (std::uint32_t i = 1; i <= 4; ++i) {
            p.tracks.push_back(make_track(i, core::TrackCategory::Audio, i <= 2 ? 5 : 0));
        }
        p.tracks.push_back(make_track(5, core::TrackCategory::Group));
        Rig rig(p, multicore);
        std::array<float, 16> out{};
        for (std::size_t b = 0; b < out.size(); ++b) {
            out[b] = rig.run({{1, 0.11F}, {2, 0.23F}, {3, 0.07F}, {4, 0.31F}});
        }
        return out;
    };
    const auto single = render(false);
    const auto multi = render(true);
    for (std::size_t i = 0; i < single.size(); ++i) {
        CHECK(single[i] == multi[i]);
    }
}

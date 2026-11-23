// M24 stage 1: Group tracks in the model, CommandBus and project file (D-016).
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <iterator>

using namespace baccan::core;

namespace {

struct Mix {
    CommandBus bus{make_empty_project()};
    std::uint32_t a = bus.create_track(TrackCategory::Instrument, "A", 0xFF0000FF, "");
    std::uint32_t b = bus.create_track(TrackCategory::Audio, "B", 0x00FF00FF, "");
    std::uint32_t g1 = bus.create_track(TrackCategory::Group, "Drums", 0x9A6FD0FF, "");
    std::uint32_t g2 = bus.create_track(TrackCategory::Group, "Bus", 0x9A6FD0FF, "");
    std::uint32_t aux = bus.create_track(TrackCategory::Aux, "Verb", 0x408CE6FF, "");

    [[nodiscard]] const TrackModel& t(std::uint32_t id) const { return *bus.model().find_track(id); }
};

} // namespace

TEST_CASE("Group tracks: output routing rules", "[core][m24][group]") {
    Mix m;
    REQUIRE(m.t(m.g1).kind == TrackCategory::Group);
    CHECK(m.t(m.g1).sends.size() == 1); // default send slot to the Aux like any non-Aux track

    CHECK(m.bus.set_track_output(m.a, m.g1));
    CHECK(m.t(m.a).output_track_id == m.g1);
    CHECK(m.bus.set_track_output(m.g1, m.g2)); // groups nest
    CHECK(m.t(m.g1).output_track_id == m.g2);

    SECTION("rejects loops, self-routing and non-Group targets") {
        CHECK_FALSE(m.bus.set_track_output(m.g2, m.g1)); // g1 -> g2 -> g1
        CHECK_FALSE(m.bus.set_track_output(m.g1, m.g1));
        CHECK_FALSE(m.bus.set_track_output(m.a, m.b));   // a Source is not a destination
        CHECK_FALSE(m.bus.set_track_output(m.a, m.aux)); // nothing routes to an Aux but sends
        CHECK_FALSE(m.bus.set_track_output(m.aux, m.g1)); // an Aux always feeds the Master
        CHECK_FALSE(m.bus.set_track_output(m.a, 9999));
    }
    SECTION("setting the same output again is not an undo step") {
        CHECK_FALSE(m.bus.set_track_output(m.a, m.g1));
    }
    SECTION("routing is undoable and redoable") {
        CHECK(m.bus.undo());
        CHECK(m.bus.undo());
        CHECK(m.t(m.g1).output_track_id == 0);
        CHECK(m.t(m.a).output_track_id == 0);
        CHECK(m.bus.redo());
        CHECK(m.bus.redo());
        CHECK(m.t(m.a).output_track_id == m.g1);
    }
}

TEST_CASE("Group tracks: no clips, no arming, but fader / solo / sends work",
          "[core][m24][group]") {
    Mix m;
    CHECK(m.bus.create_midi_clip(m.g1, "x", 0.0, 4.0, {}) == 0);
    CHECK_FALSE(m.bus.set_track_armed(m.g1, true));
    CHECK(m.bus.set_strip_solo(m.g1, true));
    CHECK(m.bus.set_strip_gain_db(m.g1, -3.0F, false));
    CHECK(m.bus.configure_send(m.g1, 0, m.aux, -6.0F, false, true, false));
    CHECK(m.t(m.g1).sends[0].enabled);
}

TEST_CASE("Deleting a Group reroutes its children to the Group's own destination in one undo step",
          "[core][m24][group]") {
    Mix m;
    REQUIRE(m.bus.set_track_output(m.a, m.g1));
    REQUIRE(m.bus.set_track_output(m.b, m.g1));
    REQUIRE(m.bus.set_track_output(m.g1, m.g2));

    REQUIRE(m.bus.remove_track(m.g1));
    CHECK(m.t(m.a).output_track_id == m.g2);
    CHECK(m.t(m.b).output_track_id == m.g2);

    REQUIRE(m.bus.remove_track(m.g2));
    CHECK(m.t(m.a).output_track_id == 0);

    REQUIRE(m.bus.undo());
    REQUIRE(m.bus.undo());
    CHECK(m.t(m.a).output_track_id == m.g1);
    CHECK(m.t(m.g1).output_track_id == m.g2);
}

TEST_CASE("group_tracks creates a Group at the first member and routes the members",
          "[core][m24][group]") {
    Mix m;
    const std::size_t before = m.bus.model().tracks.size();
    const std::uint32_t gid = m.bus.group_tracks({m.b, m.a, m.b, 9999}, "Together");
    REQUIRE(gid != 0);
    CHECK(m.bus.model().tracks.size() == before + 1);
    CHECK(m.t(m.a).output_track_id == gid);
    CHECK(m.t(m.b).output_track_id == gid);
    CHECK(m.t(gid).output_track_id == 0);
    CHECK(m.t(gid).name == "Together");
    // Placed where the first member in track order (A) was: directly before it.
    const auto& ts = m.bus.model().tracks;
    const auto git = std::ranges::find_if(ts, [gid](const TrackModel& t) { return t.track_id == gid; });
    REQUIRE(git != ts.end());
    REQUIRE(std::next(git) != ts.end());
    CHECK(std::next(git)->track_id == m.a);

    CHECK(m.bus.group_tracks({m.aux}, "no") == 0); // an Aux cannot be grouped
    CHECK(m.bus.group_tracks({}, "no") == 0);

    REQUIRE(m.bus.undo());
    CHECK(m.bus.model().tracks.size() == before);
    CHECK(m.t(m.a).output_track_id == 0);
}

TEST_CASE("Grouping tracks that already share a Group nests the new Group inside it",
          "[core][m24][group]") {
    Mix m;
    REQUIRE(m.bus.set_track_output(m.a, m.g1));
    REQUIRE(m.bus.set_track_output(m.b, m.g1));
    const std::uint32_t inner = m.bus.group_tracks({m.a, m.b}, "Inner");
    REQUIRE(inner != 0);
    CHECK(m.t(inner).output_track_id == m.g1);
    CHECK(m.t(m.a).output_track_id == inner);
}

TEST_CASE("Routing survives save / load and a duplicated track keeps its output",
          "[core][m24][group]") {
    Mix m;
    REQUIRE(m.bus.set_track_output(m.a, m.g1));
    REQUIRE(m.bus.set_track_output(m.g1, m.g2));

    const std::string json = project_to_json_string(m.bus.model());
    const auto loaded = project_from_json_string(json, {}, nullptr);
    REQUIRE(loaded.has_value());
    CHECK(*loaded == m.bus.model());
    CHECK(loaded->find_track(m.a)->output_track_id == m.g1);
    CHECK(loaded->find_track(m.g1)->kind == TrackCategory::Group);

    // Projects without routing never write the key (older builds read them unchanged).
    Mix plain;
    CHECK(project_to_json_string(plain.bus.model()).find("\"output\"") == std::string::npos);

    const std::uint32_t copy = m.bus.duplicate_track(m.a, {});
    REQUIRE(copy != 0);
    CHECK(m.t(copy).output_track_id == m.g1);
}

TEST_CASE("Loading sanitizes broken routing", "[core][m24][group]") {
    Mix m;
    REQUIRE(m.bus.set_track_output(m.a, m.g1));
    REQUIRE(m.bus.set_track_output(m.g1, m.g2));
    std::string json = project_to_json_string(m.bus.model());

    ProjectModel bad = m.bus.model();
    bad.find_track(m.g2)->output_track_id = m.g1;    // loop g1 <-> g2
    bad.find_track(m.b)->output_track_id = m.a;      // not a Group
    bad.find_track(m.aux)->output_track_id = m.g1;   // an Aux has no output
    CHECK(bad.sanitize_routing());
    CHECK(bad.find_track(m.b)->output_track_id == 0);
    CHECK(bad.find_track(m.aux)->output_track_id == 0);
    CHECK((bad.find_track(m.g1)->output_track_id == 0 || bad.find_track(m.g2)->output_track_id == 0));
    CHECK_FALSE(bad.sanitize_routing()); // idempotent
    (void)json;
}

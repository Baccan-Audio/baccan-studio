// 0.2 Teleprompter: the song's lyrics on the Timeline (docs/LYRICS.md).

#include "core/command_bus.hpp"
#include "core/lyrics.hpp"
#include "core/project_io.hpp"
#include "core/project_model.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using namespace baccan::core;

namespace {

std::vector<std::string> texts(const std::vector<LyricLineModel>& lines) {
    std::vector<std::string> out;
    for (const auto& l : lines) {
        out.push_back(l.text);
    }
    return out;
}

std::vector<double> starts(const std::vector<LyricLineModel>& lines) {
    std::vector<double> out;
    for (const auto& l : lines) {
        out.push_back(l.start_beat);
    }
    return out;
}

} // namespace

TEST_CASE("Lyrics: pasted text becomes lines", "[lyrics]") {
    CHECK(split_lyrics_text("  Prima riga \r\n\r\nSeconda\triga\n\n  \nTerza") ==
          std::vector<std::string>{"Prima riga", "Seconda riga", "Terza"});
    CHECK(split_lyrics_text("").empty());
    CHECK(split_lyrics_text("\n \n").empty());
    CHECK(split_lyrics_text("Già così è bello") == std::vector<std::string>{"Già così è bello"});
}

TEST_CASE("Lyrics: the line on screen and the next one", "[lyrics]") {
    std::vector<LyricLineModel> lines{{1, 4.0, 4.0, "a"}, {2, 8.0, 2.0, "b"}, {3, 12.0, 4.0, "c"}};
    CHECK(lyric_line_at(lines, 0.0) == -1);
    CHECK(next_lyric_line(lines, 0.0) == 0);
    CHECK(lyric_line_at(lines, 4.0) == 0);
    CHECK(lyric_line_at(lines, 7.99) == 0);
    CHECK(lyric_line_at(lines, 8.0) == 1);
    CHECK(lyric_line_at(lines, 10.5) == -1); // a gap
    CHECK(next_lyric_line(lines, 10.5) == 2);
    CHECK(lyric_line_at(lines, 15.0) == 2);
    CHECK(next_lyric_line(lines, 15.0) == -1);
    CHECK(lyric_line_at(lines, 16.0) == -1);
    // Overlapping lines: the one that started later wins.
    lines[0].length_beats = 6.0;
    CHECK(lyric_line_at(lines, 9.0) == 1);
}

TEST_CASE("Lyrics: editing the text keeps the timing of the lines that stay", "[lyrics]") {
    std::uint32_t next = 1;
    auto lines = retext_lyrics({}, {"one", "two", "three"}, 8.0, 4.0, next);
    CHECK(texts(lines) == std::vector<std::string>{"one", "two", "three"});
    CHECK(starts(lines) == std::vector<double>{8.0, 12.0, 16.0});
    CHECK(next == 4);

    // The singer moved "two" later; then fixes a typo in "three" and adds a line in the middle.
    lines[1].start_beat = 13.0;
    const std::uint32_t id_two = lines[1].line_id;
    auto edited = retext_lyrics(lines, {"one", "two", "and a half", "three!"}, 0.0, 2.0, next);
    // Sorted by start: one (8), two (13), three! (16, kept its place), and a half (17, after "two").
    CHECK(texts(edited) == std::vector<std::string>{"one", "two", "three!", "and a half"});
    CHECK(edited[1].line_id == id_two);
    CHECK(edited[1].start_beat == 13.0);
    CHECK(edited[2].line_id == lines[2].line_id); // the retyped line kept its place
    CHECK(edited[2].start_beat == 16.0);
    CHECK(edited[3].start_beat == 17.0); // right after "two"
    CHECK(edited[3].length_beats == 2.0);
    CHECK(edited[3].line_id >= 4U);

    // A line rewritten completely takes the place of the one it replaces.
    auto rewritten = retext_lyrics(lines, {"one", "something else", "three"}, 0.0, 4.0, next);
    CHECK(rewritten[1].line_id == id_two);
    CHECK(rewritten[1].text == "something else");

    // Removing a line leaves the others alone.
    auto removed = retext_lyrics(lines, {"one", "three"}, 0.0, 4.0, next);
    CHECK(texts(removed) == std::vector<std::string>{"one", "three"});
    CHECK(starts(removed) == std::vector<double>{8.0, 16.0});

    // A line added on top ends where the first one starts.
    auto top = retext_lyrics(lines, {"zero", "one", "two", "three"}, 0.0, 4.0, next);
    CHECK(texts(top) == std::vector<std::string>{"zero", "one", "two", "three"});
    CHECK(top[0].start_beat == 4.0);
}

TEST_CASE("Lyrics: edits go through the CommandBus and undo", "[lyrics]") {
    CommandBus bus(make_empty_project());
    REQUIRE(bus.set_lyrics_text("Verse one\nVerse two\n", 4.0, 4.0));
    REQUIRE(bus.model().lyrics.size() == 2);
    CHECK_FALSE(bus.set_lyrics_text("Verse one\n\nVerse two", 0.0, 4.0)); // same lines: nothing to do
    const std::uint32_t first = bus.model().lyrics[0].line_id;
    const std::uint32_t second = bus.model().lyrics[1].line_id;

    // Drag (coalesced into one step), retype, then tap sync.
    REQUIRE(bus.update_lyric_line(first, 5.0, 4.0, {}, true));
    REQUIRE(bus.update_lyric_line(first, 6.0, 4.0, {}, true));
    bus.break_coalescing();
    CHECK(bus.model().lyrics[0].start_beat == 6.0);
    REQUIRE(bus.undo());
    CHECK(bus.model().lyrics[0].start_beat == 4.0);
    REQUIRE(bus.update_lyric_line(first, 4.0, 4.0, "Verse  one, again"));
    CHECK(bus.model().lyrics[0].text == "Verse  one, again");
    (void)bus.update_lyric_line(first, -3.0, 0.0, {}); // tamed: never before the song, never empty
    CHECK(bus.model().lyrics[0].start_beat == 0.0);
    CHECK(bus.model().lyrics[0].length_beats > 0.0);
    REQUIRE(bus.undo());

    REQUIRE(bus.tap_lyric_line(first, 2.0));
    REQUIRE(bus.tap_lyric_line(second, 7.5, first));
    CHECK(bus.model().find_lyric_line(first)->start_beat == 2.0);
    CHECK(bus.model().find_lyric_line(first)->length_beats == Catch::Approx(5.5));
    CHECK(bus.model().find_lyric_line(second)->start_beat == 7.5);

    const std::uint32_t added = bus.add_lyric_line(20.0, 2.0, "Bridge");
    REQUIRE(added != 0U);
    CHECK(bus.add_lyric_line(20.0, 2.0, "  ") == 0U);
    CHECK(bus.model().lyrics.back().line_id == added);
    REQUIRE(bus.delete_lyric_line(added));
    CHECK_FALSE(bus.delete_lyric_line(added));
    REQUIRE(bus.clear_lyrics());
    CHECK(bus.model().lyrics.empty());
    CHECK_FALSE(bus.clear_lyrics());
    REQUIRE(bus.undo());
    CHECK(bus.model().lyrics.size() == 2);
}

TEST_CASE("Lyrics: the project keeps its lyrics", "[lyrics]") {
    ProjectModel project = make_first_playable_demo_project();
    CHECK(project_to_json_string(project).find("\"lyrics\"") == std::string::npos);

    project.lyrics = {{1, 0.0, 4.0, "Nel blu"}, {2, 4.5, 3.5, "dipinto di blu"}};
    project.next_lyric_id = 3;
    const auto loaded = project_from_json_string(project_to_json_string(project));
    REQUIRE(loaded.has_value());
    CHECK(loaded->lyrics == project.lyrics);
    CHECK(loaded->next_lyric_id == 3);
    CHECK(*loaded == project);

    // Hand-edited files: bad numbers tamed, lines without text dropped, ids repaired, sorted.
    const auto bad = project_from_json_string(R"({"format":"baccan-project","format_version":1,
        "lyrics":[{"id":5,"start_beat":8,"length_beats":-1,"text":"late"},
                  {"id":5,"start_beat":-2,"text":"early"},
                  {"start_beat":3,"text":""}, 7]})");
    REQUIRE(bad.has_value());
    REQUIRE(bad->lyrics.size() == 2);
    CHECK(bad->lyrics[0].text == "early");
    CHECK(bad->lyrics[0].start_beat == 0.0);
    CHECK(bad->lyrics[0].length_beats == 4.0);
    CHECK(bad->lyrics[1].length_beats > 0.0);
    CHECK(bad->lyrics[0].line_id != bad->lyrics[1].line_id);
    CHECK(bad->next_lyric_id > std::max(bad->lyrics[0].line_id, bad->lyrics[1].line_id));
}

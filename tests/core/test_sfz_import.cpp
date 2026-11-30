// The SFZ subset (docs/PLAYER.md): inheritance, includes and defines, paths, the supported opcodes,
// and that everything else is reported.

#include "player_test_utils.hpp"

#include "core/sfz_import.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>

using namespace baccan;
using baccan::test::TempDir;
using Catch::Approx;
using Kind = core::SfzIssue::Kind;

TEST_CASE("SFZ: headers inherit, defines and includes expand, paths are found", "[core][player][sfz]") {
    TempDir dir("sfz");
    test::write_level(dir.path / "Samples" / "Low Notes" / "Piano A.wav", 0.1F, 1000);
    test::write_level(dir.path / "Samples" / "Low Notes" / "b.wav", 0.2F, 1000);
    test::write_text(dir.path / "Programs" / "map.sfz",
                     "<group> lovel=$SPLIT hivel=127 // loud\n"
                     "<region> sample=low notes\\B.WAV key=c3\n");
    const auto file = test::write_text(
        dir.path / "Programs" / "piano.sfz",
        "/* a program\n   over two lines */\n"
        "<control> default_path=../Samples/\n"
        "#define $SPLIT 64\n"
        "#define $SPLITS 5\n"
        "<global> ampeg_release=0.5 volume=3 amp_veltrack=50\n"
        "<master> pan=-50\n"
        "<group> lovel=1 hivel=63 volume=-6\n"
        "<region> sample=Low Notes/Piano A.wav lokey=24 hikey=47 pitch_keycenter=c2 tune=10 transpose=-1\n"
        "         offset=10 end=499 loop_mode=loop_sustain loop_start=100 loop_end=399 loop_crossfade=0.001\n"
        "         ampeg_attack=0.1 ampeg_hold=0.2 ampeg_decay=0.3 ampeg_sustain=40\n"
        "<region> sample=Low Notes/Piano A.wav lokey=48 hikey=71 volume=0 seq_length=2 seq_position=2\n"
        "         lorand=0.25 hirand=0.75 group=3 off_by=4 off_mode=normal pitch_keytrack=0 loop_mode=one_shot\n"
        "#include \"map.sfz\"\n");
    core::SfzReport report;
    std::string error;
    const auto data = core::import_sfz(file, &report, &error);
    INFO(error);
    REQUIRE(data);
    CHECK(report.issues.empty());
    CHECK(report.regions == 3U);
    REQUIRE(data->zones.size() == 3U);

    const core::SampleZone& a = data->zones[0].zone;
    CHECK(data->zones[0].file.filename() == "Piano A.wav");
    CHECK(a.key_low == 24);
    CHECK(a.key_high == 47);
    CHECK(a.root_key == 36);
    CHECK(a.velocity_high == 63);
    CHECK(a.gain_db == Approx(-6.0F)); // the group's replaces the global one
    CHECK(a.pan == Approx(-0.5F));
    CHECK(a.tune_cents == Approx(-90.0F));
    CHECK(a.start == 10U);
    CHECK(a.end == 500U); // SFZ names the last frame
    CHECK(a.loop == core::ZoneLoop::UntilRelease);
    CHECK_FALSE(data->zones[0].loop_from_file);
    CHECK(a.loop_start == 100U);
    CHECK(a.loop_end == 400U);
    CHECK(a.crossfade_ms == Approx(1.0F));
    CHECK(a.envelope == core::ZoneEnvelope{0.1F, 0.2F, 0.3F, 0.4F, 0.5F});
    CHECK(a.velocity_track == Approx(0.5F));

    const core::SampleZone& b = data->zones[1].zone;
    CHECK(b.root_key == 60); // the SFZ default
    CHECK(b.gain_db == 0.0F);
    CHECK(b.sequence_length == 2);
    CHECK(b.sequence_position == 2);
    CHECK(b.random_low == Approx(0.25F));
    CHECK(b.random_high == Approx(0.75F));
    CHECK(b.group == 3U);
    CHECK(b.off_by == 4U);
    CHECK(b.off_release);
    CHECK_FALSE(b.key_track);
    CHECK(b.one_shot);

    const core::SampleZone& c = data->zones[2].zone; // from the include, found despite the letter case
    CHECK(data->zones[2].file.filename() == "b.wav");
    CHECK(c.key_low == 48);
    CHECK(c.key_high == 48);
    CHECK(c.root_key == 48);
    CHECK(c.velocity_low == 64);
    CHECK(c.gain_db == Approx(3.0F)); // its own group says nothing: the global value
    CHECK(data->zones[2].loop_from_file);
}

TEST_CASE("SFZ: what is not reproduced or left out is reported", "[core][player][sfz]") {
    TempDir dir("sfz-report");
    test::write_level(dir.path / "a.wav", 0.1F, 100);
    const auto file = test::write_text(
        dir.path / "p.sfz",
        "<control> set_cc4=100 label_cc4=Hat\n"
        "<curve> curve_index=1 v000=0\n"
        "<global> sw_default=24 sw_lokey=24 sw_hikey=25\n"
        "<group> sw_last=24 sw_label=First group_label=g\n"
        "<region> sample=a.wav cutoff=400 lfo01_freq=3 lfo02_freq=4\n"
        "<region> sample=a.wav trigger=release\n"
        "<region> sample=a.wav locc4=90 hicc4=127\n"
        "<region> sample=a.wav locc4=0 hicc4=40\n"
        "<region> sample=a.wav locc64=64\n"
        "<region> sample=gone.wav\n"
        "<region> sample=*sine\n"
        "<region> sample=a.wav end=-1\n"
        "<region> sample=a.wav sw_down=30\n"
        "<region> sample=a.wav lovel=90 hivel=10\n"
        "<group> sw_last=25\n"
        "<region> sample=a.wav\n"
        "<effect> type=reverb\n"
        "#include \"missing.sfz\"\n");
    core::SfzReport report;
    const auto data = core::import_sfz(file, &report);
    REQUIRE(data);
    CHECK(report.regions == 11U);
    CHECK(report.loaded == 2U); // the first and the one whose controller starts inside its range
    CHECK(data->zones.size() == 2U);
    const auto has = [&report](Kind kind, const std::string& what, std::size_t count = 1) {
        const core::SfzIssue* issue = report.find(what);
        INFO(what);
        REQUIRE(issue != nullptr);
        CHECK(issue->kind == kind);
        CHECK(issue->count >= count);
        CHECK(issue->first.find("line") != std::string::npos);
    };
    has(Kind::NotReproduced, "<curve>");
    has(Kind::NotReproduced, "<effect>");
    has(Kind::NotReproduced, "cutoff");
    has(Kind::NotReproduced, "lfoN_freq", 2);
    has(Kind::LeftOut, "regions with trigger=release");
    has(Kind::LeftOut, "regions waiting for controller 4");
    has(Kind::LeftOut, "regions waiting for controller 64");
    has(Kind::LeftOut, "samples that are not there");
    has(Kind::LeftOut, "built-in generators (sample=*sine)");
    has(Kind::LeftOut, "regions switched off (end=-1)");
    has(Kind::LeftOut, "regions that need a key switch held or played (sw_down)");
    has(Kind::LeftOut, "regions that no note can reach");
    has(Kind::LeftOut, "regions of other keyswitch articulations");
    has(Kind::LeftOut, "include not loaded: missing.sfz");
    has(Kind::AsDefault, "controller 4: loaded as at its starting value");
    has(Kind::NoEffect, "group_label");
    has(Kind::NoEffect, "label_ccN");
    CHECK(data->reference.notes.size() == report.issues.size());
    CHECK(std::ranges::any_of(data->reference.notes, [](const std::string& n) {
        return n.starts_with("Not reproduced: cutoff (1x");
    }));
}

TEST_CASE("SFZ: files far outside the library, endless includes and nonsense are refused", "[core][player][sfz]") {
    TempDir dir("sfz-unsafe");
    test::write_level(dir.path / "secret.wav", 0.5F, 100);
    const auto folder = dir.path / "1" / "2" / "3" / "4" / "5";
    test::write_level(folder / "ok.wav", 0.1F, 100);
    const auto file = test::write_text(
        folder / "p.sfz", "<region> sample=ok.wav\n"
                          "<region> sample=../../../../../secret.wav\n"
                          "<region> sample=" + (dir.path / "secret.wav").string() + "\n"
                          "#include \"p.sfz\"\n");
    core::SfzReport report;
    std::string error;
    const auto data = core::import_sfz(file, &report, &error);
    if (data) { // either the recursion is cut off or the file is refused, but nothing hangs
        for (const core::InstrumentZone& z : data->zones) {
            CHECK(z.file.filename() == "ok.wav");
        }
    }
    CHECK(report.find("samples that are not there") != nullptr);

    for (const char* text : {"", "<region>", "<group> lokey=1", "<<<<=== sample= =x \"\n#include\n#define", "<region> sample="}) {
        const auto bad = test::write_text(folder / "bad.sfz", text);
        error.clear();
        INFO(text);
        CHECK_FALSE(core::import_sfz(bad, &report, &error));
        CHECK_FALSE(error.empty());
    }
    const auto loop = test::write_text(folder / "loop.sfz", "#define $A $A$A\n#define $B $B$B\n<region> sample=ok.wav key=$A$B\n");
    CHECK_NOTHROW((void)core::import_sfz(loop, &report));
    CHECK_FALSE(core::import_sfz(folder / "none.sfz", &report, &error));
}

TEST_CASE("SFZ: credits come from the files next to the library, nothing is guessed", "[core][player][sfz]") {
    TempDir dir("sfz-credits");
    const auto library = dir.path / "Some Strings";
    test::write_level(library / "Samples" / "a.wav", 0.1F, 100);
    const auto file = test::write_text(library / "Programs" / "s.sfz", "<region> sample=../Samples/a.wav\n");
    auto data = core::import_sfz(file);
    REQUIRE(data);
    CHECK(data->reference.authors.empty());
    CHECK(data->reference.licence.empty());
    CHECK(data->zones[0].credit.empty());

    test::write_text(library / "SOURCE.json",
                     R"({"name":"Some Strings","repository":"https://example.org/s","commit":"c0ffee"})");
    test::write_text(dir.path / "CREDITS.json",
                     R"({"licence":"CC0-1.0","libraries":[{"folder":"Other","authors":["Not Me"]},
                        {"folder":"Some Strings","authors":["A. Player","B. Maker"],"requests":"Do not sell the samples."}]})");
    data = core::import_sfz(file);
    REQUIRE(data);
    CHECK(data->reference.pack_name == "Some Strings");
    CHECK(data->reference.authors == std::vector<std::string>{"A. Player", "B. Maker"});
    CHECK(data->reference.source == "https://example.org/s");
    CHECK(data->reference.source_version == "c0ffee");
    CHECK(data->reference.licence == "CC0-1.0");
    CHECK(data->reference.requests == std::vector<std::string>{"Do not sell the samples."});
    CHECK(data->zones[0].credit.author == "A. Player, B. Maker");
    CHECK(data->zones[0].credit.source == "https://example.org/s (version c0ffee)");

    // A credits.json next to the program says it itself and wins.
    test::write_text(library / "Programs" / "credits.json",
                     R"({"authors":"C. Own","source":"my disk","version":"1","licence":"CC0"})");
    data = core::import_sfz(file);
    CHECK(data->reference.authors == std::vector<std::string>{"C. Own"});
    CHECK(data->reference.source == "my disk");
}

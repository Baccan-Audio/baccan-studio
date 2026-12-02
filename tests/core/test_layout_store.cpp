// Named layouts (docs/UI_WINDOWING.md, "Layouts"): names, files, damaged files, the cap.
#include "core/layout_store.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace core = baccan::core;

namespace {

/// A new, empty folder inside the tests' own configuration folder (tests/isolated_user_dirs.cpp).
std::filesystem::path fresh_folder(const char* tag) {
    static int counter = 0;
    const char* base = std::getenv("XDG_CONFIG_HOME");
    REQUIRE(base != nullptr);
    std::filesystem::path dir = std::filesystem::path(base) / (std::string("layouts-") + tag + "-" + std::to_string(++counter));
    std::filesystem::create_directories(dir);
    return dir;
}

core::SavedLayout sample(const std::string& name) {
    core::SavedLayout l;
    l.name = name;
    l.saved_at = 1764670000;
    l.window_width = 1920;
    l.window_height = 1080;
    l.work_width = 1920.0F;
    l.work_height = 1050.0F;
    l.panels["mixer"].visible = false;
    l.panels["timeline"].detached = true;
    l.panels["timeline"].has_detached_geometry = true;
    l.panels["timeline"].detached_x = 30.0F;
    l.panels["timeline"].detached_y = 40.0F;
    l.panels["timeline"].detached_w = 800.0F;
    l.panels["timeline"].detached_h = 500.0F;
    l.panels["timeline"].last_dock_id = 0x1234;
    l.imgui_ini = "[Window][Mixer###mixer]\nPos=0,0\nSize=10,10\nDockId=0x00000002,0\n\n[Docking][Data]\n"
                  "DockSpace ID=0x8B93E3BD Window=0xA787BDB4 Pos=0,19 Size=1920,1050 Split=Y\n";
    return l;
}

void write(const std::filesystem::path& file, const std::string& text) {
    std::ofstream(file, std::ios::binary) << text;
}

std::string why_name(std::string_view raw) {
    std::string why;
    CHECK_FALSE(core::clean_layout_name(raw, &why));
    return why;
}

} // namespace

TEST_CASE("Layouts: names are trimmed, checked and kept as typed", "[layouts]") {
    CHECK(core::clean_layout_name("  Mixing  ") == "Mixing");
    CHECK(core::clean_layout_name("Mix / Edit").has_value() == false);
    CHECK(core::clean_layout_name("Edít – laptop \U0001F3B9") == "Edít – laptop \U0001F3B9");
    CHECK(core::clean_layout_name("..") == "..");          // only a name: the file is named apart
    CHECK(core::clean_layout_name("CON") == "CON");
    CHECK(why_name("") == "give the layout a name");
    CHECK(why_name("   \t ") == "give the layout a name");
    CHECK(why_name("a/b").find('/') != std::string::npos);
    CHECK(why_name("a\\b").find('\\') != std::string::npos);
    CHECK(why_name("a\tb").find("control") != std::string::npos);
    CHECK(why_name("a\nb").find("control") != std::string::npos);
    CHECK(why_name(std::string("a\x7F" "b")).find("control") != std::string::npos);
    CHECK(why_name("a\xC2\x85" "b").find("control") != std::string::npos); // C1 (NEL)
    CHECK(why_name(std::string("a\0b", 3)).find("control") != std::string::npos);
    CHECK(why_name("caf\xE9").find("UTF-8") != std::string::npos);
    CHECK(core::clean_layout_name(std::string(64, 'x')).has_value());
    CHECK(why_name(std::string(65, 'x')).find("(this one has 65)") != std::string::npos);
    // 64 characters of four bytes each are fine; a huge text is refused before it is looked at.
    std::string emoji;
    for (int i = 0; i < 64; ++i) {
        emoji += "\U0001F3B9";
    }
    CHECK(core::clean_layout_name(emoji).has_value());
    CHECK(why_name(std::string(1 << 20, 'x')).find("at most 64") != std::string::npos);

    CHECK(core::same_layout_name("Mixing", "mIXING"));
    CHECK_FALSE(core::same_layout_name("Mixing", "Mixing 2"));
    CHECK(core::layout_file_stem("Mixing") == "mixing");
    CHECK(core::layout_file_stem("  Mix & Edit: Big!! ") == "mix-edit-big");
    CHECK(core::layout_file_stem("../../etc/passwd") == "etc-passwd");
    CHECK(core::layout_file_stem("混音") == "layout"); // nothing ASCII left
    CHECK(core::layout_file_stem(std::string(200, 'a')).size() == 40);
}

TEST_CASE("Layouts: saved, listed, found ignoring case, read back whole", "[layouts]") {
    core::LayoutStore store(fresh_folder("roundtrip"));
    CHECK(store.list().layouts.empty()); // the folder may not exist yet
    core::SavedLayout written;
    REQUIRE(store.save(sample("Mixing"), false, nullptr, &written));
    CHECK(written.file == "mixing.json");
    REQUIRE(store.save(sample("editing"), false));
    REQUIRE(store.save(sample("Arrange"), false));
    const core::LayoutListing listing = store.list();
    REQUIRE(listing.layouts.size() == 3);
    CHECK(listing.layouts[0].name == "Arrange"); // by name, ignoring case
    CHECK(listing.layouts[1].name == "editing");
    CHECK(listing.layouts[2].name == "Mixing");
    CHECK(listing.unreadable.empty());

    const auto found = store.find("MIXING");
    REQUIRE(found.has_value());
    core::SavedLayout expected = sample("Mixing");
    expected.file = "mixing.json";
    CHECK(*found == expected);
    std::string why;
    CHECK_FALSE(store.find("Tracking", &why));
    CHECK(why.find("there is no layout named") != std::string::npos);
    CHECK(why.find("\"Arrange\"") != std::string::npos);
}

TEST_CASE("Layouts: a name that exists is replaced only when asked", "[layouts]") {
    core::LayoutStore store(fresh_folder("duplicate"));
    REQUIRE(store.save(sample("Mixing"), false));
    std::string why;
    CHECK_FALSE(store.save(sample("mixing"), false, &why));
    CHECK(why.find("exists") != std::string::npos);
    core::SavedLayout other = sample("MIXING");
    other.window_width = 1280;
    core::SavedLayout written;
    REQUIRE(store.save(other, true, &why, &written));
    CHECK(written.file == "mixing.json"); // the same file, the name as typed now
    REQUIRE(store.list().layouts.size() == 1);
    CHECK(store.list().layouts[0].name == "MIXING");
    CHECK(store.list().layouts[0].window_width == 1280);
    // Two names that make the same file name get files of their own.
    REQUIRE(store.save(sample("Mix!"), false, nullptr, &written));
    CHECK(written.file == "mix.json");
    REQUIRE(store.save(sample("Mix?"), false, nullptr, &written));
    CHECK(written.file == "mix-2.json");
    CHECK(store.list().layouts.size() == 3);
    CHECK_FALSE(store.save(sample("bad/name"), false, &why));
    CHECK(why.find('/') != std::string::npos);
}

TEST_CASE("Layouts: renamed and deleted, refusals say why", "[layouts]") {
    core::LayoutStore store(fresh_folder("rename"));
    REQUIRE(store.save(sample("Mixing"), false));
    REQUIRE(store.save(sample("Editing"), false));
    std::string why;
    core::SavedLayout renamed;
    REQUIRE(store.rename("mixing", "Mastering", &why, &renamed));
    CHECK(renamed.file == "mastering.json");
    CHECK_FALSE(std::filesystem::exists(store.dir() / "mixing.json"));
    CHECK(store.find("Mastering").has_value());
    CHECK_FALSE(store.find("Mixing").has_value());
    // Only the case changes: the same file.
    REQUIRE(store.rename("Mastering", "MASTERING", &why, &renamed));
    CHECK(renamed.file == "mastering.json");
    CHECK(store.find("mastering")->name == "MASTERING");
    CHECK_FALSE(store.rename("MASTERING", "editing", &why));
    CHECK(why.find("\"Editing\" exists") != std::string::npos);
    CHECK_FALSE(store.rename("Nothing", "Other", &why));
    CHECK(why.find("there is no layout named \"Nothing\"") != std::string::npos);
    CHECK_FALSE(store.rename("Editing", "", &why));
    CHECK(why == "give the layout a name");
    CHECK(store.list().layouts.size() == 2);

    REQUIRE(store.remove("editing", &why));
    CHECK_FALSE(std::filesystem::exists(store.dir() / "editing.json"));
    CHECK_FALSE(store.remove("editing", &why));
    CHECK(why.find("there is no layout") != std::string::npos);
    CHECK(store.list().layouts.size() == 1);
}

TEST_CASE("Layouts: a damaged file is skipped with its reason, never overwritten", "[layouts]") {
    const std::filesystem::path dir = fresh_folder("damaged");
    core::LayoutStore store(dir);
    REQUIRE(store.save(sample("Good"), false));
    write(dir / "broken.json", "{\"format\": \"baccan-layout\", \"name\": ");
    write(dir / "other.json", R"({"something": "else"})");
    write(dir / "future.json", R"({"format": "baccan-layout", "format_version": 99, "name": "Future", "imgui_ini": ""})");
    write(dir / "badname.json", R"({"format": "baccan-layout", "format_version": 1, "name": "a/b", "imgui_ini": ""})");
    write(dir / "twin.json", core::layout_to_json(sample("GOOD")));
    write(dir / "notes.txt", "not a layout");
    write(dir / "half.json.tmp", "{");
    const core::LayoutListing listing = store.list();
    REQUIRE(listing.layouts.size() == 1);
    CHECK(listing.layouts[0].name == "Good");
    REQUIRE(listing.unreadable.size() == 5);
    const auto reason = [&](const std::string& file) {
        for (const auto& u : listing.unreadable) {
            if (u.file == file) {
                return u.reason;
            }
        }
        return std::string("(not listed)");
    };
    CHECK(reason("broken.json") == "broken.json is not valid JSON");
    CHECK(reason("other.json").find("not a Baccan Studio layout") != std::string::npos);
    CHECK(reason("future.json").find("newer Baccan Studio") != std::string::npos);
    CHECK(reason("badname.json").find("cannot be used") != std::string::npos);
    CHECK(reason("twin.json").find("same name as good.json") != std::string::npos);
    // A new layout whose file name is taken by a damaged file gets another one.
    core::SavedLayout written;
    REQUIRE(store.save(sample("Broken"), false, nullptr, &written));
    CHECK(written.file == "broken-2.json");
    CHECK(std::filesystem::file_size(dir / "broken.json") > 0);
    // Values out of range in a readable file are dropped, not trusted.
    write(dir / "odd.json", R"({"format": "baccan-layout", "format_version": 1, "name": " Odd ", "imgui_ini": "",
                                "window": {"width": -3, "height": "tall"}, "work_area": {"width": 1e30},
                                "panels": {"mixer": {"visible": "yes", "detached": true}}})");
    const auto odd = store.find("odd");
    REQUIRE(odd.has_value());
    CHECK(odd->name == "Odd");
    CHECK(odd->window_width == 0);
    CHECK(odd->work_width == 0.0F);
    CHECK(odd->panels.at("mixer").visible);
    CHECK(odd->panels.at("mixer").detached);
}

TEST_CASE("Layouts: at most 50 are kept, and the reply says so", "[layouts]") {
    core::LayoutStore store(fresh_folder("cap"));
    for (std::size_t i = 0; i < core::kMaxLayouts; ++i) {
        REQUIRE(store.save(sample("Layout " + std::to_string(i)), false));
    }
    std::string why;
    CHECK_FALSE(store.save(sample("One more"), false, &why));
    CHECK(why.find("50 layouts") != std::string::npos);
    CHECK(store.save(sample("Layout 7"), true, &why)); // replacing one is still fine
    REQUIRE(store.remove("Layout 3"));
    CHECK(store.save(sample("One more"), false, &why));
}

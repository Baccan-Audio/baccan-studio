// The command catalogue (docs/HELP_AND_DOCS.md): Help → Search commands, the menus, the global
// shortcuts and docs/COMMANDS.md read it, so it must be consistent and the reference current.
//
// After changing the catalogue, regenerate the reference with
//   BACCAN_UPDATE_DOCS=1 ctest -R "command reference"
#include "core/command_catalog.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>

namespace core = baccan::core;

namespace {

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

std::set<std::string> guide_anchors() {
    std::set<std::string> anchors;
    std::istringstream guide(read_file(std::filesystem::path(BACCAN_SOURCE_DIR) / "docs" / "USER_GUIDE.md"));
    std::string line;
    while (std::getline(guide, line)) {
        if (line.starts_with("#")) {
            const std::size_t text = line.find_first_not_of('#');
            if (text != std::string::npos && line[text] == ' ') {
                anchors.insert(core::markdown_anchor(line.substr(text + 1)));
            }
        }
    }
    return anchors;
}

/// Each chord of a shortcut ("Ctrl+Y / Ctrl+Shift+Z").
std::vector<std::string> chords(const std::string& shortcut) {
    std::vector<std::string> out;
    std::size_t from = 0;
    while (true) {
        const std::size_t sep = shortcut.find(" / ", from);
        out.push_back(shortcut.substr(from, sep == std::string::npos ? std::string::npos : sep - from));
        if (sep == std::string::npos) {
            return out;
        }
        from = sep + 3;
    }
}

} // namespace

TEST_CASE("Command catalogue: every entry is complete and has its own id", "[commands]") {
    std::set<std::string> ids;
    for (const core::CommandInfo& c : core::builtin_commands()) {
        INFO(c.id);
        CHECK(ids.insert(c.id).second);
        CHECK_FALSE(c.title.empty());
        CHECK_FALSE(c.category.empty());
        CHECK_FALSE(c.where.empty());
        CHECK_FALSE(c.description.empty());
        CHECK(c.owner == "baccan");
        if (c.scope == core::ShortcutScope::Panel) {
            CHECK_FALSE(c.panel.empty()); // the palette shows that panel
        }
        if (c.scope != core::ShortcutScope::None) {
            CHECK_FALSE(c.shortcut.empty());
        }
    }
    CHECK(ids.size() > 100);
}

TEST_CASE("Command catalogue: no two commands share a shortcut where they work", "[commands]") {
    std::map<std::string, std::string> global;
    std::map<std::string, std::string> per_panel;
    // Look up without inserting: operator[] inside INFO would add an empty entry first.
    const auto owner = [](const std::map<std::string, std::string>& m, const std::string& k) {
        const auto it = m.find(k);
        return it == m.end() ? std::string{} : it->second;
    };
    for (const core::CommandInfo& c : core::builtin_commands()) {
        if (c.scope == core::ShortcutScope::Global) {
            for (const std::string& k : chords(c.shortcut)) {
                INFO(k << ": " << c.id << " and " << owner(global, k));
                CHECK(global.emplace(k, c.id).second);
            }
        } else if (c.scope == core::ShortcutScope::Panel) {
            for (const std::string& k : chords(c.shortcut)) {
                const std::string key = c.panel + " " + k;
                INFO(key << ": " << c.id << " and " << owner(per_panel, key));
                CHECK(per_panel.emplace(key, c.id).second);
            }
        }
    }
    CHECK(global.contains("Ctrl+Shift+P")); // Help → Search commands
    CHECK(global.contains("F1"));
}

TEST_CASE("Command catalogue: every guide link points at a section of the user guide", "[commands]") {
    const std::set<std::string> anchors = guide_anchors();
    REQUIRE(anchors.contains("9-keyboard-shortcuts"));
    for (const core::CommandInfo& c : core::builtin_commands()) {
        if (!c.guide.empty()) {
            INFO(c.id << " -> #" << c.guide);
            CHECK(anchors.contains(c.guide));
        }
    }
}

TEST_CASE("Command catalogue: the command reference is current", "[commands][docs]") {
    // Named "command reference" in ctest: BACCAN_UPDATE_DOCS=1 ctest -R "command reference"
    const std::filesystem::path file = std::filesystem::path(BACCAN_SOURCE_DIR) / "docs" / "COMMANDS.md";
    const std::string expected = core::commands_markdown(core::builtin_commands());
    if (const char* update = std::getenv("BACCAN_UPDATE_DOCS"); update != nullptr && std::string(update) == "1") {
        std::ofstream(file, std::ios::binary) << expected;
    }
    INFO("docs/COMMANDS.md is out of date: run  BACCAN_UPDATE_DOCS=1 ctest -R \"command reference\"");
    CHECK(read_file(file) == expected);
}

TEST_CASE("Command catalogue: GitHub heading anchors", "[commands]") {
    CHECK(core::markdown_anchor("3.9 Editing pitch (Baccan Tune)") == "39-editing-pitch-baccan-tune");
    CHECK(core::markdown_anchor("Windows plugins (reFX Nexus, Kontakt, …)") == "windows-plugins-refx-nexus-kontakt-");
    CHECK(core::markdown_anchor("Baccan Studio — command reference") == "baccan-studio--command-reference");
}

TEST_CASE("Command search: found by name, by what it does and by shortcut", "[commands]") {
    const auto& all = core::builtin_commands();
    const auto first = [&](std::string_view q) {
        const auto r = core::search_commands(all, q, 1);
        return r.empty() ? std::string() : all[r.front().index].id;
    };
    CHECK(first("save") == "file.save");
    CHECK(first("save as") == "file.save_as");
    CHECK(first("export mp3") == "file.export_audio");
    CHECK(first("where is the mixer") == "mix.mixer");
    CHECK(first("autotune") == "tune.correct");
    CHECK(first("search") == "help.search");
    CHECK(first("SPLIT clips") == "timeline.split");
    CHECK(first("qwertyuiop").empty());
    const auto ctrl_b = core::search_commands(all, "ctrl+b");
    REQUIRE_FALSE(ctrl_b.empty());
    for (const auto& m : ctrl_b) {
        CHECK(all[m.index].shortcut.find("Ctrl+B") != std::string::npos);
    }
    CHECK(core::search_commands(all, "").size() == all.size());
    CHECK(core::search_commands(all, "", 5).size() == 5);
}

TEST_CASE("Command registry: bound, run, disabled, and added by others", "[commands]") {
    core::CommandRegistry reg;
    REQUIRE(reg.find("file.save") != nullptr);
    CHECK_FALSE(reg.can_run("file.save")); // nothing bound yet
    int saved = 0;
    bool allowed = false;
    CHECK(reg.bind("file.save", [&] { ++saved; }, [&] { return allowed; }));
    CHECK_FALSE(reg.bind("no.such", [] {}));
    CHECK_FALSE(reg.run("file.save"));
    allowed = true;
    CHECK(reg.run("file.save"));
    CHECK(saved == 1);

    // A plugin's panel or a new feature registers its own commands, found by the search.
    const std::size_t rev = reg.revision();
    core::CommandInfo info;
    info.id = "visualizer.fullscreen";
    info.title = "Visualizer full screen";
    info.category = "Music Visualizer";
    info.where = "Music Visualizer: button";
    info.description = "Shows the visualizer on the whole screen.";
    info.owner = "visualizer";
    int shown = 0;
    CHECK(reg.add(info, [&] { ++shown; }));
    CHECK(reg.revision() > rev);
    REQUIRE_FALSE(reg.search("visualizer full").empty());
    CHECK(reg.search("visualizer full").front()->info.id == "visualizer.fullscreen");
    CHECK(reg.run("visualizer.fullscreen"));
    CHECK(shown == 1);
    reg.remove_owner("visualizer");
    CHECK(reg.find("visualizer.fullscreen") == nullptr);
    CHECK(reg.find("file.save") != nullptr);
    CHECK_FALSE(reg.add(core::CommandInfo{}));
}

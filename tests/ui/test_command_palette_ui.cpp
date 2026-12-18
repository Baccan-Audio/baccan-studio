// Help → Search commands (docs/HELP_AND_DOCS.md): shortcuts read from the catalogue, the menu
// items and the palette, driven headless.
#include "core/command_catalog.hpp"
#include "ui/command_palette.hpp"
#include "ui/fonts.hpp"
#include "ui/theme.hpp"

#include <catch2/catch_test_macros.hpp>
#include <imgui.h>

#include <algorithm>
#include <string>

namespace ui = baccan::ui;
namespace core = baccan::core;

TEST_CASE("Command palette: shortcuts are read as ImGui key chords", "[ui][commands]") {
    CHECK(ui::parse_key_chord("Ctrl+S") == (ImGuiMod_Ctrl | ImGuiKey_S));
    CHECK(ui::parse_key_chord("Ctrl+Shift+S") == (ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S));
    CHECK(ui::parse_key_chord("Ctrl+,") == (ImGuiMod_Ctrl | ImGuiKey_Comma));
    CHECK(ui::parse_key_chord("F1") == ImGuiKey_F1);
    CHECK(ui::parse_key_chord("Ctrl+Left") == (ImGuiMod_Ctrl | ImGuiKey_LeftArrow));
    CHECK(ui::parse_key_chord("Hyper+S") == 0);
    CHECK(ui::parse_key_chord("Ctrl+Nothing") == 0);
    const auto redo = ui::parse_shortcut("Ctrl+Y / Ctrl+Shift+Z");
    REQUIRE(redo.size() == 2);
    CHECK(redo[1] == (ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z));
    // Every global shortcut of the catalogue can be dispatched.
    for (const core::CommandInfo& c : core::builtin_commands()) {
        if (c.scope == core::ShortcutScope::Global) {
            INFO(c.id << ": " << c.shortcut);
            CHECK(ui::parse_shortcut(c.shortcut).size() == static_cast<std::size_t>(
                                                                 std::count(c.shortcut.begin(), c.shortcut.end(), '/') + 1));
        }
    }
}

TEST_CASE("Command palette: a typed search runs the command, or says where it lives", "[ui][commands]") {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1400.0F, 900.0F);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    ui::apply_theme(1.0F, ui::ThemeId::Graphite);
    REQUIRE(ui::fonts::load());

    core::CommandRegistry reg;
    int exported = 0;
    reg.bind("file.export_audio", [&] { ++exported; });
    std::string shown_panel;
    std::string said;
    ui::PaletteHost host;
    host.show_panel = [&](const std::string& id) { shown_panel = id; };
    host.notify = [&](const std::string& m) { said = m; };

    ui::CommandPalette palette;
    const auto frame = [&](bool enter) {
        io.DeltaTime = 1.0F / 60.0F;
        if (enter) {
            io.AddKeyEvent(ImGuiKey_Enter, true);
        }
        ImGui::NewFrame();
        palette.draw(reg, host);
        ImGui::EndFrame();
        if (enter) {
            io.AddKeyEvent(ImGuiKey_Enter, false);
        }
    };

    palette.open("export mp3");
    frame(false);
    frame(false);
    CHECK(palette.is_open());
    frame(true);
    CHECK(exported == 1);
    CHECK_FALSE(palette.is_open());

    // Not runnable from here: its panel comes forward and the banner says the shortcut and where.
    palette.open("split clips");
    frame(false);
    frame(false);
    frame(true);
    CHECK(shown_panel == "timeline");
    CHECK(said.find("Ctrl+B") != std::string::npos);
    CHECK(said.find("right-click a clip") != std::string::npos);

    ImGui::DestroyContext();
}

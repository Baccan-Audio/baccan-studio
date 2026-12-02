// Named layouts in a headless Dear ImGui (docs/UI_WINDOWING.md, "Layouts"): a saved dock tree
// comes back as it was, scaled to the room there is; the View > Layouts menu and the dialogs.
#include "core/app_settings.hpp"
#include "core/layout_store.hpp"
#include "ui/fonts.hpp"
#include "ui/layouts.hpp"
#include "ui/panel.hpp"
#include "ui/panel_host.hpp"
#include "ui/theme.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace core = baccan::core;
namespace ui = baccan::ui;

namespace {

class Harness {
public:
    Harness() {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1200.0F, 800.0F);
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        ui::apply_theme(1.0F, ui::ThemeId::Graphite);
        REQUIRE(ui::fonts::load());
    }
    Harness(const Harness&) = delete;
    Harness& operator=(const Harness&) = delete;
    ~Harness() { ImGui::DestroyContext(); }

    static void frame(const std::function<void()>& body) {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        ImGui::NewFrame();
        body();
        ImGui::Render();
        for (ImTextureData* tex : ImGui::GetPlatformIO().Textures) {
            if (tex->Status == ImTextureStatus_WantDestroy) {
                tex->SetStatus(ImTextureStatus_Destroyed);
            } else if (tex->Status != ImTextureStatus_OK) {
                tex->SetTexID(static_cast<ImTextureID>(1));
                tex->SetStatus(ImTextureStatus_OK);
            }
        }
    }
};

class NamedPanel final : public ui::Panel {
public:
    NamedPanel(const char* id, const char* title)
        : id_(id)
        , title_(title) {}
    [[nodiscard]] const char* id() const override { return id_; }
    [[nodiscard]] const char* title() const override { return title_; }
    void draw() override { ImGui::TextUnformatted(title_); }

private:
    const char* id_;
    const char* title_;
};

std::filesystem::path fresh_folder(const char* tag) {
    static int counter = 0;
    const char* base = std::getenv("XDG_CONFIG_HOME");
    REQUIRE(base != nullptr);
    return std::filesystem::path(base) / (std::string("ui-layouts-") + tag + "-" + std::to_string(++counter));
}

/// Three panels in a dock space over the whole viewport, and the layouts of one folder.
struct Rig {
    core::AppSettings settings;
    ui::PanelHost host{settings};
    ui::Layouts layouts;
    ImGuiID dock = 0;
    bool reset_asked = false;

    explicit Rig(const char* tag)
        : layouts(fresh_folder(tag), settings, host) {
        host.add(std::make_unique<NamedPanel>("alpha", "Alpha"));
        host.add(std::make_unique<NamedPanel>("beta", "Beta"));
        host.add(std::make_unique<NamedPanel>("gamma", "Gamma"));
        layouts.set_window_size_provider([] { return std::pair{1200, 800}; });
        layouts.set_reset_handler([this] { reset_asked = true; });
    }

    /// `split` > 0: Alpha left (that share of the width), Beta and Gamma as tabs on the right;
    /// `split` < 0: Alpha on top, Beta and Gamma under it.
    void arrange(float split) {
        Harness::frame([&] {
            dock = ImGui::GetID("TestDockSpace");
            ImGui::DockBuilderRemoveNode(dock);
            ImGui::DockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
            ImGui::DockBuilderSetNodeSize(dock, ImGui::GetMainViewport()->WorkSize);
            ImGuiID first = 0;
            ImGuiID second = 0;
            ImGui::DockBuilderSplitNode(dock, split > 0.0F ? ImGuiDir_Left : ImGuiDir_Up, split > 0.0F ? split : -split,
                                        &first, &second);
            ImGui::DockBuilderDockWindow("Alpha###alpha", first);
            ImGui::DockBuilderDockWindow("Beta###beta", second);
            ImGui::DockBuilderDockWindow("Gamma###gamma", second);
            ImGui::DockBuilderFinish(dock);
            draw();
        });
        frames(4);
    }

    void draw(const std::function<void()>& extra = {}) {
        dock = ImGui::GetID("TestDockSpace");
        ImGui::DockSpaceOverViewport(dock, ImGui::GetMainViewport());
        host.draw_all(dock);
        layouts.draw_dialogs();
        if (extra) {
            extra();
        }
    }

    void frames(int n, const std::function<void()>& extra = {}) {
        for (int i = 0; i < n; ++i) {
            if (layouts.pending()) {
                layouts.apply_pending(); // between frames, as the application does
            }
            Harness::frame([&] { draw(extra); });
        }
    }
};

ImGuiWindow* window_of(const char* name) {
    ImGuiWindow* w = ImGui::FindWindowByName(name);
    REQUIRE(w != nullptr);
    return w;
}

void press(ImGuiKey key) {
    ImGui::GetIO().AddKeyEvent(key, true);
}

void release(ImGuiKey key) {
    ImGui::GetIO().AddKeyEvent(key, false);
}

} // namespace

TEST_CASE("Layouts: a saved dock tree comes back as it was", "[ui][layouts]") {
    const Harness harness;
    Rig rig("dock");
    rig.arrange(0.3F);
    rig.host.hide("gamma");
    rig.frames(2);
    const ImGuiWindow* alpha = window_of("Alpha###alpha");
    REQUIRE(alpha->DockNode != nullptr);
    const float alpha_w = alpha->DockNode->Size.x;
    CHECK(alpha_w == Catch::Approx(360.0F).margin(4.0F));
    std::string why;
    core::SavedLayout saved;
    REQUIRE(rig.layouts.save_current("Side by side", false, &why, &saved));
    CHECK(saved.work_width == 1200.0F);
    CHECK(saved.window_width == 1200);
    CHECK(saved.imgui_ini.find("[Docking][Data]") != std::string::npos);
    CHECK(saved.imgui_ini.find("[Table]") == std::string::npos);
    CHECK_FALSE(saved.panels.at("gamma").visible);
    CHECK(rig.layouts.current_name() == "Side by side");

    // Another arrangement: Alpha on top, every panel shown.
    rig.host.show("gamma");
    rig.arrange(-0.5F);
    REQUIRE(window_of("Alpha###alpha")->DockNode->ParentNode != nullptr);
    CHECK(window_of("Alpha###alpha")->DockNode->ParentNode->SplitAxis == ImGuiAxis_Y);

    REQUIRE(rig.layouts.load("SIDE BY SIDE", &why));
    CHECK(rig.layouts.pending()); // applied at the frame boundary, not at once
    rig.frames(4);
    CHECK_FALSE(rig.layouts.pending());
    const ImGuiWindow* a = window_of("Alpha###alpha");
    const ImGuiWindow* b = window_of("Beta###beta");
    REQUIRE(a->DockNode != nullptr);
    REQUIRE(b->DockNode != nullptr);
    REQUIRE(a->DockNode->ParentNode != nullptr);
    CHECK(a->DockNode->ParentNode->SplitAxis == ImGuiAxis_X);
    CHECK(a->DockNode->ParentNode == b->DockNode->ParentNode);
    CHECK(a->DockNode->Size.x == Catch::Approx(alpha_w).margin(2.0F));
    CHECK_FALSE(rig.host.is_visible("gamma"));
    CHECK(rig.host.is_visible("alpha"));
    CHECK(rig.layouts.current_name() == "Side by side");

    // In a smaller window the dock tree keeps its proportions.
    ImGui::GetIO().DisplaySize = ImVec2(600.0F, 400.0F);
    rig.arrange(-0.5F);
    REQUIRE(rig.layouts.load("Side by side", &why));
    rig.frames(4);
    const ImGuiWindow* small = window_of("Alpha###alpha");
    REQUIRE(small->DockNode != nullptr);
    REQUIRE(small->DockNode->ParentNode != nullptr);
    CHECK(small->DockNode->ParentNode->SplitAxis == ImGuiAxis_X);
    CHECK(small->DockNode->Size.x == Catch::Approx(alpha_w * 0.5F).margin(4.0F));

    // Reset layout asks the application for the default arrangement.
    rig.layouts.reset();
    CHECK(rig.reset_asked);
    CHECK(rig.layouts.current_name().empty());
}

TEST_CASE("Layouts: the dock sizes in the settings text scale, nothing else does", "[ui][layouts]") {
    const std::string ini = "[Window][Mixer###mixer]\nPos=0,0\nSize=800,600\nDockId=0x00000002,0\n\n"
                            "[Table][0x1234]\nColumn 0 Width=40\n\n"
                            "[Docking][Data]\n"
                            "DockSpace   ID=0x8B93E3BD Window=0xA787BDB4 Pos=0,19 Size=1920,1050 Split=Y\n"
                            "  DockNode  ID=0x00000001 Parent=0x8B93E3BD SizeRef=1920,40 HiddenTabBar=1\n"
                            "  DockNode  ID=0x00000002 Parent=0x8B93E3BD SizeRef=326,1008 Selected=0x5\n";
    const std::string kept = ui::layout_ini_sections(ini);
    CHECK(kept.find("[Table]") == std::string::npos);
    CHECK(kept.find("[Window][Mixer###mixer]") != std::string::npos);
    CHECK(kept.find("[Docking][Data]") != std::string::npos);
    const std::string half = ui::scale_dock_sizes(kept, 0.5F, 0.25F);
    CHECK(half.find("SizeRef=960,10 HiddenTabBar=1") != std::string::npos);
    CHECK(half.find("SizeRef=163,252 Selected=0x5") != std::string::npos);
    CHECK(half.find("Size=800,600") != std::string::npos);      // a window's own size is left alone
    CHECK(half.find("Pos=0,19 Size=1920,1050") != std::string::npos);
    CHECK(ui::scale_dock_sizes("  DockNode ID=0x1 SizeRef=bad,1\n", 2.0F, 2.0F) == "  DockNode ID=0x1 SizeRef=bad,1\n");
}

TEST_CASE("Layouts: View > Layouts lists them and loads the one clicked", "[ui][layouts]") {
    const Harness harness;
    Rig rig("menu");
    rig.arrange(0.3F);
    std::string why;
    REQUIRE(rig.layouts.save_current("Mixing", false, &why));
    REQUIRE(rig.layouts.save_current("Editing", false, &why));
    ImGuiWindow* menu = nullptr;
    const auto draw_menu = [&] {
        if (ImGui::BeginPopup("##layouts_menu")) {
            menu = ImGui::GetCurrentWindow();
            rig.layouts.draw_menu_items();
            ImGui::EndPopup();
        }
    };
    Harness::frame([&] {
        rig.draw();
        ImGui::SetNextWindowPos(ImVec2(100.0F, 100.0F));
        ImGui::OpenPopup("##layouts_menu");
        draw_menu();
    });
    rig.frames(2, draw_menu);
    REQUIRE(menu != nullptr);
    // The first entry is "Editing" (by name); a click there loads it.
    const float line = ImGui::GetTextLineHeightWithSpacing();
    const ImVec2 first(menu->ContentRegionRect.Min.x + 20.0F, menu->ContentRegionRect.Min.y + line * 0.5F);
    ImGui::GetIO().AddMousePosEvent(first.x, first.y);
    rig.frames(1, draw_menu);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    rig.frames(1, draw_menu);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    Harness::frame([&] { rig.draw(draw_menu); });
    CHECK(rig.layouts.pending());
    rig.frames(2);
    CHECK(rig.layouts.current_name() == "Editing");
}

TEST_CASE("Layouts: the Save dialog checks the name as it is typed", "[ui][layouts]") {
    const Harness harness;
    Rig rig("save");
    rig.arrange(0.3F);
    const auto type = [&](const char* text) {
        rig.layouts.open_save_dialog();
        rig.frames(3);
        ImGui::GetIO().AddInputCharactersUTF8(text);
        rig.frames(2);
        press(ImGuiKey_Enter);
        rig.frames(1);
        release(ImGuiKey_Enter);
        rig.frames(2);
    };
    bool open = false;
    const auto popup_open = [&] { open = ImGui::IsPopupOpen("Save layout"); };

    type("Mixing");
    rig.frames(1, popup_open);
    CHECK_FALSE(open); // saved and closed
    REQUIRE(rig.layouts.list().layouts.size() == 1);
    CHECK(rig.layouts.list().layouts[0].name == "Mixing");

    type("Mix/ing"); // refused: the dialog stays, nothing is written
    rig.frames(1, popup_open);
    CHECK(open);
    CHECK(rig.layouts.list().layouts.size() == 1);
    press(ImGuiKey_Escape);
    rig.frames(1);
    release(ImGuiKey_Escape);
    rig.frames(2, popup_open);
    CHECK_FALSE(open);

    type("MIXING"); // exists: Enter does not replace it, the Replace button does
    rig.frames(1, popup_open);
    CHECK(open);
    CHECK(rig.layouts.list().layouts[0].name == "Mixing");
    press(ImGuiKey_Escape);
    rig.frames(1);
    release(ImGuiKey_Escape);
    rig.frames(2);
}

TEST_CASE("Layouts: Manage layouts loads the one double-clicked", "[ui][layouts]") {
    const Harness harness;
    Rig rig("manage");
    rig.arrange(0.3F);
    std::string why;
    REQUIRE(rig.layouts.save_current("Mixing", false, &why));
    REQUIRE(rig.layouts.save_current("Arrange", false, &why));
    rig.layouts.open_manage_dialog();
    rig.frames(3);
    ImGuiWindow* list = nullptr;
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        if (std::string_view(w->Name).find("##layout_list") != std::string_view::npos && w->Active) {
            list = w;
        }
    }
    REQUIRE(list != nullptr);
    const ImVec2 first(list->ContentRegionRect.Min.x + 20.0F, list->ContentRegionRect.Min.y + ImGui::GetFontSize() * 0.5F);
    ImGui::GetIO().AddMousePosEvent(first.x, first.y);
    rig.frames(1);
    for (int click = 0; click < 2; ++click) {
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        Harness::frame([&] { rig.draw(); });
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        Harness::frame([&] { rig.draw(); });
    }
    CHECK(rig.layouts.pending());
    rig.frames(2);
    CHECK(rig.layouts.current_name() == "Arrange");
    bool open = true;
    rig.frames(1, [&] { open = ImGui::IsPopupOpen("Manage layouts"); });
    CHECK_FALSE(open);
}

TEST_CASE("Layouts: a long list never makes the menu taller than the window", "[ui][layouts]") {
    const Harness harness;
    ImGui::GetIO().DisplaySize = ImVec2(1000.0F, 420.0F);
    Rig rig("long-menu");
    rig.arrange(0.3F);
    std::string why;
    for (int i = 0; i < 30; ++i) {
        REQUIRE(rig.layouts.save_current("Layout " + std::to_string(i), false, &why));
    }
    ImGuiWindow* menu = nullptr;
    const auto draw_menu = [&] {
        if (ImGui::BeginPopup("##layouts_menu")) {
            menu = ImGui::GetCurrentWindow();
            rig.layouts.draw_menu_items();
            ImGui::EndPopup();
        }
    };
    Harness::frame([&] {
        rig.draw();
        ImGui::SetNextWindowPos(ImVec2(10.0F, 10.0F));
        ImGui::OpenPopup("##layouts_menu");
        draw_menu();
    });
    rig.frames(3, draw_menu);
    REQUIRE(menu != nullptr);
    CHECK(menu->Size.y < 420.0F - 10.0F); // the rest are behind "N more..." (Manage layouts)
    CHECK(menu->Pos.y + menu->Size.y <= 420.0F);
}

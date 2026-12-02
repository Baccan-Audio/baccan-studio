// The main window (docs/UI_DESIGN.md, stage 2): size classes of the default layout and the panel
// chrome (tabs only; pop-out and the panel menu appear while the pointer is over a panel).
#include "audio/audio_engine.hpp"
#include "core/app_settings.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "ui/fonts.hpp"
#include "ui/layout_rules.hpp"
#include "ui/panel.hpp"
#include "ui/panel_host.hpp"
#include "ui/panels/device_panel.hpp"
#include "ui/panels/mixer_view.hpp"
#include "ui/panels/piano_roll_view.hpp"
#include "ui/panels/timeline_view.hpp"
#include "ui/theme.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace core = baccan::core;
namespace ui = baccan::ui;

namespace {

class Harness {
public:
    explicit Harness(float scale = 1.0F) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1200.0F, 800.0F);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        ui::apply_theme(scale, ui::ThemeId::Graphite);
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

class TestPanel final : public ui::Panel {
public:
    [[nodiscard]] const char* id() const override { return "test_panel"; }
    [[nodiscard]] const char* title() const override { return "Test"; }
    void draw_toolbar() override { ImGui::Button("Tool"); }
    void draw() override { ImGui::Dummy(ImVec2(300.0F, 200.0F)); }
};

/// Vertices drawn in the panel's top-right corner (where pop-out and the menu go).
int ink_in_corner(const char* window_name) {
    ImGuiWindow* w = ImGui::FindWindowByName(window_name);
    REQUIRE(w != nullptr);
    const float corner_x = w->WorkRect.Max.x - 2.0F * ImGui::GetFrameHeight();
    const float corner_y = w->DC.CursorStartPos.y + ImGui::GetFrameHeight();
    int n = 0;
    for (const ImDrawVert& v : w->DrawList->VtxBuffer) {
        n += v.pos.x >= corner_x && v.pos.x <= w->WorkRect.Max.x && v.pos.y >= w->DC.CursorStartPos.y &&
                     v.pos.y <= corner_y
                 ? 1
                 : 0;
    }
    return n;
}

} // namespace

TEST_CASE("Main window: the default layout follows the room there is", "[ui][layout]") {
    using ui::LayoutClass;
    // The sizes of the layout check, in window pixels and UI scale.
    CHECK(ui::layout_class_for(1920.0F, 1.0F) == LayoutClass::Wide);
    CHECK(ui::layout_class_for(1600.0F, 1.0F) == LayoutClass::Wide);
    CHECK(ui::layout_class_for(1280.0F, 1.25F) == LayoutClass::Narrow); // 1024 design pixels
    CHECK(ui::layout_class_for(1024.0F, 1.5F) == LayoutClass::Compact); // 683 design pixels
    CHECK(ui::layout_class_for(1300.0F, 1.0F) == LayoutClass::Wide);
    CHECK(ui::layout_class_for(1280.0F, 1.0F) == LayoutClass::Narrow); // a 1280-pixel laptop at 100 %
    CHECK(ui::layout_class_for(760.0F, 1.0F) == LayoutClass::Narrow);
    CHECK(ui::layout_class_for(759.0F, 1.0F) == LayoutClass::Compact);
    CHECK(ui::layout_class_for(2600.0F, 2.0F) == LayoutClass::Wide);
}

TEST_CASE("Panel chrome: tabs only, the panel buttons appear on hover", "[ui][layout][panels]") {
    const Harness harness;
    // No window-menu triangle and no node close button; a tab's close button shows on hover.
    CHECK(ImGui::GetStyle().WindowMenuButtonPosition == ImGuiDir_None);
    CHECK_FALSE(ImGui::GetStyle().DockingNodeHasCloseButton);
    CHECK(ImGui::GetStyle().TabCloseButtonMinWidthSelected == 0.0F);

    core::AppSettings settings;
    ui::PanelHost host{settings};
    host.add(std::make_unique<TestPanel>());
    const std::string name = ui::PanelHost::window_name(TestPanel{});

    // Pointer away from the panel: nothing in the corner.
    ImGui::GetIO().MousePos = ImVec2(1190.0F, 790.0F);
    int away = -1;
    for (int i = 0; i < 4; ++i) {
        Harness::frame([&] {
            ImGui::SetNextWindowPos(ImVec2(20.0F, 20.0F));
            ImGui::SetNextWindowSize(ImVec2(500.0F, 300.0F));
            host.draw_all(0);
            away = ink_in_corner(name.c_str());
        });
    }
    CHECK(away == 0);

    // Pointer over the panel: pop-out and menu are drawn there.
    ImGui::GetIO().MousePos = ImVec2(200.0F, 200.0F);
    int over = 0;
    for (int i = 0; i < 4; ++i) {
        Harness::frame([&] {
            ImGui::SetNextWindowPos(ImVec2(20.0F, 20.0F));
            ImGui::SetNextWindowSize(ImVec2(500.0F, 300.0F));
            host.draw_all(0);
            over = ink_in_corner(name.c_str());
        });
    }
    CHECK(over > 0);
    // The toolbar never runs under them.
    CHECK(host.report_toolbar_overflow() == 0);
}

TEST_CASE("Timeline: a new song says how to start until it has a clip", "[ui][layout][timeline]") {
    const Harness harness;
    baccan::audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    ui::PianoRollView roll{engine, bus};
    ui::TimelineView view{engine, bus, roll};
    bool demo_asked = false;
    view.set_empty_song_actions({[] {}, [&] { demo_asked = true; }});
    CHECK(view.song_is_empty());

    // The card is drawn over the lanes (a child window of the Timeline).
    const auto draw = [&] {
        Harness::frame([&] {
            ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
            ImGui::SetNextWindowSize(ImVec2(1100.0F, 600.0F));
            ImGui::Begin("Timeline", nullptr, ImGuiWindowFlags_NoSavedSettings);
            view.draw();
            ImGui::End();
        });
    };
    draw();
    draw();
    bool card = false;
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        card = card || (w->Active && std::string(w->Name).find("##empty_song") != std::string::npos);
    }
    CHECK(card);
    CHECK_FALSE(demo_asked);

    // A clip: the card goes away.
    const std::uint32_t track = bus.model().tracks.front().track_id;
    REQUIRE(bus.create_midi_clip(track, "Clip", 0.0, 4.0, {}) != 0U);
    CHECK_FALSE(view.song_is_empty());
    draw();
    draw();
    card = false;
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        card = card || (w->Active && std::string(w->Name).find("##empty_song") != std::string::npos);
    }
    CHECK_FALSE(card);
}

TEST_CASE("Mixer: name, fader with its value and M / S stay visible at any height", "[ui][layout][mixer]") {
    for (const float scale : {1.0F, 1.25F, 1.5F}) {
        const Harness harness(scale);
        ImGui::GetStyle().FontScaleDpi = scale;
        baccan::audio::AudioEngine engine;
        core::CommandBus bus{core::make_first_playable_demo_project()};
        // An Audio track too: its recording block is the tallest part of a strip.
        REQUIRE(bus.create_track(core::TrackCategory::Audio, "Vocal", 0x56B870FF, "") != 0U);
        engine.graph().prepare(48000.0, 256);
        engine.sync_from_project(bus.model());
        ui::DevicePanel rack{engine, bus};
        ui::MixerView mixer{engine, bus, rack};

        int previous_fold = -1;
        // From a roomy panel down to a short one (design pixels times the scale).
        for (const float design_h : {520.0F, 420.0F, 340.0F, 280.0F, 230.0F, 190.0F, 160.0F, 150.0F}) {
            const float h = design_h * scale;
            for (int frame = 0; frame < 3; ++frame) {
                Harness::frame([&] {
                    ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
                    ImGui::SetNextWindowSize(ImVec2(1150.0F, h));
                    ImGui::Begin("Mixer", nullptr, ImGuiWindowFlags_NoSavedSettings);
                    mixer.draw();
                    ImGui::End();
                });
            }
            INFO("scale " << scale << ", panel " << h << " px tall, fold " << mixer.last_fold());
            CHECK(mixer.last_cut_px() <= 0.5F);
            // Shorter panels fold more (never less) of each strip into its menu.
            CHECK(mixer.last_fold() >= previous_fold);
            previous_fold = mixer.last_fold();
        }
        CHECK(previous_fold >= 1); // the shortest panel did fold something away
    }
}

namespace {

/// A point of the item whose id `id_in(window)` gives, in any drawn window whose name contains
/// `part`, found by moving the mouse over it; {-1, -1} when no window shows it.
ImVec2 locate_item(const std::function<void()>& body, const char* part,
                   const std::function<ImGuiID(const ImGuiWindow&)>& id_in) {
    std::vector<std::pair<ImRect, ImGuiID>> candidates;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        if (w->Active && std::string(w->Name).find(part) != std::string::npos) {
            candidates.emplace_back(w->Rect(), id_in(*w));
        }
    }
    for (const auto& [area, id] : candidates) {
        for (float y = area.Min.y + 3.0F; y < area.Max.y; y += 6.0F) {
            for (float x = area.Min.x + 3.0F; x < area.Max.x; x += 7.0F) {
                ImGui::GetIO().AddMousePosEvent(x, y);
                Harness::frame(body);
                Harness::frame(body);
                if (ImGui::GetCurrentContext()->HoveredIdPreviousFrame == id) {
                    return {x + 1.0F, y + 1.0F};
                }
            }
        }
    }
    return {-1.0F, -1.0F};
}

void click_at(const std::function<void()>& body, ImVec2 at) {
    ImGui::GetIO().AddMousePosEvent(at.x, at.y);
    Harness::frame(body);
    Harness::frame(body);
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    Harness::frame(body);
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    Harness::frame(body);
    Harness::frame(body);
}

} // namespace

TEST_CASE("Effect lists: the power button bypasses an effect from the Mixer and the Inspector",
          "[ui][mixer][bypass]") {
    const Harness harness;
    baccan::audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.graph().prepare(48000.0, 256);
    engine.sync_from_project(bus.model());
    // The only effect in the project: on a track, or on the Master.
    const bool on_master = GENERATE(false, true);
    INFO("on the Master: " << on_master);
    const std::uint32_t target = on_master ? 0U : bus.model().tracks.front().track_id;
    REQUIRE(bus.load_device(target, 0, "baccan.compressor"));
    ui::DevicePanel inspector{engine, bus};
    ui::MixerView mixer{engine, bus, inspector};
    const auto bypassed = [&] {
        return on_master ? bus.model().master.inserts[0]->bypassed
                         : bus.model().find_track(target)->inserts[0]->bypassed;
    };
    const auto strip = [&] {
        return on_master ? engine.graph().master_strip() : engine.graph().find_strip(target);
    };

    const auto check_power = [&](const std::function<void()>& body, const char* part,
                                 const std::function<ImGuiID(const ImGuiWindow&)>& id_in) {
        // Selected before locating: the selection decides what the Inspector shows and where.
        inspector.select_slot(target, 2);
        for (int i = 0; i < 3; ++i) {
            Harness::frame(body);
        }
        const ImVec2 at = locate_item(body, part, id_in);
        REQUIRE(at.x > 0.0F);
        REQUIRE_FALSE(bypassed());
        click_at(body, at);
        CHECK(bypassed());
        CHECK(strip()->is_insert_bypassed(0));
        CHECK(inspector.selected_slot_index() == 2); // the button is not the line: nothing was selected
        click_at(body, at);
        CHECK_FALSE(bypassed());
        CHECK_FALSE(strip()->is_insert_bypassed(0));
        click_at(body, at); // one click is one undo step
        REQUIRE(bypassed());
        REQUIRE(bus.undo());
        CHECK_FALSE(bypassed());

        if (on_master) {
            return; // the Master cannot be frozen
        }
        // A frozen track: the button stays visible and changes nothing.
        REQUIRE(bus.execute("Freeze", [target](core::ProjectModel& p) {
            p.find_track(target)->frozen = true;
            return true;
        }));
        click_at(body, at);
        CHECK_FALSE(bypassed());
        REQUIRE(bus.undo());
    };

    SECTION("Mixer strip") {
        const std::function<void()> body = [&] {
            ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
            ImGui::SetNextWindowSize(ImVec2(700.0F, 560.0F));
            ImGui::Begin("Mixer", nullptr, ImGuiWindowFlags_NoSavedSettings);
            mixer.draw();
            ImGui::End();
        };
        check_power(body, "##strip", [](const ImGuiWindow& w) {
            const int line = 0 + 10; // MixerView::draw_devices: PushID(slot + 10)
            return ImHashStr("##power", 0, ImHashData(&line, sizeof line, w.ID));
        });
    }
    SECTION("Inspector") {
        const std::function<void()> body = [&] {
            ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
            ImGui::SetNextWindowSize(ImVec2(360.0F, 780.0F));
            ImGui::Begin("Inspector", nullptr, ImGuiWindowFlags_NoSavedSettings);
            inspector.draw();
            ImGui::End();
        };
        check_power(body, "##inspector_body",
                    [](const ImGuiWindow& w) { return ImHashStr("##power", 0, ImHashStr("fx0", 0, w.ID)); });
    }
}

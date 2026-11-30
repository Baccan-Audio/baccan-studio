// D-022 in the Timeline: the "Tempo" submenu of an audio clip, driven in a Dear ImGui context with no
// window or renderer.
#include "ui/panels/piano_roll_view.hpp"
#include "ui/panels/timeline_view.hpp"

#include "audio/audio_engine.hpp"
#include "core/clip_tempo.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <functional>
#include <memory>

namespace core = baccan::core;

namespace {

class TempoHarness {
public:
    static constexpr float kClipX = 300.0F; ///< about beat 2, inside the clips

    baccan::audio::AudioEngine engine;
    baccan::audio::TempoStretchService stretcher;
    core::CommandBus bus{core::make_empty_project()};
    baccan::ui::PianoRollView roll{engine, bus};
    baccan::ui::TimelineView view{engine, bus, roll};
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    float lane_y = 0.0F;

    TempoHarness() {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1400.0F, 700.0F);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.Fonts->AddFontDefault();

        track = bus.create_track(core::TrackCategory::Audio, "Voice");
        auto buffer = std::make_shared<core::AudioClipBuffer>();
        buffer->sample_rate = 48000;
        buffer->samples_l.assign(4U * 48000U, 0.1F);
        buffer->samples_r = buffer->samples_l;
        clip = bus.create_audio_clip(track, "take", 0.0, 8.0, "", buffer);
        view.set_stretch_service(&stretcher);
        frames(4);
        // Find the lane of the clip: where a right click opens a menu that has the Tempo entry.
        for (float y = 30.0F; y < 400.0F && lane_y == 0.0F; y += 8.0F) {
            if (open_clip_menu(y) && open_tempo_submenu()) {
                lane_y = y;
            }
        }
        REQUIRE(lane_y > 0.0F);
    }
    TempoHarness(const TempoHarness&) = delete;
    TempoHarness& operator=(const TempoHarness&) = delete;
    TempoHarness(TempoHarness&&) = delete;
    TempoHarness& operator=(TempoHarness&&) = delete;
    ~TempoHarness() { ImGui::DestroyContext(); }

    [[nodiscard]] const core::ClipModel& model() const { return *bus.model().find_clip(track, clip); }

    void frame() {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("Timeline", nullptr, view.window_flags() | ImGuiWindowFlags_NoSavedSettings);
        view.draw_toolbar();
        view.draw();
        ImGui::End();
        ImGui::Render();
        // Pretend a renderer uploaded the font textures.
        for (ImTextureData* tex : ImGui::GetPlatformIO().Textures) {
            if (tex->Status == ImTextureStatus_WantDestroy) {
                tex->SetStatus(ImTextureStatus_Destroyed);
            } else if (tex->Status != ImTextureStatus_OK) {
                tex->SetTexID(static_cast<ImTextureID>(1));
                tex->SetStatus(ImTextureStatus_OK);
            }
        }
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            frame();
        }
    }
    void click(float x, float y, ImGuiMouseButton which = ImGuiMouseButton_Left) {
        ImGuiIO& io = ImGui::GetIO();
        frames(30); // not a double click with the previous one
        io.AddMousePosEvent(x, y);
        frames(2);
        io.AddMouseButtonEvent(which, true);
        frames(2);
        io.AddMouseButtonEvent(which, false);
        frames(3);
    }
    bool open_clip_menu(float y) {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        g.OpenPopupStack.resize(0);
        frames(2);
        click(kClipX, y, ImGuiMouseButton_Right);
        ImGuiWindow* host = ImGui::FindWindowByName("Timeline");
        return g.OpenPopupStack.Size == 1 && g.OpenPopupStack[0].PopupId == host->GetID("##clip_ctx_menu");
    }
    /// Hovers down the clip menu until the submenu holding the source tempo field appears.
    bool open_tempo_submenu() {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        const ImVec2 menu = g.OpenPopupStack[0].Window->Pos;
        const float bottom = menu.y + g.OpenPopupStack[0].Window->Size.y;
        const ImGuiID tempo = g.OpenPopupStack[0].Window->GetID("Tempo");
        for (float y = menu.y + 12.0F; y < bottom; y += 6.0F) {
            ImGui::GetIO().AddMousePosEvent(menu.x + 40.0F, y);
            frames(30);
            if (g.OpenPopupStack.Size >= 2 && g.OpenPopupStack[1].PopupId == tempo &&
                g.OpenPopupStack[1].Window != nullptr) {
                return true;
            }
        }
        return false;
    }
    [[nodiscard]] ImGuiWindow* submenu() const { return ImGui::GetCurrentContext()->OpenPopupStack[1].Window; }
    /// Opens the Tempo submenu and clicks down it until `done`.
    bool choose(const std::function<bool()>& done) {
        if (!open_clip_menu(lane_y) || !open_tempo_submenu()) {
            return false;
        }
        const ImVec2 pos = submenu()->Pos;
        const float height = submenu()->Size.y;
        for (float dy = 8.0F; dy < height && !done(); dy += 5.0F) {
            if (ImGui::GetCurrentContext()->OpenPopupStack.Size < 2 &&
                (!open_clip_menu(lane_y) || !open_tempo_submenu())) {
                return false;
            }
            click(pos.x + 40.0F, pos.y + dy);
        }
        return done();
    }
};

} // namespace

TEST_CASE("The clip menu switches tempo following and the pitch mode", "[ui][timeline][tempo-follow]") {
    TempoHarness h;
    CHECK_FALSE(h.model().follow_tempo);
    REQUIRE(h.choose([&] { return h.model().follow_tempo; }));
    CHECK(h.model().source_tempo.bpm == Catch::Approx(120.0));
    CHECK(h.bus.undo_description() == "Clip Tempo");
    REQUIRE(h.choose([&] { return !h.model().preserve_pitch; }));
    REQUIRE(h.choose([&] { return h.model().preserve_pitch; }));
    REQUIRE(h.choose([&] { return !h.model().follow_tempo; }));
    h.frames(4); // the label and the menu draw whatever the state
}

TEST_CASE("Typing a source BPM in the clip menu makes the clip follow it", "[ui][timeline][tempo-follow]") {
    TempoHarness h;
    REQUIRE(h.open_clip_menu(h.lane_y));
    REQUIRE(h.open_tempo_submenu());
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiWindow* sub = h.submenu();
    const ImGuiID field = sub->GetID("BPM##source");
    bool typed = false;
    for (float dy = 8.0F; dy < sub->Size.y && !typed; dy += 5.0F) {
        ImGui::GetIO().AddMousePosEvent(sub->Pos.x + 30.0F, sub->Pos.y + dy);
        h.frames(3);
        if (g.HoveredId != field) {
            continue;
        }
        h.click(sub->Pos.x + 30.0F, sub->Pos.y + dy);
        ImGuiIO& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(ImGuiKey_A, true);
        h.frames(2);
        io.AddKeyEvent(ImGuiKey_A, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        h.frames(2);
        io.AddInputCharactersUTF8("90");
        h.frames(3);
        CHECK_FALSE(h.model().follow_tempo); // nothing happens while typing
        io.AddKeyEvent(ImGuiKey_Enter, true);
        h.frames(2);
        io.AddKeyEvent(ImGuiKey_Enter, false);
        h.frames(3);
        typed = true;
    }
    REQUIRE(typed);
    CHECK(h.model().follow_tempo);
    CHECK(h.model().source_tempo.bpm == Catch::Approx(90.0));
    CHECK(h.model().length_beats == Catch::Approx(6.0)); // 4 s of audio at 90
}

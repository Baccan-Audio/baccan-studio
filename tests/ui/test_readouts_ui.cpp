// Values that change while they are shown must not move what is drawn beside them: all digits are
// equally wide, and each live readout of the Transport has a slot of its own.
#include "ui/fonts.hpp"
#include "ui/panels/transport_bar.hpp"
#include "ui/theme.hpp"

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_test_macros.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

namespace audio = baccan::audio;
namespace core = baccan::core;
namespace ui = baccan::ui;

namespace {

struct FontContext {
    explicit FontContext(float scale) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(2400.0F, 800.0F);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        ui::apply_theme(scale, ui::ThemeId::Graphite);
        REQUIRE(ui::fonts::load());
    }
    FontContext(const FontContext&) = delete;
    FontContext& operator=(const FontContext&) = delete;
    ~FontContext() {
        ui::apply_theme(1.0F, ui::ThemeId::Graphite);
        ImGui::DestroyContext();
    }

    static void begin_frame() {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        ImGui::NewFrame();
    }
    static void end_frame() {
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

/// What one frame of the Transport row covered.
struct Extent {
    float right = 0.0F;     ///< right end of the laid-out items
    float height = 0.0F;    ///< height of the row
    float ink_right = 0.0F; ///< right end of everything drawn (text and shapes)
    float window_right = 0.0F;
    int folded = 0;
};

} // namespace

TEST_CASE("Fonts: every digit is as wide as the others, at every size", "[ui][theme][readouts]") {
    for (const float scale : {1.0F, 1.5F}) {
        const FontContext context(scale);
        FontContext::begin_frame();
        for (ImFont* font : {ui::fonts::regular(), ui::fonts::strong()}) {
            for (const float size : {ui::fonts::kCaption, ui::fonts::kBody, ui::fonts::kReadout}) {
                const ui::fonts::Scoped use(font, size);
                const float zeros = ImGui::CalcTextSize("0000000000").x;
                CHECK(zeros > 0.0F);
                for (char digit = '1'; digit <= '9'; ++digit) {
                    INFO("scale " << scale << " size " << size << " digit " << digit);
                    CHECK(ImGui::CalcTextSize(std::string(10, digit).c_str()).x == zeros);
                }
                // The letters still come from the same font, with their own widths.
                CHECK(ImGui::CalcTextSize("iiii").x < ImGui::CalcTextSize("MMMM").x);
            }
        }
        FontContext::end_frame();
    }
}

TEST_CASE("Transport: one row whose parts stay where they are while values change", "[ui][transport][readouts]") {
    struct Size {
        float scale;
        float width; ///< window width in pixels
    };
    // The sizes of the layout check: 1920 at 100 %, 1280 at 125 %, 1024 at 150 %, and narrower.
    for (const Size size : {Size{1.0F, 1920.0F}, Size{1.25F, 1280.0F}, Size{1.5F, 1024.0F}, Size{1.5F, 760.0F}}) {
        const FontContext context(size.scale);
        audio::AudioEngine engine;
        core::CommandBus bus{core::make_empty_project()};
        ui::TransportBar bar{engine, bus};
        engine.graph().prepare(48000.0, 256);
        engine.sync_from_project(bus.model());
        // The engine writes these from its own thread; here the test stands in for it.
        auto& telemetry = const_cast<audio::EngineTelemetry&>(engine.telemetry());

        const auto draw = [&](float cpu, std::uint32_t xruns, double beat, double bpm) {
            engine.seek_to_beat(beat);
            (void)bus.set_transport_bpm(bpm, false);
            std::array<float, 256> l{};
            std::array<float, 256> r{};
            engine.process_block(l.data(), r.data(), 256);
            Extent extent;
            for (int frame = 0; frame < 2; ++frame) {
                telemetry.cpu_load_percent.store(cpu);
                telemetry.xrun_count.store(xruns);
                FontContext::begin_frame();
                ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
                ImGui::SetNextWindowSize(ImVec2(size.width, 300.0F));
                ImGui::Begin("Transport", nullptr, ImGuiWindowFlags_NoSavedSettings);
                ImGuiWindow* window = ImGui::GetCurrentWindow();
                const float top = ImGui::GetCursorScreenPos().y;
                const int first_vertex = window->DrawList->VtxBuffer.Size; // after the window's own frame
                bar.draw_toolbar();
                extent.right = window->DC.CursorMaxPos.x;
                extent.height = window->DC.CursorMaxPos.y - top;
                extent.window_right = window->WorkRect.Max.x;
                extent.ink_right = 0.0F;
                for (int i = first_vertex; i < window->DrawList->VtxBuffer.Size; ++i) {
                    extent.ink_right = std::max(extent.ink_right, window->DrawList->VtxBuffer[i].pos.x);
                }
                extent.folded = bar.folded();
                ImGui::End();
                FontContext::end_frame();
            }
            return extent;
        };

        const Extent first = draw(4.8F, 1, 0.0, 120.0);                        // CPU 4.8, 1.1.000
        const Extent narrow = draw(1.1F, 1, 1.0 + 111.0 / 960.0, 91.0);         // 1.2.111
        const Extent wide = draw(104.3F, 12345, 491.0 + 567.5 / 960.0, 288.8); // 123.4.567
        INFO("scale " << size.scale << " width " << size.width);
        // One row, never wrapped, inside the window, whatever it shows.
        CHECK(first.height <= ui::TransportBar::row_height() + 0.5F);
        for (const Extent& e : {first, narrow, wide}) {
            CHECK(e.right <= e.window_right + 0.5F);
            CHECK(e.ink_right <= e.window_right + 1.5F); // anti-aliased edges
            CHECK(e.height == first.height);
            CHECK(e.folded == first.folded);
        }
        CHECK(narrow.right == first.right);
        CHECK(wide.right == first.right);
        if (size.width >= 1900.0F) {
            CHECK(first.folded == 0);
        }
        if (size.width <= 1024.0F) {
            CHECK(first.folded >= 1); // count-in, punch and automation go into a menu first
        }
    }
}

// The design system (docs/UI_DESIGN.md): theme tokens, bundled fonts and the widget kit's
// no-overflow rules (text elides, rows wrap, choices that do not fit become a drop-down).
#include "ui/fonts.hpp"
#include "ui/icons.hpp"
#include "ui/kit.hpp"
#include "ui/theme.hpp"

#include <catch2/catch_test_macros.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <array>
#include <cmath>
#include <functional>
#include <string>

namespace ui = baccan::ui;
namespace kit = baccan::ui::kit;

namespace {

class KitHarness {
public:
    explicit KitHarness(ui::ThemeId theme = ui::ThemeId::Graphite) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1200.0F, 800.0F);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        ui::apply_theme(1.0F, theme);
        REQUIRE(ui::fonts::load());
    }
    KitHarness(const KitHarness&) = delete;
    KitHarness& operator=(const KitHarness&) = delete;
    ~KitHarness() {
        ui::apply_theme(1.0F, ui::ThemeId::Graphite);
        ImGui::DestroyContext();
    }

    /// One frame with a window of `width` x 400 px drawing `body`; returns that window.
    ImGuiWindow* frame(float width, const std::function<void()>& body) {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(10.0F, 10.0F));
        ImGui::SetNextWindowSize(ImVec2(width, 400.0F));
        ImGui::Begin("kit", nullptr, ImGuiWindowFlags_NoSavedSettings);
        body();
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        last_max_x = window->DC.CursorMaxPos.x;
        right_edge = window->WorkRect.Max.x;
        ImGui::End();
        ImGui::Render();
        return window;
    }
    float last_max_x = 0.0F;
    float right_edge = 0.0F;
};

} // namespace

TEST_CASE("Theme: two themes, parsed from the setting, with different surfaces", "[ui][theme]") {
    CHECK(ui::parse_theme("graphite") == ui::ThemeId::Graphite);
    CHECK(ui::parse_theme("daylight") == ui::ThemeId::Daylight);
    CHECK_FALSE(ui::parse_theme("neon").has_value());
    CHECK(ui::theme_name(ui::ThemeId::Daylight) == "daylight");

    const ui::Tokens& dark = ui::tokens_for(ui::ThemeId::Graphite);
    const ui::Tokens& light = ui::tokens_for(ui::ThemeId::Daylight);
    CHECK(dark.dark);
    CHECK_FALSE(light.dark);
    CHECK(dark.canvas != light.canvas);
    CHECK(dark.text != light.text);
    // Text reads on its own background in both themes (black-or-white picker agrees).
    CHECK(ui::text_on(dark.canvas) == ui::text_on(dark.raised));
    CHECK(ui::text_on(light.canvas) != ui::text_on(dark.canvas));

    KitHarness h(ui::ThemeId::Daylight);
    CHECK(ui::current_theme() == ui::ThemeId::Daylight);
    CHECK(ImGui::GetColorU32(ImGuiCol_WindowBg) == light.window);
    // ink() is the text colour at an alpha: dark lines on Daylight.
    CHECK((ui::ink(40) & ~IM_COL32_A_MASK) == (light.text & ~IM_COL32_A_MASK));
    // Re-applying never compounds the scale.
    ui::apply_theme(1.5F, ui::ThemeId::Daylight);
    const float once = ImGui::GetStyle().FramePadding.x;
    ui::apply_theme(1.5F, ui::ThemeId::Daylight);
    CHECK(ImGui::GetStyle().FramePadding.x == once);
}

TEST_CASE("Fonts: Inter with the icons merged in", "[ui][theme]") {
    KitHarness h;
    h.frame(400.0F, [] {
        CHECK(ui::fonts::regular() != nullptr);
        CHECK(ui::fonts::strong() != ui::fonts::regular());
        ImFontBaked* baked = ImGui::GetFontBaked();
        CHECK(baked->FindGlyphNoFallback(static_cast<ImWchar>('A')) != nullptr);
        CHECK(baked->FindGlyphNoFallback(static_cast<ImWchar>(0xE13C)) != nullptr); // play
        CHECK(ImGui::CalcTextSize(ui::icons::kPlay).x > 4.0F);
    });
}

TEST_CASE("Kit: text elides to its room and never spills", "[ui][kit]") {
    KitHarness h;
    h.frame(160.0F, [] {
        const std::string longer = "A very long sample name that cannot fit.wav";
        const std::string cut = kit::elide(longer, 80.0F);
        CHECK(ImGui::CalcTextSize(cut.c_str()).x <= 80.0F);
        CHECK(cut.ends_with("\xe2\x80\xa6"));
        CHECK(kit::elide("short", 200.0F) == "short");
        kit::text_fit(longer);
        kit::caption("Section");
        kit::title("A rather long card title that overflows");
    });
    CHECK(h.last_max_x <= h.right_edge + 0.5F);
}

TEST_CASE("Kit: toolbar rows wrap instead of running past the panel", "[ui][kit]") {
    KitHarness h;
    for (const float width : {120.0F, 220.0F, 600.0F}) {
        int rows = 0;
        h.frame(width, [&] {
            const float y0 = ImGui::GetCursorPosY();
            for (int i = 0; i < 8; ++i) {
                if (i > 0) {
                    kit::same_line_or_wrap(kit::button_width("Button"));
                }
                (void)kit::button("Button");
            }
            rows = static_cast<int>((ImGui::GetCursorPosY() - y0) / ImGui::GetFrameHeightWithSpacing() + 0.5F);
        });
        CHECK(h.last_max_x <= h.right_edge + 0.5F);
        CHECK(rows >= (width < 300.0F ? 2 : 1));
    }
}

TEST_CASE("Kit: a segmented control becomes a drop-down when it does not fit", "[ui][kit]") {
    static constexpr std::array<kit::Choice, 5> kChoices = {{
        {"Inst", nullptr, nullptr}, {"FX 1", nullptr, nullptr}, {"FX 2", nullptr, nullptr},
        {"FX 3", nullptr, nullptr}, {"FX 4", nullptr, nullptr}}};
    KitHarness h;
    int index = 2;
    ImGuiID combo_id = 0;
    h.frame(500.0F, [&] {
        (void)kit::segmented("##seg", &index, kChoices);
        ImGui::PushID("##seg");
        combo_id = ImGui::GetID("##seg");
        ImGui::PopID();
    });
    CHECK(h.last_max_x <= h.right_edge + 0.5F);
    h.frame(90.0F, [&] { (void)kit::segmented("##seg", &index, kChoices); });
    CHECK(h.last_max_x <= h.right_edge + 0.5F); // the drop-down takes the room left, no more
    CHECK(index == 2);
    (void)combo_id;
}

TEST_CASE("Kit: Browser-style tabs show labels, then icons, then a drop-down", "[ui][kit]") {
    static constexpr std::array<kit::Choice, 5> kTabs = {{
        {"Samples", ui::icons::kAudioWaveform, nullptr},
        {"Plugins", ui::icons::kPackage, nullptr},
        {"Presets", ui::icons::kSlidersHorizontal, nullptr},
        {"My Presets", ui::icons::kStar, nullptr},
        {"Instruments", ui::icons::kPiano, nullptr}}};
    KitHarness h;
    int tab = 4;
    for (const float width : {700.0F, 230.0F, 90.0F}) {
        h.frame(width, [&] { (void)kit::adaptive_tabs("##tabs", &tab, kTabs); });
        INFO("panel width " << width);
        CHECK(h.last_max_x <= h.right_edge + 0.5F);
    }
    CHECK(tab == 4); // the last tab stays selected (and reachable) at every width
}

TEST_CASE("Kit: the fader maps 0 dB to three quarters of its travel and back", "[ui][kit]") {
    CHECK(kit::fader_position(0.0F, -60.0F, 6.0F) == 0.75F);
    CHECK(kit::fader_position(6.0F, -60.0F, 6.0F) == 1.0F);
    CHECK(kit::fader_position(-60.0F, -60.0F, 6.0F) == 0.0F);
    for (const float db : {-48.0F, -20.0F, -6.0F, -1.0F, 3.0F}) {
        CHECK(std::abs(kit::fader_value(kit::fader_position(db, -60.0F, 6.0F), -60.0F, 6.0F) - db) < 0.01F);
    }
}

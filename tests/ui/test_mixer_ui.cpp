// Mixer helpers: label cutting (needs a Dear ImGui font) and the mono / stereo input switch.
#include "ui/panels/mixer_view.hpp"

#include <catch2/catch_test_macros.hpp>
#include <imgui.h>

#include <string>

using baccan::ui::fit_text;
using baccan::ui::with_input_mode;
using Input = baccan::core::TrackInputModel;

TEST_CASE("Mixer labels are cut to the width of their strip", "[ui][mixer]") {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800.0F, 600.0F);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.Fonts->AddFontDefault();
    ImGui::NewFrame();

    const std::string name = "Scarlett Solo (3rd Gen.) Input 1 Mic \xC2\xB7 Mono";
    const float full = ImGui::CalcTextSize(name.c_str()).x;
    CHECK(fit_text(name, full + 1.0F) == name);
    for (const bool middle : {false, true}) {
        const std::string cut = fit_text(name, 100.0F, middle);
        CHECK(ImGui::CalcTextSize(cut.c_str()).x <= 100.0F);
        CHECK(cut.find("...") != std::string::npos);
        CHECK(cut.starts_with("Sca"));
    }
    CHECK(fit_text(name, 100.0F).ends_with("..."));
    CHECK(fit_text(name, 100.0F, true).ends_with("no")); // the end of a device name is kept
    CHECK(fit_text(name, 0.0F) == "...");
    // Never half a UTF-8 character.
    const std::string accented = "\xC3\xA8\xC3\xA8\xC3\xA8\xC3\xA8\xC3\xA8\xC3\xA8\xC3\xA8\xC3\xA8\xC3\xA8\xC3\xA8";
    for (float width = 5.0F; width < 80.0F; width += 3.0F) {
        std::string cut = fit_text(accented, width, true);
        if (const auto dots = cut.find("..."); dots != std::string::npos) {
            cut.erase(dots, 3);
        }
        CHECK(cut.size() % 2U == 0U);
    }

    ImGui::EndFrame();
    ImGui::DestroyContext();
}

TEST_CASE("Switching a track input between mono and stereo", "[ui][mixer]") {
    // Stereo to mono: the first input, unless only the second one carries signal.
    CHECK(with_input_mode(Input{0, true, false}, false, 0.0F, 0.0F) == Input{0, false, false});
    CHECK(with_input_mode(Input{0, true, true}, false, 0.0F, 0.4F) == Input{1, false, true});
    CHECK(with_input_mode(Input{2, true, false}, false, 0.3F, 0.4F) == Input{2, false, false});
    // Mono to stereo: the pair that holds the input.
    CHECK(with_input_mode(Input{1, false, false}, true, 0.0F, 0.0F) == Input{0, true, false});
    CHECK(with_input_mode(Input{6, false, false}, true, 0.0F, 0.0F) == Input{6, true, false});
    CHECK(with_input_mode(Input{7, false, false}, true, 0.0F, 0.0F) == Input{6, true, false});
    // Asking for the current mode changes nothing.
    CHECK(with_input_mode(Input{3, false, false}, false, 0.0F, 1.0F) == Input{3, false, false});
}

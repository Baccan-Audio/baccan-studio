#include "ui/theme.hpp"

#include <array>
#include <filesystem>
#include <system_error>

namespace baccan::ui {

namespace {

ImVec4 rgb(int r, int g, int b, float a = 1.0F) {
    return {static_cast<float>(r) / 255.0F, static_cast<float>(g) / 255.0F,
            static_cast<float>(b) / 255.0F, a};
}

} // namespace

void apply_theme(float dpi_scale) {
    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsDark(&style);

    style.WindowPadding = ImVec2(8, 8);
    style.FramePadding = ImVec2(8, 4);
    style.ItemSpacing = ImVec2(8, 6);
    style.ItemInnerSpacing = ImVec2(6, 4);
    style.ScrollbarSize = 12;
    style.GrabMinSize = 10;
    style.WindowBorderSize = 1;
    style.FrameBorderSize = 0;
    style.TabBorderSize = 0;
    style.WindowRounding = 0; // required for clean multi-viewport OS windows
    style.ChildRounding = 3;
    style.FrameRounding = 3;
    style.PopupRounding = 3;
    style.ScrollbarRounding = 6;
    style.GrabRounding = 3;
    style.TabRounding = 3;
    style.DockingSeparatorSize = 2;

    const ImVec4 bg0 = rgb(14, 15, 18);
    const ImVec4 bg1 = rgb(20, 21, 25);
    const ImVec4 bg2 = rgb(30, 32, 37);
    const ImVec4 bg3 = rgb(44, 47, 54);
    const ImVec4 bg4 = rgb(62, 66, 76);
    const ImVec4 text = rgb(232, 234, 238);
    const ImVec4 text_dim = rgb(130, 136, 148);
    const ImVec4 accent = rgb(224, 160, 48);
    const ImVec4 accent_hi = rgb(245, 188, 80);
    const ImVec4 accent_lo = rgb(150, 106, 32);

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = text_dim;
    c[ImGuiCol_WindowBg] = bg1;
    c[ImGuiCol_ChildBg] = bg0;
    c[ImGuiCol_PopupBg] = bg1;
    c[ImGuiCol_Border] = rgb(0, 0, 0, 0.6F);
    c[ImGuiCol_BorderShadow] = rgb(0, 0, 0, 0.0F);
    c[ImGuiCol_FrameBg] = bg2;
    c[ImGuiCol_FrameBgHovered] = bg3;
    c[ImGuiCol_FrameBgActive] = bg4;
    c[ImGuiCol_TitleBg] = bg0;
    c[ImGuiCol_TitleBgActive] = bg0;
    c[ImGuiCol_TitleBgCollapsed] = bg0;
    c[ImGuiCol_MenuBarBg] = bg0;
    c[ImGuiCol_ScrollbarBg] = bg0;
    c[ImGuiCol_ScrollbarGrab] = bg3;
    c[ImGuiCol_ScrollbarGrabHovered] = bg4;
    c[ImGuiCol_ScrollbarGrabActive] = accent_lo;
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = accent_hi;
    c[ImGuiCol_Button] = bg3;
    c[ImGuiCol_ButtonHovered] = bg4;
    c[ImGuiCol_ButtonActive] = accent_lo;
    c[ImGuiCol_Header] = bg3;
    c[ImGuiCol_HeaderHovered] = bg4;
    c[ImGuiCol_HeaderActive] = accent_lo;
    c[ImGuiCol_Separator] = bg3;
    c[ImGuiCol_SeparatorHovered] = accent_lo;
    c[ImGuiCol_SeparatorActive] = accent;
    c[ImGuiCol_ResizeGrip] = rgb(0, 0, 0, 0.0F);
    c[ImGuiCol_ResizeGripHovered] = accent_lo;
    c[ImGuiCol_ResizeGripActive] = accent;
    c[ImGuiCol_Tab] = bg0;
    c[ImGuiCol_TabHovered] = bg3;
    c[ImGuiCol_TabSelected] = bg2;
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_TabDimmed] = bg0;
    c[ImGuiCol_TabDimmedSelected] = bg1;
    c[ImGuiCol_TabDimmedSelectedOverline] = accent_lo;
    c[ImGuiCol_DockingPreview] = rgb(224, 160, 48, 0.5F);
    c[ImGuiCol_DockingEmptyBg] = bg0;
    c[ImGuiCol_PlotHistogram] = accent;
    c[ImGuiCol_TextSelectedBg] = rgb(224, 160, 48, 0.35F);
    c[ImGuiCol_NavCursor] = accent;
    c[ImGuiCol_ModalWindowDimBg] = rgb(0, 0, 0, 0.6F);

    style.ScaleAllSizes(dpi_scale);
    style.FontScaleDpi = dpi_scale;
}

const char* load_fonts(float base_size_px) {
    static constexpr std::array<const char*, 8> kCandidates = {
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
    };

    ImGuiIO& io = ImGui::GetIO();
    for (const char* path : kCandidates) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) {
            continue;
        }
        if (io.Fonts->AddFontFromFileTTF(path, base_size_px) != nullptr) {
            return path;
        }
    }
    ImFontConfig cfg;
    cfg.SizePixels = base_size_px;
    io.Fonts->AddFontDefault(&cfg);
    return nullptr;
}

} // namespace baccan::ui

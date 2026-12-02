#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>

namespace baccan::ui {

namespace {

constexpr ImU32 rgb(int r, int g, int b, int a = 255) {
    return IM_COL32(r, g, b, a);
}

ImVec4 vec(ImU32 c) {
    return ImGui::ColorConvertU32ToFloat4(c);
}

Tokens make_graphite() {
    Tokens t;
    t.dark = true;
    t.canvas = rgb(14, 15, 18);
    t.window = rgb(20, 21, 25);
    t.frame = rgb(30, 32, 37);
    t.raised = rgb(44, 47, 54);
    t.raised_hi = rgb(62, 66, 76);
    t.card = rgb(25, 27, 32);
    t.hairline = rgb(255, 255, 255, 18);
    t.shadow = rgb(0, 0, 0, 70);

    t.text = rgb(232, 234, 238);
    t.text_dim = rgb(138, 144, 156);
    t.text_faint = rgb(92, 98, 110);
    t.on_accent = rgb(24, 16, 4);

    t.accent = rgb(224, 160, 48);
    t.accent_hi = rgb(245, 188, 80);
    t.accent_lo = rgb(150, 106, 32);
    t.accent_soft = rgb(224, 160, 48, 60);

    t.record = rgb(226, 72, 60);
    t.mute = rgb(186, 62, 50);
    t.solo = rgb(224, 160, 48);
    t.danger = rgb(232, 84, 72);
    t.warning = rgb(230, 200, 60);
    t.success = rgb(70, 200, 110);
    t.info = rgb(88, 150, 235);

    t.track_source = rgb(224, 160, 48);
    t.track_aux = rgb(64, 140, 230);
    t.track_group = rgb(154, 111, 208);
    t.track_master = rgb(220, 70, 70);

    t.grid_bar = rgb(255, 255, 255, 40);
    t.grid_beat = rgb(255, 255, 255, 22);
    t.grid_minor = rgb(255, 255, 255, 10);
    t.playhead = rgb(245, 188, 80);
    t.loop_region = rgb(224, 160, 48, 34);
    t.selection = rgb(224, 160, 48, 70);
    t.waveform = rgb(150, 200, 255);
    t.key_white = rgb(214, 217, 224);
    t.key_black = rgb(36, 38, 44);

    t.meter_bg = rgb(10, 10, 12);
    t.meter_low = rgb(70, 200, 110);
    t.meter_mid = rgb(230, 200, 60);
    t.meter_high = rgb(230, 70, 60);

    t.clear_color = ImVec4(0.055F, 0.059F, 0.071F, 1.0F);
    return t;
}

Tokens make_daylight() {
    Tokens t;
    t.dark = false;
    t.canvas = rgb(250, 250, 251);
    t.window = rgb(238, 239, 242);
    t.frame = rgb(255, 255, 255);
    t.raised = rgb(222, 224, 229);
    t.raised_hi = rgb(206, 209, 216);
    t.card = rgb(246, 247, 249);
    t.hairline = rgb(20, 24, 32, 30);
    t.shadow = rgb(20, 24, 32, 26);

    t.text = rgb(26, 28, 34);
    t.text_dim = rgb(92, 98, 110);
    t.text_faint = rgb(150, 155, 165);
    t.on_accent = rgb(255, 255, 255);

    t.accent = rgb(196, 122, 10);
    t.accent_hi = rgb(214, 140, 28);
    t.accent_lo = rgb(240, 204, 140);
    t.accent_soft = rgb(214, 140, 28, 46);

    t.record = rgb(210, 50, 40);
    t.mute = rgb(196, 64, 52);
    t.solo = rgb(196, 122, 10);
    t.danger = rgb(200, 52, 40);
    t.warning = rgb(176, 130, 0);
    t.success = rgb(28, 150, 70);
    t.info = rgb(40, 110, 210);

    t.track_source = rgb(196, 122, 10);
    t.track_aux = rgb(40, 110, 210);
    t.track_group = rgb(128, 84, 190);
    t.track_master = rgb(200, 50, 50);

    t.grid_bar = rgb(20, 24, 32, 56);
    t.grid_beat = rgb(20, 24, 32, 30);
    t.grid_minor = rgb(20, 24, 32, 14);
    t.playhead = rgb(214, 120, 0);
    t.loop_region = rgb(214, 140, 28, 40);
    t.selection = rgb(214, 140, 28, 70);
    t.waveform = rgb(40, 96, 170);
    t.key_white = rgb(255, 255, 255);
    t.key_black = rgb(52, 55, 62);

    t.meter_bg = rgb(218, 221, 227);
    t.meter_low = rgb(40, 170, 90);
    t.meter_mid = rgb(210, 170, 20);
    t.meter_high = rgb(214, 56, 44);

    t.clear_color = ImVec4(0.933F, 0.937F, 0.949F, 1.0F);
    return t;
}

const Tokens kGraphite = make_graphite();
const Tokens kDaylight = make_daylight();
const Tokens* g_current = &kGraphite;
ThemeId g_current_id = ThemeId::Graphite;

float channel(ImU32 c, unsigned shift) {
    return static_cast<float>((c >> shift) & 0xFFU);
}

ImU32 pack(float r, float g, float b, float a) {
    const auto q = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0F, 255.0F))); };
    return IM_COL32(q(r), q(g), q(b), q(a));
}

} // namespace

std::string_view theme_name(ThemeId id) noexcept {
    return id == ThemeId::Daylight ? "daylight" : "graphite";
}

std::optional<ThemeId> parse_theme(std::string_view name) noexcept {
    if (name == "graphite") {
        return ThemeId::Graphite;
    }
    if (name == "daylight") {
        return ThemeId::Daylight;
    }
    return std::nullopt;
}

const Tokens& tokens() noexcept {
    return *g_current;
}

ThemeId current_theme() noexcept {
    return g_current_id;
}

const Tokens& tokens_for(ThemeId id) noexcept {
    return id == ThemeId::Daylight ? kDaylight : kGraphite;
}

Tokens live_tokens() noexcept {
    Tokens t = tokens();
    if (ImGui::GetCurrentContext() == nullptr || ImGui::GetStyle().Alpha >= 1.0F) {
        return t;
    }
    const auto fade = [](ImU32& c) { c = ImGui::GetColorU32(c); };
    fade(t.canvas);
    fade(t.window);
    fade(t.frame);
    fade(t.raised);
    fade(t.raised_hi);
    fade(t.card);
    fade(t.hairline);
    fade(t.shadow);
    fade(t.text);
    fade(t.text_dim);
    fade(t.text_faint);
    fade(t.on_accent);
    fade(t.accent);
    fade(t.accent_hi);
    fade(t.accent_lo);
    fade(t.accent_soft);
    fade(t.record);
    fade(t.mute);
    fade(t.solo);
    fade(t.danger);
    fade(t.warning);
    fade(t.success);
    fade(t.info);
    fade(t.track_source);
    fade(t.track_aux);
    fade(t.track_group);
    fade(t.track_master);
    fade(t.grid_bar);
    fade(t.grid_beat);
    fade(t.grid_minor);
    fade(t.playhead);
    fade(t.loop_region);
    fade(t.selection);
    fade(t.waveform);
    fade(t.key_white);
    fade(t.key_black);
    fade(t.meter_bg);
    fade(t.meter_low);
    fade(t.meter_mid);
    fade(t.meter_high);
    return t;
}

ImU32 ink(int alpha) noexcept {
    return (tokens().text & ~IM_COL32_A_MASK) | (static_cast<ImU32>(std::clamp(alpha, 0, 255)) << IM_COL32_A_SHIFT);
}

ImU32 with_alpha(ImU32 color, float alpha01) noexcept {
    const auto a = static_cast<ImU32>(std::lround(std::clamp(alpha01, 0.0F, 1.0F) * 255.0F));
    return (color & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
}

ImU32 mix(ImU32 a, ImU32 b, float t) noexcept {
    const auto lerp = [t](float x, float y) { return x + (y - x) * t; };
    return pack(lerp(channel(a, IM_COL32_R_SHIFT), channel(b, IM_COL32_R_SHIFT)),
                lerp(channel(a, IM_COL32_G_SHIFT), channel(b, IM_COL32_G_SHIFT)),
                lerp(channel(a, IM_COL32_B_SHIFT), channel(b, IM_COL32_B_SHIFT)),
                lerp(channel(a, IM_COL32_A_SHIFT), channel(b, IM_COL32_A_SHIFT)));
}

ImU32 tint_for_fill(ImU32 color) noexcept {
    const ImU32 alpha = color & IM_COL32_A_MASK;
    const ImU32 target = tokens().dark ? IM_COL32(0, 0, 0, 255) : IM_COL32(255, 255, 255, 255);
    const ImU32 blended = mix(color | IM_COL32_A_MASK, target, tokens().dark ? 0.15F : 0.55F);
    return (blended & ~IM_COL32_A_MASK) | alpha;
}

ImU32 text_on(ImU32 background) noexcept {
    const float r = channel(background, IM_COL32_R_SHIFT);
    const float g = channel(background, IM_COL32_G_SHIFT);
    const float b = channel(background, IM_COL32_B_SHIFT);
    const float luma = 0.2126F * r + 0.7152F * g + 0.0722F * b;
    return luma > 150.0F ? IM_COL32(20, 22, 28, 255) : IM_COL32(245, 246, 248, 255);
}

void apply_theme(float dpi_scale, ThemeId theme) {
    g_current_id = theme;
    g_current = &tokens_for(theme);
    const Tokens& t = *g_current;

    ImGuiStyle& style = ImGui::GetStyle();
    const float font_scale_main = style.FontScaleMain; // owned by the UI-scale setting
    const float font_size_base = style.FontSizeBase;   // set by load_ui_fonts()
    style = ImGuiStyle{};
    if (t.dark) {
        ImGui::StyleColorsDark(&style);
    } else {
        ImGui::StyleColorsLight(&style);
    }
    style.FontScaleMain = font_scale_main;
    style.FontSizeBase = font_size_base;

    style.WindowPadding = ImVec2(8, 8);
    style.FramePadding = ImVec2(8, 4);
    style.ItemSpacing = ImVec2(8, 6);
    style.ItemInnerSpacing = ImVec2(6, 4);
    style.ScrollbarSize = 12;
    style.GrabMinSize = 10;
    style.WindowBorderSize = 1;
    style.ChildBorderSize = 1;
    style.PopupBorderSize = 1;
    style.FrameBorderSize = 0;
    style.TabBorderSize = 0;
    style.WindowRounding = 0; // required for clean multi-viewport OS windows
    style.ChildRounding = 4;
    style.FrameRounding = 4;
    style.PopupRounding = 6;
    style.ScrollbarRounding = 6;
    style.GrabRounding = 4;
    style.TabRounding = 4;
    style.DockingSeparatorSize = 2;
    // Panel chrome is tabs only (docs/UI_DESIGN.md): no window-menu triangle; a tab's close
    // button appears while the tab is hovered. Pop-out and the panel menu are on hover too.
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.DockingNodeHasCloseButton = false;
    style.TabCloseButtonMinWidthSelected = 0.0F;
    style.TabCloseButtonMinWidthUnselected = 0.0F;
    style.SeparatorTextBorderSize = 1;
    style.SeparatorTextPadding = ImVec2(0, 3);

    const ImVec4 canvas = vec(t.canvas);
    const ImVec4 window = vec(t.window);
    const ImVec4 frame = vec(t.frame);
    const ImVec4 raised = vec(t.raised);
    const ImVec4 raised_hi = vec(t.raised_hi);
    const ImVec4 accent = vec(t.accent);
    const ImVec4 accent_hi = vec(t.accent_hi);
    const ImVec4 accent_lo = vec(t.accent_lo);

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = vec(t.text);
    c[ImGuiCol_TextDisabled] = vec(t.text_dim);
    c[ImGuiCol_WindowBg] = window;
    c[ImGuiCol_ChildBg] = canvas;
    c[ImGuiCol_PopupBg] = t.dark ? vec(t.card) : vec(IM_COL32(255, 255, 255, 255));
    c[ImGuiCol_Border] = vec(t.hairline);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = frame;
    c[ImGuiCol_FrameBgHovered] = raised;
    c[ImGuiCol_FrameBgActive] = raised_hi;
    c[ImGuiCol_TitleBg] = canvas;
    c[ImGuiCol_TitleBgActive] = canvas;
    c[ImGuiCol_TitleBgCollapsed] = canvas;
    c[ImGuiCol_MenuBarBg] = canvas;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = raised;
    c[ImGuiCol_ScrollbarGrabHovered] = raised_hi;
    c[ImGuiCol_ScrollbarGrabActive] = accent_lo;
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = accent_hi;
    c[ImGuiCol_Button] = raised;
    c[ImGuiCol_ButtonHovered] = raised_hi;
    c[ImGuiCol_ButtonActive] = accent_lo;
    c[ImGuiCol_Header] = raised;
    c[ImGuiCol_HeaderHovered] = raised_hi;
    c[ImGuiCol_HeaderActive] = accent_lo;
    c[ImGuiCol_Separator] = vec(t.hairline);
    c[ImGuiCol_SeparatorHovered] = accent_lo;
    c[ImGuiCol_SeparatorActive] = accent;
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ResizeGripHovered] = accent_lo;
    c[ImGuiCol_ResizeGripActive] = accent;
    c[ImGuiCol_InputTextCursor] = vec(t.text);
    c[ImGuiCol_Tab] = canvas;
    c[ImGuiCol_TabHovered] = raised;
    c[ImGuiCol_TabSelected] = window;
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_TabDimmed] = canvas;
    c[ImGuiCol_TabDimmedSelected] = window;
    c[ImGuiCol_TabDimmedSelectedOverline] = accent_lo;
    c[ImGuiCol_DockingPreview] = vec(with_alpha(t.accent, 0.5F));
    c[ImGuiCol_DockingEmptyBg] = canvas;
    c[ImGuiCol_PlotLines] = vec(t.text_dim);
    c[ImGuiCol_PlotLinesHovered] = accent_hi;
    c[ImGuiCol_PlotHistogram] = accent;
    c[ImGuiCol_PlotHistogramHovered] = accent_hi;
    c[ImGuiCol_TableHeaderBg] = raised;
    c[ImGuiCol_TableBorderStrong] = vec(t.hairline);
    c[ImGuiCol_TableBorderLight] = vec(t.hairline);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = vec(ink(8));
    c[ImGuiCol_TextLink] = vec(t.info);
    c[ImGuiCol_TextSelectedBg] = vec(t.selection);
    c[ImGuiCol_DragDropTarget] = accent;
    c[ImGuiCol_NavCursor] = accent;
    c[ImGuiCol_NavWindowingHighlight] = accent;
    c[ImGuiCol_ModalWindowDimBg] = t.dark ? ImVec4(0, 0, 0, 0.6F) : ImVec4(0.1F, 0.1F, 0.12F, 0.35F);

    style.ScaleAllSizes(dpi_scale);
    style.FontScaleDpi = dpi_scale;
}

} // namespace baccan::ui

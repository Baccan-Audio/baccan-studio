// UI study prototype: the same Dear ImGui (1.92.9b docking) the app uses, restyled.
// Scenes: mixer_flat (today's look, for cost comparison), mixer_new, synth_flat, synth_new.
// usage: proto SCENE WIDTH HEIGHT OUT.ppm [frames]
// Renders offscreen (SDL_VIDEODRIVER=offscreen, OpenGL 3), times every frame (CPU time of
// NewFrame..RenderDrawData, no swap), writes the last frame to OUT.ppm and prints the stats.
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl3.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace {

// ---------------------------------------------------------------------------------------------
// Design tokens
// ---------------------------------------------------------------------------------------------
struct Tokens {
    ImU32 bg0 = IM_COL32(12, 13, 16, 255);     // app background
    ImU32 bg1 = IM_COL32(19, 20, 24, 255);     // panel
    ImU32 bg2 = IM_COL32(27, 29, 34, 255);     // card
    ImU32 bg3 = IM_COL32(38, 41, 48, 255);     // control
    ImU32 line = IM_COL32(255, 255, 255, 14);  // hairline
    ImU32 text = IM_COL32(230, 232, 236, 255);
    ImU32 dim = IM_COL32(128, 134, 146, 255);
    ImU32 faint = IM_COL32(84, 89, 100, 255);
    ImU32 accent = IM_COL32(240, 168, 48, 255);
    ImU32 accent_soft = IM_COL32(240, 168, 48, 40);
    ImU32 mute = IM_COL32(86, 160, 255, 255);
    ImU32 solo = IM_COL32(250, 204, 70, 255);
    ImU32 rec = IM_COL32(240, 80, 80, 255);
} T;

ImFont* g_ui = nullptr;     // Lato Regular + FontAwesome merged
ImFont* g_semi = nullptr;   // Lato Semibold + FontAwesome merged
ImFont* g_light = nullptr;  // Lato Light (big numbers)

// FontAwesome 4.7 code points (system font, stand-in for a licensed icon set)
#define ICON_POWER "\xef\x80\x91"     // f011
#define ICON_ELLIPSIS "\xef\x85\x81"  // f141
#define ICON_PLAY "\xef\x81\x8b"      // f04b
#define ICON_STOP "\xef\x81\x8d"      // f04d
#define ICON_CIRCLE "\xef\x84\x91"    // f111
#define ICON_REPEAT "\xef\x80\x9e"    // f01e
#define ICON_UNDO "\xef\x83\xa2"      // f0e2
#define ICON_LEFT "\xef\x81\x93"      // f053
#define ICON_RIGHT "\xef\x81\x94"     // f054
#define ICON_SEARCH "\xef\x80\x82"    // f002
#define ICON_SLIDERS "\xef\x87\x9e"   // f1de
#define ICON_PLUS "\xef\x81\xa7"      // f067
#define ICON_HEADPHONES "\xef\x80\xa5" // f025
#define ICON_MIC "\xef\x84\xb0"       // f130
#define ICON_METRONOME "\xef\x80\x97" // f017 (clock as stand-in)
#define ICON_POPOUT "\xef\x82\x8e"    // f08e external-link
#define ICON_HEART "\xef\x80\x84"     // f004
#define ICON_RANDOM "\xef\x81\xb4"    // f074
#define ICON_COPY "\xef\x83\x85"      // f0c5
#define ICON_CARET "\xef\x83\x97"     // f0d7

ImU32 with_alpha(ImU32 c, float a) {
    ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
    v.w *= a;
    return ImGui::ColorConvertFloat4ToU32(v);
}
ImU32 mix(ImU32 a, ImU32 b, float t) {
    ImVec4 x = ImGui::ColorConvertU32ToFloat4(a), y = ImGui::ColorConvertU32ToFloat4(b);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(x.x + (y.x - x.x) * t, x.y + (y.y - x.y) * t,
                                                 x.z + (y.z - x.z) * t, x.w + (y.w - x.w) * t));
}

// Per-widget animation: eases a 0..1 value toward a target; reports whether it is still moving,
// so the host loop keeps requesting frames only while something animates (M15 friendly).
bool g_animating = false;
float animate(ImGuiID id, float target, float speed = 14.0F) {
    ImGuiStorage* st = ImGui::GetStateStorage();
    float* v = st->GetFloatRef(id, target);
    const float dt = ImGui::GetIO().DeltaTime;
    const float nv = *v + (target - *v) * std::min(1.0F, dt * speed);
    *v = std::fabs(nv - target) < 0.002F ? target : nv;
    if (*v != target) {
        g_animating = true;
    }
    return *v;
}

// Soft drop shadow: a few expanding translucent rounded rects (cheap: ~8 quads).
void shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, float size = 10.0F, float alpha = 0.35F) {
    const int steps = 5;
    for (int i = steps; i >= 1; --i) {
        const float e = size * static_cast<float>(i) / steps;
        dl->AddRectFilled(ImVec2(a.x - e * 0.5F, a.y - e * 0.2F), ImVec2(b.x + e * 0.5F, b.y + e),
                          IM_COL32(0, 0, 0, static_cast<int>(255 * alpha / steps)), r + e);
    }
}

void card(ImDrawList* dl, ImVec2 a, ImVec2 b, float r = 8.0F) {
    shadow(dl, a, b, r, 8.0F, 0.30F);
    dl->AddRectFilled(a, b, T.bg2, r);
    dl->AddRect(a, b, T.line, r);
    dl->AddLine(ImVec2(a.x + r, a.y + 0.5F), ImVec2(b.x - r, a.y + 0.5F), IM_COL32(255, 255, 255, 18));
}

void text_at(ImFont* f, float size, ImVec2 p, ImU32 col, const char* s) {
    ImGui::GetWindowDrawList()->AddText(f, size, p, col, s);
}
ImVec2 text_size(ImFont* f, float size, const char* s) {
    return f->CalcTextSizeA(size, FLT_MAX, 0.0F, s);
}
void text_centered(ImFont* f, float size, ImVec2 center, ImU32 col, const char* s) {
    const ImVec2 ts = text_size(f, size, s);
    text_at(f, size, ImVec2(center.x - ts.x * 0.5F, center.y - ts.y * 0.5F), col, s);
}

// Frameless icon button with an animated hover disc and a tooltip.
bool icon_button(const char* id, const char* icon, const char* tip, ImU32 col = 0, float size = 26.0F, bool active = false) {
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton("##b", ImVec2(size, size));
    const float h = animate(ImGui::GetID("h"), ImGui::IsItemHovered() ? 1.0F : 0.0F);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + size * 0.5F, p.y + size * 0.5F);
    if (active) {
        dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), with_alpha(col ? col : T.accent, 0.18F), 6.0F);
    }
    if (h > 0.0F) {
        dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), IM_COL32(255, 255, 255, static_cast<int>(18 * h)), 6.0F);
    }
    const ImU32 ic = active ? (col ? col : T.accent) : mix(T.dim, T.text, h);
    text_centered(g_ui, size * 0.52F, c, ic, icon);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && tip) {
        ImGui::SetTooltip("%s", tip);
    }
    ImGui::PopID();
    return pressed;
}

// Small pill toggle (M / S / R / A) with a coloured active state.
bool pill(const char* label, bool* on, ImU32 col, ImVec2 sz = ImVec2(22, 18)) {
    ImGui::PushID(label);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton("##p", sz);
    if (pressed) {
        *on = !*on;
    }
    const float h = animate(ImGui::GetID("h"), ImGui::IsItemHovered() ? 1.0F : 0.0F);
    const float a = animate(ImGui::GetID("a"), *on ? 1.0F : 0.0F, 18.0F);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), mix(mix(T.bg3, IM_COL32(52, 56, 64, 255), h), col, a), 5.0F);
    text_centered(g_semi, 12.0F, ImVec2(p.x + sz.x * 0.5F, p.y + sz.y * 0.5F), mix(T.dim, IM_COL32(16, 16, 20, 255), a), label);
    ImGui::PopID();
    return pressed;
}

// Arc knob: 270-degree track, value arc with round end, value inside, label under.
bool knob(const char* label, float* v, const char* value_text, float radius, ImU32 col, bool bipolar = false) {
    ImGui::PushID(label);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = std::max(radius * 2.0F + 8.0F, 64.0F);
    const ImVec2 sz(w, radius * 2.0F + 34.0F);
    ImGui::InvisibleButton("##k", sz);
    bool changed = false;
    if (ImGui::IsItemActive() && ImGui::GetIO().MouseDelta.y != 0.0F) {
        *v = std::clamp(*v - ImGui::GetIO().MouseDelta.y * 0.004F, 0.0F, 1.0F);
        changed = true;
    }
    const float h = animate(ImGui::GetID("h"), (ImGui::IsItemHovered() || ImGui::IsItemActive()) ? 1.0F : 0.0F);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + w * 0.5F, p.y + radius + 4.0F);
    const float a0 = IM_PI * 0.75F, a1 = IM_PI * 2.25F;
    const float av = a0 + (a1 - a0) * *v;
    const float thick = std::max(3.0F, radius * 0.16F);
    // body
    dl->AddCircleFilled(ImVec2(c.x, c.y + 1.5F), radius - thick - 1.0F, IM_COL32(0, 0, 0, 90), 40);
    dl->AddCircleFilled(c, radius - thick - 2.0F, mix(IM_COL32(44, 47, 55, 255), IM_COL32(54, 58, 67, 255), h), 40);
    dl->AddCircle(c, radius - thick - 2.0F, IM_COL32(255, 255, 255, 16), 40, 1.0F);
    // track and value
    dl->PathArcTo(c, radius - thick * 0.5F, a0, a1, 48);
    dl->PathStroke(IM_COL32(255, 255, 255, 20), thick);
    const float from = bipolar ? (a0 + a1) * 0.5F : a0;
    if (std::fabs(av - from) > 0.01F) {
        dl->PathArcTo(c, radius - thick * 0.5F, std::min(from, av), std::max(from, av), 48);
        dl->PathStroke(col, thick);
        if (h > 0.0F) { // glow on hover
            dl->PathArcTo(c, radius - thick * 0.5F, std::min(from, av), std::max(from, av), 48);
            dl->PathStroke(with_alpha(col, 0.18F * h), thick * 2.6F);
        }
    }
    // pointer
    const ImVec2 dir(std::cos(av), std::sin(av));
    dl->AddLine(ImVec2(c.x + dir.x * (radius - thick - 10.0F) * 0.25F, c.y + dir.y * (radius - thick - 10.0F) * 0.25F),
                ImVec2(c.x + dir.x * (radius - thick - 5.0F), c.y + dir.y * (radius - thick - 5.0F)), T.text, 2.0F);
    // value (shown in place of the label while hovered: no clutter at rest)
    const float lab_y = p.y + radius * 2.0F + 12.0F;
    text_centered(g_semi, 12.5F, ImVec2(c.x, lab_y), mix(T.dim, T.text, h * 0.0F), h > 0.5F ? value_text : label);
    text_centered(g_ui, 11.5F, ImVec2(c.x, lab_y + 15.0F), with_alpha(col, 0.85F), h > 0.5F ? label : value_text);
    ImGui::PopID();
    return changed;
}

// Segmented control: one rounded container, the selection slides (animated).
int segmented(const char* id, const char* const* items, int n, int* sel, float width) {
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = 24.0F, seg = width / static_cast<float>(n);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + h), T.bg0, 7.0F);
    const float x = animate(ImGui::GetID("x"), static_cast<float>(*sel), 16.0F);
    dl->AddRectFilled(ImVec2(p.x + 2 + x * seg, p.y + 2), ImVec2(p.x + (x + 1) * seg - 2, p.y + h - 2), T.bg3, 6.0F);
    for (int i = 0; i < n; ++i) {
        ImGui::SetCursorScreenPos(ImVec2(p.x + i * seg, p.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##s", ImVec2(seg, h))) {
            *sel = i;
        }
        ImGui::PopID();
        text_centered(i == *sel ? g_semi : g_ui, 12.5F, ImVec2(p.x + (i + 0.5F) * seg, p.y + h * 0.5F), i == *sel ? T.text : T.dim, items[i]);
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + 6));
    ImGui::PopID();
    return *sel;
}

// Stereo meter with a smooth gradient and a peak tick.
void meter(ImDrawList* dl, ImVec2 a, ImVec2 b, float l, float r) {
    const float gap = 2.0F, w = (b.x - a.x - gap) * 0.5F;
    for (int ch = 0; ch < 2; ++ch) {
        const float lv = ch == 0 ? l : r;
        const ImVec2 aa(a.x + ch * (w + gap), a.y), bb(aa.x + w, b.y);
        dl->AddRectFilled(aa, bb, T.bg0, 2.0F);
        const float top = bb.y - (bb.y - aa.y) * lv;
        const float mid = bb.y - (bb.y - aa.y) * 0.72F;
        dl->AddRectFilledMultiColor(ImVec2(aa.x, std::max(top, mid)), bb, IM_COL32(60, 200, 120, 255), IM_COL32(60, 200, 120, 255),
                                    IM_COL32(40, 150, 95, 255), IM_COL32(40, 150, 95, 255));
        if (top < mid) {
            dl->AddRectFilledMultiColor(ImVec2(aa.x, top), ImVec2(bb.x, mid), IM_COL32(240, 200, 70, 255), IM_COL32(240, 200, 70, 255),
                                        IM_COL32(60, 200, 120, 255), IM_COL32(60, 200, 120, 255));
        }
        const float pk = bb.y - (bb.y - aa.y) * std::min(1.0F, lv + 0.06F);
        dl->AddLine(ImVec2(aa.x, pk), ImVec2(bb.x, pk), IM_COL32(230, 232, 236, 200), 1.5F);
    }
}

// Fader: thin groove, filled part in the track colour, a raised cap.
bool fader(const char* id, float* v, ImVec2 size, ImU32 col) {
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##f", size);
    bool changed = false;
    if (ImGui::IsItemActive()) {
        *v = std::clamp(*v - ImGui::GetIO().MouseDelta.y / size.y, 0.0F, 1.0F);
        changed = true;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cx = p.x + size.x * 0.5F;
    const float y = p.y + 8 + (size.y - 16) * (1.0F - *v);
    dl->AddRectFilled(ImVec2(cx - 2, p.y + 6), ImVec2(cx + 2, p.y + size.y - 6), T.bg0, 2.0F);
    dl->AddRectFilled(ImVec2(cx - 2, y), ImVec2(cx + 2, p.y + size.y - 6), with_alpha(col, 0.7F), 2.0F);
    for (int i = 0; i <= 6; ++i) { // scale ticks
        const float ty = p.y + 8 + (size.y - 16) * i / 6.0F;
        dl->AddLine(ImVec2(cx + 7, ty), ImVec2(cx + 11, ty), T.line, 1.0F);
    }
    shadow(dl, ImVec2(cx - 11, y - 6), ImVec2(cx + 11, y + 6), 4.0F, 6.0F, 0.5F);
    dl->AddRectFilledMultiColor(ImVec2(cx - 11, y - 6), ImVec2(cx + 11, y + 6), IM_COL32(92, 97, 108, 255), IM_COL32(92, 97, 108, 255),
                                IM_COL32(58, 62, 70, 255), IM_COL32(58, 62, 70, 255));
    dl->AddLine(ImVec2(cx - 9, y), ImVec2(cx + 9, y), T.text, 1.5F);
    ImGui::PopID();
    return changed;
}

// ---------------------------------------------------------------------------------------------
// Fake project data
// ---------------------------------------------------------------------------------------------
struct Strip {
    const char* name;
    ImU32 color;
    const char* inserts[3];
    float gain, pan, send1, send2, lv, rv;
    bool m, s, r, a;
};
std::vector<Strip> g_strips = {
    {"Drums", IM_COL32(232, 90, 72, 255), {"Drum Machine", nullptr, nullptr}, 0.72F, 0.5F, 0.2F, 0.4F, 0.82F, 0.78F, false, false, false, false},
    {"Acid Bass", IM_COL32(224, 160, 48, 255), {"Multi-Wave", "Equalizer", nullptr}, 0.66F, 0.45F, 0.0F, 0.3F, 0.70F, 0.71F, false, false, false, true},
    {"Brass Stabs", IM_COL32(214, 92, 156, 255), {"Multi-Wave", nullptr, nullptr}, 0.60F, 0.62F, 0.35F, 0.25F, 0.55F, 0.6F, false, false, false, false},
    {"Orbit Lead", IM_COL32(72, 200, 150, 255), {"Multi-Wave", "Stereo Chorus", "Voice"}, 0.68F, 0.5F, 0.45F, 0.5F, 0.66F, 0.64F, false, true, false, false},
    {"Pluck Arp", IM_COL32(80, 160, 240, 255), {"Multi-Wave", nullptr, nullptr}, 0.58F, 0.3F, 0.2F, 0.6F, 0.48F, 0.52F, true, false, false, true},
    {"Hollow Pad", IM_COL32(150, 110, 230, 255), {"Multi-Wave", "Bus Comp", nullptr}, 0.54F, 0.7F, 0.6F, 0.4F, 0.40F, 0.44F, false, false, false, false},
    {"Vocal", IM_COL32(240, 120, 90, 255), {"Voice", "Equalizer", nullptr}, 0.70F, 0.5F, 0.3F, 0.2F, 0.6F, 0.58F, false, false, true, false},
    {"Plate", IM_COL32(64, 140, 230, 255), {"Reverb Pro", nullptr, nullptr}, 0.62F, 0.5F, 0.0F, 0.0F, 0.36F, 0.38F, false, false, false, false},
};

// ---------------------------------------------------------------------------------------------
// Scenes
// ---------------------------------------------------------------------------------------------

// Today's look, rebuilt from stock widgets as in mixer_view.cpp / panel_host.cpp.
void scene_mixer_flat(ImVec2 size) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("Mixer", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove);
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 70);
    ImGui::Button("Float");
    ImGui::Separator();
    ImGui::BeginChild("strips", ImVec2(0, 0), 0, ImGuiWindowFlags_HorizontalScrollbar);
    for (size_t i = 0; i < g_strips.size(); ++i) {
        Strip& s = g_strips[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginChild("strip", ImVec2(136, 0), ImGuiChildFlags_Borders);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(p, ImVec2(p.x + 108, p.y + 4), s.color);
        ImGui::Dummy(ImVec2(0, 8));
        ImGui::TextUnformatted(s.name);
        for (const char* ins : s.inserts) {
            if (ins) {
                ImGui::Button(ins, ImVec2(108, 0));
            }
        }
        ImGui::Button("+ FX 1", ImVec2(108, 0));
        static int out = 0;
        ImGui::SetNextItemWidth(108);
        ImGui::Combo("##out", &out, "Out: Master\0Group A\0");
        ImGui::SmallButton("S1");
        ImGui::SameLine();
        ImGui::SmallButton("Pst");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(36);
        ImGui::SliderFloat("##s1", &s.send1, 0, 1, "-18");
        ImGui::SmallButton("S2");
        ImGui::SameLine();
        ImGui::SmallButton("Pst");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(36);
        ImGui::SliderFloat("##s2", &s.send2, 0, 1, "-6");
        ImGui::SetNextItemWidth(40);
        ImGui::SliderFloat("Pan", &s.pan, 0, 1, "");
        ImGui::SameLine();
        ImGui::SmallButton("M");
        ImGui::SameLine();
        ImGui::SmallButton("S");
        ImGui::VSliderFloat("##g", ImVec2(24, 120), &s.gain, 0, 1, "");
        ImGui::SameLine();
        const ImVec2 mp = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(mp, ImVec2(mp.x + 6, mp.y + 120), IM_COL32(20, 20, 24, 255));
        dl->AddRectFilled(ImVec2(mp.x, mp.y + 120 * (1 - s.lv)), ImVec2(mp.x + 6, mp.y + 120), IM_COL32(60, 200, 90, 255));
        dl->AddRectFilled(ImVec2(mp.x + 8, mp.y), ImVec2(mp.x + 14, mp.y + 120), IM_COL32(20, 20, 24, 255));
        dl->AddRectFilled(ImVec2(mp.x + 8, mp.y + 120 * (1 - s.rv)), ImVec2(mp.x + 14, mp.y + 120), IM_COL32(60, 200, 90, 255));
        ImGui::EndChild();
        ImGui::PopID();
        ImGui::SameLine();
    }
    ImGui::EndChild();
    ImGui::End();
}

// Panel chrome: a tab with an icon, a kebab menu that holds Float/Detach/Dock/Close,
// and the pop-out icon that only appears on hover. No text buttons in the header.
void panel_header(const char* title, const char* icon, bool show_menu) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    dl->AddRectFilled(ImVec2(p.x - 8, p.y - 8), ImVec2(p.x + w + 8, p.y + 30), T.bg1);
    dl->AddLine(ImVec2(p.x - 8, p.y + 30), ImVec2(p.x + w + 8, p.y + 30), T.line);
    // active tab
    const ImVec2 ts = text_size(g_semi, 13.5F, title);
    dl->AddRectFilled(ImVec2(p.x - 2, p.y - 4), ImVec2(p.x + ts.x + 34, p.y + 30), T.bg2, 6.0F, ImDrawFlags_RoundCornersTop);
    dl->AddLine(ImVec2(p.x + 6, p.y + 29), ImVec2(p.x + ts.x + 26, p.y + 29), T.accent, 2.0F);
    text_at(g_ui, 12.0F, ImVec2(p.x + 6, p.y + 5), T.dim, icon);
    text_at(g_semi, 13.5F, ImVec2(p.x + 24, p.y + 3), T.text, title);
    // inactive tabs, dimmed
    float x = p.x + ts.x + 46;
    for (const char* t : {"Loudness", "Device Rack"}) {
        text_at(g_ui, 13.5F, ImVec2(x, p.y + 3), T.faint, t);
        x += text_size(g_ui, 13.5F, t).x + 22;
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x + w - 58, p.y - 1));
    icon_button("pop", ICON_POPOUT, "Open in its own window  (or drag the tab out)", 0, 26.0F);
    ImGui::SameLine(0, 4);
    if (icon_button("menu", ICON_ELLIPSIS, "Panel menu", 0, 26.0F) || show_menu) {
        ImGui::OpenPopup("panel_menu");
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6, 6));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8.0F);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImGui::ColorConvertU32ToFloat4(T.bg2));
    ImGui::SetNextWindowPos(ImVec2(p.x + w - 220, p.y + 28));
    if (ImGui::BeginPopup("panel_menu")) {
        ImGui::PushFont(g_ui, 13.5F);
        ImGui::MenuItem(ICON_POPOUT "   Open in own window", "Ctrl+Shift+D");
        ImGui::MenuItem(ICON_SLIDERS "   Compact strips", nullptr, true);
        ImGui::MenuItem(ICON_SEARCH "   Find track", "Ctrl+F");
        ImGui::Separator();
        ImGui::MenuItem("      Hide panel", "Esc");
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + 42));
}

void strip_new(Strip& s, int idx, float w, float h, bool compact) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool selected = idx == 1;
    card(dl, p, ImVec2(p.x + w, p.y + h), 8.0F);
    if (selected) {
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), with_alpha(T.accent, 0.7F), 8.0F, 0, 1.5F);
    }
    dl->AddRectFilled(ImVec2(p.x + 10, p.y + 8), ImVec2(p.x + w - 10, p.y + 11), s.color, 2.0F);
    float y = p.y + 18;
    // name (truncated with ellipsis by the font, not by hand)
    ImGui::RenderTextEllipsis(dl, ImVec2(p.x + 10, y), ImVec2(p.x + w - 8, y + 18), p.x + w - 8, s.name, nullptr, nullptr);
    y += 24;
    // inserts as a compact list with coloured dots; full names only when wide
    for (int k = 0; k < 3; ++k) {
        const ImVec2 r0(p.x + 8, y), r1(p.x + w - 8, y + 20);
        if (s.inserts[k]) {
            dl->AddRectFilled(r0, r1, T.bg3, 5.0F);
            dl->AddCircleFilled(ImVec2(r0.x + 9, r0.y + 10), 3.0F, IM_COL32(110, 210, 140, 255));
            if (!compact) {
                ImGui::PushFont(g_ui, 12.0F);
                ImGui::RenderTextEllipsis(dl, ImVec2(r0.x + 18, r0.y + 3), ImVec2(r1.x - 4, r1.y), r1.x - 4, s.inserts[k], nullptr, nullptr);
                ImGui::PopFont();
            }
        } else if (k == 0 || s.inserts[k - 1]) {
            dl->AddRect(r0, r1, IM_COL32(255, 255, 255, 22), 5.0F);
            text_centered(g_ui, 10.0F, ImVec2((r0.x + r1.x) * 0.5F, r0.y + 10), T.faint, ICON_PLUS);
        }
        y += 23;
    }
    // sends as two mini knobs
    y += 4;
    ImGui::SetCursorScreenPos(ImVec2(p.x + (w - (compact ? 64 : 128)) * 0.5F, y));
    char buf[16];
    std::snprintf(buf, sizeof buf, "%.0f dB", -40 + s.send1 * 40);
    knob("Plate", &s.send1, buf, 13.0F, IM_COL32(64, 140, 230, 255));
    if (!compact) {
        ImGui::SameLine(0, 0);
        std::snprintf(buf, sizeof buf, "%.0f dB", -40 + s.send2 * 40);
        knob("Delay", &s.send2, buf, 13.0F, IM_COL32(64, 140, 230, 255));
    }
    y += 64;
    // pan
    ImGui::SetCursorScreenPos(ImVec2(p.x + (w - 64) * 0.5F, y));
    std::snprintf(buf, sizeof buf, s.pan < 0.49F ? "L%.0f" : s.pan > 0.51F ? "R%.0f" : "C", std::fabs(s.pan - 0.5F) * 200);
    knob("Pan", &s.pan, buf, 15.0F, s.color, true);
    y += 70;
    // fader + meter
    const float fh = h - (y - p.y) - 58;
    ImGui::SetCursorScreenPos(ImVec2(p.x + w * 0.5F - 28, y));
    fader("fader", &s.gain, ImVec2(30, fh), s.color);
    meter(dl, ImVec2(p.x + w * 0.5F + 8, y + 6), ImVec2(p.x + w * 0.5F + 20, y + fh - 6), s.lv, s.rv);
    y += fh + 4;
    char db[16];
    std::snprintf(db, sizeof db, "%+.1f", (s.gain - 0.75F) * 40);
    text_centered(g_light, 15.0F, ImVec2(p.x + w * 0.5F, y + 8), T.text, db);
    y += 22;
    // M S R A pills
    const float pw = compact ? 18.0F : 22.0F, gap = 4.0F;
    const float total = pw * 4 + gap * 3;
    ImGui::SetCursorScreenPos(ImVec2(p.x + (w - total) * 0.5F, y));
    ImGui::PushID(idx);
    pill("M", &s.m, T.mute, ImVec2(pw, 18));
    ImGui::SameLine(0, gap);
    pill("S", &s.s, T.solo, ImVec2(pw, 18));
    ImGui::SameLine(0, gap);
    pill("R", &s.r, T.rec, ImVec2(pw, 18));
    ImGui::SameLine(0, gap);
    pill("A", &s.a, IM_COL32(110, 210, 140, 255), ImVec2(pw, 18));
    ImGui::PopID();
}

void scene_mixer_new(ImVec2 size, bool show_menu) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(T.bg0));
    ImGui::Begin("MixerNew", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
    panel_header("Mixer", ICON_SLIDERS, show_menu);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float h = ImGui::GetContentRegionAvail().y - 4;
    // Responsive: strip width follows the space; below 96 px a strip goes compact.
    const int n = static_cast<int>(g_strips.size());
    float w = std::clamp((avail - (n - 1) * 8.0F) / n, 76.0F, 132.0F);
    const bool compact = w < 108.0F;
    ImGui::BeginChild("strips", ImVec2(0, h), 0, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_HorizontalScrollbar);
    for (int i = 0; i < n; ++i) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::PushID(i);
        strip_new(g_strips[static_cast<size_t>(i)], i, w, h - 16, compact);
        ImGui::PopID();
        ImGui::SetCursorScreenPos(ImVec2(p.x + w + 8, p.y));
    }
    ImGui::Dummy(ImVec2(1, 1));
    ImGui::EndChild();
    ImGui::End();
    ImGui::PopStyleColor();
}

// Synth: today's generic device panel (knob rows + text buttons + on-screen keys).
float g_par[32] = {0.3F, 0.5F, 0.5F, 0.4F, 0.58F, 0.8F, 0.0F, 0.24F, 0.3F, 0.1F, 0.74F, 0.55F, 0.5F, 0.66F,
                   0.25F, 0.52F, 0.35F, 0.0F, 0.35F, 0.6F, 0.45F, 0.0F, 0.0F, 0.45F, 0.25F, 0.0F, 0.14F};
void simple_knob(const char* label, float* v) {
    ImGui::BeginGroup();
    ImGui::PushID(label);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("k", ImVec2(44, 44));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + 22, p.y + 22);
    dl->AddCircleFilled(c, 18, IM_COL32(40, 42, 48, 255));
    dl->PathArcTo(c, 18, IM_PI * 0.75F, IM_PI * 0.75F + IM_PI * 1.5F * *v);
    dl->PathStroke(IM_COL32(224, 160, 48, 255), 3.0F);
    const float a = IM_PI * 0.75F + IM_PI * 1.5F * *v;
    dl->AddLine(c, ImVec2(c.x + std::cos(a) * 14, c.y + std::sin(a) * 14), IM_COL32(230, 230, 230, 255), 2);
    ImGui::TextUnformatted(label);
    ImGui::TextColored(ImVec4(0.88F, 0.63F, 0.19F, 1), "%.0f %%", *v * 100);
    ImGui::PopID();
    ImGui::EndGroup();
}
void scene_synth_flat(ImVec2 size) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("Device Rack", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove);
    static int track = 0;
    ImGui::SetNextItemWidth(140);
    ImGui::Combo("##t", &track, "Acid Bass\0");
    ImGui::SameLine();
    ImGui::RadioButton("Inst", true);
    for (const char* fx : {"FX 1", "FX 2", "FX 3", "FX 4"}) {
        ImGui::SameLine();
        ImGui::RadioButton(fx, false);
    }
    ImGui::SameLine();
    ImGui::Button("Scan Plugins");
    ImGui::SameLine();
    ImGui::Button("Float");
    ImGui::TextColored(ImVec4(0.88F, 0.63F, 0.19F, 1), "Acid Bass");
    ImGui::SameLine();
    ImGui::TextDisabled("- Instrument Slot");
    ImGui::SameLine();
    static int dev = 0, pre = 0;
    ImGui::SetNextItemWidth(200);
    ImGui::Combo("##d", &dev, "Baccan Multi-Wave Synth\0");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160);
    ImGui::Combo("##p", &pre, "Presets...\0");
    ImGui::BeginChild("params", ImVec2(0, -70), ImGuiChildFlags_Borders);
    const char* sections[] = {"OSC 1", "OSC 2", "FILTER", "AMP ENV", "FILTER ENV", "LFO", "OUTPUT"};
    const char* names[][4] = {{"Osc1 Wave", "Osc1 Octave", "Osc1 Fine", nullptr}, {"Osc2 Wave", "Osc2 Octave", "Osc2 Fine", "Osc Mix"},
                              {"Cutoff", "Resonance", "Env Amount", "Key Track"}, {"Attack", "Decay", "Sustain", "Release"},
                              {"F Attack", "F Decay", "F Sustain", "F Release"}, {"LFO Rate", "LFO Depth", "LFO Target", nullptr},
                              {"Glide", "Unison", "Volume", nullptr}};
    int k = 0;
    for (int s = 0; s < 7; ++s) {
        ImGui::SeparatorText(sections[s]);
        for (int j = 0; j < 4 && names[s][j]; ++j) {
            if (j) {
                ImGui::SameLine();
            }
            simple_knob(names[s][j], &g_par[k++ % 27]);
        }
    }
    ImGui::EndChild();
    ImGui::Text("Live MIDI Target: Acid Bass");
    ImGui::SameLine();
    ImGui::SmallButton("Oct -");
    ImGui::SameLine();
    ImGui::Text("C4 (keys Z..M / Q..I)");
    ImGui::SameLine();
    ImGui::SmallButton("Oct +");
    ImGui::SameLine();
    ImGui::SmallButton("Panic");
    for (const char* n : {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B", "C+"}) {
        ImGui::Button(n, ImVec2(30, 0));
        ImGui::SameLine();
    }
    ImGui::End();
}

// Synth: a designed editor. Header (identity, preset browser, A/B, bypass), section cards that
// reflow with the width, curves that show what the knobs do.
void env_graph(ImDrawList* dl, ImVec2 a, ImVec2 b, const float* adsr, ImU32 col) {
    dl->AddRectFilled(a, b, T.bg0, 6.0F);
    const float w = b.x - a.x, h = b.y - a.y;
    const float at = adsr[0] * 0.25F, dc = adsr[1] * 0.25F, rl = adsr[3] * 0.25F, su = adsr[2];
    ImVec2 pts[5] = {ImVec2(a.x + 4, b.y - 4), ImVec2(a.x + 4 + w * at, a.y + 6),
                     ImVec2(a.x + 4 + w * (at + dc), a.y + 6 + (h - 12) * (1 - su)),
                     ImVec2(a.x + w * (0.98F - rl), a.y + 6 + (h - 12) * (1 - su)), ImVec2(a.x + w * 0.98F, b.y - 4)};
    // area fill under the curve (convex pieces)
    for (int i = 0; i < 4; ++i) {
        dl->AddQuadFilled(pts[i], pts[i + 1], ImVec2(pts[i + 1].x, b.y - 4), ImVec2(pts[i].x, b.y - 4), with_alpha(col, 0.12F));
    }
    dl->AddPolyline(pts, 5, col, 2.0F);
    for (const ImVec2& q : pts) {
        dl->AddCircleFilled(q, 3.0F, T.text);
    }
}
void filter_graph(ImDrawList* dl, ImVec2 a, ImVec2 b, float cutoff, float res, ImU32 col) {
    dl->AddRectFilled(a, b, T.bg0, 6.0F);
    ImVec2 pts[64];
    const float w = b.x - a.x, h = b.y - a.y;
    const float fc = 0.15F + cutoff * 0.75F;
    for (int i = 0; i < 64; ++i) {
        const float x = static_cast<float>(i) / 63.0F;
        const float d = (x - fc) * 9.0F;
        float g = d < 0 ? 0.0F : -d * d * 0.35F; // 24 dB-ish slope
        g += res * 0.9F * std::exp(-d * d * 3.0F); // resonance bump
        pts[i] = ImVec2(a.x + 4 + x * (w - 8), a.y + h * 0.45F - g * h * 0.3F);
        pts[i].y = std::clamp(pts[i].y, a.y + 4, b.y - 4);
    }
    for (int i = 0; i < 63; ++i) {
        dl->AddQuadFilled(pts[i], pts[i + 1], ImVec2(pts[i + 1].x, b.y - 4), ImVec2(pts[i].x, b.y - 4), with_alpha(col, 0.10F));
    }
    dl->AddPolyline(pts, 64, col, 2.0F);
}
struct Section {
    const char* title;
    const char* labels[4];
    const char* values[4];
    int params[4];
    int graph; // 0 none, 1 env, 2 filter, 3 wave
    ImU32 col;
};
void wave_graph(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col) {
    dl->AddRectFilled(a, b, T.bg0, 6.0F);
    ImVec2 pts[48];
    for (int i = 0; i < 48; ++i) {
        const float x = static_cast<float>(i) / 47.0F;
        const float saw = 1.0F - 2.0F * std::fmod(x * 2.0F, 1.0F);
        pts[i] = ImVec2(a.x + 6 + x * (b.x - a.x - 12), (a.y + b.y) * 0.5F - saw * (b.y - a.y) * 0.32F);
    }
    dl->AddPolyline(pts, 48, col, 2.0F);
}
void scene_synth_new(ImVec2 size) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(T.bg0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 12));
    ImGui::Begin("SynthNew", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float W = ImGui::GetContentRegionAvail().x;
    const bool narrow = W < 640.0F;
    // ---- header bar: identity | preset browser | A/B, random, power, menu
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddRectFilledMultiColor(ImVec2(p.x - 16, p.y - 12), ImVec2(p.x + W + 16, p.y + 44), IM_COL32(30, 26, 20, 255),
                                    IM_COL32(20, 21, 26, 255), IM_COL32(20, 21, 26, 255), IM_COL32(30, 26, 20, 255));
        dl->AddLine(ImVec2(p.x - 16, p.y + 44), ImVec2(p.x + W + 16, p.y + 44), T.line);
        text_at(g_semi, 19.0F, ImVec2(p.x, p.y + 2), T.text, "Multi-Wave");
        if (!narrow) {
            text_at(g_ui, 12.0F, ImVec2(p.x + 2, p.y + 25), T.dim, "BACCAN  \xc2\xb7  Acid Bass");
        }
        // preset browser, centred
        const float pw = narrow ? 200.0F : 280.0F;
        const float px = narrow ? p.x + 120 : p.x + (W - pw) * 0.5F;
        dl->AddRectFilled(ImVec2(px, p.y + 4), ImVec2(px + pw, p.y + 34), T.bg0, 8.0F);
        dl->AddRect(ImVec2(px, p.y + 4), ImVec2(px + pw, p.y + 34), T.line, 8.0F);
        ImGui::SetCursorScreenPos(ImVec2(px + 2, p.y + 6));
        icon_button("prev", ICON_LEFT, "Previous preset", 0, 26);
        text_centered(g_semi, 14.0F, ImVec2(px + pw * 0.5F, p.y + 14), T.text, "Squelch Acid 303");
        text_centered(g_ui, 10.5F, ImVec2(px + pw * 0.5F, p.y + 27), T.dim, "Bass  \xc2\xb7  Factory");
        ImGui::SetCursorScreenPos(ImVec2(px + pw - 28, p.y + 6));
        icon_button("next", ICON_RIGHT, "Next preset", 0, 26);
        // right cluster
        ImGui::SetCursorScreenPos(ImVec2(p.x + W - (narrow ? 62 : 150), p.y + 5));
        if (!narrow) {
            static int ab = 0;
            const char* abi[] = {"A", "B"};
            segmented("ab", abi, 2, &ab, 52);
            ImGui::SetCursorScreenPos(ImVec2(p.x + W - 92, p.y + 5));
            icon_button("rnd", ICON_RANDOM, "Randomise (undoable)", 0, 26);
            ImGui::SameLine(0, 2);
        }
        icon_button("pwr", ICON_POWER, "Bypass", IM_COL32(110, 210, 140, 255), 26, true);
        ImGui::SameLine(0, 2);
        icon_button("more", ICON_ELLIPSIS, "Copy, paste, save preset, MIDI learn", 0, 26);
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + 58));
    }
    // ---- section cards, reflowing
    static const Section secs[] = {
        {"OSCILLATOR 1", {"Wave", "Octave", "Fine", nullptr}, {"Saw", "+0 oct", "+0 ct", nullptr}, {0, 1, 2, -1}, 3, IM_COL32(240, 168, 48, 255)},
        {"OSCILLATOR 2", {"Wave", "Octave", "Fine", "Mix"}, {"Square", "-1 oct", "+7 ct", "35 %"}, {3, 4, 5, 6}, 3, IM_COL32(240, 168, 48, 255)},
        {"FILTER", {"Cutoff", "Reso", "Env", "Key"}, {"535 Hz", "58 %", "+60 %", "50 %"}, {7, 8, 9, 10}, 2, IM_COL32(80, 190, 230, 255)},
        {"AMP ENVELOPE", {"Attack", "Decay", "Sustain", "Release"}, {"2 ms", "180 ms", "40 %", "120 ms"}, {11, 12, 13, 14}, 1, IM_COL32(110, 210, 140, 255)},
        {"FILTER ENVELOPE", {"Attack", "Decay", "Sustain", "Release"}, {"1 ms", "240 ms", "0 %", "90 ms"}, {15, 16, 17, 18}, 1, IM_COL32(80, 190, 230, 255)},
        {"LFO", {"Rate", "Depth", "Target", nullptr}, {"1/8", "20 %", "Cutoff", nullptr}, {19, 20, 21, -1}, 0, IM_COL32(190, 130, 240, 255)},
    };
    const int nsec = 6;
    const float gap = 12.0F;
    const int cols = std::max(1, std::min(3, static_cast<int>((W + gap) / (300.0F + gap))));
    const float cw = (W - gap * (cols - 1)) / cols;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float ch = 196.0F;
    const float knob_r = cw > 330 ? 22.0F : 19.0F;
    for (int i = 0; i < nsec; ++i) {
        const Section& s = secs[i];
        const int r = i / cols, c = i % cols;
        const ImVec2 a(origin.x + c * (cw + gap), origin.y + r * (ch + gap));
        const ImVec2 b(a.x + cw, a.y + ch);
        card(dl, a, b, 10.0F);
        dl->AddCircleFilled(ImVec2(a.x + 16, a.y + 17), 3.5F, s.col);
        text_at(g_semi, 11.5F, ImVec2(a.x + 26, a.y + 9), T.dim, s.title);
        // the graph shows what the section does
        const ImVec2 ga(a.x + 12, a.y + 32), gb(b.x - 12, a.y + 32 + 64);
        if (s.graph == 1) {
            float adsr[4] = {g_par[s.params[0]], g_par[s.params[1]], g_par[s.params[2]], g_par[s.params[3]]};
            env_graph(dl, ga, gb, adsr, s.col);
        } else if (s.graph == 2) {
            filter_graph(dl, ga, gb, g_par[7], g_par[8], s.col);
        } else if (s.graph == 3) {
            wave_graph(dl, ga, gb, s.col);
        } else {
            dl->AddRectFilled(ga, gb, T.bg0, 6.0F);
            ImVec2 pts[48];
            for (int k = 0; k < 48; ++k) {
                const float x = k / 47.0F;
                pts[k] = ImVec2(ga.x + 6 + x * (gb.x - ga.x - 12), (ga.y + gb.y) * 0.5F - std::sin(x * 6.283F * 2) * 18.0F);
            }
            dl->AddPolyline(pts, 48, s.col, 2.0F);
        }
        int nk = 0;
        while (nk < 4 && s.labels[nk]) {
            ++nk;
        }
        const float kw = std::max(knob_r * 2.0F + 8.0F, 64.0F);
        const float span = (cw - 24) / nk;
        for (int k = 0; k < nk; ++k) {
            ImGui::SetCursorScreenPos(ImVec2(a.x + 12 + span * k + (span - kw) * 0.5F, a.y + 104));
            ImGui::PushID(i * 8 + k);
            knob(s.labels[k], &g_par[s.params[k]], s.values[k], knob_r, s.col);
            ImGui::PopID();
        }
    }
    const int rows = (nsec + cols - 1) / cols;
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + rows * (ch + gap)));
    // ---- keyboard strip: a drawn keyboard instead of 13 text buttons
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float kh = 44.0F;
        const int white = std::max(14, static_cast<int>(W / 22.0F));
        const float ww = W / white;
        for (int k = 0; k < white; ++k) {
            const ImVec2 a(p.x + k * ww, p.y), b(a.x + ww - 1, p.y + kh);
            dl->AddRectFilled(a, b, k == 9 ? T.accent : IM_COL32(214, 216, 222, 255), 3.0F, ImDrawFlags_RoundCornersBottom);
        }
        for (int k = 0; k < white - 1; ++k) {
            const int n = k % 7;
            if (n == 2 || n == 6) {
                continue;
            }
            const float x = p.x + (k + 1) * ww - ww * 0.3F;
            dl->AddRectFilled(ImVec2(x, p.y), ImVec2(x + ww * 0.6F, p.y + kh * 0.6F), IM_COL32(24, 25, 30, 255), 2.0F,
                              ImDrawFlags_RoundCornersBottom);
        }
        text_at(g_ui, 11.0F, ImVec2(p.x + 2, p.y + kh + 4), T.faint, "C3");
        text_at(g_ui, 11.0F, ImVec2(p.x + W - 160, p.y + kh + 4), T.faint, "Computer keys Z\xe2\x80\xa6M  \xc2\xb7  Oct \xe2\x80\x93/+");
    }
    ImGui::Dummy(ImVec2(W, 64));
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void apply_style_new() {
    ImGuiStyle& st = ImGui::GetStyle();
    ImGui::StyleColorsDark(&st);
    st.WindowRounding = 0;
    st.FrameRounding = 6;
    st.PopupRounding = 8;
    st.GrabRounding = 6;
    st.ItemSpacing = ImVec2(8, 6);
    st.FramePadding = ImVec2(10, 5);
    st.WindowBorderSize = 0;
    st.PopupBorderSize = 1;
    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(T.text);
    c[ImGuiCol_TextDisabled] = ImGui::ColorConvertU32ToFloat4(T.dim);
    c[ImGuiCol_WindowBg] = ImGui::ColorConvertU32ToFloat4(T.bg0);
    c[ImGuiCol_PopupBg] = ImGui::ColorConvertU32ToFloat4(T.bg2);
    c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.08F);
    c[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.07F);
    c[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.07F);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.12F);
}

void apply_style_flat() { // the app's theme.cpp values
    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsDark(&style);
    style.WindowPadding = ImVec2(8, 8);
    style.FramePadding = ImVec2(8, 4);
    style.ItemSpacing = ImVec2(8, 6);
    style.FrameRounding = 3;
    style.ChildRounding = 3;
    auto rgb = [](int r, int g, int b) { return ImVec4(r / 255.0F, g / 255.0F, b / 255.0F, 1.0F); };
    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = rgb(232, 234, 238);
    c[ImGuiCol_WindowBg] = rgb(20, 21, 25);
    c[ImGuiCol_ChildBg] = rgb(14, 15, 18);
    c[ImGuiCol_FrameBg] = rgb(30, 32, 37);
    c[ImGuiCol_Button] = rgb(44, 47, 54);
    c[ImGuiCol_ButtonHovered] = rgb(62, 66, 76);
    c[ImGuiCol_SliderGrab] = rgb(224, 160, 48);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = rgb(14, 15, 18);
}

double thread_ms() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        std::fprintf(stderr, "usage: proto SCENE W H OUT.ppm [frames]\n");
        return 2;
    }
    const std::string scene = argv[1];
    const int W = std::atoi(argv[2]), H = std::atoi(argv[3]);
    const int frames = argc > 5 ? std::atoi(argv[5]) : 400;
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window* win = SDL_CreateWindow("proto", W, H, SDL_WINDOW_OPENGL);
    SDL_GLContext gl = SDL_GL_CreateContext(win);
    SDL_GL_MakeCurrent(win, gl);
    SDL_GL_SetSwapInterval(0);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui_ImplSDL3_InitForOpenGL(win, gl);
    ImGui_ImplOpenGL3_Init("#version 330");

    const bool is_new = scene.find("new") != std::string::npos || scene.find("menu") != std::string::npos;
    ImFontConfig fa;
    fa.MergeMode = true;
    fa.GlyphOffset = ImVec2(0, 1);
    const char* fa_path = "/usr/share/fonts/truetype/font-awesome/fontawesome-webfont.ttf";
    if (is_new) {
        g_ui = io.Fonts->AddFontFromFileTTF("/usr/share/fonts/truetype/lato/Lato-Regular.ttf", 14.0F);
        io.Fonts->AddFontFromFileTTF(fa_path, 14.0F, &fa);
        g_semi = io.Fonts->AddFontFromFileTTF("/usr/share/fonts/truetype/lato/Lato-Semibold.ttf", 14.0F);
        io.Fonts->AddFontFromFileTTF(fa_path, 14.0F, &fa);
        g_light = io.Fonts->AddFontFromFileTTF("/usr/share/fonts/truetype/lato/Lato-Light.ttf", 14.0F);
        io.FontDefault = g_ui;
        apply_style_new();
    } else {
        g_ui = io.Fonts->AddFontFromFileTTF("/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", 15.0F);
        apply_style_flat();
    }

    std::vector<double> cpu;
    std::vector<double> wall;
    int moving_frames = 0;
    for (int f = 0; f < frames; ++f) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL3_ProcessEvent(&e);
        }
        // hover something in the second half, to exercise the hover animations
        const float t = static_cast<float>(f) / static_cast<float>(frames);
        io.AddMousePosEvent(scene.find("mixer") != std::string::npos ? 90.0F + t * W * 0.6F : 120.0F + t * W * 0.5F,
                            scene.find("mixer") != std::string::npos ? 260.0F : 200.0F);
        const double c0 = thread_ms();
        const Uint64 w0 = SDL_GetTicksNS();
        g_animating = false;
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        const ImVec2 sz(static_cast<float>(W), static_cast<float>(H));
        if (scene == "mixer_flat") {
            scene_mixer_flat(sz);
        } else if (scene == "mixer_new") {
            scene_mixer_new(sz, false);
        } else if (scene == "mixer_menu") {
            scene_mixer_new(sz, f > frames - 5);
        } else if (scene == "synth_flat") {
            scene_synth_flat(sz);
        } else {
            scene_synth_new(sz);
        }
        ImGui::Render();
        glViewport(0, 0, W, H);
        glClearColor(0.05F, 0.05F, 0.06F, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glFinish(); // GPU included in the wall time
        const double c1 = thread_ms();
        const Uint64 w1 = SDL_GetTicksNS();
        if (f >= 50) {
            cpu.push_back(c1 - c0);
            wall.push_back(static_cast<double>(w1 - w0) / 1e6);
        }
        moving_frames += g_animating ? 1 : 0;
        if (f == frames - 1) {
            std::vector<unsigned char> px(static_cast<size_t>(W) * H * 3);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, W, H, GL_RGB, GL_UNSIGNED_BYTE, px.data());
            FILE* out = std::fopen(argv[4], "wb");
            std::fprintf(out, "P6\n%d %d\n255\n", W, H);
            for (int y = H - 1; y >= 0; --y) {
                std::fwrite(px.data() + static_cast<size_t>(y) * W * 3, 1, static_cast<size_t>(W) * 3, out);
            }
            std::fclose(out);
        }
        SDL_GL_SwapWindow(win);
    }
    std::sort(cpu.begin(), cpu.end());
    std::sort(wall.begin(), wall.end());
    const ImDrawData* dd = ImGui::GetDrawData();
    std::printf("%s %dx%d  cpu/frame median %.3f ms p95 %.3f ms | wall incl. glFinish median %.3f ms | vertices %d, indices %d, cmd lists %d | frames animating %d/%d\n",
                scene.c_str(), W, H, cpu[cpu.size() / 2], cpu[cpu.size() * 95 / 100], wall[wall.size() / 2], dd->TotalVtxCount,
                dd->TotalIdxCount, dd->CmdListsCount, moving_frames, frames);
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DestroyContext(gl);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}

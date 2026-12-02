#include "ui/kit.hpp"

#include "ui/fonts.hpp"
#include "ui/icons.hpp"
#include "ui/theme.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>

namespace baccan::ui::kit {

namespace {

constexpr const char* kEllipsis = "\xe2\x80\xa6"; // …

/// Length in bytes of the UTF-8 character starting with `lead`.
std::size_t utf8_len(unsigned char lead) noexcept {
    if (lead < 0x80U) {
        return 1;
    }
    if ((lead >> 5U) == 0x6U) {
        return 2;
    }
    if ((lead >> 4U) == 0xEU) {
        return 3;
    }
    return 4;
}

} // namespace

float scale() noexcept {
    const ImGuiStyle& style = ImGui::GetStyle();
    return style.FontScaleDpi * style.FontScaleMain;
}

void same_line_or_wrap(float next_width, float spacing) {
    const float gap = spacing >= 0.0F ? spacing : ImGui::GetStyle().ItemSpacing.x;
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    // Where the next item would start on the current line, and where the line ends.
    const float x = window->DC.CursorPosPrevLine.x + gap;
    const float limit = window->WorkRect.Max.x;
    if (x + next_width <= limit + 0.5F) {
        ImGui::SameLine(0.0F, gap);
    }
}

float button_width(const char* label) noexcept {
    return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0F;
}

float icon_button_width() noexcept {
    return ImGui::GetFrameHeight();
}

std::string elide(std::string_view text, float max_width) {
    const std::string full(text);
    if (ImGui::CalcTextSize(full.c_str()).x <= max_width) {
        return full;
    }
    const float ellipsis_w = ImGui::CalcTextSize(kEllipsis).x;
    std::string out;
    float width = 0.0F;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t n = std::min(utf8_len(static_cast<unsigned char>(text[i])), text.size() - i);
        const std::string ch(text.substr(i, n));
        const float w = ImGui::CalcTextSize(ch.c_str()).x;
        if (width + w + ellipsis_w > max_width) {
            break;
        }
        out += ch;
        width += w;
        i += n;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out + kEllipsis;
}

void text_fit(std::string_view text, float max_width, ImU32 color) {
    const float room = max_width > 0.0F ? std::min(max_width, ImGui::GetContentRegionAvail().x)
                                        : ImGui::GetContentRegionAvail().x;
    const std::string shown = elide(text, std::max(0.0F, room));
    if (color != 0) {
        ImGui::PushStyleColor(ImGuiCol_Text, color);
    }
    ImGui::TextUnformatted(shown.c_str());
    if (color != 0) {
        ImGui::PopStyleColor();
    }
    if (shown.size() != text.size() && ImGui::IsItemHovered()) {
        const std::string full(text);
        ImGui::SetTooltip("%s", full.c_str());
    }
}

float readout_width(const char* text, const char* widest) noexcept {
    return std::max(ImGui::CalcTextSize(text).x, ImGui::CalcTextSize(widest).x);
}

void readout(const char* text, const char* widest, ImU32 color) {
    const float slot = std::min(readout_width(text, widest), std::max(0.0F, ImGui::GetContentRegionAvail().x));
    ImGui::BeginGroup();
    text_fit(text, 0.0F, color);
    if (const float used = ImGui::GetItemRectSize().x; used < slot) {
        ImGui::SameLine(0.0F, 0.0F);
        ImGui::Dummy(ImVec2(slot - used, 0.0F));
    }
    ImGui::EndGroup();
}

void caption(const char* text) {
    std::string upper(text);
    for (char& c : upper) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    const fonts::Scoped font(fonts::strong(), fonts::kCaption);
    text_fit(upper, 0.0F, tokens().text_dim);
}

void title(const char* text) {
    const fonts::Scoped font(fonts::strong(), fonts::kTitle);
    text_fit(text, 0.0F, tokens().text);
}

bool icon_button(const char* id, const char* icon, const char* tooltip, bool active, ImU32 active_color) {
    const Tokens t = live_tokens();
    const float size = icon_button_width();
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##icon", ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 on = active_color != 0 ? active_color : t.accent;
    const float rounding = ImGui::GetStyle().FrameRounding;
    if (active) {
        dl->AddRectFilled(p0, ImVec2(p0.x + size, p0.y + size), held ? t.accent_lo : with_alpha(on, hovered ? 0.95F : 0.85F),
                          rounding);
    } else if (hovered || held) {
        dl->AddRectFilled(p0, ImVec2(p0.x + size, p0.y + size), held ? t.raised_hi : t.raised, rounding);
    }
    const ImVec2 glyph = ImGui::CalcTextSize(icon);
    const ImU32 color = active ? text_on(on) : (hovered ? t.text : t.text_dim);
    dl->AddText(ImVec2(std::floor(p0.x + (size - glyph.x) * 0.5F), std::floor(p0.y + (size - glyph.y) * 0.5F)),
                color, icon);
    if (tooltip != nullptr && tooltip[0] != '\0') {
        ImGui::SetItemTooltip("%s", tooltip);
    }
    ImGui::PopID();
    return clicked;
}

bool button(const char* label, float width) {
    const float natural = button_width(label);
    const float room = ImGui::GetContentRegionAvail().x;
    const float w = std::max(ImGui::GetFrameHeight(), std::min(width > 0.0F ? width : natural, room));
    if (w + 0.5F >= natural) {
        return ImGui::Button(label, ImVec2(width > 0.0F ? w : 0.0F, 0.0F));
    }
    // Too narrow: elide the visible part of the label, keep its ID.
    const char* id_end = ImGui::FindRenderedTextEnd(label);
    const std::string shown =
        elide(std::string_view(label, static_cast<std::size_t>(id_end - label)), w - ImGui::GetStyle().FramePadding.x * 2.0F);
    ImGui::PushID(label);
    const bool clicked = ImGui::Button((shown + "##b").c_str(), ImVec2(w, 0.0F));
    ImGui::PopID();
    ImGui::SetItemTooltip("%.*s", static_cast<int>(id_end - label), label);
    return clicked;
}

bool toggle_pill(const char* label, bool on, ImU32 on_color, float width) {
    const Tokens t = live_tokens();
    const ImU32 fill = on_color != 0 ? on_color : t.accent;
    const float natural = button_width(label);
    const float w = std::min(width > 0.0F ? width : natural, std::max(ImGui::GetFrameHeight(), ImGui::GetContentRegionAvail().x));
    const float h = ImGui::GetFrameHeight();
    ImGui::PushID(label);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##pill", ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + h);
    const float rounding = h * 0.5F;
    if (on) {
        dl->AddRectFilled(p0, p1, hovered ? mix(fill, t.text, 0.12F) : fill, rounding);
    } else {
        dl->AddRectFilled(p0, p1, hovered ? t.raised_hi : t.raised, rounding);
    }
    const char* end = ImGui::FindRenderedTextEnd(label);
    const std::string text = elide(std::string_view(label, static_cast<std::size_t>(end - label)),
                                   w - ImGui::GetStyle().FramePadding.x);
    const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
    dl->AddText(ImVec2(std::floor(p0.x + (w - ts.x) * 0.5F), std::floor(p0.y + (h - ts.y) * 0.5F)),
                on ? text_on(fill) : t.text_dim, text.c_str());
    ImGui::PopID();
    return clicked;
}

void pill(const char* text, ImU32 color) {
    const Tokens t = live_tokens();
    const fonts::Scoped font(fonts::strong(), fonts::kCaption);
    const float pad = 6.0F * scale();
    const float dot = 6.0F * scale();
    const float room = ImGui::GetContentRegionAvail().x;
    const std::string shown = elide(text, std::max(0.0F, room - pad * 3.0F - dot));
    const ImVec2 ts = ImGui::CalcTextSize(shown.c_str());
    const float h = ts.y + 4.0F * scale();
    const ImVec2 size(pad * 3.0F + dot + ts.x, h);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + h), with_alpha(color, 0.16F), h * 0.5F);
    dl->AddCircleFilled(ImVec2(p0.x + pad + dot * 0.5F, p0.y + h * 0.5F), dot * 0.5F, color);
    dl->AddText(ImVec2(p0.x + pad * 2.0F + dot, p0.y + 2.0F * scale()), t.text, shown.c_str());
    if (shown.size() != std::string_view(text).size() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", text);
    }
}

bool segmented(const char* id, int* index, std::span<const Choice> choices, float width) {
    if (choices.empty()) {
        return false;
    }
    const Tokens t = live_tokens();
    const ImGuiStyle& style = ImGui::GetStyle();
    const float room = width > 0.0F ? std::min(width, ImGui::GetContentRegionAvail().x)
                                    : ImGui::GetContentRegionAvail().x;
    float natural = 0.0F;
    for (const Choice& c : choices) {
        natural += ImGui::CalcTextSize(c.label).x + style.FramePadding.x * 2.0F;
    }
    const int count = static_cast<int>(choices.size());
    const int current = std::clamp(*index, 0, count - 1);
    bool changed = false;
    ImGui::PushID(id);
    if (natural > room + 0.5F) {
        // Does not fit as a row: the same choices as a drop-down.
        ImGui::SetNextItemWidth(std::max(ImGui::GetFrameHeight() * 2.0F, room));
        if (ImGui::BeginCombo("##seg", choices[static_cast<std::size_t>(current)].label)) {
            for (int i = 0; i < count; ++i) {
                if (ImGui::Selectable(choices[static_cast<std::size_t>(i)].label, i == current)) {
                    changed = i != *index;
                    *index = i;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopID();
        return changed;
    }
    const float h = ImGui::GetFrameHeight();
    const float extra = width > 0.0F ? (room - natural) / static_cast<float>(count) : 0.0F;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float total = width > 0.0F ? room : natural;
    dl->AddRectFilled(origin, ImVec2(origin.x + total, origin.y + h), t.frame, style.FrameRounding);
    float x = origin.x;
    for (int i = 0; i < count; ++i) {
        const Choice& c = choices[static_cast<std::size_t>(i)];
        const float w = ImGui::CalcTextSize(c.label).x + style.FramePadding.x * 2.0F + extra;
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##s", ImVec2(w, h))) {
            changed = i != *index;
            *index = i;
        }
        const bool hovered = ImGui::IsItemHovered();
        if (c.tooltip != nullptr) {
            ImGui::SetItemTooltip("%s", c.tooltip);
        }
        ImGui::PopID();
        const bool selected = i == current;
        if (selected) {
            dl->AddRectFilled(ImVec2(x + 1.0F, origin.y + 1.0F), ImVec2(x + w - 1.0F, origin.y + h - 1.0F), t.accent,
                              style.FrameRounding);
        } else if (hovered) {
            dl->AddRectFilled(ImVec2(x + 1.0F, origin.y + 1.0F), ImVec2(x + w - 1.0F, origin.y + h - 1.0F), t.raised,
                              style.FrameRounding);
        }
        const ImVec2 ts = ImGui::CalcTextSize(c.label);
        dl->AddText(ImVec2(std::floor(x + (w - ts.x) * 0.5F), std::floor(origin.y + (h - ts.y) * 0.5F)),
                    selected ? text_on(t.accent) : (hovered ? t.text : t.text_dim), c.label);
        x += w;
    }
    // Leave the cursor after the whole control, as one item.
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(total, h));
    ImGui::PopID();
    return changed;
}

bool adaptive_tabs(const char* id, int* index, std::span<const Choice> choices) {
    if (choices.empty()) {
        return false;
    }
    const Tokens t = live_tokens();
    const ImGuiStyle& style = ImGui::GetStyle();
    const float room = ImGui::GetContentRegionAvail().x;
    const int count = static_cast<int>(choices.size());
    const int current = std::clamp(*index, 0, count - 1);
    const float pad = style.FramePadding.x;

    float labels_w = 0.0F;
    bool have_icons = true;
    for (const Choice& c : choices) {
        const float icon_w = c.icon != nullptr ? ImGui::CalcTextSize(c.icon).x + pad * 0.5F : 0.0F;
        labels_w += ImGui::CalcTextSize(c.label).x + icon_w + pad * 2.0F;
        have_icons = have_icons && c.icon != nullptr;
    }
    const float icons_w = static_cast<float>(count) * ImGui::GetFrameHeight();
    enum class Mode { Labels, Icons, Menu };
    const Mode mode = labels_w <= room + 0.5F               ? Mode::Labels
                      : (have_icons && icons_w <= room + 0.5F) ? Mode::Icons
                                                            : Mode::Menu;
    bool changed = false;
    ImGui::PushID(id);
    if (mode == Mode::Menu) {
        const Choice& sel = choices[static_cast<std::size_t>(current)];
        std::string preview = sel.icon != nullptr ? std::string(sel.icon) + "  " + sel.label : std::string(sel.label);
        ImGui::SetNextItemWidth(std::max(ImGui::GetFrameHeight() * 2.0F, room));
        if (ImGui::BeginCombo("##tabs", preview.c_str())) {
            for (int i = 0; i < count; ++i) {
                const Choice& c = choices[static_cast<std::size_t>(i)];
                const std::string item = c.icon != nullptr ? std::string(c.icon) + "  " + c.label : std::string(c.label);
                if (ImGui::Selectable(item.c_str(), i == current)) {
                    changed = i != *index;
                    *index = i;
                }
            }
            ImGui::EndCombo();
        }
    } else {
        const float h = ImGui::GetFrameHeight();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        float x = origin.x;
        for (int i = 0; i < count; ++i) {
            const Choice& c = choices[static_cast<std::size_t>(i)];
            const float icon_w = c.icon != nullptr ? ImGui::CalcTextSize(c.icon).x + pad * 0.5F : 0.0F;
            const float w = mode == Mode::Labels ? ImGui::CalcTextSize(c.label).x + icon_w + pad * 2.0F : h;
            ImGui::SetCursorScreenPos(ImVec2(x, origin.y));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##t", ImVec2(w, h))) {
                changed = i != *index;
                *index = i;
            }
            const bool hovered = ImGui::IsItemHovered();
            if (mode == Mode::Icons) {
                ImGui::SetItemTooltip("%s", c.tooltip != nullptr ? c.tooltip : c.label);
            } else if (c.tooltip != nullptr) {
                ImGui::SetItemTooltip("%s", c.tooltip);
            }
            ImGui::PopID();
            const bool selected = i == current;
            if (selected || hovered) {
                dl->AddRectFilled(ImVec2(x, origin.y), ImVec2(x + w, origin.y + h), selected ? t.raised : t.frame,
                                  style.FrameRounding);
            }
            if (selected) {
                dl->AddRectFilled(ImVec2(x + 3.0F, origin.y + h - 2.0F), ImVec2(x + w - 3.0F, origin.y + h), t.accent);
            }
            const ImU32 col = selected ? t.text : (hovered ? t.text : t.text_dim);
            float tx = x + pad;
            if (mode == Mode::Icons) {
                const ImVec2 is = ImGui::CalcTextSize(c.icon);
                dl->AddText(ImVec2(std::floor(x + (w - is.x) * 0.5F), std::floor(origin.y + (h - is.y) * 0.5F)), col, c.icon);
            } else {
                const float ty = std::floor(origin.y + (h - ImGui::GetTextLineHeight()) * 0.5F);
                if (c.icon != nullptr) {
                    dl->AddText(ImVec2(tx, ty), col, c.icon);
                    tx += icon_w;
                }
                dl->AddText(ImVec2(tx, ty), col, c.label);
            }
            x += w;
        }
        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(x - origin.x, h));
    }
    ImGui::PopID();
    return changed;
}

namespace {

/// The label of the snap step closest to `beats`.
const char* snap_label(double beats, std::span<const SnapStep> steps) {
    const SnapStep* best = steps.empty() ? nullptr : &steps.front();
    for (const SnapStep& st : steps) {
        if (std::fabs(st.beats - beats) < std::fabs(best->beats - beats)) {
            best = &st;
        }
    }
    return best != nullptr ? best->label : "";
}

} // namespace

float snap_control_width(std::span<const SnapStep> steps) {
    float widest = 0.0F;
    for (const SnapStep& st : steps) {
        widest = std::max(widest, ImGui::CalcTextSize(st.label).x);
    }
    const ImGuiStyle& style = ImGui::GetStyle();
    return icon_button_width() + style.ItemSpacing.x * 0.25F + widest + style.FramePadding.x * 2.0F +
           ImGui::GetFrameHeight();
}

bool snap_control(const char* id, double* step_beats, double* last_step, std::span<const SnapStep> steps) {
    bool changed = false;
    ImGui::PushID(id);
    const bool on = *step_beats > 0.0;
    if (on) {
        *last_step = *step_beats;
    }
    const char* current = snap_label(*last_step, steps);
    char tip[96];
    std::snprintf(tip, sizeof tip, on ? "Snap to the grid (%s): click to place freely" : "Snap is off: click to snap to %s",
                  current);
    if (icon_button("magnet", icons::kMagnet, tip, on)) {
        *step_beats = on ? 0.0 : *last_step;
        changed = true;
    }
    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 0.25F);
    float widest = 0.0F;
    for (const SnapStep& st : steps) {
        widest = std::max(widest, ImGui::CalcTextSize(st.label).x);
    }
    ImGui::SetNextItemWidth(widest + ImGui::GetStyle().FramePadding.x * 2.0F + ImGui::GetFrameHeight());
    if (ImGui::BeginCombo("##step", current)) {
        for (const SnapStep& st : steps) {
            if (ImGui::Selectable(st.label, on && std::fabs(st.beats - *step_beats) < 1e-6)) {
                *step_beats = st.beats;
                *last_step = st.beats;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Grid step%s", on ? "" : " (snap is off)");
    ImGui::PopID();
    return changed;
}

float zoom_buttons_width() {
    return 2.0F * icon_button_width() + ImGui::GetStyle().ItemSpacing.x * 0.25F;
}

bool zoom_buttons(const char* id, float* value, float min_value, float max_value, const char* what) {
    bool changed = false;
    ImGui::PushID(id);
    char tip[96];
    std::snprintf(tip, sizeof tip, "Zoom out (%s; Ctrl+wheel over the editor)", what);
    ImGui::BeginDisabled(*value <= min_value + 1e-3F);
    if (icon_button("out", icons::kZoomOut, tip)) {
        *value = std::clamp(*value / 1.25F, min_value, max_value);
        changed = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 0.25F);
    std::snprintf(tip, sizeof tip, "Zoom in (%s; Ctrl+wheel over the editor)", what);
    ImGui::BeginDisabled(*value >= max_value - 1e-3F);
    if (icon_button("in", icons::kZoomIn, tip)) {
        *value = std::clamp(*value * 1.25F, min_value, max_value);
        changed = true;
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return changed;
}

bool begin_card(const char* id, const char* caption_text, ImVec2 size) {
    const Tokens t = live_tokens();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, t.card);
    ImGui::PushStyleColor(ImGuiCol_Border, t.hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0F * scale());
    const bool open = ImGui::BeginChild(id, size, ImGuiChildFlags_Borders | (size.y <= 0.0F ? ImGuiChildFlags_AutoResizeY : 0));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    if (open && caption_text != nullptr && caption_text[0] != '\0') {
        caption(caption_text);
    }
    return open;
}

void end_card() {
    ImGui::EndChild();
}

float fader_position(float value_db, float min_db, float max_db) noexcept {
    // Piecewise: the top quarter is 0 dB .. max, the rest is min .. 0 dB on a square-root curve,
    // so the musically useful range gets most of the travel.
    if (value_db >= 0.0F) {
        return 0.75F + 0.25F * std::clamp(value_db / std::max(0.001F, max_db), 0.0F, 1.0F);
    }
    const float t = std::clamp(1.0F - value_db / std::min(-0.001F, min_db), 0.0F, 1.0F);
    return 0.75F * t * t;
}

float fader_value(float position, float min_db, float max_db) noexcept {
    position = std::clamp(position, 0.0F, 1.0F);
    if (position >= 0.75F) {
        return (position - 0.75F) / 0.25F * max_db;
    }
    const float t = std::sqrt(position / 0.75F);
    return (1.0F - t) * min_db;
}

bool fader(const char* id, float* value_db, float min_db, float max_db, ImVec2 size) {
    const Tokens t = live_tokens();
    const float s = scale();
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##fader", size);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    bool changed = false;
    const float cap_h = std::min(22.0F * s, size.y * 0.25F);
    const float travel = std::max(1.0F, size.y - cap_h);
    if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0F)) {
        const float dy = ImGui::GetIO().MouseDelta.y;
        const float fine = ImGui::GetIO().KeyShift ? 0.2F : 1.0F;
        const float pos = fader_position(*value_db, min_db, max_db) - dy / travel * fine;
        const float next = std::clamp(fader_value(pos, min_db, max_db), min_db, max_db);
        if (next != *value_db) {
            *value_db = next;
            changed = true;
        }
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        changed = *value_db != 0.0F;
        *value_db = 0.0F;
    }
    if (changed) {
        ImGui::MarkItemEdited(ImGui::GetItemID());
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cx = std::floor(p0.x + size.x * 0.5F);
    const float track_top = p0.y + cap_h * 0.5F;
    const float track_bot = p0.y + size.y - cap_h * 0.5F;
    // Track and the 0 dB tick
    dl->AddRectFilled(ImVec2(cx - 2.0F * s, track_top), ImVec2(cx + 2.0F * s, track_bot), t.meter_bg, 2.0F * s);
    const float zero_y = track_bot - travel * fader_position(0.0F, min_db, max_db);
    dl->AddLine(ImVec2(p0.x, zero_y), ImVec2(p0.x + size.x, zero_y), ink(70), 1.0F);
    // Filled part below the cap
    const float pos = fader_position(*value_db, min_db, max_db);
    const float cap_y = track_bot - travel * pos;
    dl->AddRectFilled(ImVec2(cx - 2.0F * s, cap_y), ImVec2(cx + 2.0F * s, track_bot),
                      with_alpha(t.accent, active || hovered ? 0.9F : 0.6F), 2.0F * s);
    // Cap with a soft shadow and a centre line
    const ImVec2 c0(p0.x + 1.0F, cap_y - cap_h * 0.5F);
    const ImVec2 c1(p0.x + size.x - 1.0F, cap_y + cap_h * 0.5F);
    dl->AddRectFilled(ImVec2(c0.x, c0.y + 2.0F * s), ImVec2(c1.x, c1.y + 2.0F * s), t.shadow, 3.0F * s);
    dl->AddRectFilled(c0, c1, active ? t.raised_hi : (hovered ? mix(t.raised, t.raised_hi, 0.5F) : t.raised), 3.0F * s);
    dl->AddRect(c0, c1, t.hairline, 3.0F * s);
    dl->AddLine(ImVec2(c0.x + 3.0F * s, cap_y), ImVec2(c1.x - 3.0F * s, cap_y), active ? t.accent : t.text, 1.5F * s);
    ImGui::PopID();
    return changed;
}

} // namespace baccan::ui::kit

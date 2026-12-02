#include "ui/widgets.hpp"

#include "ui/kit.hpp"
#include "ui/theme.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <string>
#include <string_view>

#include "core/param_text.hpp"

namespace baccan::ui::widgets {

namespace {

constexpr float kMeterMinDb = -60.0F;
constexpr float kMeterMaxDb = 6.0F;

float to_db(float linear) {
    return linear <= 1e-6F ? -120.0F : 20.0F * std::log10(linear);
}

} // namespace

float meter_position(float linear) {
    const float db = to_db(linear);
    return std::clamp((db - kMeterMinDb) / (kMeterMaxDb - kMeterMinDb), 0.0F, 1.0F);
}

bool value_context_menu(const char* popup_id, float* value, float min_value, float max_value,
                        float default_value, const ValueMenuHooks* hooks) {
    static std::array<char, 64> text{};
    const ImGuiID typing_key = ImGui::GetID("##typing_value");
    ImGuiStorage* store = ImGui::GetStateStorage();
    bool changed = false;
    const auto show = [&](float v, char* buf, std::size_t size) {
        if (hooks != nullptr && hooks->format) {
            hooks->format(v, buf, size);
        } else {
            std::snprintf(buf, size, "%g", static_cast<double>(v));
        }
    };
    if (ImGui::BeginPopupContextItem(popup_id)) {
        char def[64] = {};
        show(default_value, def, sizeof def);
        const std::string reset_label = std::string("Reset to default (") + def + ")";
        if (ImGui::MenuItem(reset_label.c_str())) {
            *value = default_value;
            changed = true;
        }
        if (!store->GetBool(typing_key, false)) {
            if (ImGui::Selectable("Type value...", false, ImGuiSelectableFlags_NoAutoClosePopups)) {
                store->SetBool(typing_key, true);
                char cur[64] = {};
                show(*value, cur, sizeof cur);
                std::snprintf(text.data(), text.size(), "%s", cur);
                store->SetBool(typing_key + 2, true); // focus the field on the next frame
            }
        } else {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0F);
            if (store->GetBool(typing_key + 2, false)) {
                ImGui::SetKeyboardFocusHere();
                store->SetBool(typing_key + 2, false);
            }
            const bool enter = ImGui::InputText("##typed", text.data(), text.size(),
                                                ImGuiInputTextFlags_EnterReturnsTrue |
                                                    ImGuiInputTextFlags_AutoSelectAll);
            if (ImGui::IsItemDeactivated() && !enter && !ImGui::IsItemDeactivatedAfterEdit()) {
                store->SetBool(typing_key, false); // clicked away
            }
            if (enter) {
                float parsed = *value;
                double number = 0.0;
                const bool ok = (hooks != nullptr && hooks->parse)
                                    ? hooks->parse(text.data(), &parsed)
                                    : core::param_text_number(text.data(), number);
                if (ok && !(hooks != nullptr && hooks->parse)) {
                    parsed = static_cast<float>(number);
                }
                if (ok) {
                    *value = std::clamp(parsed, min_value, max_value);
                    changed = true;
                    store->SetBool(typing_key, false);
                    ImGui::CloseCurrentPopup();
                } else {
                    store->SetBool(typing_key + 1, true); // remember the failure for the message below
                }
            }
            if (store->GetBool(typing_key + 1, false)) {
                ImGui::TextColored(ImVec4(0.95F, 0.45F, 0.4F, 1.0F), "Cannot read this value");
            }
            ImGui::TextDisabled("Enter = apply, Esc = cancel");
        }
        if (hooks != nullptr && hooks->menu_extra && !store->GetBool(typing_key, false)) {
            ImGui::Separator();
            hooks->menu_extra();
        }
        if (changed) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else {
        store->SetBool(typing_key, false);
        store->SetBool(typing_key + 1, false);
        store->SetBool(typing_key + 2, false);
    }
    return changed;
}

ValueMenuHooks number_hooks(const char* printf_format) {
    ValueMenuHooks hooks;
    hooks.format = [fmt = std::string(printf_format)](float v, char* buf, std::size_t size) {
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#endif
        std::snprintf(buf, size, fmt.c_str(), static_cast<double>(v));
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
    };
    return hooks;
}

bool knob(const char* label, float* value, float min_value, float max_value, float default_value,
          const char* format, float diameter, KnobExtras* extras) {
    constexpr float kPi = std::numbers::pi_v<float>;
    constexpr float kAngleMin = kPi * 0.75F;
    constexpr float kAngleMax = kPi * 2.25F;

    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float radius = diameter * 0.5F;
    const float item_w = extras != nullptr && extras->width > diameter ? extras->width : diameter;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 center(pos.x + item_w * 0.5F, pos.y + radius);
    const bool show_label = extras == nullptr || !extras->no_label;
    const float line_h = show_label ? ImGui::GetTextLineHeight() : 0.0F;

    ImGui::PushID(label);
    ImGui::InvisibleButton("##knob", ImVec2(item_w, diameter + line_h));
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    bool changed = false;

    if (active && io.MouseDelta.y != 0.0F) {
        const float speed = io.KeyShift ? 0.001F : 0.005F;
        *value = std::clamp(*value - io.MouseDelta.y * speed * (max_value - min_value), min_value,
                            max_value);
        changed = true;
    }
    if (extras != nullptr) {
        extras->committed = false;
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *value = default_value;
        changed = true;
        if (extras != nullptr) {
            extras->committed = true;
        }
    }
    if (value_context_menu("##knob_ctx", value, min_value, max_value, default_value,
                           extras != nullptr ? &extras->hooks : nullptr)) {
        changed = true;
        if (extras != nullptr) {
            extras->committed = true;
        }
    }

    const float t = (*value - min_value) / (max_value - min_value);
    const float angle = kAngleMin + (kAngleMax - kAngleMin) * t;

    const Tokens tk = live_tokens();
    const float s = std::max(1.0F, diameter / 36.0F);
    // Body with a soft shadow, a value arc around it and a pointer (docs/UI_DESIGN.md).
    dl->AddCircleFilled(ImVec2(center.x, center.y + 1.5F * s), radius - 2.0F, tk.shadow, 32);
    dl->AddCircleFilled(center, radius - 4.0F * s, hovered || active ? tk.raised_hi : tk.raised, 32);
    dl->PathArcTo(center, radius - 1.5F * s, kAngleMin, kAngleMax, 32);
    dl->PathStroke(tk.meter_bg, 3.0F * s);
    // Bipolar ranges (e.g. pan) fill from the centre.
    const bool bipolar = min_value < 0.0F && max_value > 0.0F;
    const float zero_angle =
        bipolar ? kAngleMin + (kAngleMax - kAngleMin) * (-min_value / (max_value - min_value)) : kAngleMin;
    if (std::fabs(angle - zero_angle) > 0.001F) {
        dl->PathArcTo(center, radius - 1.5F * s, std::min(zero_angle, angle), std::max(zero_angle, angle), 32);
        dl->PathStroke(active ? tk.accent_hi : tk.accent, 3.0F * s);
    }
    dl->AddLine(ImVec2(center.x + std::cos(angle) * (radius * 0.25F), center.y + std::sin(angle) * (radius * 0.25F)),
                ImVec2(center.x + std::cos(angle) * (radius - 6.0F * s), center.y + std::sin(angle) * (radius - 6.0F * s)),
                tk.text, 2.0F * s);

    // The label never runs into the neighbours: elided to the knob's room, full text on hover.
    const char* label_end = ImGui::FindRenderedTextEnd(label);
    const std::string_view label_text(label, static_cast<std::size_t>(label_end - label));
    const float label_room = item_w > diameter ? item_w : diameter + ImGui::GetStyle().ItemSpacing.x;
    const std::string shown = kit::elide(label_text, label_room);
    const ImVec2 text_size = ImGui::CalcTextSize(shown.c_str());
    if (show_label) {
        dl->AddText(ImVec2(std::floor(center.x - text_size.x * 0.5F), pos.y + diameter), tk.text_dim, shown.c_str());
    }

    if (active || hovered) {
        char value_text[64];
        if (extras != nullptr && extras->hooks.format) {
            extras->hooks.format(*value, value_text, sizeof value_text);
        } else {
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#endif
            std::snprintf(value_text, sizeof value_text, format, static_cast<double>(*value));
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
        }
        ImGui::SetTooltip("%.*s: %s", static_cast<int>(label_text.size()), label_text.data(), value_text);
    }
    ImGui::PopID();
    return changed;
}

void level_meter(const char* id, float peak, float rms, ImVec2 size) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    ImGui::Dummy(size);
    ImGui::PushID(id);

    dl->AddRectFilled(p0, p1, tokens().meter_bg, 2.0F);

    const auto fill = [&](float pos01, float x0, float x1, int alpha) {
        const float y_top = p1.y - size.y * pos01;
        const float y_mid = p1.y - size.y * meter_position(0.5F);  // -6 dB
        const float y_high = p1.y - size.y * meter_position(1.0F); // 0 dB
        const auto with_alpha = [alpha](ImU32 c) {
            return (c & 0x00FFFFFFU) | (static_cast<ImU32>(alpha) << 24U);
        };
        dl->AddRectFilled(ImVec2(x0, std::max(y_top, y_mid)), ImVec2(x1, p1.y),
                          with_alpha(tokens().meter_low));
        if (y_top < y_mid) {
            dl->AddRectFilled(ImVec2(x0, std::max(y_top, y_high)), ImVec2(x1, y_mid),
                              with_alpha(tokens().meter_mid));
        }
        if (y_top < y_high) {
            dl->AddRectFilled(ImVec2(x0, y_top), ImVec2(x1, y_high),
                              with_alpha(tokens().meter_high));
        }
    };
    fill(meter_position(rms), p0.x + 1.0F, p1.x - 1.0F, 255);
    const float peak_y = p1.y - size.y * meter_position(peak);
    if (peak > 1e-6F) {
        dl->AddLine(ImVec2(p0.x + 1.0F, peak_y), ImVec2(p1.x - 1.0F, peak_y),
                    tokens().text, 1.0F);
    }
    // 0 dB tick
    const float zero_y = p1.y - size.y * meter_position(1.0F);
    dl->AddLine(ImVec2(p0.x, zero_y), ImVec2(p1.x, zero_y), ink(60), 1.0F);
    ImGui::PopID();
}

} // namespace baccan::ui::widgets

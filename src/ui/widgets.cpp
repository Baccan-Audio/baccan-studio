#include "ui/widgets.hpp"

#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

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

bool knob(const char* label, float* value, float min_value, float max_value, float default_value,
          const char* format, float diameter) {
    constexpr float kPi = std::numbers::pi_v<float>;
    constexpr float kAngleMin = kPi * 0.75F;
    constexpr float kAngleMax = kPi * 2.25F;

    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float radius = diameter * 0.5F;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 center(pos.x + radius, pos.y + radius);
    const float line_h = ImGui::GetTextLineHeight();

    ImGui::PushID(label);
    ImGui::InvisibleButton("##knob", ImVec2(diameter, diameter + line_h));
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    bool changed = false;

    if (active && io.MouseDelta.y != 0.0F) {
        const float speed = io.KeyShift ? 0.001F : 0.005F;
        *value = std::clamp(*value - io.MouseDelta.y * speed * (max_value - min_value), min_value,
                            max_value);
        changed = true;
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *value = default_value;
        changed = true;
    }

    const float t = (*value - min_value) / (max_value - min_value);
    const float angle = kAngleMin + (kAngleMax - kAngleMin) * t;

    dl->AddCircleFilled(center, radius, IM_COL32(36, 38, 44, 255), 32);
    dl->PathArcTo(center, radius - 3.0F, kAngleMin, kAngleMax, 32);
    dl->PathStroke(IM_COL32(70, 74, 84, 255), 3.0F);
    dl->PathArcTo(center, radius - 3.0F, kAngleMin, angle, 32);
    dl->PathStroke(palette::kAccent, 3.0F);
    dl->AddLine(center,
                ImVec2(center.x + std::cos(angle) * (radius - 6.0F),
                       center.y + std::sin(angle) * (radius - 6.0F)),
                IM_COL32(235, 235, 240, 255), 2.0F);

    const ImVec2 text_size = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(center.x - text_size.x * 0.5F, pos.y + diameter),
                ImGui::GetColorU32(ImGuiCol_TextDisabled), label);

    if (active || hovered) {
        ImGui::SetTooltip(format, static_cast<double>(*value));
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

    dl->AddRectFilled(p0, p1, IM_COL32(10, 10, 12, 255), 2.0F);

    const auto fill = [&](float pos01, float x0, float x1, int alpha) {
        const float y_top = p1.y - size.y * pos01;
        const float y_mid = p1.y - size.y * meter_position(0.5F);  // -6 dB
        const float y_high = p1.y - size.y * meter_position(1.0F); // 0 dB
        const auto with_alpha = [alpha](ImU32 c) {
            return (c & 0x00FFFFFFU) | (static_cast<ImU32>(alpha) << 24U);
        };
        dl->AddRectFilled(ImVec2(x0, std::max(y_top, y_mid)), ImVec2(x1, p1.y),
                          with_alpha(palette::kMeterLow));
        if (y_top < y_mid) {
            dl->AddRectFilled(ImVec2(x0, std::max(y_top, y_high)), ImVec2(x1, y_mid),
                              with_alpha(palette::kMeterMid));
        }
        if (y_top < y_high) {
            dl->AddRectFilled(ImVec2(x0, y_top), ImVec2(x1, y_high),
                              with_alpha(palette::kMeterHigh));
        }
    };
    fill(meter_position(rms), p0.x + 1.0F, p1.x - 1.0F, 255);
    const float peak_y = p1.y - size.y * meter_position(peak);
    if (peak > 1e-6F) {
        dl->AddLine(ImVec2(p0.x + 1.0F, peak_y), ImVec2(p1.x - 1.0F, peak_y),
                    IM_COL32(255, 255, 255, 200), 1.0F);
    }
    // 0 dB tick
    const float zero_y = p1.y - size.y * meter_position(1.0F);
    dl->AddLine(ImVec2(p0.x, zero_y), ImVec2(p1.x, zero_y), IM_COL32(255, 255, 255, 60), 1.0F);
    ImGui::PopID();
}

} // namespace baccan::ui::widgets

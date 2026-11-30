#include "ui/param_widgets.hpp"

#include "core/param_text.hpp"
#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <algorithm>

namespace baccan::ui::widgets {

void param_knob(const audio::AudioDevice& device, std::uint32_t id, const char* label, float value,
                const std::function<void(float, const char*, bool)>& set, const std::function<void()>& finished) {
    audio::ParamInfo info{};
    for (std::uint32_t i = 0; i < device.param_count(); ++i) {
        if (device.param_info(i).id == id) {
            info = device.param_info(i);
        }
    }
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float cell = 76.0F * scale;
    const float diameter = 34.0F * scale;

    ImGui::PushID(static_cast<int>(id));
    ImGui::BeginGroup();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 0.5F * (cell - diameter), origin.y));
    KnobExtras extras;
    const auto format = [&device, id](float v, char* buf, std::size_t size) { device.format_param(id, v, buf, size); };
    extras.hooks.format = format;
    extras.hooks.parse = [&device, id, format](const char* text, float* out) {
        float parsed = 0.0F;
        if (device.parse_param_text(id, text, parsed) || core::parse_param_text(format, text, parsed)) {
            *out = std::clamp(parsed, 0.0F, 1.0F);
            return true;
        }
        return false;
    };
    // The tooltip shows the value in words; the label is cut to the cell.
    char hint[64]{};
    device.format_param(id, value, hint, sizeof hint);
    std::string literal;
    for (const char* c = hint; *c != '\0'; ++c) {
        literal += *c == '%' ? "%%" : std::string(1, *c);
    }
    std::string name = label;
    while (name.size() > 3 && ImGui::CalcTextSize(name.c_str()).x > cell) {
        name.pop_back();
    }
    const std::string tip = name == label ? literal : std::string(label) + ": " + literal;
    const bool changed =
        knob(name.c_str(), &value, 0.0F, 1.0F, info.default_normalized, tip.c_str(), diameter, &extras);
    const bool released = ImGui::IsItemDeactivated();
    if (changed) {
        if (extras.committed) {
            finished();
        }
        set(value, info.name, !extras.committed);
        if (extras.committed) {
            finished();
        }
    }
    if (released) {
        finished();
    }
    char text[48]{};
    device.format_param(id, value, text, sizeof text);
    const ImVec2 at(origin.x, ImGui::GetCursorScreenPos().y);
    const float w = ImGui::CalcTextSize(text).x;
    ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + std::max(0.0F, 0.5F * (cell - w)), at.y), palette::kAccent,
                                        text);
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(cell, ImGui::GetTextLineHeight()));
    ImGui::EndGroup();
    ImGui::PopID();
}

} // namespace baccan::ui::widgets

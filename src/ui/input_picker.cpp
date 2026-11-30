#include "ui/input_picker.hpp"

#include "audio/port_labels.hpp"

#include <imgui.h>

#include <algorithm>

namespace baccan::ui {

namespace {

bool contains_ci(std::string_view hay, std::string_view needle) {
    if (needle.empty()) {
        return true;
    }
    const auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
    return it != hay.end();
}

} // namespace

std::string port_display_name(const std::string& port, const std::vector<audio::AudioEngine::PortInfo>& ports) {
    if (port.empty()) {
        return {};
    }
    std::string alias;
    for (const auto& p : ports) {
        if (p.name == port) {
            alias = p.alias;
            break;
        }
    }
    return audio::short_port_label(port, alias);
}

bool draw_port_picker_body(PortPickerState& state, const std::vector<audio::AudioEngine::PortInfo>& ports,
                           PickerDirection direction, bool offer_stereo, const std::vector<std::string>& current,
                           std::vector<std::string>& picked) {
    bool chosen = false;
    const bool playback = direction == PickerDirection::Playback;

    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0F);
    ImGui::InputTextWithHint("##port_search", "Search a device...", state.search.data(), state.search.size());
    ImGui::SameLine();
    if (ImGui::Checkbox("Show everything", &state.show_all)) {
        // the list is rebuilt below
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(playback ? "Also list helper and virtual outputs"
                                   : "Also list loopback of the computer's output, other programs, cameras and "
                                     "system helpers");
    }
    ImGui::Separator();

    std::vector<audio::SourcePort> described;
    described.reserve(ports.size());
    for (const auto& p : ports) {
        audio::SourcePort sp = audio::describe_port(p.name, p.alias);
        if (!state.show_all && sp.category != audio::SourceCategory::Hardware) {
            continue;
        }
        if (!contains_ci(sp.device_label, state.search.data()) && !contains_ci(sp.channel_label, state.search.data()) &&
            !contains_ci(p.name, state.search.data())) {
            continue;
        }
        described.push_back(std::move(sp));
    }
    const std::vector<audio::SourceDevice> devices = audio::group_ports(described);
    if (devices.empty()) {
        ImGui::TextDisabled(state.show_all ? "No ports found." : "No microphone or audio interface found.");
        if (!state.show_all) {
            ImGui::TextDisabled("Tick \"Show everything\" to see the other sources.");
        }
        return false;
    }

    const auto is_current = [&current](const std::string& port) {
        return std::ranges::find(current, port) != current.end();
    };
    int last_category = -1;
    const bool open_all = devices.size() <= 3 || state.search[0] != '\0';
    for (const audio::SourceDevice& d : devices) {
        if (static_cast<int>(d.category) != last_category) {
            last_category = static_cast<int>(d.category);
            ImGui::SeparatorText(audio::source_category_label(d.category, playback));
        }
        bool any_current = false;
        for (const auto& ch : d.channels) {
            any_current = any_current || is_current(ch.port);
        }
        ImGui::PushID(d.device_id.c_str());
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth;
        if (open_all || any_current) {
            flags |= ImGuiTreeNodeFlags_DefaultOpen;
        }
        char header[256];
        std::snprintf(header, sizeof(header), "%s   (%zu %s)", d.label.c_str(), d.channels.size(),
                      d.channels.size() == 1 ? "channel" : "channels");
        const bool open = ImGui::TreeNodeEx("##dev", flags, "%s", header);
        if (open) {
            if (offer_stereo && d.has_stereo_pair()) {
                const bool both = is_current(d.channels[0].port) && is_current(d.channels[1].port);
                if (ImGui::Selectable("Stereo pair (Left + Right)", both)) {
                    picked = {d.channels[0].port, d.channels[1].port};
                    chosen = true;
                }
            }
            for (const auto& ch : d.channels) {
                if (ImGui::Selectable(ch.channel_label.c_str(), is_current(ch.port))) {
                    picked = {ch.port};
                    chosen = true;
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", ch.port.c_str());
                }
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    return chosen;
}

bool port_picker_combo(const char* label, std::string& value, const std::vector<audio::AudioEngine::PortInfo>& ports,
                       PortPickerState& state, PickerDirection direction) {
    bool changed = false;
    const std::string shown = value.empty() ? std::string("Automatic") : port_display_name(value, ports);
    if (ImGui::BeginCombo(label, shown.c_str(), ImGuiComboFlags_HeightLargest)) {
        if (ImGui::Selectable("Automatic (the system's first physical ports)", value.empty())) {
            value.clear();
            changed = true;
        }
        std::vector<std::string> picked;
        if (draw_port_picker_body(state, ports, direction, false, {value}, picked) && !picked.empty()) {
            value = picked[0];
            changed = true;
        }
        ImGui::EndCombo();
    }
    if (!value.empty() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", value.c_str());
    }
    return changed;
}

} // namespace baccan::ui

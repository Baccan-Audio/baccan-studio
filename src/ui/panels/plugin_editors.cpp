#include "ui/panels/plugin_editors.hpp"

#include "baccan_fx/analyzer_ui.hpp"
#include "core/device_gesture.hpp"

#include <imgui.h>

#include <algorithm>
#include <string>

namespace baccan::ui::panels {

bool PluginEditors::has_editor(const audio::AudioDevice* device) noexcept {
    return device != nullptr && device->has_imgui_editor();
}

audio::AudioDevice* PluginEditors::find_device(const Entry& e) const noexcept {
    audio::ChannelStrip* strip = engine_.graph().find_strip(e.track_id);
    if (strip == nullptr) {
        return nullptr;
    }
    return e.slot_index < 0 ? strip->instrument() : strip->insert(static_cast<std::size_t>(e.slot_index));
}

void PluginEditors::open(std::uint32_t track_id, int slot_index) {
    const Entry e{track_id, slot_index};
    if (std::ranges::find(entries_, e) == entries_.end() && has_editor(find_device(e))) {
        entries_.push_back(e);
    }
}

void PluginEditors::close(std::uint32_t track_id, int slot_index) {
    const Entry e{track_id, slot_index};
    if (std::erase(entries_, e) > 0) {
        if (audio::AudioDevice* dev = find_device(e); has_editor(dev)) {
            dev->editor_closed();
        }
    }
}

bool PluginEditors::is_open(std::uint32_t track_id, int slot_index) const noexcept {
    return std::ranges::find(entries_, Entry{track_id, slot_index}) != entries_.end();
}

void PluginEditors::pump_devices() const {
    const auto pump = [](const audio::ChannelStrip* strip) {
        if (strip == nullptr) {
            return;
        }
        for (std::size_t i = 0; i < audio::ChannelStrip::kMaxInserts; ++i) {
            if (audio::AudioDevice* dev = strip->insert(i); has_editor(dev)) {
                dev->pump_analysis();
            }
        }
    };
    pump(engine_.graph().master_strip());
    for (const auto& strip : engine_.graph().strips()) {
        pump(strip.get());
    }
}

void PluginEditors::draw() {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    std::vector<Entry> closing;
    for (const Entry& e : entries_) {
        audio::AudioDevice* dev = find_device(e);
        if (!has_editor(dev)) { // the device was removed or replaced
            closing.push_back(e);
            continue;
        }
        const audio::ChannelStrip* strip = engine_.graph().find_strip(e.track_id);
        const std::string title = std::string(dev->name()) + " — " + (strip != nullptr ? strip->name() : "") + "###editor_" +
                                  std::to_string(e.track_id) + "_" + std::to_string(e.slot_index + 1);
        const ImVec2 first = fx::analyzer_editor_default_size(*dev);
        // The first size suits the editor, but never more than most of the main window (small screens).
        const ImVec2 work = ImGui::GetMainViewport()->WorkSize;
        ImGui::SetNextWindowSize(ImVec2(std::min(first.x * scale, work.x * 0.9F), std::min(first.y * scale, work.y * 0.85F)),
                                 ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints(ImVec2(400.0F * scale, 280.0F * scale), ImVec2(FLT_MAX, FLT_MAX));
        bool open = true;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0F * scale, 10.0F * scale));
        if (ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            // The frame every first-party editor shares: presets, A/B, randomise, bypass, menu.
            const EditorFrame::Request req =
                frame_.draw_header(e.track_id, e.slot_index, *dev, EditorFrame::Place::Window, true, true);
            if (req.dock) {
                open = false;
            }
            ImGui::Spacing();
            const auto to_engine = [this, e](std::uint32_t param_id, float value) {
                engine_.submit_command(
                    audio::EngineCommand::make_device_param(e.track_id, static_cast<std::int8_t>(e.slot_index), param_id, value));
            };
            // The engine follows only what the project accepted (a frozen track refuses edits).
            const fx::ParamSetter setter = [this, e, &to_engine](std::uint32_t param_id, float value) {
                if (bus_.set_device_param(e.track_id, e.slot_index, param_id, value, true)) {
                    to_engine(param_id, value);
                }
            };
            const fx::ParamBatchSetter batch = [this, e, &to_engine](std::span<const std::pair<std::uint32_t, float>> params,
                                                                     const char* label, bool gesture) {
                if (core::set_device_params_gesture(bus_, e.track_id, e.slot_index, params, label, gesture)) {
                    for (const auto& [param_id, value] : params) {
                        to_engine(param_id, value);
                    }
                }
            };
            // The body scrolls only when the window is smaller than the editor's own minimum.
            if (ImGui::BeginChild("##editor_body", ImVec2(0.0F, 0.0F), ImGuiChildFlags_None)) {
                (void)fx::draw_analyzer_editor(*dev, ImGui::GetContentRegionAvail(), setter, batch);
            }
            ImGui::EndChild();
            // One mouse gesture (a slider drag, a button, a pan) is one undo step.
            if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                bus_.break_coalescing();
            }
        }
        ImGui::End();
        ImGui::PopStyleVar();
        if (!open) {
            closing.push_back(e);
        }
    }
    for (const Entry& e : closing) {
        close(e.track_id, e.slot_index);
    }
}

} // namespace baccan::ui::panels

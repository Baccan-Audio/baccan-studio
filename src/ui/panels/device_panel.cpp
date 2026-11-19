#include "ui/panels/device_panel.hpp"

#include "core/paths.hpp"
#include "plugins/plugin_scanner.hpp"
#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

namespace baccan::ui {

DevicePanel::DevicePanel(audio::AudioEngine& engine, core::CommandBus& command_bus) noexcept
    : engine_(engine)
    , bus_(command_bus) {
}

void DevicePanel::select_slot(std::uint32_t track_id, int slot_index) noexcept {
    selected_track_id_ = track_id;
    selected_slot_index_ =
        std::clamp(slot_index, -1, static_cast<int>(audio::ChannelStrip::kMaxInserts) - 1);
}

void DevicePanel::set_base_octave(int octave) noexcept {
    base_octave_ = std::clamp(octave, 1, 7);
}

void DevicePanel::notify_key_state(std::uint8_t midi_key, bool pressed) noexcept {
    if (midi_key < key_down_.size()) {
        key_down_[midi_key] = pressed;
    }
}

void DevicePanel::draw_toolbar() {
    const audio::ChannelStrip* strip = engine_.graph().find_strip(selected_track_id_);
    if (strip == nullptr) {
        selected_track_id_ = 1;
        strip = engine_.graph().find_strip(selected_track_id_);
    }

    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0F);
    const char* current_track_name = strip != nullptr ? strip->name() : "Master";
    if (ImGui::BeginCombo("##track_sel", current_track_name)) {
        for (const auto& s : engine_.graph().strips()) {
            const bool is_sel = (s->track_id() == selected_track_id_);
            if (ImGui::Selectable(s->name(), is_sel)) {
                selected_track_id_ = s->track_id();
                if (s->kind() == audio::TrackKind::Instrument) {
                    selected_slot_index_ = -1;
                    engine_.set_active_midi_track_id(s->track_id());
                } else {
                    selected_slot_index_ = 0;
                }
            }
        }
        const bool master_sel = (selected_track_id_ == audio::ChannelStrip::kMasterTrackId);
        if (ImGui::Selectable("Master", master_sel)) {
            selected_track_id_ = audio::ChannelStrip::kMasterTrackId;
            selected_slot_index_ = 0;
        }
        ImGui::EndCombo();
    }

    strip = engine_.graph().find_strip(selected_track_id_);
    if (strip == nullptr) {
        return;
    }

    ImGui::SameLine();
    if (strip->kind() == audio::TrackKind::Instrument) {
        if (ImGui::RadioButton("Inst", selected_slot_index_ == -1)) {
            selected_slot_index_ = -1;
        }
        ImGui::SameLine();
    } else if (selected_slot_index_ < 0) {
        selected_slot_index_ = 0;
    }

    constexpr int kNumInserts = static_cast<int>(audio::ChannelStrip::kMaxInserts);
    for (int i = 0; i < kNumInserts; ++i) {
        char slot_label[16];
        std::snprintf(slot_label, sizeof(slot_label), "FX %d", i + 1);
        if (ImGui::RadioButton(slot_label, selected_slot_index_ == i)) {
            selected_slot_index_ = i;
        }
        if (i + 1 < kNumInserts) {
            ImGui::SameLine();
        }
    }

    ImGui::SameLine();
    if (ImGui::SmallButton("Scan Plugins")) {
        if (scan_handler_) {
            scan_handler_(); // background scan incl. custom + yabridge folders
        } else {
            auto& scanner = plugins::PluginScanner::global();
            (void)scanner.scan_default_paths(true);
            (void)scanner.save_cache(core::config_dir() / "plugins_cache.json");
        }
    }
}

void DevicePanel::draw() {
    audio::ChannelStrip* strip = engine_.graph().find_strip(selected_track_id_);
    if (strip == nullptr) {
        ImGui::TextDisabled("No track selected.");
        return;
    }

    audio::AudioDevice* dev = strip->device_at_slot(selected_slot_index_);

    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(palette::kAccent), "%s", strip->name());
    ImGui::SameLine();
    if (selected_slot_index_ == -1) {
        ImGui::TextDisabled("· Instrument Slot");
    } else {
        ImGui::TextDisabled("· FX Insert %d", selected_slot_index_ + 1);
    }

    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 2.0F);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 15.0F);
    const bool loading =
        dev == nullptr && engine_.graph().is_slot_loading(strip->track_id(), selected_slot_index_);
    const char* current_dev_name =
        dev != nullptr ? dev->name() : (loading ? "Loading plugin..." : "(Empty Slot)");
    if (ImGui::BeginCombo("##device_loader", current_dev_name)) {
        const auto all_plugins = plugins::PluginScanner::global().descriptors();
        const bool want_instrument = (selected_slot_index_ == -1);

        for (const auto& pd : all_plugins) {
            if (pd.status == plugins::ScanStatus::Crashed) {
                const std::string crashed_label = "[CRASHED] " + pd.name;
                ImGui::BeginDisabled();
                (void)ImGui::Selectable(crashed_label.c_str(), false);
                ImGui::EndDisabled();
                continue;
            }
            if (pd.status != plugins::ScanStatus::Ok) {
                continue;
            }
            if (want_instrument && !pd.is_instrument) {
                continue;
            }
            if (!want_instrument && !pd.is_effect) {
                continue;
            }

            const char* badge = "[Built-in]";
            if (pd.format == plugins::PluginFormat::Clap) {
                badge = pd.is_yabridge ? "[CLAP/yabridge]" : "[CLAP]";
            } else if (pd.format == plugins::PluginFormat::Vst3) {
                badge = pd.is_yabridge ? "[VST3/yabridge]" : "[VST3]";
            }

            const std::string label = std::string(badge) + " " + pd.name + " (" + pd.id + ")";
            const bool is_current = (dev != nullptr && std::string_view(dev->id()) == pd.id);
            if (ImGui::Selectable(label.c_str(), is_current)) {
                if (plugin_windows_ != nullptr && dev != nullptr) {
                    plugin_windows_->close_window_for_device(dev);
                }
                bus_.load_device(strip->track_id(), selected_slot_index_, pd.id);
                dev = strip->device_at_slot(selected_slot_index_);
            }
        }

        if (dev != nullptr && ImGui::Selectable("(Remove Device)", false)) {
            if (plugin_windows_ != nullptr) {
                plugin_windows_->close_window_for_device(dev);
            }
            bus_.load_device(strip->track_id(), selected_slot_index_, "");
            dev = nullptr;
        }
        ImGui::EndCombo();
    }

    if (dev != nullptr && dev->preset_count() > 0U) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0F);
        if (ImGui::BeginCombo("##preset_loader", "Presets...")) {
            const std::uint32_t pcount = dev->preset_count();
            for (std::uint32_t p = 0; p < pcount; ++p) {
                const char* pname = dev->preset_name(p);
                if (ImGui::Selectable(pname, false)) {
                    if (dev->load_preset(p)) {
                        std::vector<std::pair<std::uint32_t, float>> batch;
                        batch.reserve(dev->param_count());
                        for (std::uint32_t k = 0; k < dev->param_count(); ++k) {
                            const auto pinfo = dev->param_info(k);
                            const float norm = dev->get_param_normalized(pinfo.id);
                            batch.emplace_back(pinfo.id, norm);
                            engine_.submit_command(audio::EngineCommand::make_device_param(
                                strip->track_id(),
                                static_cast<std::int8_t>(selected_slot_index_),
                                pinfo.id,
                                norm));
                        }
                        (void)bus_.set_device_params_batch(
                            strip->track_id(),
                            selected_slot_index_,
                            batch,
                            std::string("Load Preset: ") + pname);
                    }
                }
            }
            ImGui::EndCombo();
        }
    }

    if (dev != nullptr && dev->has_gui() && plugin_windows_ != nullptr) {
        ImGui::SameLine();
        const bool is_open = plugin_windows_->is_window_open(dev);
        if (ImGui::SmallButton(is_open ? "Close GUI" : "Open GUI")) {
            if (is_open) {
                plugin_windows_->close_window_for_device(dev);
            } else {
                (void)plugin_windows_->open_window_for_device(dev);
            }
        }
    }

    ImGui::Separator();

    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float piano_h = 68.0F * scale;
    const float params_h = std::max(80.0F, ImGui::GetContentRegionAvail().y - piano_h);

    ImGui::BeginChild("##device_params", ImVec2(0.0F, params_h), ImGuiChildFlags_Borders);
    if (dev != nullptr) {
        draw_parameters(*strip, *dev);
    } else {
        ImGui::TextDisabled("No device loaded in this slot. Use the selector above to load one.");
    }
    ImGui::EndChild();

    draw_piano_strip(engine_.active_midi_track_id());
}

void DevicePanel::draw_parameters(audio::ChannelStrip& strip, audio::AudioDevice& device) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float cell_w = 88.0F * scale;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const int cols = std::max(1, static_cast<int>(avail_w / cell_w));
    const std::uint32_t count = device.param_count();

    std::string_view current_group;
    int col_in_group = 0;

    for (std::uint32_t i = 0; i < count; ++i) {
        const audio::ParamInfo info = device.param_info(i);
        const std::string_view grp = (info.group != nullptr && *info.group != '\0')
                                         ? std::string_view(info.group)
                                         : std::string_view("General");
        if (grp != current_group) {
            if (i > 0U && col_in_group != 0) {
                ImGui::NewLine();
            }
            ImGui::SeparatorText(info.group != nullptr ? info.group : "General");
            current_group = grp;
            col_in_group = 0;
        }

        float val = device.get_param_normalized(info.id);
        char formatted[48]{};
        device.format_param(info.id, val, formatted, sizeof(formatted));

        ImGui::PushID(static_cast<int>(info.id));
        ImGui::BeginGroup();
        if (widgets::knob(info.name, &val, 0.0F, 1.0F, info.default_normalized, "%.2f",
                          40.0F * scale)) {
            bus_.set_device_param(strip.track_id(), selected_slot_index_, info.id, val, true);
            engine_.submit_command(audio::EngineCommand::make_device_param(
                strip.track_id(), static_cast<std::int8_t>(selected_slot_index_), info.id, val));
            device.format_param(info.id, val, formatted, sizeof(formatted));
        }
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(palette::kAccent), "%s", formatted);
        ImGui::EndGroup();
        ImGui::PopID();

        ++col_in_group;
        const bool next_same_group =
            (i + 1 < count) &&
            (std::string_view(device.param_info(i + 1).group != nullptr
                                  ? device.param_info(i + 1).group
                                  : "General") == current_group);

        if ((col_in_group % cols) != 0 && next_same_group) {
            ImGui::SameLine(0.0F, 18.0F * scale);
        } else {
            col_in_group = 0;
            ImGui::Spacing();
        }
    }
}

void DevicePanel::draw_piano_strip(std::uint32_t target_track_id) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const audio::ChannelStrip* target = engine_.graph().find_strip(target_track_id);

    ImGui::TextDisabled("Live MIDI Target:");
    ImGui::SameLine();
    ImGui::Text("%s", target != nullptr ? target->name() : "None");
    ImGui::SameLine(0.0F, 12.0F * scale);
    if (ImGui::SmallButton("Oct -")) {
        set_base_octave(base_octave_ - 1);
    }
    ImGui::SameLine();
    ImGui::Text("C%d (keys Z..M / Q..I)", base_octave_);
    ImGui::SameLine();
    if (ImGui::SmallButton("Oct +")) {
        set_base_octave(base_octave_ + 1);
    }
    ImGui::SameLine(0.0F, 12.0F * scale);
    if (ImGui::SmallButton("Panic")) {
        engine_.submit_command(audio::EngineCommand::make_all_notes_off(target_track_id));
        key_down_.fill(false);
        mouse_held_key_ = -1;
    }

    static constexpr std::array<const char*, 13> kNoteLabels{
        {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B", "C+"}};
    static constexpr std::array<bool, 13> kIsBlack{
        {false, true, false, true, false, false, true, false, true, false, true, false, false}};

    const int base_midi = std::clamp((base_octave_ + 1) * 12, 12, 108);
    int newly_held = -1;

    for (std::size_t i = 0; i < kNoteLabels.size(); ++i) {
        const int midi_key = std::clamp(base_midi + static_cast<int>(i), 0, 127);
        const bool active =
            key_down_[static_cast<std::size_t>(midi_key)] || (mouse_held_key_ == midi_key);

        ImGui::PushID(midi_key);
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, palette::kAccent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette::kAccent);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette::kAccent);
        } else if (kIsBlack[i]) {
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(22, 23, 28, 255));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(42, 44, 52, 255));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette::kAccent);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(58, 60, 70, 255));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(78, 82, 94, 255));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette::kAccent);
        }

        ImGui::Button(kNoteLabels[i], ImVec2(32.0F * scale, 26.0F * scale));
        if (ImGui::IsItemActive()) {
            newly_held = midi_key;
        }
        ImGui::PopStyleColor(3);
        ImGui::PopID();

        if (i + 1 < kNoteLabels.size()) {
            ImGui::SameLine(0.0F, 3.0F * scale);
        }
    }

    if (newly_held != mouse_held_key_) {
        if (mouse_held_key_ >= 0) {
            engine_.submit_command(audio::EngineCommand::make_note_off(
                target_track_id, static_cast<std::uint8_t>(mouse_held_key_)));
        }
        if (newly_held >= 0) {
            engine_.submit_command(audio::EngineCommand::make_note_on(
                target_track_id, static_cast<std::uint8_t>(newly_held), 0.85F));
        }
        mouse_held_key_ = newly_held;
    }
}

} // namespace baccan::ui

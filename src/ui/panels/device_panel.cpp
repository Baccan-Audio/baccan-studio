#include "ui/panels/device_panel.hpp"

#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <cstdio>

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
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 13.0F);
    const char* current_dev_name = dev != nullptr ? dev->name() : "(Empty Slot)";
    if (ImGui::BeginCombo("##device_loader", current_dev_name)) {
        if (selected_slot_index_ == -1) {
            if (ImGui::Selectable("Baccan Basic Synth (builtin.basic_synth)",
                                  dev != nullptr &&
                                      std::string_view(dev->id()) == "builtin.basic_synth")) {
                bus_.load_device(strip->track_id(), -1, "builtin.basic_synth");
                dev = strip->device_at_slot(selected_slot_index_);
            }
        } else {
            if (ImGui::Selectable("Baccan Algorithmic Reverb (builtin.reverb)",
                                  dev != nullptr &&
                                      std::string_view(dev->id()) == "builtin.reverb")) {
                bus_.load_device(strip->track_id(), selected_slot_index_, "builtin.reverb");
                dev = strip->device_at_slot(selected_slot_index_);
            }
            if (ImGui::Selectable("Baccan Stereo Delay (builtin.delay)",
                                  dev != nullptr &&
                                      std::string_view(dev->id()) == "builtin.delay")) {
                bus_.load_device(strip->track_id(), selected_slot_index_, "builtin.delay");
                dev = strip->device_at_slot(selected_slot_index_);
            }
        }
        if (dev != nullptr && ImGui::Selectable("(Remove Device)", false)) {
            bus_.load_device(strip->track_id(), selected_slot_index_, "");
            dev = nullptr;
        }
        ImGui::EndCombo();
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

    for (std::uint32_t i = 0; i < count; ++i) {
        const audio::ParamInfo info = device.param_info(i);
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

        if (((i + 1) % static_cast<std::uint32_t>(cols)) != 0 && (i + 1) < count) {
            ImGui::SameLine(0.0F, 18.0F * scale);
        } else {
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

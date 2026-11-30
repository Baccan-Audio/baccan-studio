#include "ui/panels/device_panel.hpp"

#include "audio/sampler_service.hpp"
#include "ui/midi_learn_menu.hpp"

#include "audio/device_presets.hpp"
#include "core/param_text.hpp"
#include "core/user_presets.hpp"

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
    , bus_(command_bus)
    , drum_pads_(engine, command_bus) {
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

std::string DevicePanel::current_plugin_id(const audio::ChannelStrip& strip) const {
    // The id stored in the project (the same key the MCP tools and the catalog use).
    const core::ProjectModel& proj = bus_.model();
    if (strip.track_id() == audio::ChannelStrip::kMasterTrackId) {
        if (selected_slot_index_ >= 0 &&
            static_cast<std::size_t>(selected_slot_index_) < proj.master.inserts.size() &&
            proj.master.inserts[static_cast<std::size_t>(selected_slot_index_)].has_value()) {
            return proj.master.inserts[static_cast<std::size_t>(selected_slot_index_)]->plugin_id;
        }
    } else if (const core::TrackModel* t = proj.find_track(strip.track_id())) {
        if (selected_slot_index_ == -1 && t->instrument.has_value()) {
            return t->instrument->plugin_id;
        }
        if (selected_slot_index_ >= 0 && static_cast<std::size_t>(selected_slot_index_) < t->inserts.size() &&
            t->inserts[static_cast<std::size_t>(selected_slot_index_)].has_value()) {
            return t->inserts[static_cast<std::size_t>(selected_slot_index_)]->plugin_id;
        }
    }
    return std::string{};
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
        const auto all_plugins = plugins::PluginScanner::global().listed_descriptors();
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

    if (dev != nullptr) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0F);
        if (ImGui::BeginCombo("##preset_loader", "Presets...")) {
            // M22: user presets (every plugin), then the factory presets.
            const std::string plugin_id = current_plugin_id(*strip);
            const auto user = core::list_user_presets(plugin_id);
            if (ImGui::Selectable("Save current settings as preset...", false)) {
                preset_name_buf_.fill('\0');
                open_save_preset_popup_ = true;
            }
            if (!user.empty()) {
                ImGui::SeparatorText("User presets");
            }
            for (const auto& info : user) {
                ImGui::PushID(info.path.string().c_str());
                if (ImGui::Selectable(info.name.c_str(), false)) {
                    core::UserPresetData data;
                    if (core::load_user_preset(info.path, data)) {
                        (void)audio::apply_user_preset(*dev, strip->track_id(), selected_slot_index_,
                                                       data, bus_, engine_);
                    }
                }
                if (ImGui::BeginPopupContextItem("##user_preset_ctx")) {
                    if (ImGui::MenuItem("Delete preset")) {
                        (void)core::delete_user_preset(info.path);
                    }
                    ImGui::EndPopup();
                }
                ImGui::PopID();
            }
            if (dev->preset_count() > 0U) {
                ImGui::SeparatorText("Factory presets");
            }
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

    if (open_save_preset_popup_) {
        ImGui::OpenPopup("Save preset");
        open_save_preset_popup_ = false;
    }
    if (ImGui::BeginPopupModal("Save preset", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextDisabled("Saves the settings of this device so you can load them in any project.");
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0F);
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere();
        }
        const bool enter = ImGui::InputText("Name", preset_name_buf_.data(), preset_name_buf_.size(),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        const bool can_save = preset_name_buf_[0] != '\0' && dev != nullptr;
        ImGui::BeginDisabled(!can_save);
        if (ImGui::Button("Save") || (enter && can_save)) {
            (void)core::save_user_preset(audio::capture_user_preset(
                *dev, current_plugin_id(*strip), std::string(preset_name_buf_.data())));
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // M24: sidechain key for effects that listen to one (FX inserts only)
    if (dev != nullptr && selected_slot_index_ >= 0 && dev->supports_sidechain()) {
        const core::ProjectModel& proj = bus_.model();
        const core::DeviceInstanceModel* model_dev = nullptr;
        if (strip->track_id() == 0) {
            const auto& slot = proj.master.inserts[static_cast<std::size_t>(selected_slot_index_)];
            model_dev = slot.has_value() ? &*slot : nullptr;
        } else if (const core::TrackModel* t = proj.find_track(strip->track_id())) {
            const auto& slot = t->inserts[static_cast<std::size_t>(selected_slot_index_)];
            model_dev = slot.has_value() ? &*slot : nullptr;
        }
        if (model_dev != nullptr) {
            const std::uint32_t key = model_dev->sidechain_track_id;
            const core::TrackModel* key_track = proj.find_track(key);
            const std::string label =
                "Key: " + (key != 0 && key_track != nullptr ? key_track->name : "own input");
            // Own line: the header row is already full in narrow docks.
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Sidechain");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0F);
            if (ImGui::BeginCombo("##sidechain", label.c_str())) {
                if (ImGui::Selectable("Own input (no sidechain)", key == 0)) {
                    (void)bus_.set_sidechain(strip->track_id(), selected_slot_index_, 0);
                }
                for (const core::TrackModel& cand : proj.tracks) {
                    if (cand.is_source() && proj.can_sidechain(strip->track_id(), cand.track_id)) {
                        ImGui::PushID(static_cast<int>(cand.track_id));
                        if (ImGui::Selectable(cand.name.c_str(), key == cand.track_id)) {
                            (void)bus_.set_sidechain(strip->track_id(), selected_slot_index_,
                                                     cand.track_id);
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Sidechain: the effect reacts to this track's signal (taken before "
                                  "its fader) instead of its own input");
            }
        }
    }

    if (dev != nullptr && plugin_editors_ != nullptr && dev->has_imgui_editor()) { // M26
        ImGui::SameLine();
        const bool is_open = plugin_editors_->is_open(strip->track_id(), selected_slot_index_);
        if (ImGui::SmallButton(is_open ? "Close editor" : "Open editor")) {
            if (is_open) {
                plugin_editors_->close(strip->track_id(), selected_slot_index_);
            } else {
                plugin_editors_->open(strip->track_id(), selected_slot_index_);
            }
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

void DevicePanel::draw_parameter(audio::ChannelStrip& strip, audio::AudioDevice& device,
                                 const audio::ParamInfo& info) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    float val = device.get_param_normalized(info.id);
    char formatted[48]{};
    device.format_param(info.id, val, formatted, sizeof(formatted));

    ImGui::PushID(static_cast<int>(info.id));
    ImGui::BeginGroup();
    widgets::KnobExtras extras;
    const auto format_fn = [&device, id = info.id](float v, char* buf, std::size_t size) {
        device.format_param(id, v, buf, size);
    };
    extras.hooks.format = format_fn;
    extras.hooks.parse = [&device, id = info.id, format_fn](const char* text, float* out) {
        float parsed = 0.0F;
        if (device.parse_param_text(id, text, parsed) ||
            core::parse_param_text(format_fn, text, parsed)) {
            *out = std::clamp(parsed, 0.0F, 1.0F);
            return true;
        }
        return false;
    };
    const audio::MidiLearn::Target learn_target{core::AutomationTargetKind::DeviceParam, strip.track_id(),
                                                selected_slot_index_, info.id};
    extras.hooks.menu_extra = midi_learn_menu(midi_learn_, bus_, learn_target);
    if (widgets::knob(info.name, &val, 0.0F, 1.0F, info.default_normalized, "%.2f",
                      40.0F * scale, &extras)) {
        if (extras.committed) {
            bus_.break_coalescing();
        }
        bus_.set_device_param(strip.track_id(), selected_slot_index_, info.id, val,
                              !extras.committed);
        if (extras.committed) {
            bus_.break_coalescing();
        }
        engine_.submit_command(audio::EngineCommand::make_device_param(
            strip.track_id(), static_cast<std::int8_t>(selected_slot_index_), info.id, val));
        device.format_param(info.id, val, formatted, sizeof(formatted));
    }
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(palette::kAccent), "%s", formatted);
    if (midi_learn_ != nullptr) { // M25: tiny badge for bound / learning controls
        if (midi_learn_->learning_target().has_value() && *midi_learn_->learning_target() == learn_target) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(palette::kAccent), "learning...");
        } else if (const auto* map = midi_learn_->mapping_for(learn_target)) {
            ImGui::TextDisabled("CC %u", static_cast<unsigned>(map->cc));
        }
    }
    ImGui::EndGroup();
    ImGui::PopID();
}

void DevicePanel::draw_sampler_summary(std::uint32_t track_id) {
    const core::TrackModel* track = bus_.model().find_track(track_id);
    if (track == nullptr || !track->instrument.has_value() || !core::is_sampler(*track->instrument)) {
        return;
    }
    const std::size_t zones = track->instrument->samples.size();
    const std::string first = zones == 0 ? std::string("No sample: open the sampler, or drop an audio file here")
                              : zones == 1 ? track->instrument->samples.front().name
                                           : std::to_string(zones) + " zones";
    const bool frozen = track->frozen;
    if (ImGui::Button("Open Sampler") && open_sampler_) {
        open_sampler_(track_id);
    }
    ImGui::SetItemTooltip("Waveform, loop points, slices, zones and recording");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", first.c_str());
    if (!frozen && ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("BACCAN_WAV_PATH")) {
            const auto* path = static_cast<const char*>(payload->Data);
            if (path != nullptr && payload->DataSize > 1) {
                const std::filesystem::path file(path);
                if (audio::sampler::load_sample(bus_, track_id, file).ok && open_sampler_) {
                    open_sampler_(track_id);
                }
            }
        }
        ImGui::EndDragDropTarget();
    }
}

void DevicePanel::draw_player_summary(std::uint32_t track_id) {
    const core::TrackModel* track = bus_.model().find_track(track_id);
    if (track == nullptr || !track->instrument.has_value() || !core::is_player(*track->instrument)) {
        return;
    }
    if (ImGui::Button("Open Player") && open_player_) {
        open_player_(track_id);
    }
    ImGui::SetItemTooltip("Pick a sound, see who made it, shape it");
    ImGui::SameLine();
    const auto& sound = track->instrument->sound;
    if (sound.has_value()) {
        ImGui::TextDisabled("%s  -  %s", sound->instrument_name.c_str(),
                            sound->authors.empty() ? "author not stated" : sound->authors.front().c_str());
    } else {
        ImGui::TextDisabled("No sound loaded: open the player");
    }
}

void DevicePanel::draw_parameters(audio::ChannelStrip& strip, audio::AudioDevice& device) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float cell_w = 88.0F * scale;
    const std::uint32_t count = device.param_count();

    // Devices with sample slots (the drum machine) get the pad editor first; the parameters that
    // shape one slot's sample are shown there instead of in the grid below.
    const bool has_slots = device.sample_slot_count() > 0U && selected_slot_index_ == -1;
    if (has_slots) {
        drum_pads_.draw(strip.track_id(), device, [&](const audio::ParamInfo& info) {
            draw_parameter(strip, device, info);
        });
    }
    if (device.accepts_sample_zones() && selected_slot_index_ == -1) {
        draw_sampler_summary(strip.track_id());
        draw_player_summary(strip.track_id());
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const int cols = std::max(1, static_cast<int>(avail_w / cell_w));

    std::string_view current_group;
    int col_in_group = 0;

    for (std::uint32_t i = 0; i < count; ++i) {
        const audio::ParamInfo info = device.param_info(i);
        if (has_slots && info.sample_slot >= 0) {
            continue;
        }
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

        draw_parameter(strip, device, info);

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

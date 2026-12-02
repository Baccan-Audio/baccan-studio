#include "ui/panels/device_panel.hpp"

#include "audio/sampler_service.hpp"
#include "baccan_fx/analyzer_ui.hpp"
#include "core/device_gesture.hpp"
#include "ui/midi_learn_menu.hpp"

#include "audio/device_presets.hpp"
#include "core/param_text.hpp"
#include "core/user_presets.hpp"

#include "core/paths.hpp"
#include "plugins/plugin_scanner.hpp"
#include "ui/icons.hpp"
#include "ui/fonts.hpp"
#include "ui/kit.hpp"
#include "ui/panels/routing_controls.hpp"
#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <span>
#include <cstdio>
#include <string>

namespace baccan::ui {

DevicePanel::DevicePanel(audio::AudioEngine& engine, core::CommandBus& command_bus) noexcept
    : engine_(engine)
    , bus_(command_bus)
    , drum_pads_(engine, command_bus)
    , frame_(engine, command_bus) {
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
    if (strip == nullptr && !engine_.graph().strips().empty()) {
        // The track went away (or never existed in this project): show the first one.
        const audio::ChannelStrip& first = *engine_.graph().strips().front();
        select_slot(first.track_id(), first.kind() == audio::TrackKind::Instrument ? -1 : 0);
        strip = engine_.graph().find_strip(selected_track_id_);
    }

    // The track picker leaves room for the rescan button on the same row.
    ImGui::SetNextItemWidth(std::max(ImGui::GetFrameHeight() * 2.0F,
                                     std::min(ImGui::GetFontSize() * 10.0F, ImGui::GetContentRegionAvail().x -
                                                                                kit::icon_button_width() -
                                                                                ImGui::GetStyle().ItemSpacing.x)));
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

    kit::same_line_or_wrap(kit::icon_button_width());
    if (kit::icon_button("scan", icons::kRefreshCw, "Scan for plugins")) {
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


// ---- Inspector sections (stage 2): what the selected track has, top to bottom -----------------

namespace {

/// The power button of an effect's row (`routing::power_button`), at its right end.
struct RowPower {
    const core::ProjectModel& project;
    std::uint32_t track_id = 0;
    int slot = 0;
    bool clicked = false; ///< out
};

/// A row of the instrument / effects list: a card-like selectable with an icon, a name and a
/// detail line, plus a power button for an effect (dim while it is bypassed). Returns true when
/// the row itself is clicked.
bool device_row(const char* id, const char* icon, const std::string& name, const std::string& detail, bool selected,
                bool placeholder, RowPower* power = nullptr) {
    const Tokens t = live_tokens();
    const float s = kit::scale();
    const float w = ImGui::GetContentRegionAvail().x;
    const core::DeviceInstanceModel* effect =
        power != nullptr ? routing::insert_model(power->project, power->track_id, power->slot) : nullptr;
    const bool off = effect != nullptr && effect->bypassed;
    const float power_w = effect != nullptr ? ImGui::GetFrameHeight() + 4.0F * s : 0.0F;
    const float line = ImGui::GetTextLineHeight();
    float detail_h = 0.0F;
    {
        const fonts::Scoped small(fonts::regular(), fonts::kCaption);
        detail_h = detail.empty() ? 0.0F : ImGui::GetTextLineHeight();
    }
    const float h = std::max(ImGui::GetFrameHeight(), line + detail_h + 10.0F * s);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    const bool clicked = ImGui::InvisibleButton("##row", ImVec2(std::max(1.0F, w - power_w), h));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + h);
    const float r = 6.0F * s;
    if (placeholder) {
        dl->AddRect(p0, p1, hovered ? t.text_dim : t.hairline, r, 1.0F);
    } else {
        dl->AddRectFilled(p0, p1, hovered ? mix(t.card, t.text, 0.05F) : t.card, r);
        dl->AddRect(p0, p1, selected ? t.accent : t.hairline, r, selected ? 1.5F * s : 1.0F);
    }
    const float icon_box = std::min(h - 10.0F * s, 26.0F * s);
    float x = p0.x + 8.0F * s;
    if (icon != nullptr) {
        const ImVec2 b0(x, p0.y + (h - icon_box) * 0.5F);
        if (!placeholder) {
            dl->AddRectFilled(b0, ImVec2(b0.x + icon_box, b0.y + icon_box),
                              with_alpha(off ? t.text_faint : t.accent, 0.18F), 4.0F * s);
        }
        const ImVec2 is = ImGui::CalcTextSize(icon);
        dl->AddText(ImVec2(std::floor(b0.x + (icon_box - is.x) * 0.5F), std::floor(b0.y + (icon_box - is.y) * 0.5F)),
                    placeholder ? t.text_dim : (off ? t.text_faint : t.accent), icon);
        x += icon_box + 8.0F * s;
    }
    const float room = std::max(0.0F, p1.x - power_w - x - 8.0F * s);
    const float ty = p0.y + (h - line - detail_h) * 0.5F;
    const std::string shown = kit::elide(name, room);
    {
        const fonts::Scoped strong(placeholder ? fonts::regular() : fonts::strong(), fonts::kBody);
        dl->AddText(ImVec2(x, ty), placeholder || off ? t.text_dim : t.text, shown.c_str());
    }
    if (!detail.empty()) {
        const fonts::Scoped small(fonts::regular(), fonts::kCaption);
        // "Bypassed" comes first, so a narrow row never cuts it off.
        const std::string text = off ? "Bypassed \xc2\xb7 " + detail : detail;
        dl->AddText(ImVec2(x, ty + line), off ? t.warning : t.text_dim, kit::elide(text, room).c_str());
    }
    if (hovered && (shown != name)) {
        ImGui::SetTooltip("%s", name.c_str());
    }
    if (effect != nullptr) {
        // Same top and height as the row, so the next row starts where it would anyway.
        ImGui::SetCursorScreenPos(ImVec2(p1.x - power_w, p0.y));
        power->clicked = routing::power_button(power->project, power->track_id, power->slot, power_w, h);
    }
    ImGui::PopID();
    return clicked;
}

/// "label ........ value" on one line, the value right-aligned (both elided to fit).
void property_row(const char* label, const std::string& value) {
    const float x0 = ImGui::GetCursorPosX();
    const float w = ImGui::GetContentRegionAvail().x;
    const float label_w = std::min(ImGui::CalcTextSize(label).x, w * 0.5F);
    kit::text_fit(label, label_w, tokens().text_dim);
    const std::string shown = kit::elide(value, std::max(0.0F, w - label_w - ImGui::GetStyle().ItemSpacing.x));
    const float vw = ImGui::CalcTextSize(shown.c_str()).x;
    ImGui::SameLine(x0 + std::max(label_w + ImGui::GetStyle().ItemSpacing.x, w - vw));
    ImGui::TextUnformatted(shown.c_str());
    if (shown != value && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", value.c_str());
    }
}

} // namespace

float DevicePanel::piano_strip_height() {
    const ImGuiStyle& style = ImGui::GetStyle();
    return ImGui::GetFrameHeight() + style.ItemSpacing.y + 26.0F * style.FontScaleDpi + style.ItemSpacing.y;
}

void DevicePanel::draw() {
    audio::ChannelStrip* strip = engine_.graph().find_strip(selected_track_id_);
    if (strip == nullptr) {
        kit::text_fit("No track selected: click a track header or a mixer strip.", 0.0F, tokens().text_dim);
        return;
    }
    // Everything scrolls above the keyboard strip, which keeps its place at the bottom. In a short
    // panel the strip keeps only its row of controls (the computer keyboard still plays).
    const float avail_h = ImGui::GetContentRegionAvail().y;
    show_keys_ = avail_h >= piano_strip_height() + ImGui::GetFrameHeight() * 8.0F;
    const float strip_h = show_keys_ ? piano_strip_height() : ImGui::GetFrameHeightWithSpacing();
    const float body_h = std::max(ImGui::GetFrameHeight() * 2.0F, avail_h - strip_h);
    if (ImGui::BeginChild("##inspector_body", ImVec2(0.0F, body_h), ImGuiChildFlags_None)) {
        draw_track_sections(*strip);
        draw_device_section(*strip);
    }
    ImGui::EndChild();
    draw_piano_strip(engine_.active_midi_track_id());
}

void DevicePanel::draw_track_sections(audio::ChannelStrip& strip) {
    const std::uint32_t tid = strip.track_id();
    const audio::TrackKind kind = strip.kind();
    const core::TrackModel* track = bus_.model().find_track(tid);
    const char* kind_name = kind == audio::TrackKind::Instrument ? "Instrument track"
                            : kind == audio::TrackKind::Audio    ? "Audio track"
                            : kind == audio::TrackKind::Aux      ? "Aux return"
                            : kind == audio::TrackKind::Group    ? "Group track"
                                                                 : "Master";
    kit::title(strip.name());
    kit::caption(kind_name);
    ImGui::Spacing();

    const auto select = [&](int slot) {
        select_slot(tid, slot);
        reveal_device();
        if (kind == audio::TrackKind::Instrument) {
            engine_.set_active_midi_track_id(tid);
        }
    };
    const auto format_of = [](const std::string& plugin_id) -> std::string {
        if (plugin_id.empty()) {
            return {};
        }
        const auto desc = plugins::PluginScanner::global().find_descriptor(plugin_id);
        if (!desc.has_value() || desc->format == plugins::PluginFormat::Builtin) {
            return "Built-in";
        }
        return desc->format == plugins::PluginFormat::Clap ? (desc->is_yabridge ? "CLAP (yabridge)" : "CLAP")
                                                            : (desc->is_yabridge ? "VST3 (yabridge)" : "VST3");
    };
    const auto slot_plugin = [&](int slot) -> std::string {
        if (tid == audio::ChannelStrip::kMasterTrackId) {
            const auto& ins = bus_.model().master.inserts;
            return slot >= 0 && static_cast<std::size_t>(slot) < ins.size() && ins[static_cast<std::size_t>(slot)]
                       ? ins[static_cast<std::size_t>(slot)]->plugin_id
                       : std::string{};
        }
        if (track == nullptr) {
            return {};
        }
        if (slot < 0) {
            return track->instrument.has_value() ? track->instrument->plugin_id : std::string{};
        }
        const auto& ins = track->inserts;
        return static_cast<std::size_t>(slot) < ins.size() && ins[static_cast<std::size_t>(slot)]
                   ? ins[static_cast<std::size_t>(slot)]->plugin_id
                   : std::string{};
    };

    // ---- Instrument
    if (kind == audio::TrackKind::Instrument) {
        kit::caption("Instrument");
        const audio::AudioDevice* dev = strip.device_at_slot(-1);
        const bool loading = dev == nullptr && engine_.graph().is_slot_loading(tid, -1);
        const std::string name = dev != nullptr ? dev->name() : (loading ? "Loading..." : "No instrument");
        if (device_row("inst", icons::kPiano, name, dev != nullptr ? format_of(slot_plugin(-1)) : "Click to choose one",
                       selected_slot_index_ == -1, dev == nullptr && !loading)) {
            select(-1);
        }
        ImGui::Spacing();
    }

    // ---- Effects: the slots in use, then one row to add an effect in the first free slot
    kit::caption("Effects");
    constexpr int kInserts = static_cast<int>(audio::ChannelStrip::kMaxInserts);
    int first_free = -1;
    int toggle_slot = -1; // the effect whose power button was clicked; applied after the rows
    for (int i = 0; i < kInserts; ++i) {
        const audio::AudioDevice* dev = strip.device_at_slot(i);
        const bool loading = dev == nullptr && engine_.graph().is_slot_loading(tid, i);
        char id[16];
        std::snprintf(id, sizeof id, "fx%d", i);
        char where[24];
        std::snprintf(where, sizeof where, "Insert %d", i + 1);
        if (dev != nullptr || loading) {
            const std::string detail = std::string(where) + (dev != nullptr ? " \xc2\xb7 " + format_of(slot_plugin(i)) : "");
            RowPower power{bus_.model(), tid, i};
            if (device_row(id, icons::kSlidersHorizontal, dev != nullptr ? dev->name() : "Loading...", detail,
                           selected_slot_index_ == i, false, &power)) {
                select(i);
            }
            if (power.clicked) {
                toggle_slot = i;
            }
        } else if (first_free < 0) {
            first_free = i;
        } else if (selected_slot_index_ == i) {
            // An empty slot chosen elsewhere (a mixer strip): shown so it is clear what is edited.
            if (device_row(id, nullptr, std::string("Empty ") + where, "Choose a plugin below", true, true)) {
                select(i);
            }
        }
    }
    if (first_free >= 0) {
        char detail[32];
        std::snprintf(detail, sizeof detail, "Into insert %d", first_free + 1);
        if (device_row("add_fx", icons::kPlus, "Add effect", selected_slot_index_ == first_free ? "Choose a plugin below" : detail,
                       selected_slot_index_ == first_free, true)) {
            select(first_free);
        }
    }
    if (const core::DeviceInstanceModel* effect = routing::insert_model(bus_.model(), tid, toggle_slot)) {
        (void)bus_.set_device_bypass(tid, toggle_slot, !effect->bypassed);
        track = bus_.model().find_track(tid); // the command replaced the model
    }
    ImGui::Spacing();

    // ---- Routing: output and sends (Source and Group tracks)
    const bool routed = kind == audio::TrackKind::Instrument || kind == audio::TrackKind::Audio ||
                        kind == audio::TrackKind::Group;
    if (routed && track != nullptr) {
        kit::caption("Routing");
        const float x0 = ImGui::GetCursorPosX();
        const float w = ImGui::GetContentRegionAvail().x;
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Output");
        ImGui::SameLine(x0 + std::min(w * 0.35F, ImGui::GetFontSize() * 5.0F));
        routing::output_combo(bus_, tid, std::max(ImGui::GetFrameHeight(), ImGui::GetContentRegionAvail().x));
        for (std::uint8_t i = 0; i < 2; ++i) {
            (void)routing::send_row(bus_, engine_, midi_learn_, strip, i, ImGui::GetContentRegionAvail().x);
        }
        if (routing::sends_in_use(strip) == 0) {
            ImGui::PushStyleColor(ImGuiCol_Text, tokens().text_faint);
            ImGui::TextWrapped("No sends: add one from the track's menu (right-click its header)");
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
    }

    // ---- The clip selected on the Timeline, when it is on this track
    if (clip_selection_) {
        const auto [clip_track, clip_id] = clip_selection_();
        const core::ClipModel* clip = clip_track == tid ? bus_.model().find_clip(clip_track, clip_id) : nullptr;
        if (clip != nullptr) {
            kit::caption(("Clip \xc2\xb7 " + clip->name).c_str());
            const auto& tmap = bus_.model().transport.tempo_map();
            const double bar_beats = std::max(1.0, static_cast<double>(tmap.bar_at(clip->start_beat).beats_per_bar));
            char text[64];
            const double bars = clip->length_beats / bar_beats;
            if (std::fabs(bars - std::round(bars)) < 1e-6) {
                std::snprintf(text, sizeof text, "%.0f bar%s", bars, std::fabs(bars - 1.0) < 1e-6 ? "" : "s");
            } else {
                std::snprintf(text, sizeof text, "%.2f beats", clip->length_beats);
            }
            property_row("Length", text);
            const auto start = tmap.bar_at(clip->start_beat);
            std::snprintf(text, sizeof text, "bar %d", start.bar);
            property_row("Starts at", text);
            if (clip->kind == core::ClipKind::Midi) {
                property_row("Notes", std::to_string(clip->notes.size()));
            } else {
                property_row("File", std::filesystem::path(clip->audio_path).filename().string());
                std::snprintf(text, sizeof text, "%+.1f dB", static_cast<double>(clip->gain_db));
                property_row("Gain", text);
            }
            if (clip->muted) {
                property_row("State", "Deactivated");
            }
            ImGui::PushStyleColor(ImGuiCol_Text, tokens().text_faint);
            ImGui::TextWrapped("Double-click a clip to edit it \xc2\xb7 right-click for more");
            ImGui::PopStyleColor();
            ImGui::Spacing();
        }
    }
    ImGui::Separator();
}

void DevicePanel::draw_device_section(audio::ChannelStrip& strip) {
    audio::ChannelStrip* const strip_ptr = &strip;
    if (reveal_device_) { // a device line was clicked: its editor comes into view
        ImGui::SetScrollHereY(0.0F);
        reveal_device_ = false;
    }
    audio::AudioDevice* dev = strip.device_at_slot(selected_slot_index_);
    {
        char where[32];
        if (selected_slot_index_ == -1) {
            std::snprintf(where, sizeof where, "Instrument");
        } else {
            std::snprintf(where, sizeof where, "Insert %d", selected_slot_index_ + 1);
        }
        const std::string heading = std::string(strip.name()) + "  \xc2\xb7  " + where;
        kit::caption(heading.c_str());
    }
    // Any slot, including an empty insert after a free one (a drop-down when narrow).
    {
        constexpr int kNumInserts = static_cast<int>(audio::ChannelStrip::kMaxInserts);
        static constexpr std::array<kit::Choice, 1 + kNumInserts> kSlots = {{
            {"Inst", nullptr, "The instrument"},
            {"FX 1", nullptr, "Insert effect 1"},
            {"FX 2", nullptr, "Insert effect 2"},
            {"FX 3", nullptr, "Insert effect 3"},
            {"FX 4", nullptr, "Insert effect 4"},
        }};
        const bool has_instrument = strip.kind() == audio::TrackKind::Instrument;
        const std::span<const kit::Choice> slots = has_instrument ? std::span<const kit::Choice>(kSlots)
                                                                  : std::span<const kit::Choice>(kSlots).subspan(1);
        float slots_w = 0.0F;
        for (const kit::Choice& c : slots) {
            slots_w += kit::button_width(c.label);
        }
        int slot = selected_slot_index_ + (has_instrument ? 1 : 0);
        if (kit::segmented("##slot", &slot, slots, std::min(slots_w, ImGui::GetContentRegionAvail().x))) {
            select_slot(strip.track_id(), slot - (has_instrument ? 1 : 0));
            dev = strip.device_at_slot(selected_slot_index_);
        }
    }
    const float device_w = std::min(ImGui::GetFontSize() * 15.0F, ImGui::GetContentRegionAvail().x);
    ImGui::SetNextItemWidth(std::min(device_w, ImGui::GetContentRegionAvail().x));
    const bool loading =
        dev == nullptr && engine_.graph().is_slot_loading(strip_ptr->track_id(), selected_slot_index_);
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
                bus_.load_device(strip_ptr->track_id(), selected_slot_index_, pd.id);
                dev = strip_ptr->device_at_slot(selected_slot_index_);
            }
        }

        if (dev != nullptr && ImGui::Selectable("(Remove Device)", false)) {
            if (plugin_windows_ != nullptr) {
                plugin_windows_->close_window_for_device(dev);
            }
            bus_.load_device(strip_ptr->track_id(), selected_slot_index_, "");
            dev = nullptr;
        }
        ImGui::EndCombo();
    }

    // M24: sidechain key for effects that listen to one (FX inserts only)
    if (dev != nullptr && selected_slot_index_ >= 0 && dev->supports_sidechain()) {
        const core::ProjectModel& proj = bus_.model();
        const core::DeviceInstanceModel* model_dev = nullptr;
        if (strip_ptr->track_id() == 0) {
            const auto& slot = proj.master.inserts[static_cast<std::size_t>(selected_slot_index_)];
            model_dev = slot.has_value() ? &*slot : nullptr;
        } else if (const core::TrackModel* t = proj.find_track(strip_ptr->track_id())) {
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
            kit::same_line_or_wrap(std::min(ImGui::GetFontSize() * 14.0F, ImGui::GetContentRegionAvail().x));
            ImGui::SetNextItemWidth(std::min(ImGui::GetFontSize() * 14.0F, ImGui::GetContentRegionAvail().x));
            if (ImGui::BeginCombo("##sidechain", label.c_str())) {
                if (ImGui::Selectable("Own input (no sidechain)", key == 0)) {
                    (void)bus_.set_sidechain(strip_ptr->track_id(), selected_slot_index_, 0);
                }
                for (const core::TrackModel& cand : proj.tracks) {
                    if (cand.is_source() && proj.can_sidechain(strip_ptr->track_id(), cand.track_id)) {
                        ImGui::PushID(static_cast<int>(cand.track_id));
                        if (ImGui::Selectable(cand.name.c_str(), key == cand.track_id)) {
                            (void)bus_.set_sidechain(strip_ptr->track_id(), selected_slot_index_,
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

    // The editor frame (stage 3): identity, presets, A/B, randomise, bypass, menu.
    if (dev != nullptr) {
        ImGui::Spacing();
        const bool has_editor = plugin_editors_ != nullptr && dev->has_imgui_editor();
        const bool window_open = has_editor && plugin_editors_->is_open(strip_ptr->track_id(), selected_slot_index_);
        const panels::EditorFrame::Request req = frame_.draw_header(
            strip_ptr->track_id(), selected_slot_index_, *dev, panels::EditorFrame::Place::Inspector, window_open,
            has_editor);
        if (req.pop_out) {
            plugin_editors_->open(strip_ptr->track_id(), selected_slot_index_);
        } else if (req.dock) {
            plugin_editors_->close(strip_ptr->track_id(), selected_slot_index_);
        }
    }

    if (dev != nullptr && dev->has_gui() && plugin_windows_ != nullptr) {
        kit::same_line_or_wrap(kit::button_width("Close GUI"));
        const bool is_open = plugin_windows_->is_window_open(dev);
        if (ImGui::SmallButton(is_open ? "Close GUI" : "Open GUI")) {
            if (is_open) {
                plugin_windows_->close_window_for_device(dev);
            } else {
                (void)plugin_windows_->open_window_for_device(dev);
            }
        }
    }


    if (dev != nullptr) {
        const core::DeviceInstanceModel* model = nullptr;
        if (const core::TrackModel* t = bus_.model().find_track(strip_ptr->track_id());
            t != nullptr && selected_slot_index_ >= 0) {
            const auto& slot = t->inserts[static_cast<std::size_t>(selected_slot_index_)];
            model = slot.has_value() ? &*slot : nullptr;
        } else if (strip_ptr->track_id() == 0 && selected_slot_index_ >= 0) {
            const auto& slot = bus_.model().master.inserts[static_cast<std::size_t>(selected_slot_index_)];
            model = slot.has_value() ? &*slot : nullptr;
        }
        const bool bypassed = model != nullptr && model->bypassed;
        if (bypassed) { // the settings stay editable, but read as "not in use"
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.55F);
        }
        ImGui::Spacing();
        if (plugin_editors_ != nullptr && dev->has_imgui_editor()) {
            draw_embedded_editor(strip, *dev);
        } else {
            draw_parameters(strip, *dev);
        }
        if (bypassed) {
            ImGui::PopStyleVar();
        }
    } else {
        kit::text_fit("No plugin in this slot: choose one above.", 0.0F, tokens().text_dim);
    }
}

void DevicePanel::draw_embedded_editor(audio::ChannelStrip& strip, audio::AudioDevice& device) {
    const std::uint32_t track_id = strip.track_id();
    const int slot = selected_slot_index_;
    if (plugin_editors_->is_open(track_id, slot)) {
        kit::text_fit("The editor is open in its own window.", 0.0F, tokens().text_dim);
        if (kit::button("Back to the Inspector")) {
            plugin_editors_->close(track_id, slot);
        }
        return;
    }
    const auto to_engine = [this, track_id, slot](std::uint32_t param_id, float value) {
        engine_.submit_command(
            audio::EngineCommand::make_device_param(track_id, static_cast<std::int8_t>(slot), param_id, value));
    };
    // The engine follows only what the project accepted (a frozen track refuses edits).
    const fx::ParamSetter setter = [this, track_id, slot, &to_engine](std::uint32_t param_id, float value) {
        if (bus_.set_device_param(track_id, slot, param_id, value, true)) {
            to_engine(param_id, value);
        }
    };
    const fx::ParamBatchSetter batch = [this, track_id, slot, &to_engine](
                                           std::span<const std::pair<std::uint32_t, float>> params, const char* label,
                                           bool gesture) {
        if (core::set_device_params_gesture(bus_, track_id, slot, params, label, gesture)) {
            for (const auto& [param_id, value] : params) {
                to_engine(param_id, value);
            }
        }
    };
    const float s = ImGui::GetStyle().FontScaleDpi;
    const float w = ImGui::GetContentRegionAvail().x;
    const std::string_view id = device.id();
    ImGui::PushID("embedded_editor");
    if (id == "baccan.compressor" || id == "baccan.limiter") {
        // sizes itself from the width (cards stack in a narrow Inspector, which scrolls)
        (void)fx::draw_analyzer_editor(device, ImVec2(w, 0.0F), setter, batch);
    } else {
        // the canvases fill what they are given: a height that suits the width
        // The Voice has two rows of module controls under its curve: it gets more height.
        const float h = id == "baccan.voice" ? std::clamp(w * 1.9F, 560.0F * s, 860.0F * s)
                                             : std::clamp(w * 1.3F, 420.0F * s, 680.0F * s);
        // What still does not fit scrolls inside the editor instead of being cut off.
        if (ImGui::BeginChild("##editor", ImVec2(w, h), ImGuiChildFlags_None, ImGuiWindowFlags_None)) {
            (void)fx::draw_analyzer_editor(device, ImGui::GetContentRegionAvail(), setter, batch);
        }
        ImGui::EndChild();
    }
    ImGui::PopID();
    // One mouse gesture (a slider drag, a handle) is one undo step.
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        bus_.break_coalescing();
    }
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
    extras.width = 70.0F * scale; // the grid cell (88 px) less the gap: room for the label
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
    kit::text_fit(formatted, extras.width, tokens().accent);
    if (midi_learn_ != nullptr) { // M25: tiny badge for bound / learning controls
        if (midi_learn_->learning_target().has_value() && *midi_learn_->learning_target() == learn_target) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().accent), "learning...");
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
    if (kit::button((std::string(icons::kAudioWaveform) + "  Open Sampler").c_str()) && open_sampler_) {
        open_sampler_(track_id);
    }
    ImGui::SetItemTooltip("Waveform, loop points, slices, zones and recording");
    kit::same_line_or_wrap(ImGui::GetFontSize() * 6.0F);
    kit::text_fit(first, 0.0F, tokens().text_dim);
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
    if (kit::button((std::string(icons::kLibrary) + "  Open Baciccia").c_str()) && open_player_) {
        open_player_(track_id);
    }
    ImGui::SetItemTooltip("Pick a sound, see who made it, shape it");
    kit::same_line_or_wrap(ImGui::GetFontSize() * 6.0F);
    const auto& sound = track->instrument->sound;
    if (sound.has_value()) {
        kit::text_fit(sound->instrument_name + "  -  " +
                          (sound->authors.empty() ? std::string("author not stated") : sound->authors.front()),
                      0.0F, tokens().text_dim);
    } else {
        kit::text_fit("No sound loaded: open Baciccia", 0.0F, tokens().text_dim);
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

    // One card per parameter group, in the order the groups first appear (a device that declares a
    // group's parameters in two runs still gets one card), reflowing 3 -> 2 -> 1 columns.
    std::vector<std::string_view> groups;
    for (std::uint32_t i = 0; i < count; ++i) {
        const audio::ParamInfo info = device.param_info(i);
        if ((has_slots && info.sample_slot >= 0) || info.midi_controller) {
            continue;
        }
        const std::string_view grp =
            info.group != nullptr && *info.group != '\0' ? std::string_view(info.group) : std::string_view("General");
        if (std::ranges::find(groups, grp) == groups.end()) {
            groups.push_back(grp);
        }
    }
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float gap = 8.0F * scale;
    const float min_card = 3.0F * cell_w + 2.0F * ImGui::GetStyle().WindowPadding.x;
    const int columns = std::clamp(static_cast<int>((avail_w + gap) / (min_card + gap)), 1, 3);
    const float card_w = std::floor((avail_w - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns));
    const int per_row = std::max(1, static_cast<int>((card_w - 2.0F * ImGui::GetStyle().WindowPadding.x + 4.0F) / cell_w));
    int col = 0;
    for (const std::string_view grp : groups) {
        if (col > 0) {
            ImGui::SameLine(0.0F, gap);
        }
        const std::string label(grp);
        ImGui::BeginGroup();
        if (kit::begin_card(("##card_" + label).c_str(), label.c_str(), ImVec2(card_w, 0.0F))) {
            const float inner = ImGui::GetContentRegionAvail().x;
            (void)panels::draw_group_picture(device, label.c_str(), ImVec2(inner, 52.0F * scale));
            int in_row = 0;
            for (std::uint32_t i = 0; i < count; ++i) {
                const audio::ParamInfo info = device.param_info(i);
                const std::string_view g = info.group != nullptr && *info.group != '\0' ? std::string_view(info.group)
                                                                                        : std::string_view("General");
                if (g != grp || (has_slots && info.sample_slot >= 0) || info.midi_controller) {
                    continue;
                }
                if (in_row > 0) {
                    ImGui::SameLine(0.0F, 18.0F * scale);
                }
                draw_parameter(strip, device, info);
                in_row = (in_row + 1) % per_row;
            }
        }
        kit::end_card();
        ImGui::EndGroup();
        col = (col + 1) % columns;
        if (col == 0) {
            ImGui::Dummy(ImVec2(0.0F, gap - ImGui::GetStyle().ItemSpacing.y));
        }
    }
}

void DevicePanel::draw_piano_strip(std::uint32_t target_track_id) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const audio::ChannelStrip* target = engine_.graph().find_strip(target_track_id);

    // One row that never wraps: octave and panic buttons at the right, the target elided before them.
    const float ib = kit::icon_button_width();
    const float sp = ImGui::GetStyle().ItemSpacing.x * 0.5F;
    char octave[8];
    std::snprintf(octave, sizeof octave, "C%d", base_octave_);
    const float octave_w = kit::readout_width(octave, "C0") + 2.0F * sp;
    const float right_w = ib + octave_w + ib + sp + ib;
    const float row_x = ImGui::GetCursorPosX();
    const float row_w = ImGui::GetContentRegionAvail().x;
    const char* target_name = target != nullptr ? target->name() : "None";
    ImGui::AlignTextToFramePadding();
    kit::text_fit(std::string(icons::kKeyboardMusic) + "  " + target_name, std::max(0.0F, row_w - right_w - sp),
                  tokens().text_dim);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("The computer keyboard and these keys play %s\nZ..M and Q..I play two octaves; "
                          "[ and ] (or - and =) change the octave",
                          target_name);
    }
    ImGui::SameLine(row_x + std::max(0.0F, row_w - right_w));
    if (kit::icon_button("oct_down", icons::kChevronLeft, "Octave down")) {
        set_base_octave(base_octave_ - 1);
    }
    ImGui::SameLine(0.0F, sp);
    ImGui::AlignTextToFramePadding();
    kit::readout(octave, "C0");
    ImGui::SetItemTooltip("Lowest key: C%d", base_octave_);
    ImGui::SameLine(0.0F, sp);
    if (kit::icon_button("oct_up", icons::kChevronRight, "Octave up")) {
        set_base_octave(base_octave_ + 1);
    }
    ImGui::SameLine(0.0F, sp);
    if (kit::icon_button("panic", icons::kVolumeX, "Panic: stop every note of this track")) {
        engine_.submit_command(audio::EngineCommand::make_all_notes_off(target_track_id));
        key_down_.fill(false);
        mouse_held_key_ = -1;
    }

    if (!show_keys_) {
        return;
    }
    static constexpr std::array<const char*, 13> kNoteLabels{
        {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B", "C+"}};
    static constexpr std::array<bool, 13> kIsBlack{
        {false, true, false, true, false, false, true, false, true, false, true, false, false}};

    const int base_midi = std::clamp((base_octave_ + 1) * 12, 12, 108);
    int newly_held = -1;
    // The 13 keys share the panel's width (at most 32 px each), so they never run past it.
    const float key_gap = 3.0F * scale;
    const float key_w = std::clamp((ImGui::GetContentRegionAvail().x - key_gap * 12.0F) / 13.0F, 8.0F * scale,
                                   32.0F * scale);

    for (std::size_t i = 0; i < kNoteLabels.size(); ++i) {
        const int midi_key = std::clamp(base_midi + static_cast<int>(i), 0, 127);
        const bool active =
            key_down_[static_cast<std::size_t>(midi_key)] || (mouse_held_key_ == midi_key);

        ImGui::PushID(midi_key);
        const ImVec2 k0 = ImGui::GetCursorScreenPos();
        const ImVec2 k_size(key_w, 26.0F * scale);
        ImGui::InvisibleButton("##key", k_size);
        const bool key_hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemActive()) {
            newly_held = midi_key;
        }
        const ImU32 base = kIsBlack[i] ? tokens().key_black : tokens().key_white;
        const ImU32 fill = active ? tokens().accent : (key_hovered ? mix(base, tokens().accent, 0.25F) : base);
        ImDrawList* kdl = ImGui::GetWindowDrawList();
        kdl->AddRectFilled(k0, ImVec2(k0.x + k_size.x, k0.y + k_size.y), fill, ImGui::GetStyle().FrameRounding);
        // The note name only when it fits inside the key (never clipped by its edge).
        const ImVec2 ts = ImGui::CalcTextSize(kNoteLabels[i]);
        if (ts.x + 2.0F * scale <= key_w) {
            kdl->AddText(ImVec2(std::floor(k0.x + (key_w - ts.x) * 0.5F), std::floor(k0.y + (k_size.y - ts.y) * 0.5F)),
                         text_on(fill), kNoteLabels[i]);
        }
        ImGui::SetItemTooltip("%s%d", kNoteLabels[i][1] == '+' ? "C" : kNoteLabels[i],
                              (midi_key / 12) - 1);
        ImGui::PopID();

        if (i + 1 < kNoteLabels.size()) {
            ImGui::SameLine(0.0F, key_gap);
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

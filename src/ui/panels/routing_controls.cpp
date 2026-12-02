#include "ui/panels/routing_controls.hpp"

#include "ui/icons.hpp"
#include "ui/kit.hpp"
#include "ui/midi_learn_menu.hpp"
#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace baccan::ui::routing {

void output_combo(core::CommandBus& bus, std::uint32_t track_id, float width) {
    const core::ProjectModel& proj = bus.model();
    const core::TrackModel* tm = proj.find_track(track_id);
    if (tm == nullptr) {
        return;
    }
    const core::TrackModel* cur = proj.find_track(tm->output_track_id);
    const std::string dest = tm->output_track_id != 0 && cur != nullptr ? cur->name : std::string("Master");
    // A narrow combo (a mixer strip) drops its arrow so the destination has the room.
    const bool narrow = width < ImGui::GetFontSize() * 8.0F;
    const float arrow = (narrow ? 0.0F : ImGui::GetFrameHeight()) + 2.0F * ImGui::GetStyle().FramePadding.x;
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo("##output", kit::elide("\xe2\x86\x92 " + dest, std::max(0.0F, width - arrow)).c_str(),
                          narrow ? ImGuiComboFlags_NoArrowButton : ImGuiComboFlags_None)) {
        if (ImGui::Selectable("Master", tm->output_track_id == 0)) {
            (void)bus.set_track_output(track_id, 0);
        }
        for (const core::TrackModel& g : proj.tracks) {
            if (g.kind == core::TrackCategory::Group && proj.can_route_to(track_id, g.track_id)) {
                ImGui::PushID(static_cast<int>(g.track_id));
                if (ImGui::Selectable(g.name.c_str(), tm->output_track_id == g.track_id)) {
                    (void)bus.set_track_output(track_id, g.track_id);
                }
                ImGui::PopID();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Output: %s\nWhere this track goes: the Master or a Group track", dest.c_str());
}

int sends_in_use(const audio::ChannelStrip& strip) noexcept {
    int n = 0;
    for (std::uint8_t i = 0; i < 2; ++i) {
        n += strip.send(i).target_aux_id != 0 ? 1 : 0;
    }
    return n;
}

bool send_row(core::CommandBus& bus, audio::AudioEngine& engine, audio::MidiLearn* learn, audio::ChannelStrip& strip,
              std::uint8_t index, float width) {
    const audio::SendSlot& slot = strip.send(index);
    if (slot.target_aux_id == 0) {
        return false;
    }
    const std::uint32_t tid = strip.track_id();
    const float s = kit::scale();
    const audio::ChannelStrip* aux = engine.graph().find_strip(slot.target_aux_id);
    const char* aux_name = aux != nullptr ? aux->name() : "Aux";

    ImGui::PushID(100 + index);
    const bool en = slot.enabled.load(std::memory_order_relaxed);
    const bool pre = slot.pre_fader.load(std::memory_order_relaxed);
    float send_db = slot.gain_db.load(std::memory_order_relaxed);

    char en_lbl[16];
    std::snprintf(en_lbl, sizeof(en_lbl), "S%u###en", static_cast<unsigned>(index + 1));
    const float pill_w = 28.0F * s;
    if (kit::toggle_pill(en_lbl, en, tokens().info, pill_w)) {
        (void)bus.configure_send(tid, index, slot.target_aux_id, send_db, pre, !en, false);
        engine.submit_command(audio::EngineCommand::make_send_enabled(tid, index, !en));
    }
    ImGui::SetItemTooltip("Send %u -> %s (%s). Click to %s.", static_cast<unsigned>(index + 1), aux_name,
                          en ? "on" : "bypassed", en ? "bypass it" : "turn it on");
    ImGui::SameLine(0.0F, 2.0F * s);
    if (kit::toggle_pill(pre ? "Pre###pre" : "Post###pre", pre, tokens().accent_lo, 36.0F * s)) {
        (void)bus.configure_send(tid, index, slot.target_aux_id, send_db, !pre, en, false);
        engine.submit_command(audio::EngineCommand::make_send_pre_fader(tid, index, !pre));
    }
    ImGui::SetItemTooltip(pre ? "Pre-fader: the send ignores the track's fader. Click for post-fader."
                              : "Post-fader: the send follows the track's fader. Click for pre-fader.");
    ImGui::SameLine(0.0F, 2.0F * s);
    ImGui::SetNextItemWidth(std::max(ImGui::GetFrameHeight(), width - pill_w - 36.0F * s - 4.0F * s));
    if (ImGui::SliderFloat("##send_db", &send_db, audio::ChannelStrip::kMinGainDb, audio::ChannelStrip::kMaxGainDb,
                           "%.0f dB")) {
        (void)bus.configure_send(tid, index, slot.target_aux_id, send_db, pre, en, true);
        engine.submit_command(audio::EngineCommand::make_send_gain_db(tid, index, send_db));
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        bus.break_coalescing();
    }
    {
        auto hooks = widgets::number_hooks("%.1f dB");
        hooks.menu_extra =
            midi_learn_menu(learn, bus, {core::AutomationTargetKind::SendGain, tid, static_cast<int>(index), 0});
        if (widgets::value_context_menu("##send_ctx", &send_db, audio::ChannelStrip::kMinGainDb,
                                        audio::ChannelStrip::kMaxGainDb, 0.0F, &hooks)) {
            bus.break_coalescing();
            (void)bus.configure_send(tid, index, slot.target_aux_id, send_db, pre, en, false);
            engine.submit_command(audio::EngineCommand::make_send_gain_db(tid, index, send_db));
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Send to %s: %.1f dB (%s)", aux_name, static_cast<double>(send_db),
                          pre ? "pre-fader" : "post-fader");
    }
    ImGui::PopID();
    return true;
}

const core::DeviceInstanceModel* insert_model(const core::ProjectModel& project, std::uint32_t track_id,
                                             int slot_index) noexcept {
    if (slot_index < 0) {
        return nullptr;
    }
    const auto slot = static_cast<std::size_t>(slot_index);
    if (track_id == audio::ChannelStrip::kMasterTrackId) {
        const auto& inserts = project.master.inserts;
        return slot < inserts.size() && inserts[slot].has_value() ? &*inserts[slot] : nullptr;
    }
    const core::TrackModel* track = project.find_track(track_id);
    return track != nullptr && slot < track->inserts.size() && track->inserts[slot].has_value()
               ? &*track->inserts[slot]
               : nullptr;
}

bool power_button(const core::ProjectModel& project, std::uint32_t track_id, int slot_index, float width,
                  float height) {
    const core::DeviceInstanceModel* device = insert_model(project, track_id, slot_index);
    if (device == nullptr) {
        return false;
    }
    const core::TrackModel* track = project.find_track(track_id);
    const bool frozen = track != nullptr && track->frozen;
    const Tokens t = live_tokens();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##power", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hovered && !frozen) {
        dl->AddRectFilled(p0, ImVec2(p0.x + width, p0.y + height), t.raised, 4.0F * kit::scale());
    }
    const ImVec2 size = ImGui::CalcTextSize(icons::kPower);
    dl->AddText(ImVec2(std::floor(p0.x + (width - size.x) * 0.5F), std::floor(p0.y + (height - size.y) * 0.5F)),
                frozen || device->bypassed ? t.text_faint : t.success, icons::kPower);
    if (hovered) {
        ImGui::SetTooltip("%s", frozen ? "The track is frozen: unfreeze it to turn its effects on or off"
                                : device->bypassed
                                    ? "Bypassed: the audio passes through untouched. Click to turn the effect on"
                                    : "On. Click to bypass the effect (its settings stay)");
    }
    return clicked && !frozen;
}

} // namespace baccan::ui::routing

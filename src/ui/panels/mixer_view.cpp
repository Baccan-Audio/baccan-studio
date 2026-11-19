#include "ui/panels/mixer_view.hpp"

#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <cstdio>

namespace baccan::ui {

namespace {

ImU32 rgba_to_imu32(std::uint32_t rgba) noexcept {
    const std::uint32_t r = (rgba >> 24U) & 0xFFU;
    const std::uint32_t g = (rgba >> 16U) & 0xFFU;
    const std::uint32_t b = (rgba >> 8U) & 0xFFU;
    const std::uint32_t a = rgba & 0xFFU;
    return IM_COL32(r, g, b, a);
}

const char* kind_badge(audio::TrackKind kind) noexcept {
    switch (kind) {
    case audio::TrackKind::Instrument:
        return "INST";
    case audio::TrackKind::Audio:
        return "AUDIO";
    case audio::TrackKind::Aux:
        return "AUX";
    case audio::TrackKind::Master:
        return "MASTER";
    }
    return "";
}

bool small_toggle(const char* label, bool active, ImU32 active_col, ImVec2 size) {
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, active_col);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active_col);
    }
    const bool clicked = ImGui::Button(label, size);
    if (active) {
        ImGui::PopStyleColor(2);
    }
    return clicked;
}

} // namespace

MixerView::MixerView(audio::AudioEngine& engine, core::CommandBus& command_bus,
                     DevicePanel& device_panel) noexcept
    : engine_(engine)
    , bus_(command_bus)
    , device_panel_(device_panel) {
}

void MixerView::draw() {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float strip_w = 112.0F * scale;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    if (avail_h <= 20.0F) {
        return;
    }

    // Snapshot the strip pointers: any edit made inside draw_strip() (fader, pan, sends...)
    // goes through the CommandBus, whose change listener re-syncs the AudioGraph and replaces
    // its strips vector. Iterating graph().strips() directly would use invalidated iterators.
    // The ChannelStrip objects themselves stay alive (ownership is moved, not reallocated).
    strip_snapshot_.clear();
    for (const auto& s : engine_.graph().strips()) {
        strip_snapshot_.push_back(s.get());
    }

    for (audio::ChannelStrip* s : strip_snapshot_) {
        if (s->kind() == audio::TrackKind::Instrument || s->kind() == audio::TrackKind::Audio) {
            draw_strip(*s, strip_w, avail_h);
            ImGui::SameLine();
        }
    }

    for (audio::ChannelStrip* s : strip_snapshot_) {
        if (s->kind() == audio::TrackKind::Aux) {
            draw_strip(*s, strip_w, avail_h);
            ImGui::SameLine();
        }
    }

    if (audio::ChannelStrip* master = engine_.graph().master_strip(); master != nullptr) {
        draw_strip(*master, strip_w, avail_h);
    }
}

void MixerView::draw_strip(audio::ChannelStrip& strip, float strip_w, float strip_h) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const std::uint32_t tid = strip.track_id();
    const audio::TrackKind kind = strip.kind();
    const bool is_source =
        (kind == audio::TrackKind::Instrument || kind == audio::TrackKind::Audio);
    const bool is_active_midi =
        (kind == audio::TrackKind::Instrument && engine_.active_midi_track_id() == tid);

    ImGui::PushID(static_cast<int>(tid));
    if (is_active_midi) {
        ImGui::PushStyleColor(ImGuiCol_Border, palette::kAccent);
    }
    ImGui::BeginChild("##strip", ImVec2(strip_w, strip_h), ImGuiChildFlags_Borders);
    if (is_active_midi) {
        ImGui::PopStyleColor();
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float inner_w = ImGui::GetContentRegionAvail().x;
    ImU32 bar_col = rgba_to_imu32(strip.color_rgba());
    if (kind == audio::TrackKind::Aux) {
        bar_col = palette::kAuxTrack;
    } else if (kind == audio::TrackKind::Master) {
        bar_col = palette::kMaster;
    }
    dl->AddRectFilled(p0, ImVec2(p0.x + inner_w, p0.y + 4.0F * scale), bar_col);
    ImGui::Dummy(ImVec2(0.0F, 5.0F * scale));

    ImGui::TextDisabled("[%s]", kind_badge(kind));
    ImGui::SameLine();
    if (ImGui::Selectable(strip.name(), device_panel_.selected_track_id() == tid,
                          ImGuiSelectableFlags_None, ImVec2(0.0F, ImGui::GetTextLineHeight()))) {
        if (kind == audio::TrackKind::Instrument) {
            engine_.set_active_midi_track_id(tid);
            device_panel_.select_slot(tid, -1);
        } else {
            device_panel_.select_slot(tid, 0);
        }
    }

    const auto draw_slot_btn = [&](int slot_idx, const char* empty_label) {
        const audio::AudioDevice* dev = strip.device_at_slot(slot_idx);
        const bool selected = (device_panel_.selected_track_id() == tid &&
                               device_panel_.selected_slot_index() == slot_idx);
        ImGui::PushID(slot_idx + 10);
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, palette::kAccentDim);
        }
        const bool loading = dev == nullptr && engine_.graph().is_slot_loading(tid, slot_idx);
        const char* label = dev != nullptr ? dev->name() : (loading ? "Loading..." : empty_label);
        if (ImGui::Button(label, ImVec2(inner_w, ImGui::GetFrameHeight() * 0.85F))) {
            device_panel_.select_slot(tid, slot_idx);
            if (kind == audio::TrackKind::Instrument) {
                engine_.set_active_midi_track_id(tid);
            }
        }
        if (selected) {
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
    };

    if (kind == audio::TrackKind::Instrument) {
        draw_slot_btn(-1, "+ Instrument");
    }
    draw_slot_btn(0, "+ FX 1");

    if (is_source) {
        for (std::uint8_t s_idx = 0; s_idx < 2; ++s_idx) {
            const audio::SendSlot& slot = strip.send(s_idx);
            if (slot.target_aux_id == 0) {
                continue;
            }
            const audio::ChannelStrip* aux = engine_.graph().find_strip(slot.target_aux_id);
            const char* aux_name = aux != nullptr ? aux->name() : "Aux";

            ImGui::PushID(100 + s_idx);
            const bool en = slot.enabled.load(std::memory_order_relaxed);
            const bool pre = slot.pre_fader.load(std::memory_order_relaxed);
            float send_db = slot.gain_db.load(std::memory_order_relaxed);

            char en_lbl[12];
            std::snprintf(en_lbl, sizeof(en_lbl), "S%u", static_cast<unsigned>(s_idx + 1));
            if (small_toggle(en_lbl, en, palette::kAuxTrack, ImVec2(24.0F * scale, 0.0F))) {
                bus_.configure_send(tid, s_idx, slot.target_aux_id, send_db, pre, !en, false);
                engine_.submit_command(audio::EngineCommand::make_send_enabled(tid, s_idx, !en));
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Send %u -> %s (%s)", static_cast<unsigned>(s_idx + 1), aux_name,
                                  en ? "Enabled" : "Bypassed");
            }
            ImGui::SameLine(0.0F, 2.0F * scale);
            if (small_toggle(pre ? "Pre" : "Pst", pre, palette::kAccentDim,
                             ImVec2(28.0F * scale, 0.0F))) {
                bus_.configure_send(tid, s_idx, slot.target_aux_id, send_db, !pre, en, false);
                engine_.submit_command(audio::EngineCommand::make_send_pre_fader(tid, s_idx, !pre));
            }
            ImGui::SameLine(0.0F, 2.0F * scale);
            ImGui::SetNextItemWidth(inner_w - 58.0F * scale);
            if (ImGui::SliderFloat("##send_db", &send_db, audio::ChannelStrip::kMinGainDb,
                                   audio::ChannelStrip::kMaxGainDb, "%.0f")) {
                bus_.configure_send(tid, s_idx, slot.target_aux_id, send_db, pre, en, true);
                engine_.submit_command(
                    audio::EngineCommand::make_send_gain_db(tid, s_idx, send_db));
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                bus_.break_coalescing();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Send to %s: %.1f dB (%s)", aux_name,
                                  static_cast<double>(send_db), pre ? "Pre-Fader" : "Post-Fader");
            }
            ImGui::PopID();
        }
    }

    float pan = strip.pan();
    if (widgets::knob("Pan", &pan, -1.0F, 1.0F, 0.0F, "%.2f", 30.0F * scale)) {
        bus_.set_strip_pan(tid, pan, true);
        engine_.submit_command(audio::EngineCommand::make_strip_pan(tid, pan));
    }

    ImGui::SameLine(0.0F, 6.0F * scale);
    ImGui::BeginGroup();
    const bool muted = strip.is_muted();
    if (small_toggle("M", muted, IM_COL32(180, 55, 45, 255), ImVec2(24.0F * scale, 0.0F))) {
        bus_.set_strip_mute(tid, !muted);
        engine_.submit_command(audio::EngineCommand::make_strip_mute(tid, !muted));
    }
    if (is_source) {
        const bool soloed = strip.is_soloed();
        if (small_toggle("S", soloed, palette::kAccent, ImVec2(24.0F * scale, 0.0F))) {
            bus_.set_strip_solo(tid, !soloed);
            engine_.submit_command(audio::EngineCommand::make_strip_solo(tid, !soloed));
        }
    }
    ImGui::EndGroup();

    float gain_db = strip.gain_db();
    const float fader_h = std::max(44.0F * scale, ImGui::GetContentRegionAvail().y -
                                                      ImGui::GetTextLineHeightWithSpacing());
    if (ImGui::VSliderFloat("##fader", ImVec2(22.0F * scale, fader_h), &gain_db,
                            audio::ChannelStrip::kMinGainDb, audio::ChannelStrip::kMaxGainDb, "",
                            ImGuiSliderFlags_None)) {
        bus_.set_strip_gain_db(tid, gain_db, true);
        engine_.submit_command(audio::EngineCommand::make_strip_gain_db(tid, gain_db));
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        bus_.break_coalescing();
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        gain_db = 0.0F;
        bus_.set_strip_gain_db(tid, 0.0F, false);
        engine_.submit_command(audio::EngineCommand::make_strip_gain_db(tid, 0.0F));
    }
    ImGui::SetItemTooltip("%.1f dB", static_cast<double>(gain_db));

    const audio::MeterSnapshot meter = strip.meter_snapshot();
    ImGui::SameLine();
    widgets::level_meter("##meter_l", meter.peak_l, meter.rms_l, ImVec2(9.0F * scale, fader_h));
    ImGui::SameLine(0.0F, 2.0F * scale);
    widgets::level_meter("##meter_r", meter.peak_r, meter.rms_r, ImVec2(9.0F * scale, fader_h));

    if (gain_db <= audio::ChannelStrip::kMinGainDb) {
        ImGui::TextDisabled("-inf dB");
    } else {
        ImGui::Text("%.1f dB", static_cast<double>(gain_db));
    }

    ImGui::EndChild();
    ImGui::PopID();
}

} // namespace baccan::ui

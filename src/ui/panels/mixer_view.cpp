#include "ui/panels/mixer_view.hpp"
#include "ui/midi_learn_menu.hpp"

#include "ui/theme.hpp"
#include "core/param_text.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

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
    case audio::TrackKind::Group:
        return "GROUP";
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
        if (s->kind() == audio::TrackKind::Group) {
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
    const bool can_send = is_source || kind == audio::TrackKind::Group; // M24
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

    if (kind == audio::TrackKind::Master) {
        if (const std::uint32_t pdc = engine_.graph().total_latency_samples(); pdc > 0U) {
            const double sr = std::max(1.0, engine_.transport().sample_rate());
            ImGui::TextDisabled("PDC %u smp (%.1f ms)", static_cast<unsigned>(pdc),
                                1000.0 * static_cast<double>(pdc) / sr);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Plugin delay compensation: the whole mix is delayed by the "
                                  "slowest plugin path so every track stays in time");
            }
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

    // M24: output routing (Source and Group strips): Master or a Group (D-016)
    if (can_send) {
        if (const core::TrackModel* tm = bus_.model().find_track(tid); tm != nullptr) {
            const core::ProjectModel& proj = bus_.model();
            const core::TrackModel* cur = proj.find_track(tm->output_track_id);
            const std::string label =
                "Out: " + (tm->output_track_id != 0 && cur != nullptr ? cur->name : "Master");
            ImGui::SetNextItemWidth(inner_w);
            if (ImGui::BeginCombo("##output", label.c_str())) {
                if (ImGui::Selectable("Master", tm->output_track_id == 0)) {
                    (void)bus_.set_track_output(tid, 0);
                }
                for (const core::TrackModel& g : proj.tracks) {
                    if (g.kind == core::TrackCategory::Group &&
                        proj.can_route_to(tid, g.track_id)) {
                        ImGui::PushID(static_cast<int>(g.track_id));
                        if (ImGui::Selectable(g.name.c_str(), tm->output_track_id == g.track_id)) {
                            (void)bus_.set_track_output(tid, g.track_id);
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Where this strip's output goes: the Master or a Group track");
            }
        }
    }

    // M17: recording input, arm, monitoring and input level (Audio tracks)
    if (kind == audio::TrackKind::Audio) {
        if (const core::TrackModel* tm = bus_.model().find_track(tid); tm != nullptr) {
            const core::TrackInputModel in = tm->input;
            const bool armed = tm->armed;
            char label[32];
            if (in.stereo) {
                std::snprintf(label, sizeof(label), "In %d+%d", in.first_channel + 1,
                              in.first_channel + 2);
            } else {
                std::snprintf(label, sizeof(label), "In %d", in.first_channel + 1);
            }
            ImGui::SetNextItemWidth(inner_w);
            if (ImGui::BeginCombo("##input", label, ImGuiComboFlags_HeightLarge)) {
                ImGui::TextDisabled("Stereo");
                for (int c = 0; c + 1 < static_cast<int>(audio::AudioEngine::kMaxInputs); c += 2) {
                    char item[32];
                    std::snprintf(item, sizeof(item), "In %d+%d", c + 1, c + 2);
                    if (ImGui::Selectable(item, in.stereo && in.first_channel == c)) {
                        (void)bus_.set_track_input(tid, c, true, in.monitor);
                    }
                }
                ImGui::TextDisabled("Mono");
                for (int c = 0; c < static_cast<int>(audio::AudioEngine::kMaxInputs); ++c) {
                    char item[32];
                    std::snprintf(item, sizeof(item), "In %d", c + 1);
                    if (ImGui::Selectable(item, !in.stereo && in.first_channel == c)) {
                        (void)bus_.set_track_input(tid, c, false, in.monitor);
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Recording input (engine inputs in_1..in_8 are connected in "
                                  "Settings > Audio)");
            }
            const float bw = (inner_w - 2.0F * scale) * 0.5F;
            if (small_toggle("R", armed, IM_COL32(190, 45, 45, 255), ImVec2(bw, 0.0F))) {
                (void)bus_.set_track_armed(tid, !armed);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Record arm");
            }
            ImGui::SameLine(0.0F, 2.0F * scale);
            if (small_toggle("IN", in.monitor, palette::kAccentDim, ImVec2(bw, 0.0F))) {
                (void)bus_.set_track_input(tid, in.first_channel, in.stereo, !in.monitor);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Input monitoring: hear the input through this track");
            }
            // Input level meter
            float peak = engine_.input_peak(static_cast<std::size_t>(in.first_channel));
            if (in.stereo) {
                peak = std::max(peak, engine_.input_peak(static_cast<std::size_t>(in.first_channel) + 1U));
            }
            const ImVec2 m0 = ImGui::GetCursorScreenPos();
            const float mh = 4.0F * scale;
            ImDrawList* mdl = ImGui::GetWindowDrawList();
            mdl->AddRectFilled(m0, ImVec2(m0.x + inner_w, m0.y + mh), IM_COL32(30, 32, 38, 255));
            const float frac = std::clamp(peak, 0.0F, 1.0F);
            const ImU32 col = frac > 0.89F   ? IM_COL32(230, 60, 60, 255)
                              : armed        ? IM_COL32(230, 120, 60, 255)
                                             : IM_COL32(80, 190, 110, 255);
            mdl->AddRectFilled(m0, ImVec2(m0.x + inner_w * frac, m0.y + mh), col);
            ImGui::Dummy(ImVec2(inner_w, mh));
        }
    }

    if (can_send) {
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
            {
                auto hooks = widgets::number_hooks("%.1f dB");
                hooks.menu_extra = midi_learn_menu(
                    midi_learn_, bus_, {core::AutomationTargetKind::SendGain, tid, static_cast<int>(s_idx), 0});
                if (widgets::value_context_menu("##send_ctx", &send_db,
                                                audio::ChannelStrip::kMinGainDb,
                                                audio::ChannelStrip::kMaxGainDb, 0.0F, &hooks)) {
                    bus_.break_coalescing();
                    bus_.configure_send(tid, s_idx, slot.target_aux_id, send_db, pre, en, false);
                    engine_.submit_command(
                        audio::EngineCommand::make_send_gain_db(tid, s_idx, send_db));
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Send to %s: %.1f dB (%s)", aux_name,
                                  static_cast<double>(send_db), pre ? "Pre-Fader" : "Post-Fader");
            }
            ImGui::PopID();
        }
    }

    float pan = strip.pan();
    widgets::KnobExtras pan_extras;
    pan_extras.hooks.format = [](float v, char* buf, std::size_t size) {
        const int pct = static_cast<int>(std::lround(std::fabs(static_cast<double>(v)) * 100.0));
        if (pct == 0) {
            std::snprintf(buf, size, "C");
        } else {
            std::snprintf(buf, size, "%d%% %c", pct, v < 0.0F ? 'L' : 'R');
        }
    };
    pan_extras.hooks.parse = [](const char* text, float* out) {
        double v = 0.0;
        std::string_view sv(text);
        if (!core::param_text_number(sv, v)) {
            return false;
        }
        const bool left = sv.find_first_of("lL") != std::string_view::npos;
        const bool pct = sv.find('%') != std::string_view::npos || std::fabs(v) > 1.0;
        if (pct) {
            v /= 100.0;
        }
        *out = static_cast<float>(left ? -std::fabs(v) : v);
        return true;
    };
    pan_extras.hooks.menu_extra = midi_learn_menu(
        midi_learn_, bus_, {core::AutomationTargetKind::StripPan, tid, -1, 0});
    if (widgets::knob("Pan", &pan, -1.0F, 1.0F, 0.0F, "%.2f", 30.0F * scale, &pan_extras)) {
        if (pan_extras.committed) {
            bus_.break_coalescing();
        }
        bus_.set_strip_pan(tid, pan, !pan_extras.committed);
        if (pan_extras.committed) {
            bus_.break_coalescing();
        }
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
    {
        auto hooks = widgets::number_hooks("%.1f dB");
        hooks.menu_extra = midi_learn_menu(
            midi_learn_, bus_, {core::AutomationTargetKind::StripGain, tid, -1, 0});
        if (widgets::value_context_menu("##fader_ctx", &gain_db, audio::ChannelStrip::kMinGainDb,
                                        audio::ChannelStrip::kMaxGainDb, 0.0F, &hooks)) {
            bus_.break_coalescing();
            bus_.set_strip_gain_db(tid, gain_db, false);
            engine_.submit_command(audio::EngineCommand::make_strip_gain_db(tid, gain_db));
        }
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

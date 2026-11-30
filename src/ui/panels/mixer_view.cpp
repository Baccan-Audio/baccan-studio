#include "ui/panels/mixer_view.hpp"

#include "audio/port_labels.hpp"
#include "ui/midi_learn_menu.hpp"

#include "ui/theme.hpp"
#include "core/param_text.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <vector>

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

/// A button as wide as `width` whose label is cut to fit; the full text is in the tooltip.
bool fitted_button(const char* text, const char* id, float width, float height, const char* tooltip = nullptr) {
    const std::string shown = fit_text(text, width - 2.0F * ImGui::GetStyle().FramePadding.x);
    const bool clicked = ImGui::Button((shown + "###" + id).c_str(), ImVec2(width, height));
    if ((shown != text || tooltip != nullptr) && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tooltip != nullptr ? tooltip : text);
    }
    return clicked;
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

std::string fit_text(std::string_view text, float width, bool middle) {
    const auto fits = [width](const std::string& s) { return ImGui::CalcTextSize(s.c_str()).x <= width; };
    std::string whole(text);
    if (fits(whole)) {
        return whole;
    }
    std::vector<std::size_t> starts; // byte offset of every character, then the end
    for (std::size_t i = 0; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xC0U) != 0x80U) {
            starts.push_back(i);
        }
    }
    starts.push_back(text.size());
    const std::size_t characters = starts.size() - 1;
    for (std::size_t keep = characters; keep-- > 0;) {
        const std::size_t front = middle ? (keep + 1) / 2 : keep;
        const std::size_t back = keep - front;
        std::string cut(text.substr(0, starts[front]));
        cut += "...";
        cut += text.substr(starts[characters - back]);
        if (fits(cut)) {
            return cut;
        }
    }
    return "...";
}

core::TrackInputModel with_input_mode(core::TrackInputModel in, bool stereo, float peak_first,
                                      float peak_second) noexcept {
    if (stereo == in.stereo) {
        return in;
    }
    constexpr int kInputs = static_cast<int>(audio::AudioEngine::kMaxInputs);
    if (stereo) {
        in.first_channel = std::clamp(in.first_channel - in.first_channel % 2, 0, kInputs - 2);
    } else if (peak_second > 0.001F && peak_second > 4.0F * peak_first && in.first_channel + 1 < kInputs) {
        ++in.first_channel; // the first input is silent (or 12 dB below): record the one in use
    }
    in.stereo = stereo;
    return in;
}

MixerView::MixerView(audio::AudioEngine& engine, core::CommandBus& command_bus,
                     DevicePanel& device_panel) noexcept
    : engine_(engine)
    , bus_(command_bus)
    , device_panel_(device_panel) {
}

MixerView::Rows MixerView::rows_needed() const {
    Rows rows;
    for (const audio::ChannelStrip* s : strip_snapshot_) {
        const audio::TrackKind k = s->kind();
        const bool source = k == audio::TrackKind::Instrument || k == audio::TrackKind::Audio;
        rows.input = rows.input || k == audio::TrackKind::Audio;
        if (source || k == audio::TrackKind::Group) {
            rows.output = true;
            int sends = 0;
            for (std::uint8_t i = 0; i < 2; ++i) {
                sends = s->send(i).target_aux_id != 0 ? static_cast<int>(i) + 1 : sends;
            }
            rows.sends = std::max(rows.sends, sends);
        }
    }
    return rows;
}

void MixerView::draw() {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float strip_w = 136.0F * scale;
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
    rows_ = rows_needed();

    const float strip_h = avail_h - ImGui::GetStyle().ScrollbarSize; // room for the scrollbar below
    // The Master is pinned at the left (it stays visible while the other strips scroll); the
    // Sources, Groups and Aux returns follow in their own horizontally scrolling area.
    if (audio::ChannelStrip* master = engine_.graph().master_strip(); master != nullptr) {
        draw_strip(*master, strip_w, strip_h);
        ImGui::SameLine();
    }

    if (ImGui::BeginChild("##mixer_strips", ImVec2(0.0F, avail_h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
        const auto draw_kind = [&](auto pred) {
            for (audio::ChannelStrip* s : strip_snapshot_) {
                if (pred(s->kind())) {
                    draw_strip(*s, strip_w, strip_h);
                    ImGui::SameLine();
                }
            }
        };
        draw_kind([](audio::TrackKind k) { return k == audio::TrackKind::Instrument || k == audio::TrackKind::Audio; });
        draw_kind([](audio::TrackKind k) { return k == audio::TrackKind::Group; });
        draw_kind([](audio::TrackKind k) { return k == audio::TrackKind::Aux; });
        ImGui::NewLine();
    }
    ImGui::EndChild();
}

void MixerView::refresh_capture_ports() {
    const double now = ImGui::GetTime();
    if (now - capture_ports_time_ < 1.0) {
        return;
    }
    capture_ports_time_ = now;
    capture_ports_ = engine_.list_ports(audio::AudioEngine::PortKind::AudioCapture);
}

std::string MixerView::input_port(int channel) {
    const auto& map = engine_.backend_config().input_ports;
    const auto slot = static_cast<std::size_t>(std::max(0, channel));
    if (slot < map.size() && !map[slot].empty()) {
        return map[slot];
    }
    if (map.empty()) { // automatic: the physical capture ports in order
        std::size_t n = 0;
        for (const auto& p : capture_ports_) {
            if (p.physical && n++ == slot) {
                return p.name;
            }
        }
    }
    return {};
}

/// Text for the input button of a strip: the device and channel the track records from.
std::string MixerView::input_label(const core::TrackInputModel& in) {
    refresh_capture_ports();
    const std::string first = input_port(in.first_channel);
    const std::string second = in.stereo ? input_port(in.first_channel + 1) : std::string();
    char fallback[32];
    if (in.stereo) {
        std::snprintf(fallback, sizeof(fallback), "In %d+%d", in.first_channel + 1, in.first_channel + 2);
    } else {
        std::snprintf(fallback, sizeof(fallback), "In %d", in.first_channel + 1);
    }
    if (!in.stereo) {
        if (first.empty()) {
            return fallback;
        }
        std::string alias;
        for (const auto& p : capture_ports_) {
            if (p.name == first) {
                alias = p.alias;
                break;
            }
        }
        // The channel comes first: it is what tells two inputs of one interface apart.
        const audio::SourcePort port = audio::describe_port(first, alias);
        const bool named = port.channel_index != 100 && port.channel_label != "Mono";
        return named ? port.channel_label + " \xC2\xB7 " + port.device_label : port.device_label;
    }
    if (first.empty() || second.empty()) {
        return fallback;
    }
    const audio::SourcePort a = audio::describe_port(first, "");
    const audio::SourcePort b = audio::describe_port(second, "");
    // Two different devices in one pair is easy to do by accident: say so instead of naming one.
    return a.device_id == b.device_id ? a.device_label : std::string("2 devices (L+R)");
}

void MixerView::draw_input_block(std::uint32_t tid, float width) {
    const core::TrackModel* tm = bus_.model().find_track(tid);
    if (tm == nullptr) {
        return;
    }
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const core::TrackInputModel in = tm->input;
    const bool armed = tm->armed;
    const auto first = static_cast<std::size_t>(in.first_channel);
    const float peak_first = engine_.input_peak(first);
    const float peak_second = first + 1 < audio::AudioEngine::kMaxInputs ? engine_.input_peak(first + 1) : 0.0F;
    auto& recent = recent_input_peaks_[tid];
    recent[0] = std::max(recent[0] * 0.995F, peak_first);
    recent[1] = std::max(recent[1] * 0.995F, peak_second);

    // Record arm, input monitoring, mono / stereo
    const float gap = 2.0F * scale;
    const float small_w = 28.0F * scale;
    if (small_toggle("R", armed, IM_COL32(190, 45, 45, 255), ImVec2(small_w, 0.0F))) {
        (void)bus_.set_track_armed(tid, !armed);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Record arm");
    }
    ImGui::SameLine(0.0F, gap);
    if (small_toggle("IN", in.monitor, palette::kAccentDim, ImVec2(small_w, 0.0F))) {
        (void)bus_.set_track_input(tid, in.first_channel, in.stereo, !in.monitor);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Input monitoring: hear the input through this track");
    }
    ImGui::SameLine(0.0F, gap);
    if (ImGui::Button(in.stereo ? "Stereo###mode" : "Mono###mode",
                      ImVec2(width - 2.0F * (small_w + gap), 0.0F))) {
        const core::TrackInputModel next = with_input_mode(in, !in.stereo, recent[0], recent[1]);
        (void)bus_.set_track_input(tid, next.first_channel, next.stereo, next.monitor);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(in.stereo ? "Records two inputs (left and right). Click to record one input only (mono)."
                                    : "Records one input, heard in the centre. Click to record a stereo pair.");
    }

    // Source
    const std::string label = input_label(in);
    const float arrow = ImGui::GetFrameHeight() + 2.0F * ImGui::GetStyle().FramePadding.x;
    const std::string shown = fit_text(label, width - arrow, true);
    ImGui::SetNextItemWidth(width);
    ImGui::SetNextWindowSizeConstraints(ImVec2(340.0F * scale, 0.0F), ImVec2(FLT_MAX, 560.0F * scale));
    if (ImGui::BeginCombo("##input", shown.c_str(), ImGuiComboFlags_HeightLargest)) {
        refresh_capture_ports();
        if (engine_.is_alsa()) {
            ImGui::TextDisabled("Direct ALSA: the input device is chosen in Settings > Audio.");
        }
        std::vector<std::string> current;
        {
            const auto& map = engine_.backend_config().input_ports;
            for (int k = 0; k < (in.stereo ? 2 : 1); ++k) {
                const auto slot = static_cast<std::size_t>(in.first_channel + k);
                if (slot < map.size()) {
                    current.push_back(map[slot]);
                }
            }
        }
        std::vector<std::string> picked;
        if (draw_port_picker_body(input_pick_, capture_ports_, PickerDirection::Capture, true, current, picked) &&
            input_handler_) {
            (void)input_handler_(tid, picked);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SeparatorText("Engine inputs (advanced)");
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
        const std::string left = input_port(in.first_channel);
        const std::string right = in.stereo ? input_port(in.first_channel + 1) : std::string();
        if (in.stereo) {
            ImGui::SetTooltip("Recording input (click to change)\nLeft: %s\nRight: %s",
                              left.empty() ? "not connected" : left.c_str(),
                              right.empty() ? "not connected" : right.c_str());
        } else {
            ImGui::SetTooltip("Recording input (click to change)\n%s", left.empty() ? "not connected" : left.c_str());
        }
    }

    // Input level: one bar for mono, left above right for stereo
    const ImVec2 m0 = ImGui::GetCursorScreenPos();
    const float height = 10.0F * scale;
    const float bar = in.stereo ? 0.5F * (height - gap) : height;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int k = 0; k < (in.stereo ? 2 : 1); ++k) {
        const float y = m0.y + static_cast<float>(k) * (bar + gap);
        const float frac = std::clamp(k == 0 ? peak_first : peak_second, 0.0F, 1.0F);
        const ImU32 col = frac > 0.89F ? IM_COL32(230, 60, 60, 255)
                          : armed      ? IM_COL32(230, 120, 60, 255)
                                       : IM_COL32(80, 190, 110, 255);
        dl->AddRectFilled(ImVec2(m0.x, y), ImVec2(m0.x + width, y + bar), IM_COL32(30, 32, 38, 255));
        dl->AddRectFilled(ImVec2(m0.x, y), ImVec2(m0.x + width * frac, y + bar), col);
    }
    ImGui::Dummy(ImVec2(width, height));
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(in.stereo ? "Input level: left (top) and right (bottom)" : "Input level (mono)");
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
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    const float row_h = ImGui::GetFrameHeight();
    const float slot_h = row_h * 0.85F;
    ImU32 bar_col = rgba_to_imu32(strip.color_rgba());
    if (kind == audio::TrackKind::Aux) {
        bar_col = palette::kAuxTrack;
    } else if (kind == audio::TrackKind::Master) {
        bar_col = palette::kMaster;
    }
    dl->AddRectFilled(p0, ImVec2(p0.x + inner_w, p0.y + 4.0F * scale), bar_col);
    ImGui::Dummy(ImVec2(0.0F, 5.0F * scale));

    // Name on its own line, the kind (and the Master's delay) under it
    const std::string name = fit_text(strip.name(), inner_w);
    if (ImGui::Selectable((name + "###name").c_str(), device_panel_.selected_track_id() == tid,
                          ImGuiSelectableFlags_None, ImVec2(inner_w, ImGui::GetTextLineHeight()))) {
        if (kind == audio::TrackKind::Instrument) {
            engine_.set_active_midi_track_id(tid);
            device_panel_.select_slot(tid, -1);
        } else {
            device_panel_.select_slot(tid, 0);
        }
    }
    if (name != strip.name() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", strip.name());
    }
    // Every section ends at the same height in all strips, so that knobs and faders line up.
    float section_end = ImGui::GetCursorPosY();
    const auto end_section = [&section_end](float height) {
        section_end += height;
        ImGui::SetCursorPosY(section_end);
    };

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
        if (fitted_button(label, "slot", inner_w, slot_h)) {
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

    // First row: the instrument, or what kind of strip this is (the Master shows its delay there)
    if (kind == audio::TrackKind::Instrument) {
        draw_slot_btn(-1, "+ Instrument");
    } else if (const std::uint32_t pdc =
                   kind == audio::TrackKind::Master ? engine_.graph().total_latency_samples() : 0U;
               pdc > 0U) {
        const double sr = std::max(1.0, engine_.transport().sample_rate());
        const double ms = 1000.0 * static_cast<double>(pdc) / sr;
        ImGui::TextDisabled("PDC %.1f ms", ms);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Plugin delay compensation (%u samples): the whole mix is delayed by the "
                              "slowest plugin path so every track stays in time",
                              static_cast<unsigned>(pdc));
        }
    } else {
        ImGui::TextDisabled("%s", kind_badge(kind));
    }
    end_section(slot_h + spacing);
    draw_slot_btn(0, "+ FX 1");
    end_section(slot_h + spacing);

    // M24: output routing (Source and Group strips): Master or a Group (D-016)
    if (can_send) {
        if (const core::TrackModel* tm = bus_.model().find_track(tid); tm != nullptr) {
            const core::ProjectModel& proj = bus_.model();
            const core::TrackModel* cur = proj.find_track(tm->output_track_id);
            const std::string label =
                "Out: " + (tm->output_track_id != 0 && cur != nullptr ? cur->name : "Master");
            const float arrow = row_h + 2.0F * ImGui::GetStyle().FramePadding.x;
            ImGui::SetNextItemWidth(inner_w);
            if (ImGui::BeginCombo("##output", fit_text(label, inner_w - arrow).c_str())) {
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
                ImGui::SetTooltip("%s\nWhere this strip's output goes: the Master or a Group track", label.c_str());
            }
        }
    }
    if (rows_.output) {
        end_section(row_h + spacing);
    }

    // M17: recording input, arm, monitoring and input level (Audio tracks)
    if (kind == audio::TrackKind::Audio) {
        draw_input_block(tid, inner_w);
    }
    if (rows_.input) {
        end_section(2.0F * (row_h + spacing) + 10.0F * scale + spacing);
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
            if (small_toggle(en_lbl, en, palette::kAuxTrack, ImVec2(26.0F * scale, 0.0F))) {
                bus_.configure_send(tid, s_idx, slot.target_aux_id, send_db, pre, !en, false);
                engine_.submit_command(audio::EngineCommand::make_send_enabled(tid, s_idx, !en));
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Send %u -> %s (%s)", static_cast<unsigned>(s_idx + 1), aux_name,
                                  en ? "Enabled" : "Bypassed");
            }
            ImGui::SameLine(0.0F, 2.0F * scale);
            if (small_toggle(pre ? "Pre" : "Pst", pre, palette::kAccentDim,
                             ImVec2(30.0F * scale, 0.0F))) {
                bus_.configure_send(tid, s_idx, slot.target_aux_id, send_db, !pre, en, false);
                engine_.submit_command(audio::EngineCommand::make_send_pre_fader(tid, s_idx, !pre));
            }
            ImGui::SameLine(0.0F, 2.0F * scale);
            ImGui::SetNextItemWidth(inner_w - 60.0F * scale);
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

    if (rows_.sends > 0) {
        end_section(static_cast<float>(rows_.sends) * (row_h + spacing));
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

    const float knob_h = 30.0F * scale + ImGui::GetTextLineHeightWithSpacing(); // knob and label
    ImGui::SameLine(0.0F, 10.0F * scale);
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0.0F, std::max(0.0F, 0.5F * (30.0F * scale - row_h) - spacing)));
    const bool muted = strip.is_muted();
    if (small_toggle("M", muted, IM_COL32(180, 55, 45, 255), ImVec2(28.0F * scale, 0.0F))) {
        bus_.set_strip_mute(tid, !muted);
        engine_.submit_command(audio::EngineCommand::make_strip_mute(tid, !muted));
    }
    if (is_source) {
        const bool soloed = strip.is_soloed();
        ImGui::SameLine(0.0F, 4.0F * scale);
        if (small_toggle("S", soloed, palette::kAccent, ImVec2(28.0F * scale, 0.0F))) {
            bus_.set_strip_solo(tid, !soloed);
            engine_.submit_command(audio::EngineCommand::make_strip_solo(tid, !soloed));
        }
    }
    ImGui::EndGroup();
    end_section(knob_h + spacing);

    float gain_db = strip.gain_db();
    const float fader_h = std::max(60.0F * scale, ImGui::GetContentRegionAvail().y -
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

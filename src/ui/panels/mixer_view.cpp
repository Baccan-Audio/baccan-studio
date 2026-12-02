#include "ui/panels/mixer_view.hpp"

#include "audio/port_labels.hpp"
#include "ui/midi_learn_menu.hpp"

#include "ui/fonts.hpp"
#include <imgui_internal.h>
#include "ui/icons.hpp"
#include "ui/kit.hpp"
#include "ui/panels/routing_controls.hpp"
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
        }
        rows.devices = std::max(rows.devices, device_rows(*s));
    }
    if (const audio::ChannelStrip* master = engine_.graph().master_strip(); master != nullptr) {
        rows.devices = std::max(rows.devices, device_rows(*master));
    }
    return rows;
}

int MixerView::device_rows(const audio::ChannelStrip& strip) {
    int rows = strip.kind() == audio::TrackKind::Instrument ? 1 : 0;
    bool empty = false;
    for (int i = 0; i < static_cast<int>(audio::ChannelStrip::kMaxInserts); ++i) {
        if (strip.device_at_slot(i) != nullptr) {
            ++rows;
        } else {
            empty = true;
        }
    }
    return rows + (empty ? 1 : 0);
}

MixerView::Layout MixerView::layout(float strip_h) const {
    const float s = ImGui::GetStyle().FontScaleDpi;
    const ImGuiStyle& style = ImGui::GetStyle();
    Layout l;
    l.strip_w = 112.0F * s;
    l.row_h = ImGui::GetFrameHeight();
    l.slot_h = std::floor(ImGui::GetFrameHeight() * 0.8F);
    l.knob = 28.0F * s;
    float name_h = 0.0F;
    {
        const fonts::Scoped strong(fonts::strong(), fonts::kBody);
        name_h = ImGui::GetTextLineHeight();
    }
    // Border + padding, the colour bar (a 4 px item), the name.
    l.head_h = style.WindowPadding.y + 4.0F * s + style.ItemSpacing.y + name_h + style.ItemSpacing.y;
    l.devices_h = rows_.devices > 0 ? static_cast<float>(rows_.devices) * (l.slot_h + 2.0F * s) + style.ItemSpacing.y
                                    : 0.0F;
    l.output_h = rows_.output ? l.row_h + style.ItemSpacing.y : 0.0F;
    l.input_h = rows_.input ? 2.0F * (l.row_h + style.ItemSpacing.y) + 10.0F * s + style.ItemSpacing.y : 0.0F;
    l.pan_h = l.knob + style.ItemSpacing.y;
    l.bottom_h = style.ItemSpacing.y + ImGui::GetTextLineHeight() + style.ItemSpacing.y + l.row_h + style.WindowPadding.y;
    l.bottom_row_h = style.ItemSpacing.y + l.row_h + style.WindowPadding.y;
    l.min_fader = 44.0F * s;
    while (l.fold < 5 && strip_height(l, l.fold) > strip_h) {
        ++l.fold;
    }
    if (strip_height(l, l.fold) > strip_h) {
        l.min_fader = 20.0F * s; // last resort before the panel has to scroll
    }
    return l;
}

float MixerView::strip_height(const Layout& l, int fold) {
    return l.head_h + (fold < 1 ? l.devices_h : 0.0F) + (fold < 2 ? l.output_h : 0.0F) + (fold < 3 ? l.pan_h : 0.0F) +
           (fold < 4 ? l.input_h : 0.0F) + l.min_fader + (fold < 5 ? l.bottom_h : l.bottom_row_h);
}

void MixerView::draw() {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.y <= 20.0F) {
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

    // The strips take the panel's height (less the horizontal scrollbar): what does not fit folds
    // into each strip's ⋯ menu, so the name, the fader with its value and M / S always show.
    const float scrollbar = ImGui::GetStyle().ScrollbarSize;
    float strip_h = avail.y - scrollbar;
    Layout l = layout(strip_h);
    strip_h = std::max(strip_h, strip_height(l, l.fold)); // only when even the last resort is too tall
    last_fold_ = l.fold;
    last_cut_px_ = strip_h + scrollbar - avail.y;
    visible_bottom_ = ImGui::GetCursorScreenPos().y + avail.y - scrollbar;

    // When not every strip fits across, they share the width so the last visible one is whole.
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const int count = static_cast<int>(strip_snapshot_.size()) + (engine_.graph().master_strip() != nullptr ? 1 : 0);
    if (static_cast<float>(count) * (l.strip_w + gap) > avail.x + gap) {
        const int fit = std::max(1, static_cast<int>((avail.x + gap) / (l.strip_w + gap)));
        l.strip_w = std::min(l.strip_w * 1.4F, (avail.x + gap) / static_cast<float>(fit) - gap);
    }

    // The Master is pinned at the left (it stays visible while the other strips scroll); the
    // Sources, Groups and Aux returns follow in their own horizontally scrolling area.
    if (audio::ChannelStrip* master = engine_.graph().master_strip(); master != nullptr) {
        draw_strip(*master, l, strip_h);
        ImGui::SameLine();
    }

    if (ImGui::BeginChild("##mixer_strips", ImVec2(0.0F, strip_h + scrollbar), ImGuiChildFlags_None,
                          ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const auto draw_kind = [&](auto pred) {
            for (audio::ChannelStrip* s : strip_snapshot_) {
                if (pred(s->kind())) {
                    // Strips scrolled out of view take their room but draw nothing (a big
                    // project has dozens of them).
                    if (ImGui::IsRectVisible(ImVec2(l.strip_w, strip_h))) {
                        draw_strip(*s, l, strip_h);
                    } else {
                        ImGui::Dummy(ImVec2(l.strip_w, strip_h));
                    }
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
    if (small_toggle("R", armed, tokens().record, ImVec2(small_w, 0.0F))) {
        (void)bus_.set_track_armed(tid, !armed);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Record arm");
    }
    ImGui::SameLine(0.0F, gap);
    if (small_toggle("IN", in.monitor, tokens().accent_lo, ImVec2(small_w, 0.0F))) {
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
        const ImU32 col = frac > 0.89F ? tokens().meter_high
                          : armed      ? mix(tokens().meter_mid, tokens().meter_high, 0.5F)
                                       : tokens().meter_low;
        dl->AddRectFilled(ImVec2(m0.x, y), ImVec2(m0.x + width, y + bar), tokens().meter_bg);
        dl->AddRectFilled(ImVec2(m0.x, y), ImVec2(m0.x + width * frac, y + bar), col);
    }
    ImGui::Dummy(ImVec2(width, height));
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(in.stereo ? "Input level: left (top) and right (bottom)" : "Input level (mono)");
    }
}

void MixerView::draw_devices(audio::ChannelStrip& strip, float width, const Layout& l) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const Tokens t = live_tokens();
    const std::uint32_t tid = strip.track_id();
    const audio::TrackKind kind = strip.kind();
    const float row_gap = 2.0F * scale;
    int toggle_slot = -1; // the effect whose power button was clicked; applied after the lines
    const auto device_line = [&](int slot_idx, const char* text, bool placeholder) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const bool selected = device_panel_.selected_track_id() == tid && device_panel_.selected_slot_index() == slot_idx;
        // An effect in a slot has a power button at the left, apart from the line that selects it.
        const core::DeviceInstanceModel* effect =
            placeholder ? nullptr : routing::insert_model(bus_.model(), tid, slot_idx);
        const bool bypassed = effect != nullptr && effect->bypassed;
        const float lead = std::floor(18.0F * scale);
        const float power_w = effect != nullptr ? lead : 0.0F;
        ImGui::PushID(slot_idx + 10);
        const ImVec2 r0 = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(r0.x + power_w, r0.y));
        const bool clicked = ImGui::InvisibleButton("##dev", ImVec2(width - power_w, l.slot_h));
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 r1(r0.x + width, r0.y + l.slot_h);
        const ImU32 bg = selected ? with_alpha(t.accent, 0.22F) : (hovered ? t.raised : t.frame);
        dl->AddRectFilled(r0, r1, bg, 4.0F * scale);
        const fonts::Scoped small(fonts::regular(), fonts::kCaption);
        const float ty = std::floor(r0.y + (l.slot_h - ImGui::GetTextLineHeight()) * 0.5F);
        if (placeholder) {
            const ImVec2 ps = ImGui::CalcTextSize(text);
            dl->AddText(ImVec2(std::floor(r0.x + (width - ps.x) * 0.5F), ty), t.text_dim, text);
        } else {
            if (effect == nullptr) { // the instrument, or an effect still being loaded
                const float dot = 3.0F * scale;
                dl->AddCircleFilled(ImVec2(r0.x + lead * 0.5F, r0.y + l.slot_h * 0.5F), dot * 0.5F + 0.5F,
                                    slot_idx < 0 ? t.accent : t.success);
            }
            const std::string shown = kit::elide(text, width - lead - 3.0F * scale);
            const ImU32 name_col = bypassed ? t.text_faint : (selected ? t.text : t.text_dim);
            dl->AddText(ImVec2(r0.x + lead, ty), name_col, shown.c_str());
        }
        if (hovered) {
            ImGui::SetTooltip("%s%s\nClick to edit it in the Inspector", text, bypassed ? " (bypassed)" : "");
        }
        if (effect != nullptr) {
            ImGui::SetCursorScreenPos(r0);
            if (routing::power_button(bus_.model(), tid, slot_idx, power_w, l.slot_h)) {
                toggle_slot = slot_idx;
            }
        }
        ImGui::PopID();
        ImGui::SetCursorScreenPos(ImVec2(r0.x, r1.y + row_gap));
        ImGui::Dummy(ImVec2(0.0F, 0.0F));
        ImGui::SetCursorScreenPos(ImVec2(r0.x, r1.y + row_gap));
        return clicked;
    };
    const auto select_device = [&](int slot_idx) {
        device_panel_.select_slot(tid, slot_idx);
        device_panel_.reveal_device();
        if (kind == audio::TrackKind::Instrument) {
            engine_.set_active_midi_track_id(tid);
        }
    };
    if (kind == audio::TrackKind::Instrument) {
        const audio::AudioDevice* inst = strip.device_at_slot(-1);
        const bool loading = inst == nullptr && engine_.graph().is_slot_loading(tid, -1);
        if (device_line(-1, inst != nullptr ? inst->name() : (loading ? "Loading..." : "+ Instrument"),
                        inst == nullptr && !loading)) {
            select_device(-1);
        }
    }
    int first_free = -1;
    for (int i = 0; i < static_cast<int>(audio::ChannelStrip::kMaxInserts); ++i) {
        const audio::AudioDevice* dev = strip.device_at_slot(i);
        const bool loading = dev == nullptr && engine_.graph().is_slot_loading(tid, i);
        if (dev != nullptr || loading) {
            if (device_line(i, dev != nullptr ? dev->name() : "Loading...", false)) {
                select_device(i);
            }
        } else if (first_free < 0) {
            first_free = i;
        }
    }
    if (first_free >= 0 && device_line(first_free, "+", true)) {
        select_device(first_free);
    }
    if (const core::DeviceInstanceModel* effect = routing::insert_model(bus_.model(), tid, toggle_slot)) {
        (void)bus_.set_device_bypass(tid, toggle_slot, !effect->bypassed);
    }
}

void MixerView::draw_output(audio::ChannelStrip& strip, float width) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const std::uint32_t tid = strip.track_id();
    const audio::TrackKind kind = strip.kind();
    const bool can_send =
        kind == audio::TrackKind::Instrument || kind == audio::TrackKind::Audio || kind == audio::TrackKind::Group;
    if (can_send) {
        const int sends = routing::sends_in_use(strip);
        const float sends_w = sends > 0 ? ImGui::GetFrameHeight() : 0.0F;
        const float out_w = width - (sends > 0 ? sends_w + 2.0F * scale : 0.0F);
        {
            const fonts::Scoped small(fonts::regular(), fonts::kCaption);
            routing::output_combo(bus_, tid, out_w);
        }
        if (sends > 0) {
            ImGui::SameLine(0.0F, 2.0F * scale);
            char label[32];
            std::snprintf(label, sizeof label, "%d###sends", sends);
            bool any_on = false;
            for (std::uint8_t i = 0; i < 2; ++i) {
                any_on = any_on || (strip.send(i).target_aux_id != 0 && strip.send(i).enabled.load(std::memory_order_relaxed));
            }
            if (kit::toggle_pill(label, any_on, tokens().info, sends_w)) {
                ImGui::OpenPopup("##sends");
            }
            ImGui::SetItemTooltip("%d send%s: click to set the levels (also in the Inspector)", sends,
                                  sends == 1 ? "" : "s");
            if (ImGui::BeginPopup("##sends")) {
                ImGui::TextDisabled("Sends of %s", strip.name());
                for (std::uint8_t i = 0; i < 2; ++i) {
                    (void)routing::send_row(bus_, engine_, midi_learn_, strip, i, 260.0F * scale);
                }
                ImGui::EndPopup();
            }
        }
    } else if (const std::uint32_t pdc =
                   kind == audio::TrackKind::Master ? engine_.graph().total_latency_samples() : 0U;
               pdc > 0U) {
        const double sr = std::max(1.0, engine_.transport().sample_rate());
        const double ms = 1000.0 * static_cast<double>(pdc) / sr;
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("PDC %.1f ms", ms);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Plugin delay compensation (%u samples): the whole mix is delayed by the "
                              "slowest plugin path so every track stays in time",
                              static_cast<unsigned>(pdc));
        }
    }
}

void MixerView::draw_pan(audio::ChannelStrip& strip, float width, float diameter, bool label) {
    const std::uint32_t tid = strip.track_id();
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
    pan_extras.width = width;
    pan_extras.no_label = !label; // in a strip: the knob alone; "Pan" and its value show on hover
    if (widgets::knob("Pan", &pan, -1.0F, 1.0F, 0.0F, "%.2f", diameter, &pan_extras)) {
        if (pan_extras.committed) {
            bus_.break_coalescing();
        }
        bus_.set_strip_pan(tid, pan, !pan_extras.committed);
        if (pan_extras.committed) {
            bus_.break_coalescing();
        }
        engine_.submit_command(audio::EngineCommand::make_strip_pan(tid, pan));
    }
}

void MixerView::draw_strip(audio::ChannelStrip& strip, const Layout& l, float strip_h) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const Tokens t = live_tokens();
    const std::uint32_t tid = strip.track_id();
    const audio::TrackKind kind = strip.kind();
    const bool is_source =
        (kind == audio::TrackKind::Instrument || kind == audio::TrackKind::Audio);
    const bool inspected = device_panel_.selected_track_id() == tid;

    // A card: rounded, a step above the panel; the track shown in the Inspector has an accent edge.
    ImGui::PushID(static_cast<int>(tid));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, t.card);
    ImGui::PushStyleColor(ImGuiCol_Border, inspected ? t.accent : t.hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0F * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, inspected ? 1.5F * scale : 1.0F);
    ImGui::BeginChild("##strip", ImVec2(l.strip_w, strip_h), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float inner_w = ImGui::GetContentRegionAvail().x;
    ImU32 bar_col = rgba_to_imu32(strip.color_rgba());
    if (kind == audio::TrackKind::Aux) {
        bar_col = t.track_aux;
    } else if (kind == audio::TrackKind::Master) {
        bar_col = t.track_master;
    }
    dl->AddRectFilled(p0, ImVec2(p0.x + inner_w, p0.y + 3.0F * scale), bar_col, 1.5F * scale);
    ImGui::Dummy(ImVec2(0.0F, 4.0F * scale));

    // What this strip has that the height left out: the ⋯ button on the name row opens it.
    const bool has_devices = l.devices_h > 0.0F;
    const bool has_output = l.output_h > 0.0F && (is_source || kind == audio::TrackKind::Group ||
                                                  (kind == audio::TrackKind::Master &&
                                                   engine_.graph().total_latency_samples() > 0U));
    const bool has_input = kind == audio::TrackKind::Audio;
    const bool folded_devices = l.fold >= 1 && has_devices;
    const bool folded_output = l.fold >= 2 && has_output;
    const bool folded_pan = l.fold >= 3;
    const bool folded_input = l.fold >= 4 && has_input;
    const bool more = folded_devices || folded_output || folded_pan || folded_input;

    // Name: click to show the track in the Inspector
    {
        const fonts::Scoped strong(fonts::strong(), fonts::kBody);
        const float line = ImGui::GetTextLineHeight();
        const float more_w = more ? line + 2.0F * scale : 0.0F;
        const std::string name = kit::elide(strip.name(), inner_w - more_w);
        if (ImGui::Selectable((name + "###name").c_str(), false, ImGuiSelectableFlags_None,
                              ImVec2(inner_w - more_w, line))) {
            if (kind == audio::TrackKind::Instrument) {
                engine_.set_active_midi_track_id(tid);
                device_panel_.select_slot(tid, -1);
            } else {
                device_panel_.select_slot(tid, 0);
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\nClick to show it in the Inspector", strip.name());
        }
        if (more) {
            ImGui::SameLine(0.0F, 2.0F * scale);
            const ImVec2 b0 = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##more", ImVec2(line, line))) {
                ImGui::OpenPopup("##strip_more");
            }
            const bool hov = ImGui::IsItemHovered();
            if (hov) {
                dl->AddRectFilled(b0, ImVec2(b0.x + line, b0.y + line), t.raised, 3.0F * scale);
            }
            const fonts::Scoped icon(fonts::regular(), fonts::kCaption);
            const ImVec2 is = ImGui::CalcTextSize(icons::kEllipsis);
            dl->AddText(ImVec2(std::floor(b0.x + (line - is.x) * 0.5F), std::floor(b0.y + (line - is.y) * 0.5F)),
                        hov ? t.text : t.text_dim, icons::kEllipsis);
            ImGui::SetItemTooltip("More of this strip (the Mixer is too short to show it all)");
        }
        if (ImGui::BeginPopup("##strip_more")) {
            const float w = 240.0F * scale;
            ImGui::TextDisabled("%s", strip.name());
            if (folded_devices) {
                kit::caption("Devices");
                draw_devices(strip, w, l);
            }
            if (folded_output) {
                kit::caption("Output");
                draw_output(strip, w);
            }
            if (folded_input) {
                kit::caption("Recording input");
                draw_input_block(tid, w);
            }
            if (folded_pan) {
                draw_pan(strip, w, 32.0F * scale, true);
            }
            ImGui::EndPopup();
        }
    }
    // Every section ends at the same height in all strips, so that knobs and faders line up.
    float section_end = ImGui::GetCursorPosY();
    const auto end_section = [&section_end](float height) {
        section_end += height;
        ImGui::SetCursorPosY(section_end);
    };

    if (l.fold < 1 && has_devices) {
        draw_devices(strip, inner_w, l);
    }
    if (l.fold < 1) {
        end_section(l.devices_h);
    }
    if (l.fold < 2 && has_output) {
        draw_output(strip, inner_w);
    }
    if (l.fold < 2) {
        end_section(l.output_h);
    }
    if (l.fold < 4 && has_input) {
        draw_input_block(tid, inner_w);
    }
    if (l.fold < 4) {
        end_section(l.input_h);
    }
    if (l.fold < 3) {
        draw_pan(strip, inner_w, l.knob, false);
        end_section(l.pan_h);
    }

    // Fader with its cap and the gradient meters, centred; the dB value under them. The fader
    // takes exactly what the sections above and the rows below leave.
    float gain_db = strip.gain_db();
    const float m_w = 6.0F * scale;
    const float f_w = 20.0F * scale;
    const float group_w = f_w + 4.0F * scale + m_w * 2.0F + 2.0F * scale;
    const bool one_row = l.fold >= 5;
    const float fader_h =
        std::max(l.min_fader, strip_h - ImGui::GetCursorPosY() - (one_row ? l.bottom_row_h : l.bottom_h));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0F, (inner_w - group_w) * 0.5F));
    const bool reset = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    if (kit::fader("##fader", &gain_db, audio::ChannelStrip::kMinGainDb, audio::ChannelStrip::kMaxGainDb,
                   ImVec2(f_w, fader_h))) {
        // A double-click resets to 0 dB as its own undo step; a drag coalesces.
        bus_.set_strip_gain_db(tid, gain_db, !reset);
        engine_.submit_command(audio::EngineCommand::make_strip_gain_db(tid, gain_db));
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        bus_.break_coalescing();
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
    ImGui::SetItemTooltip("%.1f dB (drag; Shift: fine; double-click: 0 dB; right-click: more)",
                          static_cast<double>(gain_db));

    const audio::MeterSnapshot meter = strip.meter_snapshot();
    ImGui::SameLine(0.0F, 4.0F * scale);
    widgets::level_meter("##meter_l", meter.peak_l, meter.rms_l, ImVec2(m_w, fader_h));
    ImGui::SameLine(0.0F, 2.0F * scale);
    widgets::level_meter("##meter_r", meter.peak_r, meter.rms_r, ImVec2(m_w, fader_h));

    // The level in a fixed slot: its digits never move what is around it. Under the fader, or
    // between M and S on one row when the strip is short.
    char db_text[16];
    if (gain_db <= audio::ChannelStrip::kMinGainDb) {
        std::snprintf(db_text, sizeof db_text, "-inf");
    } else {
        std::snprintf(db_text, sizeof db_text, "%.1f", static_cast<double>(gain_db));
    }
    constexpr const char* kDbWidest = "-00.0";
    const float slot = kit::readout_width(db_text, kDbWidest);
    const auto draw_value = [&]() {
        // Right-aligned in its slot, so the decimal point stays put.
        const float pad = slot - ImGui::CalcTextSize(db_text).x;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad);
        kit::readout(db_text, db_text, t.text_dim);
        ImGui::SetItemTooltip("Level %s dB", db_text);
    };
    const bool muted = strip.is_muted();
    const auto draw_mute = [&](float w) {
        if (kit::toggle_pill("M###mute", muted, t.mute, w)) {
            bus_.set_strip_mute(tid, !muted);
            engine_.submit_command(audio::EngineCommand::make_strip_mute(tid, !muted));
        }
        ImGui::SetItemTooltip(muted ? "Muted: click to hear it" : "Mute");
    };
    const auto draw_solo = [&](float w) {
        const bool soloed = strip.is_soloed();
        if (kit::toggle_pill("S###solo", soloed, t.solo, w)) {
            bus_.set_strip_solo(tid, !soloed);
            engine_.submit_command(audio::EngineCommand::make_strip_solo(tid, !soloed));
        }
        ImGui::SetItemTooltip(soloed ? "Soloed: click to unsolo" : "Solo");
    };
    const float gap = 4.0F * scale;
    if (one_row) {
        const float pill_w = std::min(
            std::floor((inner_w - slot - gap * 2.0F) / (is_source ? 2.0F : 1.0F)), 30.0F * scale);
        const float row_w = pill_w * (is_source ? 2.0F : 1.0F) + slot + gap * (is_source ? 2.0F : 1.0F);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0F, (inner_w - row_w) * 0.5F));
        draw_mute(pill_w);
        ImGui::SameLine(0.0F, gap);
        const float row_y = ImGui::GetCursorPosY();
        ImGui::SetCursorPosY(row_y + (l.row_h - ImGui::GetTextLineHeight()) * 0.5F);
        draw_value();
        if (is_source) {
            ImGui::SameLine(0.0F, gap);
            ImGui::SetCursorPosY(row_y);
            draw_solo(pill_w);
        }
    } else {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0F, (inner_w - slot) * 0.5F));
        draw_value();
        // M / S pills, centred
        const float pill_w =
            std::min(is_source ? std::floor((inner_w - 4.0F * scale) * 0.5F) : inner_w, 40.0F * scale);
        const float pills_w = is_source ? 2.0F * pill_w + gap : pill_w;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0F, (inner_w - pills_w) * 0.5F));
        draw_mute(pill_w);
        if (is_source) {
            ImGui::SameLine(0.0F, gap);
            draw_solo(pill_w);
        }
    }
    // Layout check: the lowest control against the strip's own bottom and the visible area.
    {
        const ImGuiWindow* w = ImGui::GetCurrentWindow();
        const float bottom = std::min(w->Pos.y + w->Size.y, visible_bottom_);
        last_cut_px_ = std::max(last_cut_px_, ImGui::GetItemRectMax().y - bottom);
    }

    ImGui::EndChild();
    ImGui::PopID();
}

} // namespace baccan::ui

#include "ui/panels/transport_bar.hpp"

#include "core/paths.hpp"
#include "core/wav_io.hpp"
#include "ui/fonts.hpp"
#include "ui/icons.hpp"
#include "ui/kit.hpp"
#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

namespace baccan::ui {

namespace {

// Samples that size the readout slots: a new digit never moves what follows.
constexpr const char* kPositionWidest = "000.0.000";
constexpr const char* kBpmWidest = "000.0";
constexpr const char* kSignatureWidest = "00/00";
constexpr const char* kLoadWidest = "000 %";
constexpr const char* kXrunsWidest = "00000 XRuns";
constexpr const char* kLostWidest = "000000";

/// Padding inside the readout block and the chips.
float pad_x() {
    return 8.0F * kit::scale();
}
float pad_y() {
    return 3.0F * kit::scale();
}

float value_line() {
    const fonts::Scoped font(fonts::strong(), fonts::kBody);
    return ImGui::GetTextLineHeight();
}

float caption_line() {
    const fonts::Scoped font(fonts::strong(), fonts::kCaption);
    return ImGui::GetTextLineHeight();
}

float value_width(const char* text) {
    const fonts::Scoped font(fonts::strong(), fonts::kBody);
    return ImGui::CalcTextSize(text).x;
}

float caption_width(const char* text) {
    const fonts::Scoped font(fonts::strong(), fonts::kCaption);
    return ImGui::CalcTextSize(text).x;
}

/// One cell of the readout block: its width (the wider of value slot and caption).
float cell_width(const char* widest, const char* caption_text) {
    return std::max(value_width(widest), caption_width(caption_text)) + 2.0F * pad_x();
}

void draw_caption(ImDrawList* dl, ImVec2 pos, float width, const char* text) {
    const fonts::Scoped font(fonts::strong(), fonts::kCaption);
    const float w = ImGui::CalcTextSize(text).x;
    dl->AddText(ImVec2(std::floor(pos.x + (width - w) * 0.5F), pos.y), tokens().text_dim, text);
}

void draw_value(ImDrawList* dl, ImVec2 pos, float width, const char* text, ImU32 color) {
    const fonts::Scoped font(fonts::strong(), fonts::kBody);
    const float w = ImGui::CalcTextSize(text).x;
    dl->AddText(ImVec2(std::floor(pos.x + (width - w) * 0.5F), pos.y), color, text);
}

/// Width of a status chip: optional dot, optional bar, and the text slots.
struct ChipLayout {
    bool dot = true;
    bool bar = false;
    const char* widest = "";
    const char* extra_widest = nullptr; ///< a second, coloured part (XRuns, lost frames)
};

float chip_width(const ChipLayout& c) {
    const fonts::Scoped font(fonts::strong(), fonts::kCaption);
    const float s = kit::scale();
    float w = 2.0F * pad_x() + ImGui::CalcTextSize(c.widest).x;
    if (c.dot) {
        w += 6.0F * s + 6.0F * s;
    }
    if (c.bar) {
        w += 22.0F * s + 6.0F * s;
    }
    if (c.extra_widest != nullptr) {
        w += 8.0F * s + ImGui::CalcTextSize(c.extra_widest).x;
    }
    return w;
}

/// A read-only status chip (a rounded badge). Returns true when hovered.
bool status_chip(const char* id, const ChipLayout& c, ImU32 dot_color, const char* text, float bar_fraction,
                 const char* extra = nullptr, ImU32 extra_color = 0, ImU32 border = 0) {
    const Tokens t = live_tokens();
    const float s = kit::scale();
    const float w = chip_width(c);
    const float h = ImGui::GetFrameHeight();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    ImGui::Dummy(ImVec2(w, h));
    ImGui::PopID();
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + h);
    dl->AddRectFilled(p0, p1, hovered ? t.raised : t.frame, h * 0.5F);
    if (border != 0) {
        dl->AddRect(p0, p1, border, h * 0.5F, 1.5F * s);
    }
    const fonts::Scoped font(fonts::strong(), fonts::kCaption);
    float x = p0.x + pad_x();
    const float cy = p0.y + h * 0.5F;
    if (c.dot) {
        dl->AddCircleFilled(ImVec2(x + 3.0F * s, cy), 3.0F * s, dot_color);
        x += 12.0F * s;
    }
    if (c.bar) {
        const float bw = 22.0F * s;
        const float bh = 4.0F * s;
        dl->AddRectFilled(ImVec2(x, cy - bh * 0.5F), ImVec2(x + bw, cy + bh * 0.5F), t.meter_bg, bh * 0.5F);
        const float f = std::clamp(bar_fraction, 0.0F, 1.0F);
        if (f > 0.0F) {
            const ImU32 fill = f > 0.85F ? t.danger : (f > 0.6F ? t.warning : t.success);
            dl->AddRectFilled(ImVec2(x, cy - bh * 0.5F), ImVec2(x + std::max(bh, bw * f), cy + bh * 0.5F), fill,
                              bh * 0.5F);
        }
        x += bw + 6.0F * s;
    }
    const float th = ImGui::GetTextLineHeight();
    // Numbers are right-aligned in their slot (tabular digits): the unit stays where it is.
    const float slot = ImGui::CalcTextSize(c.widest).x;
    const float tw = ImGui::CalcTextSize(text).x;
    dl->AddText(ImVec2(std::floor(x + slot - tw), std::floor(cy - th * 0.5F)), t.text, text);
    x += slot;
    if (c.extra_widest != nullptr && extra != nullptr) {
        x += 8.0F * s;
        dl->AddText(ImVec2(std::floor(x), std::floor(cy - th * 0.5F)), extra_color != 0 ? extra_color : t.text, extra);
    }
    return hovered;
}

} // namespace

TransportBar::TransportBar(audio::AudioEngine& engine, core::CommandBus& command_bus) noexcept
    : engine_(engine)
    , bus_(command_bus) {
}

float TransportBar::row_height() {
    return std::max(ImGui::GetFrameHeight(), 2.0F * pad_y() + value_line() + caption_line());
}

void TransportBar::toggle_record() {
    if (session_->active) {
        stop_and_commit();
        return;
    }
    (void)audio::start_recording(engine_, bus_, *session_, audio::RecordOptions{count_in, punch});
}

void TransportBar::stop_and_commit() {
    const std::filesystem::path dir =
        recordings_dir_ ? recordings_dir_() : core::config_dir() / "recordings";
    (void)audio::stop_recording_and_commit(engine_, bus_, *session_, dir);
}

void TransportBar::toggle_play_or_stop_recording() {
    const bool playing = engine_.transport().is_playing();
    // Only the transport's own take: the sampler records independently of the transport.
    if (session_->active && (playing || engine_.is_counting_in())) {
        engine_.submit_command(audio::EngineCommand::make_play(false)); // the cursor stays where the take ended
        stop_and_commit();
        return;
    }
    engine_.submit_command(audio::EngineCommand::make_play(!playing));
}

void TransportBar::cycle_automation_mode() {
    if (automation_ == nullptr) {
        return;
    }
    const auto mode = automation_->mode();
    automation_->set_mode(mode == audio::AutomationRecordMode::Off     ? audio::AutomationRecordMode::Write
                          : mode == audio::AutomationRecordMode::Write ? audio::AutomationRecordMode::Touch
                                                                       : audio::AutomationRecordMode::Off);
}

float TransportBar::readout_block_width() {
    return cell_width(kPositionWidest, "BAR \xc2\xb7 BEAT") + cell_width(kBpmWidest, "BPM") +
           cell_width(kSignatureWidest, "SIG");
}

void TransportBar::draw_readout_block() {
    const audio::Transport& tp = engine_.transport();
    const Tokens t = live_tokens();
    const float h = row_height();
    const float w_pos = cell_width(kPositionWidest, "BAR \xc2\xb7 BEAT");
    const float w_bpm = cell_width(kBpmWidest, "BPM");
    const float w_sig = cell_width(kSignatureWidest, "SIG");
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rounding = ImGui::GetStyle().FrameRounding;
    dl->AddRectFilled(p0, ImVec2(p0.x + w_pos + w_bpm + w_sig, p0.y + h), t.frame, rounding);
    dl->AddLine(ImVec2(p0.x + w_pos, p0.y + pad_y()), ImVec2(p0.x + w_pos, p0.y + h - pad_y()), t.hairline);
    dl->AddLine(ImVec2(p0.x + w_pos + w_bpm, p0.y + pad_y()), ImVec2(p0.x + w_pos + w_bpm, p0.y + h - pad_y()),
                t.hairline);
    const float value_y = p0.y + pad_y();
    const float caption_y = value_y + value_line();

    // Position (bar.beat.tick)
    char bbt[32]{};
    tp.format_bar_beat_tick(bbt, sizeof(bbt));
    draw_value(dl, ImVec2(p0.x, value_y), w_pos, bbt, t.accent);
    draw_caption(dl, ImVec2(p0.x, caption_y), w_pos, "BAR \xc2\xb7 BEAT");
    ImGui::Dummy(ImVec2(w_pos, h));
    ImGui::SetItemTooltip("Song position: bar . beat . tick");

    // Tempo: dragged or typed (double-click), right-click for the value menu
    ImGui::SameLine(0.0F, 0.0F);
    {
        const ImVec2 c0 = ImGui::GetCursorScreenPos();
        const fonts::Scoped font(fonts::strong(), fonts::kBody);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, 0);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, with_alpha(t.raised, 0.8F));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, t.raised);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0F, 0.0F));
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.5F, 0.0F));
        ImGui::SetCursorScreenPos(ImVec2(c0.x + 2.0F, value_y));
        ImGui::SetNextItemWidth(w_bpm - 4.0F);
        auto bpm = static_cast<float>(bus_.model().transport.bpm);
        if (ImGui::DragFloat("##bpm", &bpm, 0.1F, 20.0F, 999.0F, "%.1f", ImGuiSliderFlags_AlwaysClamp)) {
            bus_.set_transport_bpm(static_cast<double>(bpm), true);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            bus_.break_coalescing();
        }
        ImGui::SetItemTooltip("Tempo: drag, or double-click to type (right-click: more)");
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(3);
        {
            const auto hooks = widgets::number_hooks("%.1f BPM");
            if (widgets::value_context_menu("##bpm_ctx", &bpm, 20.0F, 999.0F, 120.0F, &hooks)) {
                bus_.break_coalescing();
                bus_.set_transport_bpm(static_cast<double>(bpm), false);
            }
        }
        draw_caption(dl, ImVec2(c0.x, caption_y), w_bpm, "BPM");
        ImGui::SetCursorScreenPos(c0);
        ImGui::Dummy(ImVec2(w_bpm, h));
    }

    // Time signature
    ImGui::SameLine(0.0F, 0.0F);
    {
        const ImVec2 c0 = ImGui::GetCursorScreenPos();
        char signature[16]{};
        std::snprintf(signature, sizeof(signature), "%u/%u", static_cast<unsigned>(tp.time_sig_numerator()),
                      static_cast<unsigned>(tp.time_sig_denominator()));
        draw_value(dl, ImVec2(c0.x, value_y), w_sig, signature, t.text);
        draw_caption(dl, ImVec2(c0.x, caption_y), w_sig, "SIG");
        ImGui::Dummy(ImVec2(w_sig, h));
        ImGui::SetItemTooltip("Time signature here (right-click the Timeline's tempo strip to change it)");
    }
}

void TransportBar::draw_toolbar() {
    const audio::Transport& tp = engine_.transport();
    const audio::EngineTelemetry& tel = engine_.telemetry();
    const ImGuiStyle& style = ImGui::GetStyle();
    const Tokens t = live_tokens();
    const bool playing = tp.is_playing();
    const bool recording = tp.is_recording();
    const bool capturing = session_->active;
    const bool counting = engine_.is_counting_in();

    const float h = row_height();
    const float ib = kit::icon_button_width();
    const float sp = style.ItemSpacing.x * 0.5F;
    const float gap = style.ItemSpacing.x * 2.0F;
    const float room = ImGui::GetContentRegionAvail().x;
    const ImVec2 origin = ImGui::GetCursorScreenPos();

    // ---- What is shown, by priority: fold the least used parts first so the row never wraps.
    const float cpu = tel.cpu_load_percent.load(std::memory_order_relaxed);
    const std::uint32_t xruns = tel.xrun_count.load(std::memory_order_relaxed);
    const std::uint32_t sr = tel.sample_rate.load(std::memory_order_relaxed);
    const std::uint32_t buf = tel.buffer_size.load(std::memory_order_relaxed);
    const bool jack_ok = tel.jack_connected.load(std::memory_order_relaxed);
    const bool running = tel.backend_running.load(std::memory_order_relaxed);
    const bool lost = session_->dropped_frames > 0U && !capturing;

    std::string clip_label;
    std::string clip_name;
    if (const auto& alone = engine_.clip_playback(); alone.has_value()) {
        const core::ClipModel* clip = bus_.model().find_clip(alone->track_id, alone->clip_id);
        clip_name = clip != nullptr ? clip->name : std::string{};
        clip_label = "Clip: " + kit::elide(clip_name, ImGui::GetFontSize() * 7.0F) + "###clip_alone";
    }

    const ChipLayout audio_chip{true, false, "000 k \xc2\xb7 0000", nullptr};
    const ChipLayout load_chip{false, true, kLoadWidest, xruns > 0 ? kXrunsWidest : nullptr};
    const ChipLayout merged_chip{true, false, kLoadWidest, xruns > 0 ? kXrunsWidest : nullptr};
    const ChipLayout lost_chip{true, false, kLostWidest, nullptr};

    const float w_undo = 2.0F * ib + sp;
    const float w_play = 3.0F * ib + 2.0F * sp;
    const float w_read = readout_block_width();
    const int toggles_full = automation_ != nullptr ? 5 : 4;
    const float w_toggles_full = static_cast<float>(toggles_full) * ib + static_cast<float>(toggles_full - 1) * sp;
    const float w_toggles_folded = 3.0F * ib + 2.0F * sp;
    const float w_clip = clip_label.empty() ? 0.0F : gap + kit::button_width(clip_label.c_str());
    const float w_lost = lost ? gap + chip_width(lost_chip) : 0.0F;
    const float w_chips_full = chip_width(audio_chip) + sp + chip_width(load_chip);
    const float w_chips_merged = chip_width(merged_chip);

    // Fold levels (folded()): 1 count-in, punch and automation go into a menu; 2 the two chips
    // merge; 3 undo / redo leave (Edit menu, Ctrl+Z); 4 loop and metronome join the menu; 5 the
    // status chip goes into the menu too; 6 the clip name is shortened to "Clip".
    const float w_clip_short = clip_label.empty() ? 0.0F : gap + kit::button_width("Clip###clip_alone");
    const auto total = [&](int level) {
        const float toggles = level >= 4 ? ib : (level >= 1 ? w_toggles_folded : w_toggles_full);
        const float chips = level >= 5 ? 0.0F : gap + (level >= 2 ? w_chips_merged : w_chips_full);
        return (level >= 3 ? 0.0F : w_undo + gap) + w_play + gap + w_read + gap + toggles +
               (level >= 6 ? w_clip_short : w_clip) + w_lost + chips;
    };
    fold_ = 0;
    while (fold_ < 6 && total(fold_) > room + 0.5F) {
        ++fold_;
    }
    if (fold_ >= 6 && !clip_label.empty()) {
        clip_label = "Clip###clip_alone";
    }

    // Audio state and load (the chips, or lines of the menu once they are folded)
    char audio_text[48]{};
    char audio_full[96]{};
    ImU32 audio_color = t.text_faint;
    if (jack_ok || running) {
        std::snprintf(audio_text, sizeof(audio_text), "%u k \xc2\xb7 %u", (sr + 500U) / 1000U, buf);
        std::snprintf(audio_full, sizeof(audio_full), "Audio: %s (%u Hz \xc2\xb7 %u frames per block)",
                      jack_ok ? "PipeWire / JACK" : "Internal Clock", sr, buf);
        audio_color = jack_ok ? t.success : t.warning;
    } else {
        std::snprintf(audio_text, sizeof(audio_text), "Stopped");
        std::snprintf(audio_full, sizeof(audio_full), "Audio: stopped");
    }
    char load_text[16]{};
    std::snprintf(load_text, sizeof(load_text), "%.0f %%", static_cast<double>(cpu));
    char xrun_text[24]{};
    std::snprintf(xrun_text, sizeof(xrun_text), "%u XRuns", xruns);
    char status_text[192]{};
    std::snprintf(status_text, sizeof(status_text),
                  "%s\nDSP load %.1f %%\nXRuns (audio dropouts) %u\nInterface %.0f frames per second", audio_full,
                  static_cast<double>(cpu), xruns, static_cast<double>(ImGui::GetIO().Framerate));

    float x = origin.x;
    const auto place = [&](float width, float item_h) {
        ImGui::SetCursorScreenPos(ImVec2(x, std::floor(origin.y + (h - item_h) * 0.5F)));
        x += width;
    };

    // ---- Undo / redo
    if (fold_ < 3) {
        place(ib, ib);
        ImGui::BeginDisabled(!bus_.can_undo());
        if (kit::icon_button("undo", icons::kUndo2, nullptr)) {
            bus_.undo();
        }
        if (bus_.can_undo() && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Undo: %.*s (Ctrl+Z)", static_cast<int>(bus_.undo_description().size()),
                              bus_.undo_description().data());
        }
        ImGui::EndDisabled();
        x += sp;
        place(ib, ib);
        ImGui::BeginDisabled(!bus_.can_redo());
        if (kit::icon_button("redo", icons::kRedo2, nullptr)) {
            bus_.redo();
        }
        if (bus_.can_redo() && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Redo: %.*s (Ctrl+Y)", static_cast<int>(bus_.redo_description().size()),
                              bus_.redo_description().data());
        }
        ImGui::EndDisabled();
        x += gap;
    }

    // ---- Stop / play / record
    place(ib, ib);
    if (kit::icon_button("stop", icons::kSquare, "Stop (back to where play started)")) {
        engine_.submit_command(audio::EngineCommand::make_stop());
        if (session_->active) {
            stop_and_commit();
        }
    }
    x += sp;
    place(ib, ib);
    if (kit::icon_button("play", playing ? icons::kPause : icons::kPlay, playing ? "Pause (Space)" : "Play (Space)",
                         playing)) {
        engine_.submit_command(audio::EngineCommand::make_play(!playing));
    }
    x += sp;
    place(ib, ib);
    if (kit::icon_button("rec", counting ? icons::kTimer : icons::kCircle, nullptr, recording || capturing,
                         t.record)) {
        toggle_record();
    }
    ImGui::SetItemTooltip(counting ? "Counting in..."
                                   : "Record every armed track from its own input (Audio) or MIDI (Instrument)");
    x += gap;

    // ---- Position, tempo and metre
    place(w_read, h);
    draw_readout_block();
    x += gap;

    // ---- Loop, metronome, count-in, punch, automation
    const auto& loop = bus_.model().transport;
    const bool metro = tp.metronome_enabled();
    const auto toggle_loop = [&] {
        (void)bus_.set_transport_loop(!loop.loop_enabled, loop.loop_start_beats, loop.loop_end_beats);
        engine_.submit_command(audio::EngineCommand::make_loop(
            loop.loop_enabled, static_cast<float>(loop.loop_start_beats), static_cast<float>(loop.loop_end_beats)));
    };
    if (fold_ < 4) {
        place(ib, ib);
        if (kit::icon_button("loop", icons::kRepeat, nullptr, loop.loop_enabled)) {
            toggle_loop();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Loop %.2f - %.2f beats (Ctrl+L). Drag on the Timeline loop strip to set it.",
                              loop.loop_start_beats, loop.loop_end_beats);
        }
        x += sp;
        place(ib, ib);
        if (kit::icon_button("click", icons::kMetronome, "Metronome (accented on bar downbeats)", metro)) {
            engine_.submit_command(audio::EngineCommand::make_metronome(!metro));
        }
        x += sp;
    }

    const auto mode = automation_ != nullptr ? automation_->mode() : audio::AutomationRecordMode::Off;
    const char* mode_text = mode == audio::AutomationRecordMode::Write   ? "Write"
                            : mode == audio::AutomationRecordMode::Touch ? "Touch"
                                                                         : "Off";
    if (fold_ == 0) {
        place(ib, ib);
        if (kit::icon_button("count", icons::kTimer, "Count-in: one bar of clicks before recording starts",
                             count_in)) {
            count_in = !count_in;
        }
        x += sp;
        place(ib, ib);
        if (kit::icon_button("punch", icons::kArrowDownToLine,
                             "Punch in/out: keep only what is recorded inside the loop region", punch)) {
            punch = !punch;
        }
        if (automation_ != nullptr) {
            x += sp;
            place(ib, ib);
            const ImU32 color = mode == audio::AutomationRecordMode::Write ? t.record : t.warning;
            if (kit::icon_button("auto", icons::kSpline, nullptr, mode != audio::AutomationRecordMode::Off, color)) {
                cycle_automation_mode();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Automation recording: %s. Click: Off -> Write (keeps writing until Stop) -> "
                                  "Touch (writes only while you move a control).\nMove a fader, pan, send or "
                                  "plugin knob during playback to record it.",
                                  mode_text);
            }
        }
    } else {
        // The folded options: one button, lit when any of them is on (red with XRuns once the
        // status chip is folded too).
        place(ib, ib);
        const bool any = count_in || punch || mode != audio::AutomationRecordMode::Off ||
                         (fold_ >= 4 && (loop.loop_enabled || metro));
        const bool alarm = fold_ >= 5 && xruns > 0;
        if (kit::icon_button("rec_options", icons::kEllipsisVertical, nullptr, any || alarm,
                             alarm ? t.danger : 0)) {
            ImGui::OpenPopup("##rec_options");
        }
        if (ImGui::IsItemHovered()) {
            if (fold_ >= 5) {
                ImGui::SetTooltip("Transport options\nCount-in: %s \xc2\xb7 Punch: %s \xc2\xb7 Automation: %s\n%s",
                                  count_in ? "on" : "off", punch ? "on" : "off", mode_text, status_text);
            } else {
                ImGui::SetTooltip("Recording options\nCount-in: %s\nPunch in/out: %s\nAutomation: %s",
                                  count_in ? "on" : "off", punch ? "on" : "off", mode_text);
            }
        }
        if (ImGui::BeginPopup("##rec_options")) {
            if (fold_ >= 4) {
                if (ImGui::MenuItem("Loop", "Ctrl+L", loop.loop_enabled)) {
                    toggle_loop();
                }
                if (ImGui::MenuItem("Metronome", nullptr, metro)) {
                    engine_.submit_command(audio::EngineCommand::make_metronome(!metro));
                }
                ImGui::Separator();
            }
            ImGui::MenuItem("Count-in (one bar before recording)", nullptr, &count_in);
            ImGui::MenuItem("Punch in/out (inside the loop only)", nullptr, &punch);
            if (automation_ != nullptr) {
                ImGui::SeparatorText("Automation recording");
                if (ImGui::MenuItem("Off", nullptr, mode == audio::AutomationRecordMode::Off)) {
                    automation_->set_mode(audio::AutomationRecordMode::Off);
                }
                if (ImGui::MenuItem("Write (until Stop)", nullptr, mode == audio::AutomationRecordMode::Write)) {
                    automation_->set_mode(audio::AutomationRecordMode::Write);
                }
                if (ImGui::MenuItem("Touch (while you move a control)", nullptr,
                                    mode == audio::AutomationRecordMode::Touch)) {
                    automation_->set_mode(audio::AutomationRecordMode::Touch);
                }
            }
            if (fold_ >= 5) {
                ImGui::SeparatorText("Status");
                ImGui::TextUnformatted(status_text);
            }
            ImGui::EndPopup();
        }
    }

    // ---- The Piano Roll is playing one clip alone
    if (!clip_label.empty()) {
        x += gap;
        const float w = kit::button_width(clip_label.c_str());
        place(w, ImGui::GetFrameHeight());
        if (kit::toggle_pill(clip_label.c_str(), true, t.accent_lo)) {
            engine_.clear_clip_playback();
        }
        ImGui::SetItemTooltip("Only the clip \"%s\" is playing. Click to play the whole song.", clip_name.c_str());
    }

    // ---- The last take lost frames
    if (lost) {
        x += gap;
        place(chip_width(lost_chip), ImGui::GetFrameHeight());
        char text[24]{};
        std::snprintf(text, sizeof(text), "%llu", static_cast<unsigned long long>(session_->dropped_frames));
        if (status_chip("lost", lost_chip, t.danger, text, 0.0F, nullptr, 0, t.danger)) {
            ImGui::SetTooltip("The last take lost %llu frames: the disk thread could not keep up.",
                              static_cast<unsigned long long>(session_->dropped_frames));
        }
    }

    // ---- Audio state and load, at the right end when there is room
    const ImU32 border = xruns > 0 ? t.danger : 0;
    if (fold_ < 5) {
        const float chips_w = fold_ >= 2 ? w_chips_merged : w_chips_full;
        x = std::max(x + gap, origin.x + room - chips_w);
        if (fold_ >= 2) {
            place(w_chips_merged, ImGui::GetFrameHeight());
            if (status_chip("status", merged_chip, audio_color, load_text, 0.0F, xrun_text, t.danger, border)) {
                ImGui::SetTooltip("%s", status_text);
            }
        } else {
            place(chip_width(audio_chip), ImGui::GetFrameHeight());
            if (status_chip("audio", audio_chip, audio_color, audio_text, 0.0F)) {
                ImGui::SetTooltip("%s", status_text);
            }
            x += sp;
            place(chip_width(load_chip), ImGui::GetFrameHeight());
            if (status_chip("load", load_chip, 0, load_text, cpu / 100.0F, xrun_text, t.danger, border)) {
                ImGui::SetTooltip("%s", status_text);
            }
        }
    }

    // The row as one item, so the panel knows its extent.
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(std::max(0.0F, std::min(room, x - origin.x)), h));
}

void TransportBar::draw() {
    // Everything is on the one row (draw_toolbar): no second status row.
}

} // namespace baccan::ui

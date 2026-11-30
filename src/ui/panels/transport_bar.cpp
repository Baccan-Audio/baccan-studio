#include "ui/panels/transport_bar.hpp"

#include "core/paths.hpp"
#include "core/wav_io.hpp"
#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

namespace baccan::ui {

namespace {

bool toggle_button(const char* label, bool active, ImU32 active_color) {
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, active_color);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, active_color);
    }
    const bool pressed = ImGui::Button(label, ImVec2(ImGui::GetFrameHeight() * 2.4F, 0.0F));
    if (active) {
        ImGui::PopStyleColor(2);
    }
    return pressed;
}

} // namespace

TransportBar::TransportBar(audio::AudioEngine& engine, core::CommandBus& command_bus) noexcept
    : engine_(engine)
    , bus_(command_bus) {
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

void TransportBar::draw_toolbar() {
    const audio::Transport& tp = engine_.transport();
    const bool playing = tp.is_playing();
    const bool recording = tp.is_recording();

    if (toggle_button(playing ? "Pause" : "Play", playing, palette::kAccentDim)) {
        engine_.submit_command(audio::EngineCommand::make_play(!playing));
    }
    ImGui::SameLine();
    if (ImGui::Button("Stop", ImVec2(ImGui::GetFrameHeight() * 2.4F, 0.0F))) {
        engine_.submit_command(audio::EngineCommand::make_stop());
        if (session_->active) {
            stop_and_commit();
        }
    }
    ImGui::SameLine();
    const bool capturing = session_->active;
    const bool counting = engine_.is_counting_in();
    if (toggle_button(counting ? "1..2.." : "Rec", recording || capturing,
                      IM_COL32(170, 40, 40, 255))) {
        toggle_record();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Record every armed Audio track from its own input (R)");
    }
    ImGui::SameLine();
    if (toggle_button("Count", count_in, palette::kAccentDim)) {
        count_in = !count_in;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Count-in: one bar of clicks before recording starts");
    }
    ImGui::SameLine();
    if (toggle_button("Punch", punch, palette::kAccentDim)) {
        punch = !punch;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Punch in/out: keep only what is recorded inside the loop region");
    }
    if (session_->dropped_frames > 0U && !capturing) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.95F, 0.35F, 0.35F, 1.0F), "Rec lost %llu frames",
                           static_cast<unsigned long long>(session_->dropped_frames));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("The disk/collector thread could not keep up during the last take.");
        }
    }

    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 2.5F);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0F);
    auto bpm = static_cast<float>(bus_.model().transport.bpm);
    if (ImGui::DragFloat("BPM", &bpm, 0.1F, 20.0F, 999.0F, "%.1f", ImGuiSliderFlags_AlwaysClamp)) {
        bus_.set_transport_bpm(static_cast<double>(bpm), true);
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        bus_.break_coalescing();
    }
    {
        const auto hooks = widgets::number_hooks("%.1f BPM");
        if (widgets::value_context_menu("##bpm_ctx", &bpm, 20.0F, 999.0F, 120.0F, &hooks)) {
            bus_.break_coalescing();
            bus_.set_transport_bpm(static_cast<double>(bpm), false);
        }
    }

    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 2.5F);
    ImGui::Text("%u/%u", static_cast<unsigned>(tp.time_sig_numerator()),
                static_cast<unsigned>(tp.time_sig_denominator()));

    char bbt[32]{};
    tp.format_bar_beat_tick(bbt, sizeof(bbt));
    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 2.5F);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(palette::kAccent), "%s", bbt);

    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 2.5F);
    const bool metro = tp.metronome_enabled();
    if (toggle_button("Click", metro, palette::kAccentDim)) {
        engine_.submit_command(audio::EngineCommand::make_metronome(!metro));
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Metronome Click (accented on bar downbeats)");
    }

    ImGui::SameLine();
    const auto& loop = bus_.model().transport;
    if (toggle_button("Loop", loop.loop_enabled, palette::kAccentDim)) {
        (void)bus_.set_transport_loop(!loop.loop_enabled, loop.loop_start_beats,
                                      loop.loop_end_beats);
        engine_.submit_command(audio::EngineCommand::make_loop(
            loop.loop_enabled, static_cast<float>(loop.loop_start_beats),
            static_cast<float>(loop.loop_end_beats)));
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Loop %.2f - %.2f beats (Ctrl+L). Drag on the Timeline loop strip to set it.",
                          loop.loop_start_beats, loop.loop_end_beats);
    }

    if (automation_ != nullptr) {
        ImGui::SameLine();
        const auto mode = automation_->mode();
        const char* label = mode == audio::AutomationRecordMode::Write   ? "Auto: Write"
                            : mode == audio::AutomationRecordMode::Touch ? "Auto: Touch"
                                                                         : "Auto";
        if (toggle_button(label, mode != audio::AutomationRecordMode::Off,
                          mode == audio::AutomationRecordMode::Write ? IM_COL32(190, 45, 45, 255) : IM_COL32(200, 130, 40, 255))) {
            automation_->set_mode(mode == audio::AutomationRecordMode::Off     ? audio::AutomationRecordMode::Write
                                  : mode == audio::AutomationRecordMode::Write ? audio::AutomationRecordMode::Touch
                                                                               : audio::AutomationRecordMode::Off);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Automation recording while playing: Off -> Write (keeps writing until "
                              "Stop) -> Touch (writes only while you move a control).\nMove a fader, "
                              "pan, send or plugin knob during playback to record it.");
        }
    }

    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 3.0F);
    ImGui::BeginDisabled(!bus_.can_undo());
    if (ImGui::Button("Undo")) {
        bus_.undo();
    }
    if (bus_.can_undo() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Undo: %.*s (Ctrl+Z)", static_cast<int>(bus_.undo_description().size()),
                          bus_.undo_description().data());
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(!bus_.can_redo());
    if (ImGui::Button("Redo")) {
        bus_.redo();
    }
    if (bus_.can_redo() && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Redo: %.*s (Ctrl+Y)", static_cast<int>(bus_.redo_description().size()),
                          bus_.redo_description().data());
    }
    ImGui::EndDisabled();
}

void TransportBar::draw() {
    const ImGuiIO& io = ImGui::GetIO();
    const audio::EngineTelemetry& tel = engine_.telemetry();

    const float cpu = tel.cpu_load_percent.load(std::memory_order_relaxed);
    const std::uint32_t xruns = tel.xrun_count.load(std::memory_order_relaxed);
    const std::uint32_t sr = tel.sample_rate.load(std::memory_order_relaxed);
    const std::uint32_t buf = tel.buffer_size.load(std::memory_order_relaxed);
    const bool jack_ok = tel.jack_connected.load(std::memory_order_relaxed);
    const bool running = tel.backend_running.load(std::memory_order_relaxed);

    ImGui::TextDisabled("CPU  %.1f%%", static_cast<double>(cpu));
    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 3.0F);
    if (xruns > 0) {
        ImGui::TextColored(ImVec4(0.95F, 0.35F, 0.35F, 1.0F), "XRuns  %u", xruns);
    } else {
        ImGui::TextDisabled("XRuns  0");
    }
    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 3.0F);
    ImGui::TextDisabled("UI  %.0f FPS", static_cast<double>(io.Framerate));
    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 3.0F);

    if (jack_ok) {
        ImGui::TextColored(ImVec4(0.45F, 0.85F, 0.55F, 1.0F),
                           "Audio: PipeWire / JACK (%u Hz · %u f)", sr, buf);
    } else if (running) {
        ImGui::TextColored(ImVec4(0.85F, 0.72F, 0.38F, 1.0F),
                           "Audio: Internal Clock (%u Hz · %u f)", sr, buf);
    } else {
        ImGui::TextDisabled("Audio: stopped");
    }
}

} // namespace baccan::ui

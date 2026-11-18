#include "ui/panels/transport_bar.hpp"

#include "ui/theme.hpp"

#include <cstdio>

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
    }
    ImGui::SameLine();
    if (toggle_button("Rec", recording, IM_COL32(170, 40, 40, 255))) {
        engine_.submit_command(audio::EngineCommand::make_recording(!recording));
    }

    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 2.5F);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0F);
    auto bpm = static_cast<float>(bus_.model().transport.bpm);
    if (ImGui::DragFloat("BPM", &bpm, 0.1F, 20.0F, 999.0F, "%.1f", ImGuiSliderFlags_AlwaysClamp)) {
        bus_.set_transport_bpm(static_cast<double>(bpm), true);
        engine_.submit_command(audio::EngineCommand::make_bpm(bpm));
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        bus_.break_coalescing();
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

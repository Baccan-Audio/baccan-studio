#include "ui/panels/transport_bar.hpp"

#include "core/paths.hpp"
#include "core/wav_io.hpp"
#include "ui/theme.hpp"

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

void commit_recorded_take(audio::AudioEngine& engine, core::CommandBus& bus) {
    auto take = engine.stop_recording_capture();
    if (!take.has_value() || take->buffer == nullptr || take->buffer->frame_count() == 0) {
        return;
    }

    const std::filesystem::path rec_dir = core::config_dir() / "recordings";
    std::error_code ec;
    std::filesystem::create_directories(rec_dir, ec);

    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    const std::filesystem::path wav_path = rec_dir / ("rec_" + std::to_string(now_ms) + ".wav");

    const std::size_t frames = take->buffer->frame_count();
    const std::uint32_t sample_rate =
        take->buffer->sample_rate > 0 ? take->buffer->sample_rate : 48000U;
    (void)core::write_wav_file(wav_path, take->buffer->samples_l.data(),
                               take->buffer->samples_r.data(), frames, sample_rate);

    const double dur_sec =
        static_cast<double>(frames) / std::max(1.0, static_cast<double>(sample_rate));
    const double dur_beats = std::max(0.25, dur_sec * (bus.model().transport.bpm / 60.0));
    (void)bus.create_audio_clip(take->track_id, wav_path.stem().string(), take->start_beat,
                                dur_beats, wav_path.string(), take->buffer);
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
        if (engine_.is_capturing_audio()) {
            commit_recorded_take(engine_, bus_);
        }
    }
    ImGui::SameLine();
    if (toggle_button("Rec", recording, IM_COL32(170, 40, 40, 255))) {
        if (!recording) {
            std::uint32_t tid = 0;
            const auto& tracks = bus_.model().tracks;
            for (const core::TrackModel& trk : tracks) {
                if (trk.kind == core::TrackCategory::Audio && trk.armed) {
                    tid = trk.track_id;
                    break;
                }
            }
            if (tid == 0) {
                for (const core::TrackModel& trk : tracks) {
                    if (trk.kind == core::TrackCategory::Audio) {
                        tid = trk.track_id;
                        break;
                    }
                }
            }
            if (tid == 0) {
                tid = bus_.create_track(core::TrackCategory::Audio, "Rec Audio", 0xD45555FF);
                if (tid != 0) {
                    (void)bus_.set_track_armed(tid, true);
                }
            }
            if (tid != 0) {
                (void)engine_.begin_recording_capture(tid, tp.beat_position());
            }
            engine_.submit_command(audio::EngineCommand::make_recording(true));
        } else {
            engine_.submit_command(audio::EngineCommand::make_recording(false));
            commit_recorded_take(engine_, bus_);
        }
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

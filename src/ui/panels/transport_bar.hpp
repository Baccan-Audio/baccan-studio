#pragma once

#include "audio/audio_engine.hpp"
#include "audio/automation_recorder.hpp"
#include "audio/recording_session.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"

#include <filesystem>
#include <functional>

namespace baccan::ui {

/// Transport Bar wired to the live AudioEngine & CommandBus (SPEC UI-3, TP-1, CB-1).
class TransportBar final : public Panel {
public:
    TransportBar(audio::AudioEngine& engine, core::CommandBus& command_bus) noexcept;
    ~TransportBar() override = default;

    [[nodiscard]] const char* id() const override { return "transport"; }
    [[nodiscard]] const char* title() const override { return "Transport"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {900.0F, 90.0F}; }
    [[nodiscard]] ImGuiWindowFlags window_flags() const override {
        return ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    }
    void draw_toolbar() override;
    void draw() override;

    /// M17: shared recording session (also used by MCP) and where takes are written.
    void set_recording_context(audio::RecordingSession* session,
                               std::function<std::filesystem::path()> recordings_dir) {
        session_ = session;
        recordings_dir_ = std::move(recordings_dir);
    }
    /// M25: automation recording (the "Auto" button cycles Off / Write / Touch).
    void set_automation_recorder(audio::AutomationRecorder* recorder) { automation_ = recorder; }
    /// Space bar: play / pause, but while a take is being recorded it stops the recording and
    /// puts the take on the timeline (pausing alone would leave the capture running).
    void toggle_play_or_stop_recording();
    /// Count-in / punch toggles (persisted by the owner via the getters).
    bool count_in = false;
    bool punch = false;

private:
    void toggle_record();
    void stop_and_commit();

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    audio::RecordingSession own_session_;
    audio::AutomationRecorder* automation_ = nullptr;
    audio::RecordingSession* session_ = &own_session_;
    std::function<std::filesystem::path()> recordings_dir_;
};

} // namespace baccan::ui

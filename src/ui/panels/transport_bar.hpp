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
    [[nodiscard]] ImVec2 default_detached_size() const override { return {900.0F, 64.0F}; }
    [[nodiscard]] ImGuiWindowFlags window_flags() const override {
        return ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar;
    }
    /// One row: the panel has no content under its toolbar.
    [[nodiscard]] bool toolbar_only() const override { return true; }
    void draw_toolbar() override;
    void draw() override;

    /// Height of the Transport's one row at the current UI scale (the readout block).
    [[nodiscard]] static float row_height();
    /// How much of the row was folded on the last frame to keep it on one line: 0 = nothing,
    /// 1 = count-in / punch / automation in a menu, 2 = the two status chips merged into one,
    /// 3 = undo / redo hidden too (they stay in the Edit menu and on Ctrl+Z / Ctrl+Y), 4 = loop and
    /// metronome in the menu too, 5 = the status chip in the menu, 6 = the clip name shortened.
    [[nodiscard]] int folded() const noexcept { return fold_; }

    /// M17: shared recording session (also used by MCP) and where takes are written.
    void set_recording_context(audio::RecordingSession* session,
                               std::function<std::filesystem::path()> recordings_dir) {
        session_ = session;
        recordings_dir_ = std::move(recordings_dir);
    }
    /// M25: automation recording (the automation icon cycles Off / Write / Touch).
    void set_automation_recorder(audio::AutomationRecorder* recorder) { automation_ = recorder; }
    /// Space bar: play / pause, but while a take is being recorded it stops the recording and
    /// puts the take on the timeline (pausing alone would leave the capture running).
    void toggle_play_or_stop_recording();
    /// Count-in / punch toggles (persisted by the owner via the getters).
    bool count_in = false;
    bool punch = false;
    /// The Record button (Help → Search commands runs it too).
    void toggle_record();
    /// The Stop button.
    void stop_and_commit();

private:
    void cycle_automation_mode();
    [[nodiscard]] static float readout_block_width();
    void draw_readout_block();

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    audio::RecordingSession own_session_;
    audio::AutomationRecorder* automation_ = nullptr;
    audio::RecordingSession* session_ = &own_session_;
    std::function<std::filesystem::path()> recordings_dir_;
    int fold_ = 0;
};

} // namespace baccan::ui

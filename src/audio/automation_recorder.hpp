#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace baccan::audio {

/// Automation recording (M25 stage 3). While the transport plays and a mode other than `Off` is
/// set, every fader / pan / send-level / device-parameter edit that reaches the CommandBus (knobs,
/// MIDI, MCP) is captured with the playhead position; when the pass ends the points are merged
/// into the parameter's lane in ONE undo step (the lane is created if needed).
///
/// - **Write:** the pass lasts until Stop (or the mode is switched off); the value is held until then.
/// - **Touch:** the pass ends 0.4 s after the last edit; the lane then resumes by itself.
/// While a pass is open the lane's own playback is suspended (engine lane override) so it does not
/// fight the hand. Main thread only; `pump()` once per frame.
enum class AutomationRecordMode : std::uint8_t { Off, Write, Touch };

class AutomationRecorder {
public:
    static constexpr double kTouchReleaseSeconds = 0.4;

    AutomationRecorder(AudioEngine& engine, core::CommandBus& bus,
                       std::function<double()> clock_seconds = nullptr);

    void set_mode(AutomationRecordMode mode);
    [[nodiscard]] AutomationRecordMode mode() const noexcept { return mode_; }

    /// Observer for `CommandBus::set_edit_observer` (does nothing but remember the edit).
    void on_edit(const core::CommandBus::ParamEdit& edit);
    /// Ends the passes that are over and commits them.
    void pump();
    [[nodiscard]] std::size_t open_passes() const noexcept { return passes_.size(); }

private:
    using Key = std::tuple<int, std::uint32_t, int, std::uint32_t>; // kind, track, slot, param
    struct Pass {
        core::AutomationTargetKind kind = core::AutomationTargetKind::StripGain;
        std::uint32_t track_id = 0;
        int slot_index = -1;
        std::uint32_t param_id = 0;
        std::uint32_t lane_id = 0; ///< existing lane suspended during the pass (0 = none yet)
        std::vector<std::pair<double, float>> points;
        double first_beat = 0.0;
        double end_beat = 0.0;
        float last_value = 0.0F;
        double last_edit_time = 0.0;
    };

    void finish(const Pass& pass);
    [[nodiscard]] std::uint32_t find_lane(const Pass& pass) const;

    AudioEngine& engine_;
    core::CommandBus& bus_;
    std::function<double()> clock_;
    AutomationRecordMode mode_ = AutomationRecordMode::Off;
    std::map<Key, Pass> passes_;
};

} // namespace baccan::audio

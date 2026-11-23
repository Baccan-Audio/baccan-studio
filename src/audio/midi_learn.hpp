#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"

#include <cstdint>
#include <functional>
#include <optional>

namespace baccan::audio {

/// MIDI learn (M25 stage 5). A parameter is put in "learn" state; the next control change from the
/// hardware binds that controller (and channel) to it, stored in the project (`MidiMappingModel`,
/// undoable). Afterwards the controller moves the parameter: absolute value CC 0..127 -> 0..1,
/// applied through the CommandBus (so automation recording sees it and a drag is one coalesced undo
/// step) and sent to the engine for immediate effect. Bound controllers are not forwarded to the
/// instrument. Main thread only; `pump()` once per frame.
class MidiLearn {
public:
    struct Target {
        core::AutomationTargetKind kind = core::AutomationTargetKind::DeviceParam;
        std::uint32_t track_id = 0; ///< 0 = Master
        int slot_index = -1;        ///< device slot (-1 instrument, 0..3 insert) or send index
        std::uint32_t param_id = 0;
        bool operator==(const Target&) const = default;
    };

    MidiLearn(AudioEngine& engine, core::CommandBus& bus, std::function<double()> clock_seconds = nullptr);

    void start_learning(const Target& target);
    void cancel_learning();
    [[nodiscard]] bool is_learning() const noexcept { return learning_.has_value(); }
    [[nodiscard]] const std::optional<Target>& learning_target() const noexcept { return learning_; }

    /// The mapping bound to `target`, if any.
    [[nodiscard]] const core::MidiMappingModel* mapping_for(const Target& target) const;

    /// Drains the engine's control-change queue and applies / learns; call once per frame.
    void pump();
    /// Same path as a hardware message (tools, tests): `value` 0..127.
    void inject_cc(std::uint8_t channel, std::uint8_t cc, std::uint8_t value);

private:
    void handle(const AudioEngine::MidiCcEvent& ev);
    void apply(const core::MidiMappingModel& m, std::uint8_t value);
    void refresh_engine_map();

    AudioEngine& engine_;
    core::CommandBus& bus_;
    std::function<double()> clock_;
    std::optional<Target> learning_;
    std::uint64_t seen_revision_ = ~0ULL;
    double last_apply_time_ = 0.0;
    bool applied_since_break_ = false;
};

} // namespace baccan::audio

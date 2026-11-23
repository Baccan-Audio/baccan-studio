#pragma once

#include "audio/audio_engine.hpp"
#include "audio/midi_learn.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"
#include "ui/panels/device_panel.hpp"

#include <vector>

namespace baccan::ui {

/// Mixer View synced 1:1 with Source Tracks + Aux Returns + Master Bus via CommandBus
/// (SPEC UI-5, UI-8, RO-1..RO-4, CB-1).
class MixerView final : public Panel {
public:
    MixerView(audio::AudioEngine& engine, core::CommandBus& command_bus,
              DevicePanel& device_panel) noexcept;
    ~MixerView() override = default;

    [[nodiscard]] const char* id() const override { return "mixer"; }
    [[nodiscard]] const char* title() const override { return "Mixer"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {920.0F, 440.0F}; }
    void draw() override;
    void set_midi_learn(audio::MidiLearn* learn) noexcept { midi_learn_ = learn; }

private:
    void draw_strip(audio::ChannelStrip& strip, float strip_w, float strip_h);

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    DevicePanel& device_panel_;
    audio::MidiLearn* midi_learn_ = nullptr;
    std::vector<audio::ChannelStrip*> strip_snapshot_; ///< Per-frame copy, see draw()
};

} // namespace baccan::ui

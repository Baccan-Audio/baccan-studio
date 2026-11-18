#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"

#include <array>
#include <cstdint>

namespace baccan::ui {

/// Generic parameter editor and live keyboard strip for built-in devices
/// (SPEC §7 DV-2..DV-3, CB-1, Issues #25, #28).
class DevicePanel final : public Panel {
public:
    DevicePanel(audio::AudioEngine& engine, core::CommandBus& command_bus) noexcept;
    ~DevicePanel() override = default;

    [[nodiscard]] const char* id() const override { return "device"; }
    [[nodiscard]] const char* title() const override { return "Device Rack"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {640.0F, 420.0F}; }

    void draw_toolbar() override;
    void draw() override;

    /// Selects which track and slot (-1 = instrument, 0..3 = insert) is inspected.
    void select_slot(std::uint32_t track_id, int slot_index) noexcept;

    [[nodiscard]] std::uint32_t selected_track_id() const noexcept { return selected_track_id_; }
    [[nodiscard]] int selected_slot_index() const noexcept { return selected_slot_index_; }

    /// Computer-keyboard base octave (default 4 -> C4 = MIDI 60).
    [[nodiscard]] int base_octave() const noexcept { return base_octave_; }
    void set_base_octave(int octave) noexcept;

    /// Tracks active notes from QWERTY / on-screen piano for visual feedback.
    void notify_key_state(std::uint8_t midi_key, bool pressed) noexcept;

private:
    void draw_parameters(audio::ChannelStrip& strip, audio::AudioDevice& device);
    void draw_piano_strip(std::uint32_t target_track_id);

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    std::uint32_t selected_track_id_ = 1;
    int selected_slot_index_ = -1; // -1 = Instrument, 0..3 = FX Insert
    int base_octave_ = 4;
    int mouse_held_key_ = -1;
    std::array<bool, 128> key_down_{};
};

} // namespace baccan::ui

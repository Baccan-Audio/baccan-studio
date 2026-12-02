#pragma once

#include "audio/audio_engine.hpp"
#include "audio/midi_learn.hpp"
#include "core/command_bus.hpp"

#include <cstdint>

/// Output routing and send controls shared by the Mixer strips and the Inspector, so both edit a
/// track the same way (every change goes through the CommandBus).
namespace baccan::ui::routing {

/// The output of a Source or Group track: the Master or a Group (D-016). A combo `width` wide.
void output_combo(core::CommandBus& bus, std::uint32_t track_id, float width);

/// One configured send of `strip` (`index` 0 or 1): on / off, pre / post fader and the level in
/// dB (drag; right-click for a value, reset and MIDI learn). Draws nothing for an unused send.
/// Returns true if the send exists (a row was drawn).
bool send_row(core::CommandBus& bus, audio::AudioEngine& engine, audio::MidiLearn* learn, audio::ChannelStrip& strip,
              std::uint8_t index, float width);

/// How many sends of `strip` are in use (0..2).
[[nodiscard]] int sends_in_use(const audio::ChannelStrip& strip) noexcept;

/// The effect in insert `slot_index` of a track (0: the Master) as the project describes it;
/// nullptr for an empty slot, an instrument or an unknown track.
[[nodiscard]] const core::DeviceInstanceModel* insert_model(const core::ProjectModel& project, std::uint32_t track_id,
                                                           int slot_index) noexcept;

/// The on / off switch in the lists of a track's effects (a Mixer strip, the Inspector): a power
/// mark in a box `width` x `height` at the cursor. Dim while the effect is bypassed; on a frozen
/// track it is disabled and says why. Draws nothing for an empty slot. Returns true when clicked:
/// the caller then calls `CommandBus::set_device_bypass` once it has finished reading the project
/// (a command replaces the model).
[[nodiscard]] bool power_button(const core::ProjectModel& project, std::uint32_t track_id, int slot_index, float width,
                                float height);

} // namespace baccan::ui::routing

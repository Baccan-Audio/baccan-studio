#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/user_presets.hpp"

#include <cstdint>
#include <span>

namespace baccan::audio {

/// The whole opaque state of a plugin, however large. Empty if it cannot be saved. Main thread; the
/// view is valid until the next call.
[[nodiscard]] std::span<const std::uint8_t> save_device_state(const AudioDevice& device);

/// Snapshot of a live device for a user preset: every parameter except the MIDI controller stand-ins,
/// plus the opaque plugin state for devices that have one (third-party plugins).
[[nodiscard]] core::UserPresetData capture_user_preset(const AudioDevice& device,
                                                       const std::string& plugin_id,
                                                       const std::string& name);

/// Applies a user preset to the device in (`track_id`, `slot_index`) (-1 = instrument): the plugin
/// state is loaded first (when both have one), then the saved parameters (format 2), then what the
/// device reports goes through the CommandBus as one undoable step and is mirrored to the RT engine.
/// Returns false if nothing could be applied.
bool apply_user_preset(AudioDevice& device, std::uint32_t track_id, int slot_index,
                       const core::UserPresetData& preset, core::CommandBus& bus,
                       AudioEngine& engine);

} // namespace baccan::audio

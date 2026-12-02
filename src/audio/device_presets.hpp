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

/// Snapshot of a live device for a user preset. A device with an opaque state (third-party plugins)
/// stores that state and, of its parameters, only `host_params`: the ones the project set on it. A
/// device without a state stores every parameter. MIDI controller stand-ins are never stored.
[[nodiscard]] core::UserPresetData capture_user_preset(
    AudioDevice& device, const std::string& plugin_id, const std::string& name,
    std::span<const std::pair<std::uint32_t, float>> host_params);

/// Applies a user preset to the device in (`track_id`, `slot_index`) (-1 = instrument) as one undo
/// step. With a plugin state: the state is loaded, then the preset's own parameters (format 3; older
/// files list them all, so they are ignored), which replace the project's settings of the slot.
/// Without one: the parameters are set. Returns false if nothing could be applied.
bool apply_user_preset(AudioDevice& device, std::uint32_t track_id, int slot_index,
                       const core::UserPresetData& preset, core::CommandBus& bus,
                       AudioEngine& engine);

} // namespace baccan::audio

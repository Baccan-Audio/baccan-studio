#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

/// What the editor frame does to a device, shared by the frame (src/ui/panels/editor_frame.cpp) and
/// the MCP tools, so a person and an AI client get the same result: presets in browser order with
/// the one in use, previous / next, A/B compare and randomise. Every change goes through the
/// CommandBus as one undo step and reaches the engine at once. Main thread only.
namespace baccan::audio {

using ParamValues = std::vector<std::pair<std::uint32_t, float>>;

/// Every parameter a person sets on a running device (MIDI-controller stand-ins left out).
[[nodiscard]] ParamValues device_param_values(const AudioDevice& device);

/// One entry of a device's preset list: its factory presets, then the user presets saved for it.
struct PresetChoice {
    std::string name;
    bool user = false;
    std::uint32_t factory_index = 0;  ///< factory presets
    std::filesystem::path path;       ///< user presets
    /// "<plugin id>/<name>": the key of `AppSettings::favorite_presets`.
    [[nodiscard]] std::string favorite_key(const std::string& plugin_id) const { return plugin_id + "/" + name; }
};

/// Factory presets, then user presets (sorted by name).
[[nodiscard]] std::vector<PresetChoice> preset_choices(const AudioDevice& device, const std::string& plugin_id);

/// The entry of `choices` whose values the device holds now, -1 if none does (edited or never
/// loaded). Factory presets are compared through a fresh instance of the device, user presets
/// without a plugin state through their file. Values within 1e-4 count as equal.
[[nodiscard]] int current_preset(const AudioDevice& device, const std::string& plugin_id,
                                 const std::vector<PresetChoice>& choices);

/// Loads `choice` on the device in (`track_id`, `slot_index`) as one undo step; false with `error`.
bool load_preset_choice(AudioDevice& device, std::uint32_t track_id, int slot_index, const std::string& plugin_id,
                        const PresetChoice& choice, core::CommandBus& bus, AudioEngine& engine,
                        std::string* error = nullptr);

/// The index `step` places after the current preset (wrapping); the first (or last) entry when no
/// preset is in use. -1 when there are none.
[[nodiscard]] int stepped_preset(int current, int step, std::size_t count) noexcept;

/// Parameters randomise may change: not MIDI-controller stand-ins, pad sample settings, on / off
/// switches, triggers (a meter's Reset) nor output levels (makeup, output / master gain, a drum
/// voice's level), so that one click cannot make the sound much louder.
[[nodiscard]] bool randomizable(const AudioDevice& device, const ParamInfo& info);

/// New values for the randomisable parameters: each moves at most `amount` (0..1 of its range) from
/// where it is, at random but repeatably for the same `seed`.
[[nodiscard]] ParamValues random_params(const AudioDevice& device, float amount, std::uint32_t seed);

/// Randomises the device in a slot as one undo step ("Randomise"). False when nothing changes.
bool randomize_device(AudioDevice& device, std::uint32_t track_id, int slot_index, float amount,
                      std::uint32_t seed, core::CommandBus& bus, AudioEngine& engine);

/// A/B compare of the device in a slot: switch to the other setting, or copy this one over it.
bool compare_switch(const AudioDevice& device, std::uint32_t track_id, int slot_index, core::CommandBus& bus,
                    AudioEngine& engine);
bool compare_copy(const AudioDevice& device, std::uint32_t track_id, int slot_index, core::CommandBus& bus);

/// Sends the project's values of a slot to the running device at once (the engine would otherwise
/// pick them up at its next sync).
void push_params_to_engine(std::uint32_t track_id, int slot_index, const ParamValues& values, AudioEngine& engine);

} // namespace baccan::audio

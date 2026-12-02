#include "audio/device_presets.hpp"

#include "core/base64.hpp"

#include <algorithm>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace baccan::audio {

std::span<const std::uint8_t> save_device_state(const AudioDevice& device) {
    // Sample-based synths (reFX Nexus) have large states. A plugin reports the size it wanted to
    // write, so a state that does not fit is saved again into a buffer that does.
    constexpr std::size_t kUsual = 16U << 20;
    constexpr std::size_t kLimit = 512U << 20;
    static thread_local std::vector<std::uint8_t> buf(kUsual); // zero-filled once per thread
    std::size_t n = device.save_state_to_buffer(buf.data(), buf.size());
    if (n > buf.size() && n <= kLimit) {
        buf.resize(n);
        n = device.save_state_to_buffer(buf.data(), buf.size());
    }
    if (n > buf.size()) {
        return {}; // never read past the buffer
    }
    return {buf.data(), n};
}

namespace {

std::unordered_set<std::uint32_t> controller_params(const AudioDevice& device) {
    // Controller stand-ins are never saved nor written (see ParamInfo::midi_controller).
    std::unordered_set<std::uint32_t> out;
    for (std::uint32_t i = 0; i < device.param_count(); ++i) {
        if (const ParamInfo info = device.param_info(i); info.midi_controller) {
            out.insert(info.id);
        }
    }
    return out;
}

} // namespace

core::UserPresetData capture_user_preset(
    AudioDevice& device, const std::string& plugin_id, const std::string& name,
    std::span<const std::pair<std::uint32_t, float>> host_params) {
    core::UserPresetData p;
    p.name = name;
    p.plugin_id = plugin_id;
    device.refresh_parameters(true);
    if (device.has_state_stream()) {
        if (const auto state = save_device_state(device); !state.empty()) {
            p.state_b64 = core::base64_encode(state.data(), state.size());
        }
    }
    const auto controllers = controller_params(device);
    if (!p.state_b64.empty()) {
        // The state holds the sound. Beside it go only the parameters set from Baccan, which a plugin
        // that has not processed them yet does not have in its state. Writing all of them back after a
        // state silenced a Kontakt instrument: its values were not yet the instrument's.
        for (const auto& [id, value] : host_params) {
            if (!controllers.contains(id)) {
                p.params.emplace_back(id, device.get_param_normalized(id));
            }
        }
        return p;
    }
    for (std::uint32_t i = 0; i < device.param_count(); ++i) {
        const ParamInfo info = device.param_info(i);
        if (!info.midi_controller) {
            p.params.emplace_back(info.id, device.get_param_normalized(info.id));
        }
    }
    return p;
}

bool apply_user_preset(AudioDevice& device, std::uint32_t track_id, int slot_index,
                       const core::UserPresetData& preset, core::CommandBus& bus,
                       AudioEngine& engine) {
    const auto controllers = controller_params(device);
    const auto saved_params = [&]() {
        std::vector<std::pair<std::uint32_t, float>> out;
        for (const auto& [id, value] : preset.params) {
            if (!controllers.contains(id)) {
                out.emplace_back(id, value);
            }
        }
        return out;
    };
    bool applied = false;
    if (!preset.state_b64.empty() && device.has_state_stream()) {
        const auto bytes = core::base64_decode(preset.state_b64);
        applied = !bytes.empty() && device.load_state_from_buffer(bytes.data(), bytes.size());
    }
    if (applied) {
        // Older files list every parameter, which may not be what the state holds: their state alone
        // is trusted.
        const auto overrides = preset.state_decides_params() ? saved_params()
                                                             : std::vector<std::pair<std::uint32_t, float>>{};
        for (const auto& [id, value] : overrides) {
            device.set_param_normalized(id, value);
        }
        // The project's settings of the previous sound would be written over the new one: they are
        // replaced by the preset's (one undo step).
        const bool ok = bus.replace_device_params(track_id, slot_index, overrides, "Load Preset: " + preset.name);
        for (const auto& [id, value] : overrides) {
            engine.submit_command(EngineCommand::make_device_param(
                track_id, static_cast<std::int8_t>(slot_index), id, value));
        }
        return ok || applied;
    }
    std::vector<std::pair<std::uint32_t, float>> batch = saved_params();
    // A first-party preset saved before the device gained parameters does not list them: they go to
    // their defaults, so that the preset sounds as it did when it was saved.
    if (std::string_view(device.format_name()) == "builtin" && !batch.empty()) {
        for (std::uint32_t i = 0; i < device.param_count(); ++i) {
            const ParamInfo info = device.param_info(i);
            if (info.sample_slot < 0 &&
                std::ranges::none_of(preset.params, [&](const auto& p) { return p.first == info.id; })) {
                batch.emplace_back(info.id, info.default_normalized);
            }
        }
    }
    for (const auto& [id, value] : batch) {
        device.set_param_normalized(id, value);
    }
    if (batch.empty()) {
        return false;
    }
    const bool ok = bus.set_device_params_batch(track_id, slot_index, batch,
                                                "Load Preset: " + preset.name);
    for (const auto& [id, value] : batch) {
        engine.submit_command(EngineCommand::make_device_param(
            track_id, static_cast<std::int8_t>(slot_index), id, value));
    }
    return ok;
}

} // namespace baccan::audio

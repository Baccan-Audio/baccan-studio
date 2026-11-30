#include "audio/device_presets.hpp"

#include "core/base64.hpp"

#include <algorithm>
#include <string_view>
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

core::UserPresetData capture_user_preset(const AudioDevice& device, const std::string& plugin_id,
                                         const std::string& name) {
    core::UserPresetData p;
    p.name = name;
    p.plugin_id = plugin_id;
    for (std::uint32_t i = 0; i < device.param_count(); ++i) {
        const ParamInfo info = device.param_info(i);
        p.params.emplace_back(info.id, device.get_param_normalized(info.id));
    }
    if (device.has_state_stream()) {
        if (const auto state = save_device_state(device); !state.empty()) {
            p.state_b64 = core::base64_encode(state.data(), state.size());
        }
    }
    return p;
}

bool apply_user_preset(AudioDevice& device, std::uint32_t track_id, int slot_index,
                       const core::UserPresetData& preset, core::CommandBus& bus,
                       AudioEngine& engine) {
    bool applied = false;
    if (!preset.state_b64.empty() && device.has_state_stream()) {
        const auto bytes = core::base64_decode(preset.state_b64);
        applied = !bytes.empty() && device.load_state_from_buffer(bytes.data(), bytes.size());
    }
    std::vector<std::pair<std::uint32_t, float>> batch;
    if (applied) {
        // The plugin now holds the loaded state: mirror what it reports into the project.
        for (std::uint32_t i = 0; i < device.param_count(); ++i) {
            const ParamInfo info = device.param_info(i);
            batch.emplace_back(info.id, device.get_param_normalized(info.id));
        }
    } else {
        batch = preset.params;
        // A first-party preset saved before the device gained parameters does not list them: they go
        // to their defaults, so that the preset sounds as it did when it was saved.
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
    }
    if (batch.empty()) {
        return applied;
    }
    const bool ok = bus.set_device_params_batch(track_id, slot_index, batch,
                                                "Load Preset: " + preset.name);
    for (const auto& [id, value] : batch) {
        engine.submit_command(EngineCommand::make_device_param(
            track_id, static_cast<std::int8_t>(slot_index), id, value));
    }
    return ok || applied;
}

} // namespace baccan::audio

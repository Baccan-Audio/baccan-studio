#include "audio/device_presets.hpp"

#include "core/base64.hpp"

#include <vector>

namespace baccan::audio {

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
        static thread_local std::vector<std::uint8_t> buf(16U << 20); // plugin states can be large
        const std::size_t n = device.save_state_to_buffer(buf.data(), buf.size());
        if (n > 0) {
            p.state_b64 = core::base64_encode(buf.data(), n);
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

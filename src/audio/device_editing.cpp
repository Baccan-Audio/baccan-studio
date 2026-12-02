#include "audio/device_editing.hpp"

#include "audio/device_presets.hpp"
#include "core/user_presets.hpp"
#include "plugins/plugin_scanner.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <string_view>

namespace baccan::audio {

namespace {

constexpr float kSameValue = 1e-4F;

/// Factory preset values of a plugin, read once from a fresh instance (loading a preset on the
/// running device would change it). Main thread only.
const std::vector<ParamValues>& factory_values(const std::string& plugin_id) {
    static std::map<std::string, std::vector<ParamValues>> cache;
    if (const auto it = cache.find(plugin_id); it != cache.end()) {
        return it->second;
    }
    std::vector<ParamValues> values;
    if (auto proto = plugins::PluginScanner::global().create_device(plugin_id, false); proto != nullptr) {
        for (std::uint32_t p = 0; p < proto->preset_count(); ++p) {
            ParamValues v;
            if (proto->load_preset(p)) {
                for (std::uint32_t i = 0; i < proto->param_count(); ++i) {
                    const ParamInfo info = proto->param_info(i);
                    if (!info.midi_controller && info.sample_slot < 0) {
                        v.emplace_back(info.id, proto->get_param_normalized(info.id));
                    }
                }
            }
            values.push_back(std::move(v));
        }
    }
    return cache.emplace(plugin_id, std::move(values)).first->second;
}

/// User preset parameters by file, re-read when the file changes. Main thread only.
const ParamValues* user_values(const std::filesystem::path& file) {
    struct Entry {
        std::filesystem::file_time_type time{};
        ParamValues values;
        bool usable = false;
    };
    static std::map<std::filesystem::path, Entry> cache;
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(file, ec);
    if (ec) {
        return nullptr;
    }
    Entry& e = cache[file];
    if (e.time != time) {
        e = Entry{time, {}, false};
        core::UserPresetData data;
        if (core::load_user_preset(file, data) && data.state_b64.empty()) {
            e.values = std::move(data.params);
            e.usable = true;
        }
    }
    return e.usable ? &e.values : nullptr;
}

bool holds(const AudioDevice& device, const ParamValues& values) {
    if (values.empty()) {
        return false;
    }
    return std::ranges::all_of(values, [&](const auto& p) {
        return std::fabs(device.get_param_normalized(p.first) - p.second) <= kSameValue;
    });
}

/// A switch: its value at 0 and at 1 reads "Off" and "On" (or the other way round).
bool is_switch(const AudioDevice& device, const ParamInfo& info) {
    char lo[32]{};
    char hi[32]{};
    device.format_param(info.id, 0.0F, lo, sizeof lo);
    device.format_param(info.id, 1.0F, hi, sizeof hi);
    const auto onoff = [](const char* t) { return std::strcmp(t, "On") == 0 || std::strcmp(t, "Off") == 0; };
    return onoff(lo) && onoff(hi);
}

/// A parameter that sets how loud the device is overall: makeup, output and master gain, a voice's
/// level, a limiter's ceiling (its output level) and the input gain that pushes into it. Randomise
/// leaves these alone.
bool is_output_level(const ParamInfo& info) {
    const std::string_view name = info.name != nullptr ? info.name : "";
    const std::string_view group = info.group != nullptr ? info.group : "";
    return name.find("Makeup") != std::string_view::npos || name.find("Output") != std::string_view::npos ||
           name.find("Master Gain") != std::string_view::npos || name.find("Volume") != std::string_view::npos ||
           (name == "Gain" && (group == "MASTER" || group == "OUTPUT")) || name.ends_with(" Level") ||
           name == "Ceiling" || name == "Input Gain";
}

/// A parameter that sets the latency the device adds (a look-ahead): Randomise leaves it alone, so
/// one click does not move the whole mix's delay compensation.
bool is_latency(const ParamInfo& info) {
    const std::string_view name = info.name != nullptr ? info.name : "";
    return name == "Look-ahead";
}

} // namespace

ParamValues device_param_values(const AudioDevice& device) {
    ParamValues out;
    out.reserve(device.param_count());
    for (std::uint32_t i = 0; i < device.param_count(); ++i) {
        const ParamInfo info = device.param_info(i);
        if (!info.midi_controller) {
            out.emplace_back(info.id, device.get_param_normalized(info.id));
        }
    }
    return out;
}

std::vector<PresetChoice> preset_choices(const AudioDevice& device, const std::string& plugin_id) {
    std::vector<PresetChoice> out;
    for (std::uint32_t p = 0; p < device.preset_count(); ++p) {
        PresetChoice c;
        c.name = device.preset_name(p);
        c.factory_index = p;
        out.push_back(std::move(c));
    }
    for (const core::UserPresetInfo& info : core::list_user_presets(plugin_id)) {
        PresetChoice c;
        c.name = info.name;
        c.user = true;
        c.path = info.path;
        out.push_back(std::move(c));
    }
    return out;
}

int current_preset(const AudioDevice& device, const std::string& plugin_id, const std::vector<PresetChoice>& choices) {
    const bool builtin = std::string_view(device.format_name()) == "builtin";
    for (std::size_t i = 0; i < choices.size(); ++i) {
        const PresetChoice& c = choices[i];
        if (!c.user) {
            if (!builtin) {
                continue; // a plugin's own presets live in its state: not compared here
            }
            const auto& all = factory_values(plugin_id);
            if (c.factory_index < all.size() && holds(device, all[c.factory_index])) {
                return static_cast<int>(i);
            }
        } else if (const ParamValues* v = user_values(c.path); v != nullptr && holds(device, *v)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool load_preset_choice(AudioDevice& device, std::uint32_t track_id, int slot_index, const std::string& plugin_id,
                        const PresetChoice& choice, core::CommandBus& bus, AudioEngine& engine, std::string* error) {
    const auto fail = [error](const char* why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    if (choice.user) {
        core::UserPresetData data;
        if (!core::load_user_preset(choice.path, data)) {
            return fail("the preset file could not be read");
        }
        return apply_user_preset(device, track_id, slot_index, data, bus, engine) ||
               fail("the preset holds nothing this plugin can apply");
    }
    const auto& all = factory_values(plugin_id);
    if (choice.factory_index >= all.size() || all[choice.factory_index].empty()) {
        return fail("the plugin does not have that factory preset");
    }
    ParamValues batch;
    for (const auto& [id, value] : all[choice.factory_index]) {
        batch.emplace_back(id, value);
    }
    if (!bus.set_device_params_batch(track_id, slot_index, batch, "Load Preset: " + choice.name)) {
        return fail("the slot refused the change (a frozen track keeps its settings)");
    }
    (void)device.load_preset(choice.factory_index);
    push_params_to_engine(track_id, slot_index, batch, engine);
    return true;
}

int stepped_preset(int current, int step, std::size_t count) noexcept {
    if (count == 0) {
        return -1;
    }
    const auto n = static_cast<int>(count);
    if (current < 0 || current >= n) {
        return step >= 0 ? 0 : n - 1;
    }
    return ((current + step) % n + n) % n;
}

bool randomizable(const AudioDevice& device, const ParamInfo& info) {
    if (info.midi_controller || info.sample_slot >= 0) {
        return false;
    }
    const std::string_view group = info.group != nullptr ? info.group : "";
    const std::string_view name = info.name != nullptr ? info.name : "";
    if (group == "RESET" || name == "Reset") {
        return false;
    }
    if (is_output_level(info)) {
        return false; // one click must not make the sound much louder
    }
    if (is_latency(info)) {
        return false;
    }
    return !is_switch(device, info);
}

ParamValues random_params(const AudioDevice& device, float amount, std::uint32_t seed) {
    amount = std::clamp(amount, 0.0F, 1.0F);
    std::uint32_t state = seed != 0U ? seed : 0x9E3779B9U;
    const auto next = [&state]() { // xorshift32: the same values for the same seed everywhere
        state ^= state << 13U;
        state ^= state >> 17U;
        state ^= state << 5U;
        return static_cast<float>(state >> 8U) / 16777216.0F; // [0, 1)
    };
    ParamValues out;
    for (std::uint32_t i = 0; i < device.param_count(); ++i) {
        const ParamInfo info = device.param_info(i);
        if (!randomizable(device, info)) {
            continue;
        }
        const float now = device.get_param_normalized(info.id);
        const float v = std::clamp(now + (next() * 2.0F - 1.0F) * amount, 0.0F, 1.0F);
        out.emplace_back(info.id, v);
    }
    return out;
}

bool randomize_device(AudioDevice& device, std::uint32_t track_id, int slot_index, float amount, std::uint32_t seed,
                      core::CommandBus& bus, AudioEngine& engine) {
    const ParamValues values = random_params(device, amount, seed);
    if (values.empty() || !bus.set_device_params_batch(track_id, slot_index, values, "Randomise")) {
        return false;
    }
    for (const auto& [id, v] : values) {
        device.set_param_normalized(id, v);
    }
    push_params_to_engine(track_id, slot_index, values, engine);
    return true;
}

bool compare_switch(const AudioDevice& device, std::uint32_t track_id, int slot_index, core::CommandBus& bus,
                    AudioEngine& engine) {
    if (!bus.compare_switch(track_id, slot_index, device_param_values(device))) {
        return false;
    }
    push_params_to_engine(track_id, slot_index, bus.device_params(track_id, slot_index), engine);
    return true;
}

bool compare_copy(const AudioDevice& device, std::uint32_t track_id, int slot_index, core::CommandBus& bus) {
    return bus.compare_copy(track_id, slot_index, device_param_values(device));
}

void push_params_to_engine(std::uint32_t track_id, int slot_index, const ParamValues& values, AudioEngine& engine) {
    for (const auto& [id, v] : values) {
        engine.submit_command(EngineCommand::make_device_param(track_id, static_cast<std::int8_t>(slot_index), id, v));
    }
}

} // namespace baccan::audio

#pragma once

// Factory presets that were renamed: the old name keeps working for scripts and saved favourites.

#include <array>
#include <string>
#include <string_view>

namespace baccan::core {

struct PresetRename {
    std::string_view plugin_id;
    std::string_view old_name;
    std::string_view new_name;
};

inline constexpr std::array<PresetRename, 1> kPresetRenames{{
    // It is a compressor followed by a soft (tanh) limiter, not a brickwall: the Baccan Limiter is.
    {"baccan.compressor", "Brickwall Safety Limiter", "Soft Safety Limiter"},
}};

/// The current name of a factory preset of `plugin_id` called `name`: the new name when it was
/// renamed (compared ignoring case for A-Z), `name` unchanged otherwise.
[[nodiscard]] inline std::string current_preset_name(std::string_view plugin_id, std::string_view name) {
    const auto same = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
            const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
            if (fold(a[i]) != fold(b[i])) {
                return false;
            }
        }
        return true;
    };
    for (const PresetRename& r : kPresetRenames) {
        if (r.plugin_id == plugin_id && same(r.old_name, name)) {
            return std::string(r.new_name);
        }
    }
    return std::string(name);
}

/// A favourite key "<plugin id>/<preset name>" with a renamed preset brought up to date.
[[nodiscard]] inline std::string current_favorite_key(const std::string& key) {
    const std::size_t slash = key.find('/');
    if (slash == std::string::npos) {
        return key;
    }
    const std::string_view plugin_id(key.data(), slash);
    return std::string(plugin_id) + "/" + current_preset_name(plugin_id, std::string_view(key).substr(slash + 1));
}

} // namespace baccan::core

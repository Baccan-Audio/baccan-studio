#include "core/atomic_file.hpp"
#include "core/app_settings.hpp"
#include "core/preset_aliases.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <system_error>
#include <type_traits>

namespace baccan::core {

namespace {

using nlohmann::json;

template <typename T>
void read_if(const json& obj, const char* key, T& out) {
    if (!obj.is_object()) {
        return;
    }
    const auto it = obj.find(key);
    if (it == obj.end()) {
        return;
    }
    if constexpr (std::is_same_v<T, bool>) {
        if (it->is_boolean()) {
            out = it->template get<bool>();
        }
    } else if constexpr (std::is_floating_point_v<T> || std::is_integral_v<T>) {
        if (it->is_number()) {
            out = it->template get<T>();
        }
    } else {
        if (it->is_string()) {
            out = it->template get<std::string>();
        }
    }
}

json panel_to_json(const PanelState& p) {
    json j = {
        {"visible", p.visible},
        {"detached", p.detached},
        {"last_dock_id", p.last_dock_id},
    };
    if (p.has_detached_geometry) {
        j["detached_geometry"] = {
            {"x", p.detached_x},
            {"y", p.detached_y},
            {"w", p.detached_w},
            {"h", p.detached_h},
        };
    }
    return j;
}

PanelState panel_from_json(const json& j) {
    PanelState p;
    read_if(j, "visible", p.visible);
    read_if(j, "detached", p.detached);
    read_if(j, "last_dock_id", p.last_dock_id);
    if (j.is_object()) {
        if (const auto g = j.find("detached_geometry"); g != j.end() && g->is_object()) {
            read_if(*g, "x", p.detached_x);
            read_if(*g, "y", p.detached_y);
            read_if(*g, "w", p.detached_w);
            read_if(*g, "h", p.detached_h);
            p.has_detached_geometry = p.detached_w > 0.0F && p.detached_h > 0.0F;
        }
    }
    return p;
}

json window_to_json(const WindowSettings& w) {
    json j = {
        {"width", w.width},
        {"height", w.height},
        {"maximized", w.maximized},
        {"fullscreen", w.fullscreen},
    };
    if (w.has_position) {
        j["x"] = w.x;
        j["y"] = w.y;
    }
    return j;
}

WindowSettings window_from_json(const json& j) {
    WindowSettings w;
    read_if(j, "width", w.width);
    read_if(j, "height", w.height);
    read_if(j, "maximized", w.maximized);
    read_if(j, "fullscreen", w.fullscreen);
    if (j.is_object() && j.contains("x") && j.contains("y") && j["x"].is_number_integer() &&
        j["y"].is_number_integer()) {
        read_if(j, "x", w.x);
        read_if(j, "y", w.y);
        w.has_position = true;
    }
    sanitize(w);
    return w;
}

void read_strings(const json& obj, const char* key, std::vector<std::string>& out,
                  bool keep_empty = false) {
    if (!obj.is_object()) {
        return;
    }
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_array()) {
        return;
    }
    out.clear();
    for (const auto& v : *it) {
        if (v.is_string() && (keep_empty || !v.get<std::string>().empty())) {
            out.push_back(v.get<std::string>());
        }
    }
}

const json& section(const json& doc, const char* key) {
    static const json kEmpty = json::object();
    if (!doc.is_object()) {
        return kEmpty;
    }
    const auto it = doc.find(key);
    return (it != doc.end() && it->is_object()) ? *it : kEmpty;
}

} // namespace

void sanitize(AppSettings& s) {
    if (s.renderer != "auto" && s.renderer != "vulkan" && s.renderer != "opengl") {
        s.renderer = "auto";
    }
    if (s.ui_scale != 0.0F) {
        s.ui_scale = std::clamp(s.ui_scale, 0.75F, 2.5F);
    }
    if (s.theme != "graphite" && s.theme != "daylight") {
        s.theme = "graphite";
    }
    auto& a = s.audio;
    if (a.requested_buffer_size != 0U) {
        // Power of two between 32 and 4096 (the engine prepares at most 4096 frames).
        std::uint32_t p = 32;
        while (p < a.requested_buffer_size && p < 4096U) {
            p <<= 1U;
        }
        a.requested_buffer_size = p;
    }
    if (a.backend != "auto" && a.backend != "jack" && a.backend != "alsa") {
        a.backend = "auto";
    }
    a.alsa_periods = std::clamp(a.alsa_periods, 2U, 8U);
    if (a.requested_sample_rate != 0U &&
        (a.requested_sample_rate < 8000U || a.requested_sample_rate > 384000U)) {
        a.requested_sample_rate = 0;
    }
    if (s.pitch_preview != "voice" && s.pitch_preview != "tone" && s.pitch_preview != "off") {
        s.pitch_preview = "voice";
    }
    s.autosave_interval_s = std::clamp(s.autosave_interval_s, 15U, 3600U);
    s.randomize_amount = std::isfinite(s.randomize_amount) ? std::clamp(s.randomize_amount, 0.05F, 1.0F) : 0.35F;
    std::erase_if(s.favorite_presets, [](const std::string& f) { return f.find('/') == std::string::npos; });
    for (std::string& f : s.favorite_presets) {
        f = current_favorite_key(f); // a renamed factory preset keeps its star
    }
    std::vector<std::string> favorites; // without a name twice (an old key and its renamed one), in order
    for (std::string& f : s.favorite_presets) {
        if (std::ranges::find(favorites, f) == favorites.end()) {
            favorites.push_back(std::move(f));
        }
    }
    s.favorite_presets = std::move(favorites);
    if (s.recent_projects.size() > AppSettings::kMaxRecentProjects) {
        s.recent_projects.resize(AppSettings::kMaxRecentProjects);
    }
    sanitize(s.window);
    if (s.mcp.http_port < 1024U) {
        s.mcp.http_port = McpSettings{}.http_port;
    }
}

std::string to_json(const AppSettings& settings) {
    json panels = json::object();
    for (const auto& [id, state] : settings.panels) {
        panels[id] = panel_to_json(state);
    }
    const json doc = {
        {"format_version", AppSettings::kFormatVersion},
        {"video_driver", std::string(to_string(settings.video_driver))},
        {"vsync", settings.vsync},
        {"ui_scale", settings.ui_scale},
        {"theme", settings.theme},
        {"renderer", settings.renderer},
        {"vulkan_gpu", settings.vulkan_gpu},
        {"idle_power_saving", settings.idle_power_saving},
        {"panels", panels},
        {"window", window_to_json(settings.window)},
        {"flp_sample_dirs", settings.flp_sample_dirs},
        {"browser_dirs", settings.browser_dirs},
        {"sound_dirs", settings.sound_dirs},
        {"recent_projects", settings.recent_projects},
        {"last_project_dir", settings.last_project_dir},
        {"last_export_dir", settings.last_export_dir},
        {"welcome_shown_for", settings.welcome_shown_for},
        {"sample_save_dir", settings.sample_save_dir},
        {"pitch_preview", settings.pitch_preview},
        {"autosave_enabled", settings.autosave_enabled},
        {"autosave_interval_s", settings.autosave_interval_s},
        {"favorite_presets", settings.favorite_presets},
        {"randomize_amount", settings.randomize_amount},
        {"audio",
         {
             {"backend", settings.audio.backend},
             {"alsa_playback", settings.audio.alsa_playback},
             {"alsa_capture", settings.audio.alsa_capture},
             {"alsa_periods", settings.audio.alsa_periods},
             {"requested_buffer_size", settings.audio.requested_buffer_size},
             {"requested_sample_rate", settings.audio.requested_sample_rate},
             {"output_ports", settings.audio.output_ports},
             {"input_ports", settings.audio.input_ports},
             {"auto_connect_inputs", settings.audio.auto_connect_inputs},
         }},
        {"midi",
         {
             {"connect_all_inputs", settings.midi.connect_all_inputs},
             {"enabled_inputs", settings.midi.enabled_inputs},
         }},
        {"plugins",
         {
             {"extra_paths", settings.plugins.extra_paths},
             {"scan_out_of_process", settings.plugins.scan_out_of_process},
             {"scan_wine_prefixes", settings.plugins.scan_wine_prefixes},
             {"extra_wine_prefixes", settings.plugins.extra_wine_prefixes},
         }},
        {"mcp",
         {
             {"enabled", settings.mcp.enabled},
             {"socket_path", settings.mcp.socket_path},
             {"http_enabled", settings.mcp.http_enabled},
             {"http_port", settings.mcp.http_port},
         }},
    };
    return doc.dump(2);
}

AppSettings settings_from_json(std::string_view text) {
    AppSettings settings;
    const json doc = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded() || !doc.is_object()) {
        return settings;
    }

    std::string driver;
    read_if(doc, "video_driver", driver);
    settings.video_driver = parse_video_driver(driver, settings.video_driver);
    read_if(doc, "vsync", settings.vsync);

    read_if(doc, "ui_scale", settings.ui_scale);
    read_if(doc, "theme", settings.theme);
    read_if(doc, "renderer", settings.renderer);
    read_if(doc, "vulkan_gpu", settings.vulkan_gpu);
    read_if(doc, "idle_power_saving", settings.idle_power_saving);
    read_strings(doc, "flp_sample_dirs", settings.flp_sample_dirs);
    read_strings(doc, "browser_dirs", settings.browser_dirs);
    read_strings(doc, "sound_dirs", settings.sound_dirs);
    read_strings(doc, "recent_projects", settings.recent_projects);
    read_if(doc, "last_project_dir", settings.last_project_dir);
    read_if(doc, "last_export_dir", settings.last_export_dir);
    read_if(doc, "welcome_shown_for", settings.welcome_shown_for);
    read_if(doc, "sample_save_dir", settings.sample_save_dir);
    read_if(doc, "pitch_preview", settings.pitch_preview);
    read_if(doc, "autosave_enabled", settings.autosave_enabled);
    read_if(doc, "autosave_interval_s", settings.autosave_interval_s);
    read_strings(doc, "favorite_presets", settings.favorite_presets);
    read_if(doc, "randomize_amount", settings.randomize_amount);

    const json& audio = section(doc, "audio");
    read_if(audio, "backend", settings.audio.backend);
    read_if(audio, "alsa_playback", settings.audio.alsa_playback);
    read_if(audio, "alsa_capture", settings.audio.alsa_capture);
    read_if(audio, "alsa_periods", settings.audio.alsa_periods);
    read_if(audio, "requested_buffer_size", settings.audio.requested_buffer_size);
    read_if(audio, "requested_sample_rate", settings.audio.requested_sample_rate);
    read_strings(audio, "output_ports", settings.audio.output_ports);
    // Positions matter (entry i feeds engine input i+1): keep empty placeholders.
    read_strings(audio, "input_ports", settings.audio.input_ports, true);
    read_if(audio, "auto_connect_inputs", settings.audio.auto_connect_inputs);

    const json& midi = section(doc, "midi");
    read_if(midi, "connect_all_inputs", settings.midi.connect_all_inputs);
    read_strings(midi, "enabled_inputs", settings.midi.enabled_inputs);

    const json& plugins = section(doc, "plugins");
    read_strings(plugins, "extra_paths", settings.plugins.extra_paths);
    read_if(plugins, "scan_out_of_process", settings.plugins.scan_out_of_process);
    read_if(plugins, "scan_wine_prefixes", settings.plugins.scan_wine_prefixes);
    read_strings(plugins, "extra_wine_prefixes", settings.plugins.extra_wine_prefixes);

    const json& mcp = section(doc, "mcp");
    read_if(mcp, "enabled", settings.mcp.enabled);
    read_if(mcp, "socket_path", settings.mcp.socket_path);
    read_if(mcp, "http_enabled", settings.mcp.http_enabled);
    read_if(mcp, "http_port", settings.mcp.http_port);
    settings.window = window_from_json(section(doc, "window"));
    if (const auto it = doc.find("panels"); it != doc.end() && it->is_object()) {
        for (const auto& [id, value] : it->items()) {
            settings.panels[id] = panel_from_json(value);
        }
    }
    sanitize(settings);
    return settings;
}

std::optional<AppSettings> apply_settings_patch(const AppSettings& base,
                                                std::string_view patch_json,
                                                std::string* error_out) {
    const json patch = json::parse(patch_json, nullptr, false);
    if (patch.is_discarded() || !patch.is_object()) {
        if (error_out != nullptr) {
            *error_out = "Settings patch must be a JSON object";
        }
        return std::nullopt;
    }
    json doc = json::parse(to_json(base));
    doc.merge_patch(patch);
    return settings_from_json(doc.dump());
}

AppSettings load_settings(const std::filesystem::path& file) {
    const std::ifstream in(file);
    if (!in) {
        return {};
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    return settings_from_json(buffer.str());
}

bool save_settings(const AppSettings& settings, const std::filesystem::path& file) {
    return write_file_atomically(file, to_json(settings) + "\n");
}

} // namespace baccan::core

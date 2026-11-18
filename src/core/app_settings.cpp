#include "core/app_settings.hpp"

#include <nlohmann/json.hpp>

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

} // namespace

std::string to_json(const AppSettings& settings) {
    json panels = json::object();
    for (const auto& [id, state] : settings.panels) {
        panels[id] = panel_to_json(state);
    }
    const json doc = {
        {"format_version", AppSettings::kFormatVersion},
        {"video_driver", std::string(to_string(settings.video_driver))},
        {"vsync", settings.vsync},
        {"panels", panels},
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

    if (const auto it = doc.find("panels"); it != doc.end() && it->is_object()) {
        for (const auto& [id, value] : it->items()) {
            settings.panels[id] = panel_from_json(value);
        }
    }
    return settings;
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
    std::filesystem::path tmp = file;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) {
            return false;
        }
        out << to_json(settings) << '\n';
        if (!out) {
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, file, ec);
    return !ec;
}

} // namespace baccan::core

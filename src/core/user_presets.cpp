#include "core/atomic_file.hpp"
#include "core/user_presets.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>

namespace baccan::core {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

/// File-system safe form of a name (kept readable, unicode letters stay).
std::string safe_name(const std::string& name) {
    std::string out;
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        out.push_back((std::isalnum(u) != 0 || c == ' ' || c == '-' || c == '_' || c == '.' || u >= 0x80U) ? c : '_');
    }
    // no leading dots / spaces (hidden or odd files), no trailing spaces
    while (!out.empty() && (out.front() == '.' || out.front() == ' ')) {
        out.erase(out.begin());
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    if (out.size() > 96) {
        out.resize(96);
    }
    return out;
}

} // namespace

fs::path data_dir() {
    if (const char* d = std::getenv("BACCAN_DATA_DIR"); d != nullptr && *d != '\0') {
        return fs::path(d);
    }
    if (const char* x = std::getenv("XDG_DATA_HOME"); x != nullptr && *x != '\0') {
        return fs::path(x) / "baccan-studio";
    }
    if (const char* h = std::getenv("HOME"); h != nullptr && *h != '\0') {
        return fs::path(h) / ".local" / "share" / "baccan-studio";
    }
    return fs::temp_directory_path() / "baccan-studio-data";
}

fs::path user_preset_dir(const std::string& plugin_id) {
    return data_dir() / "presets" / safe_name(plugin_id);
}

std::vector<UserPresetInfo> list_user_presets(const std::string& plugin_id) {
    std::vector<UserPresetInfo> out;
    std::error_code ec;
    const fs::path dir = user_preset_dir(plugin_id);
    if (!fs::is_directory(dir, ec)) {
        return out;
    }
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.path().extension() != ".json") {
            continue;
        }
        UserPresetData data;
        if (load_user_preset(entry.path(), data) && data.plugin_id == plugin_id) {
            out.push_back({data.name.empty() ? entry.path().stem().string() : data.name, entry.path()});
        }
    }
    std::ranges::sort(out, [](const UserPresetInfo& a, const UserPresetInfo& b) {
        return lower(a.name) < lower(b.name);
    });
    return out;
}

fs::path save_user_preset(const UserPresetData& preset, std::string* error_out) {
    const std::string stem = safe_name(preset.name);
    if (stem.empty() || preset.plugin_id.empty()) {
        if (error_out != nullptr) {
            *error_out = "A preset needs a name";
        }
        return {};
    }
    const fs::path dir = user_preset_dir(preset.plugin_id);
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path file = dir / (stem + ".json");
    json params = json::array();
    for (const auto& [id, value] : preset.params) {
        params.push_back({{"id", id}, {"value", value}});
    }
    const json doc{
        {"format", "baccan-preset"},
        {"format_version", 1},
        {"plugin_id", preset.plugin_id},
        {"name", preset.name},
        {"params", std::move(params)},
        {"state_b64", preset.state_b64},
    };
    const std::string text = doc.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
    if (!write_file_atomically(file, text, error_out)) {
        return {};
    }
    return file;
}

namespace {

bool parse_user_preset(const fs::path& file, UserPresetData& out, std::string* error_out) {
    std::ifstream in(file, std::ios::binary);
    const json doc = json::parse(in, nullptr, false);
    if (doc.is_discarded() || !doc.is_object() || doc.value("format", std::string{}) != "baccan-preset") {
        if (error_out != nullptr) {
            *error_out = "Not a Baccan preset: " + file.string();
        }
        return false;
    }
    out = {};
    out.name = doc.value("name", file.stem().string());
    out.plugin_id = doc.value("plugin_id", std::string{});
    out.state_b64 = doc.value("state_b64", std::string{});
    if (doc.contains("params") && doc["params"].is_array()) {
        for (const auto& p : doc["params"]) {
            if (p.is_object() && p.contains("id") && p.contains("value")) {
                out.params.emplace_back(p["id"].get<std::uint32_t>(),
                                        std::clamp(p["value"].get<float>(), 0.0F, 1.0F));
            }
        }
    }
    return true;
}

} // namespace

bool load_user_preset(const fs::path& file, UserPresetData& out, std::string* error_out) {
    try {
        return parse_user_preset(file, out, error_out);
    } catch (const std::exception& e) { // e.g. a parameter id that is not a number
        if (error_out != nullptr) {
            *error_out = "Not a valid Baccan preset: " + file.string() + " (" + e.what() + ")";
        }
        return false;
    }
}

fs::path find_user_preset(const std::string& plugin_id, const std::string& name) {
    const std::string wanted = lower(name);
    for (const UserPresetInfo& info : list_user_presets(plugin_id)) {
        if (lower(info.name) == wanted || lower(info.path.stem().string()) == wanted) {
            return info.path;
        }
    }
    return {};
}

bool delete_user_preset(const fs::path& file) {
    std::error_code ec;
    return fs::remove(file, ec);
}

} // namespace baccan::core

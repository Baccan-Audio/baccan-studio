#include "core/atomic_file.hpp"
#include "core/user_presets.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>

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

// ---- meta ---------------------------------------------------------------------------------------

constexpr std::size_t kMaxText = 2000;
constexpr std::size_t kMaxList = 128;

bool fail(std::string* error, std::string why) {
    if (error != nullptr) {
        *error = std::move(why);
    }
    return false;
}

/// A text field; `ok` false (with the reason) when strict and the value is not a string.
bool read_text(const json& in, const char* key, std::string& out, std::string* error, bool strict) {
    const auto it = in.find(key);
    if (it == in.end() || it->is_null()) {
        return true;
    }
    if (!it->is_string()) {
        return !strict || fail(error, std::string("info.") + key + " must be text");
    }
    out = it->get<std::string>();
    if (out.size() > kMaxText) {
        if (strict) {
            return fail(error, std::string("info.") + key + " is longer than 2000 characters");
        }
        out.resize(kMaxText);
    }
    return true;
}

bool read_note(const json& in, const char* key, int& out, std::string* error, bool strict) {
    const auto it = in.find(key);
    if (it == in.end() || it->is_null()) {
        return true;
    }
    if (!it->is_number_integer() || it->get<std::int64_t>() < 0 || it->get<std::int64_t>() > 127) {
        return !strict || fail(error, std::string("info.") + key + " must be a MIDI note 0..127");
    }
    out = it->get<int>();
    return true;
}

} // namespace

bool PresetMeta::empty() const noexcept {
    return *this == PresetMeta{};
}

json preset_meta_to_json(const PresetMeta& m) {
    json out = json::object();
    const auto put = [&out](const char* key, const std::string& value) {
        if (!value.empty()) {
            out[key] = value;
        }
    };
    put("description", m.description);
    put("category", m.category);
    put("instrument", m.instrument);
    put("articulation", m.articulation);
    put("family", m.family);
    put("library", m.library);
    put("plugin_name", m.plugin_name);
    put("catalogue_entry", m.catalogue_entry);
    put("source_file", m.source_file);
    if (!m.tags.empty()) {
        out["tags"] = m.tags;
    }
    if (m.range_low >= 0) {
        out["range_low"] = m.range_low;
    }
    if (m.range_high >= 0) {
        out["range_high"] = m.range_high;
    }
    if (!m.keyswitches.empty()) {
        json list = json::array();
        for (const PresetKeySwitch& k : m.keyswitches) {
            list.push_back({{"note", k.note}, {"name", k.name}});
        }
        out["keyswitches"] = std::move(list);
    }
    if (!m.controllers.empty()) {
        json list = json::array();
        for (const PresetController& c : m.controllers) {
            list.push_back({{"cc", c.cc}, {"name", c.name}});
        }
        out["controllers"] = std::move(list);
    }
    return out;
}

bool preset_meta_from_json(const json& in, PresetMeta& out, std::string* error, bool strict) {
    if (!in.is_object()) {
        return !strict || fail(error, "info must be an object");
    }
    static const std::vector<std::string> kKeys{
        "description", "category", "tags", "instrument", "articulation", "family", "library", "plugin_name",
        "range_low", "range_high", "keyswitches", "controllers", "catalogue_entry", "source_file"};
    if (strict) {
        for (const auto& [key, value] : in.items()) {
            if (std::ranges::find(kKeys, key) == kKeys.end()) {
                return fail(error, "info." + key + " is not a preset field; the fields are description, category, "
                                   "tags, instrument, articulation, family, library, plugin_name, range_low, "
                                   "range_high, keyswitches, controllers, catalogue_entry, source_file");
            }
        }
    }
    PresetMeta m;
    if (!read_text(in, "description", m.description, error, strict) ||
        !read_text(in, "category", m.category, error, strict) ||
        !read_text(in, "instrument", m.instrument, error, strict) ||
        !read_text(in, "articulation", m.articulation, error, strict) ||
        !read_text(in, "family", m.family, error, strict) ||
        !read_text(in, "library", m.library, error, strict) ||
        !read_text(in, "plugin_name", m.plugin_name, error, strict) ||
        !read_text(in, "catalogue_entry", m.catalogue_entry, error, strict) ||
        !read_text(in, "source_file", m.source_file, error, strict) ||
        !read_note(in, "range_low", m.range_low, error, strict) ||
        !read_note(in, "range_high", m.range_high, error, strict)) {
        return false;
    }
    if (strict && m.range_low >= 0 && m.range_high >= 0 && m.range_low > m.range_high) {
        return fail(error, "info.range_low is above info.range_high");
    }
    if (const auto it = in.find("tags"); it != in.end() && !it->is_null()) {
        if (!it->is_array()) {
            if (strict) {
                return fail(error, "info.tags must be a list of words");
            }
        } else {
            for (const json& t : *it) {
                if (t.is_string() && !t.get<std::string>().empty() && m.tags.size() < kMaxList) {
                    m.tags.push_back(t.get<std::string>());
                } else if (strict) {
                    return fail(error, "info.tags must be a list of words (at most 128)");
                }
            }
        }
    }
    const auto list_of = [&](const char* key, const char* number, auto&& add) -> bool {
        const auto it = in.find(key);
        if (it == in.end() || it->is_null()) {
            return true;
        }
        const std::string why = std::string("info.") + key + " must be a list of {" + number + ": 0..127, name}";
        if (!it->is_array()) {
            return !strict || fail(error, why);
        }
        for (const json& item : *it) {
            const bool good = item.is_object() && item.contains(number) && item[number].is_number_integer() &&
                              item[number].get<std::int64_t>() >= 0 && item[number].get<std::int64_t>() <= 127 &&
                              item.value("name", json("")).is_string();
            if (!good) {
                if (strict) {
                    return fail(error, why);
                }
                continue;
            }
            if (m.keyswitches.size() + m.controllers.size() < 2 * kMaxList) {
                add(item[number].get<int>(), item.value("name", std::string{}));
            }
        }
        return true;
    };
    if (!list_of("keyswitches", "note", [&m](int n, std::string name) { m.keyswitches.push_back({n, std::move(name)}); }) ||
        !list_of("controllers", "cc", [&m](int n, std::string name) { m.controllers.push_back({n, std::move(name)}); })) {
        return false;
    }
    out = std::move(m);
    return true;
}

// ---- files --------------------------------------------------------------------------------------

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

fs::path user_presets_root() {
    return data_dir() / "presets";
}

fs::path user_preset_dir(const std::string& plugin_id) {
    return user_presets_root() / safe_name(plugin_id);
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
        // The header only: listing never reads the plugin states.
        const PresetLibraryEntry header = read_preset_header(entry.path());
        if (header.error.empty() && header.plugin_id == plugin_id) {
            out.push_back({header.name, entry.path()});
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
    // Keys are written in alphabetical order, so `state_b64` comes last and a listing can stop before it.
    json doc{
        {"format", "baccan-preset"},
        {"format_version", UserPresetData::kFormatVersion},
        {"plugin_id", preset.plugin_id},
        {"name", preset.name},
        {"params", std::move(params)},
        {"state_b64", preset.state_b64},
    };
    if (!preset.meta.empty()) {
        doc["meta"] = preset_meta_to_json(preset.meta);
    }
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
    const auto version = doc.find("format_version");
    out.format_version = version != doc.end() && version->is_number_integer() ? version->get<int>() : 1;
    if (doc.contains("params") && doc["params"].is_array()) {
        for (const auto& p : doc["params"]) {
            if (p.is_object() && p.contains("id") && p.contains("value")) {
                out.params.emplace_back(p["id"].get<std::uint32_t>(),
                                        std::clamp(p["value"].get<float>(), 0.0F, 1.0F));
            }
        }
    }
    if (const auto it = doc.find("meta"); it != doc.end()) {
        (void)preset_meta_from_json(*it, out.meta, nullptr, false);
    }
    return true;
}

/// Builds the document of a preset file but stops at the plugin state: SAX events into a DOM, and the
/// parse ends (successfully for us) at the top-level key `state_b64`.
class HeaderSax final : public nlohmann::json_sax<json> {
public:
    json root;
    bool stopped_at_state = false;

    bool null() override { return put(nullptr); }
    bool boolean(bool v) override { return put(v); }
    bool number_integer(number_integer_t v) override { return put(v); }
    bool number_unsigned(number_unsigned_t v) override { return put(v); }
    bool number_float(number_float_t v, const string_t& /*s*/) override { return put(v); }
    bool string(string_t& v) override { return put(v); }
    bool binary(binary_t& /*v*/) override { return put(nullptr); }
    bool start_object(std::size_t /*n*/) override { return open(json::object()); }
    bool end_object() override { return close(); }
    bool start_array(std::size_t /*n*/) override { return open(json::array()); }
    bool end_array() override { return close(); }
    bool key(string_t& k) override {
        if (stack_.size() == 1 && k == "state_b64") {
            stopped_at_state = true;
            return false;
        }
        key_ = k;
        return true;
    }
    bool parse_error(std::size_t /*pos*/, const std::string& /*token*/,
                     const nlohmann::detail::exception& /*e*/) override {
        return false;
    }

private:
    std::vector<json*> stack_;
    std::string key_;

    json* place(json v) {
        if (stack_.empty()) {
            root = std::move(v);
            return &root;
        }
        json& parent = *stack_.back();
        if (parent.is_array()) {
            parent.push_back(std::move(v));
            return &parent.back();
        }
        json& slot = parent[key_];
        slot = std::move(v);
        return &slot;
    }
    bool put(json v) {
        (void)place(std::move(v));
        return true;
    }
    bool open(json v) {
        stack_.push_back(place(std::move(v)));
        return true;
    }
    bool close() {
        if (!stack_.empty()) {
            stack_.pop_back();
        }
        return true;
    }
};

std::string relative_id(const fs::path& file) {
    return file.parent_path().filename().string() + "/" + file.stem().string();
}

} // namespace

PresetLibraryEntry read_preset_header(const fs::path& file) {
    PresetLibraryEntry e;
    e.path = file;
    e.id = relative_id(file);
    e.name = file.stem().string();
    std::error_code ec;
    e.file_bytes = fs::file_size(file, ec);
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        e.error = "the file cannot be read";
        return e;
    }
    HeaderSax sax;
    bool complete = false;
    try {
        complete = json::sax_parse(in, &sax);
    } catch (const std::exception&) {
        complete = false;
    }
    if ((!complete && !sax.stopped_at_state) || !sax.root.is_object() ||
        sax.root.value("format", json("")) != "baccan-preset") {
        e.error = "not a Baccan preset file (unreadable JSON or another format)";
        return e;
    }
    const json& doc = sax.root;
    if (doc.contains("name") && doc["name"].is_string() && !doc["name"].get<std::string>().empty()) {
        e.name = doc["name"].get<std::string>();
    }
    if (doc.contains("plugin_id") && doc["plugin_id"].is_string()) {
        e.plugin_id = doc["plugin_id"].get<std::string>();
    }
    if (e.plugin_id.empty()) {
        e.error = "the preset does not say which plugin it belongs to";
    }
    if (doc.contains("params") && doc["params"].is_array()) {
        e.param_count = doc["params"].size();
    }
    if (const auto it = doc.find("meta"); it != doc.end()) {
        (void)preset_meta_from_json(*it, e.meta, nullptr, false);
    }
    return e;
}

std::vector<PresetLibraryEntry> scan_preset_library() {
    struct Cached {
        fs::file_time_type mtime;
        std::uintmax_t size = 0;
        PresetLibraryEntry entry;
    };
    static std::mutex mutex;
    static std::map<fs::path, Cached> cache;

    std::vector<PresetLibraryEntry> out;
    const fs::path root = user_presets_root();
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        return out;
    }
    const std::scoped_lock lock(mutex);
    std::map<fs::path, Cached> seen;
    for (const auto& dir : fs::directory_iterator(root, ec)) {
        if (!dir.is_directory(ec)) {
            continue;
        }
        for (const auto& f : fs::directory_iterator(dir.path(), ec)) {
            if (f.path().extension() != ".json" || !f.is_regular_file(ec)) {
                continue;
            }
            const auto mtime = fs::last_write_time(f.path(), ec);
            const auto size = fs::file_size(f.path(), ec);
            const auto hit = cache.find(f.path());
            Cached c = (hit != cache.end() && hit->second.mtime == mtime && hit->second.size == size)
                           ? hit->second
                           : Cached{mtime, size, read_preset_header(f.path())};
            out.push_back(c.entry);
            seen.emplace(f.path(), std::move(c));
        }
    }
    cache = std::move(seen);
    std::ranges::sort(out, [](const PresetLibraryEntry& a, const PresetLibraryEntry& b) {
        return std::pair(a.plugin_id, lower(a.name)) < std::pair(b.plugin_id, lower(b.name));
    });
    return out;
}

fs::path preset_file_for_id(const std::string& id) {
    const auto slash = id.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= id.size() ||
        id.find('/', slash + 1) != std::string::npos || id.find("..") != std::string::npos ||
        id.find('\\') != std::string::npos) {
        return {};
    }
    const fs::path file = user_presets_root() / id.substr(0, slash) / (id.substr(slash + 1) + ".json");
    std::error_code ec;
    return fs::is_regular_file(file, ec) ? file : fs::path{};
}

bool update_user_preset_meta(const fs::path& file, const PresetMeta& meta, std::string* error_out) {
    std::ifstream in(file, std::ios::binary);
    json doc = json::parse(in, nullptr, false);
    in.close();
    if (doc.is_discarded() || !doc.is_object() || doc.value("format", std::string{}) != "baccan-preset") {
        return fail(error_out, "not a Baccan preset file: " + file.filename().string());
    }
    if (meta.empty()) {
        doc.erase("meta");
    } else {
        doc["meta"] = preset_meta_to_json(meta); // format_version stays: it says what the parameters are
    }
    const std::string text = doc.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
    return write_file_atomically(file, text, error_out);
}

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

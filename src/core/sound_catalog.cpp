#include "core/sound_catalog.hpp"

#include "sound_catalog_data.hpp" // generated from assets/sound-catalog/catalog.json

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>

namespace baccan::core {
namespace {

using nlohmann::json;
namespace fs = std::filesystem;

constexpr double kMaxPresetGainDb = 24.0;
/// The player's volume parameter: 0 dB at its default, a cubic law (`gain_linear`).
constexpr float kUnityVolume = 0.75F;

const json* member(const json& object, const char* key) {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &*it;
}

bool read_string(const json& object, const char* key, std::string& out, bool required) {
    const json* value = member(object, key);
    if (value == nullptr) {
        return !required;
    }
    if (!value->is_string()) {
        return false;
    }
    out = value->get<std::string>();
    return !required || !out.empty();
}

bool read_values(const json* object, NamedValues& out) {
    if (object == nullptr) {
        return true;
    }
    if (!object->is_object()) {
        return false;
    }
    for (const auto& [name, value] : object->items()) {
        if (!value.is_number()) {
            return false;
        }
        const double v = value.get<double>();
        if (!std::isfinite(v) || v < 0.0 || v > 1.0) {
            return false;
        }
        out.emplace_back(name, static_cast<float>(v));
    }
    return true;
}

} // namespace

std::optional<SoundCatalog> SoundCatalog::parse(std::string_view text, std::string* error) {
    const auto refuse = [error](std::string why) -> std::optional<SoundCatalog> {
        if (error != nullptr) {
            *error = std::move(why);
        }
        return std::nullopt;
    };
    const json doc = json::parse(text, nullptr, false);
    if (!doc.is_object()) {
        return refuse("not a JSON object");
    }
    const json* format = member(doc, "format");
    if (format == nullptr || !format->is_number_integer() || format->get<int>() != kCatalogFormat) {
        return refuse("unknown format");
    }
    SoundCatalog out;
    const json* categories = member(doc, "categories");
    const json* libraries = member(doc, "libraries");
    if (categories == nullptr || !categories->is_array() || libraries == nullptr || !libraries->is_array()) {
        return refuse("categories and libraries must be lists");
    }
    for (const json& c : *categories) {
        CatalogCategory category;
        if (!c.is_object() || !read_string(c, "name", category.name, true) ||
            out.category(category.name) != nullptr) {
            return refuse("a category needs a name of its own");
        }
        if (const json* presets = member(c, "presets")) {
            if (!presets->is_array()) {
                return refuse(category.name + ": presets must be a list");
            }
            for (const json& p : *presets) {
                CatalogPreset preset;
                if (!p.is_object() || !read_string(p, "name", preset.name, true) ||
                    !read_values(member(p, "params"), preset.params)) {
                    return refuse(category.name + ": a preset is malformed");
                }
                if (const json* gain = member(p, "gain_db")) {
                    if (!gain->is_number() || !(std::abs(gain->get<double>()) <= kMaxPresetGainDb)) {
                        return refuse(category.name + ": a preset's gain_db is out of range");
                    }
                    preset.gain_db = gain->get<float>();
                }
                category.presets.push_back(std::move(preset));
            }
        }
        out.categories_.push_back(std::move(category));
    }
    for (const json& l : *libraries) {
        CatalogLibrary library;
        const json* programs = l.is_object() ? member(l, "programs") : nullptr;
        if (programs == nullptr || !programs->is_array() || !read_string(l, "folder", library.folder, true) ||
            !read_string(l, "version", library.version, true)) {
            return refuse("a library needs a folder, a version and programs");
        }
        for (const json& p : *programs) {
            CatalogEntry entry;
            std::string file;
            if (!p.is_object() || !read_string(p, "file", file, true) || !read_string(p, "name", entry.name, false) ||
                !read_string(p, "category", entry.category, false) ||
                !read_string(p, "reason", entry.reason, false) || !read_values(member(p, "defaults"), entry.defaults)) {
                return refuse(library.folder + ": a program is malformed");
            }
            if (const json* hidden = member(p, "hidden")) {
                if (!hidden->is_boolean()) {
                    return refuse(file + ": hidden must be true or false");
                }
                entry.hidden = hidden->get<bool>();
            }
            if (entry.hidden ? entry.reason.empty()
                             : entry.name.empty() || out.category(entry.category) == nullptr) {
                return refuse(file + (entry.hidden ? ": a hidden program needs a reason"
                                                   : ": needs a name and a listed category"));
            }
            if (!library.programs.emplace(file, std::move(entry)).second) {
                return refuse(file + ": listed twice");
            }
        }
        out.libraries_.push_back(std::move(library));
    }
    return out;
}

const SoundCatalog& SoundCatalog::builtin() {
    static const SoundCatalog catalog = parse(kSoundCatalogJson).value_or(SoundCatalog{});
    return catalog;
}

const CatalogCategory* SoundCatalog::category(std::string_view name) const noexcept {
    const auto it = std::ranges::find(categories_, name, &CatalogCategory::name);
    return it == categories_.end() ? nullptr : &*it;
}

bool SoundCatalog::may_know(const fs::path& file) const {
    return std::ranges::any_of(file.parent_path(), [this](const fs::path& part) {
        return std::ranges::any_of(libraries_,
                                   [&part](const CatalogLibrary& l) { return part.string() == l.folder; });
    });
}

const CatalogEntry* SoundCatalog::find(const fs::path& file, std::string_view version) const {
    const fs::path normal = file.lexically_normal();
    for (fs::path folder = normal.parent_path(); folder.has_filename(); folder = folder.parent_path()) {
        const std::string name = folder.filename().string();
        for (const CatalogLibrary& library : libraries_) {
            if (library.folder != name || library.version != version) {
                continue;
            }
            const auto it = library.programs.find(normal.lexically_relative(folder).generic_string());
            if (it != library.programs.end()) {
                return &it->second;
            }
        }
    }
    return nullptr;
}

void apply_catalog(const SoundCatalog& catalog, const std::filesystem::path& file, InstrumentData& data) {
    const CatalogEntry* entry = catalog.find(file, data.reference.source_version);
    if (entry == nullptr || entry->hidden) {
        return;
    }
    data.reference.instrument_name = entry->name;
    data.reference.category = entry->category;
    data.defaults.insert(data.defaults.end(), entry->defaults.begin(), entry->defaults.end());
    const CatalogCategory* category = catalog.category(entry->category);
    if (category == nullptr) {
        return;
    }
    float volume = kUnityVolume;
    for (const auto& [name, value] : data.defaults) {
        if (name == "volume") {
            volume = value;
        }
    }
    for (const CatalogPreset& preset : category->presets) {
        NamedValues values = preset.params;
        if (preset.gain_db != 0.0F) {
            values.emplace_back("volume", std::clamp(volume * std::pow(10.0F, preset.gain_db / 60.0F), 0.0F, 1.0F));
        }
        data.presets.emplace_back(preset.name, std::move(values));
    }
}

} // namespace baccan::core

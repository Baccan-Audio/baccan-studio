// The sound catalogue: readable names, categories and presets laid over SFZ libraries that come
// without them (docs/PLAYER.md). It holds no audio and never changes a library; an entry applies only
// to the library version it was written for. Not real-time safe.
#pragma once

#include "core/instrument_source.hpp"

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::core {

inline constexpr int kCatalogFormat = 1;

/// A preset every instrument of a category offers.
struct CatalogPreset {
    std::string name;
    NamedValues params;
    /// Level against the instrument's own volume, for settings that make it louder (drive).
    float gain_db = 0.0F;
};

/// A kind of instrument, in the order the player shows them, with its presets.
struct CatalogCategory {
    std::string name;
    std::vector<CatalogPreset> presets;
};

/// What the catalogue says about one program.
struct CatalogEntry {
    std::string name;
    std::string category;
    bool hidden = false;
    std::string reason;   ///< why a hidden program is left out
    NamedValues defaults; ///< the instrument's own settings, before any preset
};

struct CatalogLibrary {
    std::string folder;  ///< the library's folder name
    std::string version; ///< commit or version the entries were written for
    std::map<std::string, CatalogEntry> programs; ///< by path inside the folder, with '/'
};

class SoundCatalog {
public:
    SoundCatalog() = default; ///< empty: every program keeps its file name

    /// Nullopt, with the reason in `error`, when the text is not a catalogue: wrong format, an
    /// entry whose category is not listed, a preset value outside 0..1, unknown types.
    [[nodiscard]] static std::optional<SoundCatalog> parse(std::string_view json, std::string* error = nullptr);
    /// The catalogue shipped with the application (`assets/sound-catalog/catalog.json`).
    [[nodiscard]] static const SoundCatalog& builtin();

    /// The entry of an `.sfz` file: one of its folders must carry a library's name, the path below it
    /// must be listed and `version` (what the library's credit files state) must be the one the
    /// entries were written for. Nullptr otherwise.
    [[nodiscard]] const CatalogEntry* find(const std::filesystem::path& file, std::string_view version) const;
    /// True when some folder of `file` carries the name of a catalogued library (so its version is
    /// worth reading).
    [[nodiscard]] bool may_know(const std::filesystem::path& file) const;

    [[nodiscard]] const std::vector<CatalogCategory>& categories() const noexcept { return categories_; }
    [[nodiscard]] const CatalogCategory* category(std::string_view name) const noexcept;
    [[nodiscard]] const std::vector<CatalogLibrary>& libraries() const noexcept { return libraries_; }
    [[nodiscard]] bool empty() const noexcept { return libraries_.empty(); }

private:
    std::vector<CatalogCategory> categories_;
    std::vector<CatalogLibrary> libraries_;
};

/// Lays the catalogue over an instrument read from `file`: its name, category, own settings and the
/// presets of its category. Nothing happens for a program the catalogue does not know or hides.
void apply_catalog(const SoundCatalog& catalog, const std::filesystem::path& file, InstrumentData& data);

} // namespace baccan::core

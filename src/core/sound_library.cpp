#include "core/sound_library.hpp"

#include "core/sample_library.hpp"
#include "core/sfz_import.hpp"
#include "core/sound_pack.hpp"
#include "core/user_presets.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <set>
#include <string_view>
#include <system_error>
#include <tuple>

namespace baccan::core {
namespace {

namespace fs = std::filesystem;
constexpr int kMaxDepth = 8;
constexpr std::size_t kMaxFolders = 20000;

std::string lower(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool fragments(const std::string& folder) {
    constexpr std::array<std::string_view, 6> kNames{"modules", "mappings", "includes", "controls", "maps", "keymaps"};
    return std::ranges::find(kNames, std::string_view(folder)) != kNames.end();
}

struct Scanner {
    LibraryScan scan;
    const std::atomic<bool>* cancel = nullptr;
    const SoundCatalog* catalog = nullptr;
    std::size_t folders = 0;
    std::set<fs::path> seen;
    std::map<fs::path, std::string> versions; ///< what the credit files of a folder state

    /// Names and categorises an SFZ program as the catalogue says; false when it hides it.
    bool catalogue(LibraryItem& item) {
        if (!catalog->may_know(item.path)) {
            return true;
        }
        auto [it, added] = versions.try_emplace(item.path.parent_path());
        if (added) {
            it->second = find_library_credits(item.path).source_version;
        }
        const CatalogEntry* entry = catalog->find(item.path, it->second);
        if (entry == nullptr) {
            return true;
        }
        if (entry->hidden) {
            return false;
        }
        item.name = entry->name;
        item.category = entry->category;
        item.catalogued = true;
        return true;
    }

    void add(LibraryItem item) {
        if (scan.items.size() >= kLibraryMaxItems) {
            scan.truncated = true;
        } else {
            scan.items.push_back(std::move(item));
        }
    }

    void pack(const fs::path& folder) {
        std::string error;
        const auto info = read_pack_info(folder, &error);
        if (!info.has_value()) {
            scan.refused.emplace_back(folder, error);
            return;
        }
        for (const PackInstrumentInfo& i : info->instruments) {
            add({folder, i.id, i.name, info->name, i.category, {}, false, false, i.zones});
        }
    }

    void walk(const fs::path& root, const fs::path& folder, int depth) {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            scan.truncated = true;
            return;
        }
        std::error_code ec;
        const fs::path real = fs::weakly_canonical(folder, ec);
        if (ec || !seen.insert(real).second) {
            return; // visited, also through a link
        }
        if (++folders > kMaxFolders || depth > kMaxDepth) {
            scan.truncated = true;
            return;
        }
        if (fs::is_regular_file(folder / kPackManifest, ec)) {
            pack(folder);
            return;
        }
        std::vector<fs::path> below;
        for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (name.empty() || name.front() == '.') {
                continue;
            }
            std::error_code type;
            if (it->is_directory(type)) {
                if (!fragments(lower(name))) {
                    below.push_back(it->path());
                }
            } else if (lower(it->path().extension().string()) == ".sfz") {
                // The first folder below the root names the library, the rest the category.
                const fs::path relative = it->path().parent_path().lexically_relative(root);
                LibraryItem item;
                item.path = it->path();
                item.name = it->path().stem().string();
                item.file_name = item.name;
                item.sfz = true;
                auto part = relative.begin();
                if (part == relative.end() || *part == ".") {
                    item.library = root.filename().string();
                } else {
                    item.library = part->string();
                    for (++part; part != relative.end(); ++part) {
                        if (part->string() != "Programs") {
                            item.category += (item.category.empty() ? "" : " / ") + part->string();
                        }
                    }
                }
                if (catalogue(item)) {
                    add(std::move(item));
                } else {
                    ++scan.hidden;
                }
            }
        }
        std::ranges::sort(below);
        for (const fs::path& next : below) {
            walk(root, next, depth + 1);
        }
    }
};

} // namespace

LibraryScan scan_sound_folders(const std::vector<fs::path>& folders, const std::atomic<bool>* cancel,
                               const SoundCatalog& catalog) {
    Scanner scanner;
    scanner.cancel = cancel;
    scanner.catalog = &catalog;
    for (const fs::path& folder : folders) {
        std::error_code ec;
        if (fs::is_directory(folder, ec)) {
            scanner.walk(folder.lexically_normal(), folder.lexically_normal(), 0);
        }
    }
    std::ranges::sort(scanner.scan.items, [](const LibraryItem& a, const LibraryItem& b) {
        return std::tuple(lower(a.library), lower(a.category), lower(a.name)) <
               std::tuple(lower(b.library), lower(b.category), lower(b.name));
    });
    return std::move(scanner.scan);
}

std::vector<fs::path> default_sound_folders() {
    return {data_dir() / "packs", default_sample_dir().parent_path() / "Libraries"};
}

} // namespace baccan::core

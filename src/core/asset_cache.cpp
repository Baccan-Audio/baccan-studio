#include "core/asset_cache.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace baccan::core {

namespace fs = std::filesystem;

namespace {

std::string hex(std::uint64_t v, int width = 16) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%0*llx", width, static_cast<unsigned long long>(v));
    return buf;
}

std::string safe_name(std::string name) {
    for (char& c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (!(std::isalnum(u) != 0 || c == '.' || c == '-' || c == '_' || c == ' ' || u >= 0x80U)) {
            c = '_';
        }
    }
    if (name.empty() || name == "." || name == "..") {
        name = "audio";
    }
    return name;
}

} // namespace

fs::path cache_root() {
    if (const char* d = std::getenv("BACCAN_CACHE_DIR"); d != nullptr && *d != '\0') {
        return fs::path(d);
    }
    if (const char* x = std::getenv("XDG_CACHE_HOME"); x != nullptr && *x != '\0') {
        return fs::path(x) / "baccan-studio";
    }
    if (const char* h = std::getenv("HOME"); h != nullptr && *h != '\0') {
        return fs::path(h) / ".cache" / "baccan-studio";
    }
    return fs::temp_directory_path() / "baccan-studio-cache";
}

fs::path asset_cache_dir() {
    return cache_root() / "assets";
}

fs::path project_work_dir(const fs::path& project_file) {
    std::uint64_t h = 1469598103934665603ULL; // FNV-1a
    std::error_code ec;
    const std::string key = project_file.empty() ? std::string("untitled")
                                                 : fs::absolute(project_file, ec).lexically_normal().string();
    for (const unsigned char c : key) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return cache_root() / "work" / (project_file.empty() ? std::string("untitled") : hex(h));
}

namespace {
std::atomic<std::uint64_t> disk_reserve{kAssetDiskReserveBytes};
} // namespace

void set_asset_disk_reserve_for_tests(std::uint64_t bytes) noexcept { disk_reserve.store(bytes); }

fs::path extract_asset(ZipReader& zip, const ZipReader::Entry& entry, std::string* error) {
    // Entry names look like "audio/003-kick.wav": keep the part after the first '-' as file name.
    std::string base = fs::path(entry.name).filename().string();
    const std::size_t dash = base.find('-');
    if (dash != std::string::npos && dash <= 4) {
        base = base.substr(dash + 1);
    }
    const std::string key = zip.asset_key(entry);
    if (key.empty()) {
        return {};
    }
    const fs::path dir = asset_cache_dir() / key;
    const fs::path dest = dir / safe_name(base);
    std::error_code ec;
    if (fs::is_symlink(fs::symlink_status(dir, ec))) {
        if (error != nullptr) {
            *error = "Cannot use a symbolic link as an asset cache entry";
        }
        return {};
    }
    if (fs::is_regular_file(fs::symlink_status(dest, ec)) && fs::file_size(dest, ec) == entry.size && !ec) {
        fs::last_write_time(dest, fs::file_time_type::clock::now(), ec);
        return dest;
    }
    fs::create_directories(asset_cache_dir(), ec);
    const fs::space_info space = fs::space(asset_cache_dir(), ec);
    if (!ec && (space.available < entry.size || space.available - entry.size < disk_reserve.load())) {
        if (error != nullptr) {
            *error = "Not enough free disk space for the project's audio (" + std::to_string(entry.size >> 20U) +
                     " MB more needed, and 1 GB is always left free)";
        }
        return {};
    }
    if (!zip.extract(entry, dest)) {
        return {};
    }
    return dest;
}

std::size_t collect_cache_garbage(std::chrono::hours max_age) {
    std::size_t removed = 0;
    const auto cutoff = fs::file_time_type::clock::now() - max_age;
    for (const char* sub : {"assets", "work", "tune"}) {
        const fs::path dir = cache_root() / sub;
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) {
            continue;
        }
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            // Newest modification anywhere inside the entry decides (a project working directory
            // changes when a recording is added to it).
            auto newest = fs::last_write_time(entry.path(), ec);
            if (entry.is_directory(ec)) {
                for (const auto& f : fs::recursive_directory_iterator(entry.path(), ec)) {
                    newest = std::max(newest, fs::last_write_time(f.path(), ec));
                }
            }
            if (newest < cutoff) {
                fs::remove_all(entry.path(), ec);
                ++removed;
            }
        }
    }
    return removed;
}

} // namespace baccan::core

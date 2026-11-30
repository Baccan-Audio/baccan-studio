#pragma once

#include "core/zip_archive.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

namespace baccan::core {

/// Per-user cache root: `$BACCAN_CACHE_DIR`, else `$XDG_CACHE_HOME/baccan-studio`, else
/// `~/.cache/baccan-studio`. Not created by this call.
[[nodiscard]] std::filesystem::path cache_root();

/// Audio extracted from project containers lives here, addressed by content (CRC + size), so the
/// same file is never extracted twice and nothing is ever written into the user's folders.
[[nodiscard]] std::filesystem::path asset_cache_dir();

/// Working directory of a project (recordings of a container project are written here and embedded
/// at save time): `<cache>/work/<hash of the project path>`. An empty path gives the "untitled"
/// directory.
[[nodiscard]] std::filesystem::path project_work_dir(const std::filesystem::path& project_file);

/// Free space extraction always leaves on the cache's disk (AUDIT_2 M7: a small project of very
/// compressible audio could fill it).
inline constexpr std::uint64_t kAssetDiskReserveBytes = 1ULL << 30U;

/// Extracts `entry` into the asset cache (or reuses the existing copy) and returns its path; an
/// empty path on failure, with the reason in `error` when it is not the archive's (not enough free
/// disk space). Touches the file so the garbage collector keeps it.
[[nodiscard]] std::filesystem::path extract_asset(ZipReader& zip, const ZipReader::Entry& entry,
                                                  std::string* error = nullptr);
/// For tests: another reserve than kAssetDiskReserveBytes.
void set_asset_disk_reserve_for_tests(std::uint64_t bytes) noexcept;

/// Removes cache entries (extracted assets, working directories) not used for `max_age`.
/// Returns the number of removed top-level entries.
std::size_t collect_cache_garbage(std::chrono::hours max_age = std::chrono::hours(24 * 30));

} // namespace baccan::core

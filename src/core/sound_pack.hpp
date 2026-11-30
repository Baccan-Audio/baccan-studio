#pragma once

#include "core/instrument_source.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// Sound packs: a folder with a manifest, `pack.json`, listing instruments and their zones, and for
/// every sample its authors, source, version and licence (docs/PLAYER.md). A pack that does not name
/// them all is refused. Packs are files other people wrote: nothing outside the folder is read.
/// Not real-time safe.
namespace baccan::core {

inline constexpr int kPackFormat = 1;
inline constexpr const char* kPackManifest = "pack.json";
inline constexpr std::size_t kPackMaxManifestBytes = 32U << 20U;
inline constexpr std::size_t kPackMaxInstruments = 2000;

/// Who made some samples, where they come from and what is asked of users.
struct PackCredits {
    std::vector<std::string> authors;
    std::string source;  ///< URL or description
    std::string version; ///< commit or version
    std::string licence;
    std::vector<std::string> requests;
};

struct PackInstrumentInfo {
    std::string id;
    std::string name;
    std::string category;
    std::size_t zones = 0;
};

struct PackInfo {
    std::filesystem::path directory;
    std::string id;
    std::string name;
    std::string version;
    std::string description;
    PackCredits credits; ///< of the pack as a whole (single samples may name others)
    std::vector<PackInstrumentInfo> instruments;
};

/// The pack in `directory`. Nullopt, with the reason in `error`, when the manifest is missing,
/// malformed, names a sample that is not there, or leaves any sample without author, source, version
/// or licence.
[[nodiscard]] std::optional<PackInfo> read_pack_info(const std::filesystem::path& directory,
                                                     std::string* error = nullptr);

/// One instrument of a pack, ready to load (an empty id: the first one). The whole pack is checked as
/// for `read_pack_info`.
[[nodiscard]] std::optional<InstrumentData> read_pack_instrument(const std::filesystem::path& directory,
                                                                 std::string_view instrument_id,
                                                                 std::string* error = nullptr);

} // namespace baccan::core

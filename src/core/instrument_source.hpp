#pragma once

#include "core/project_model.hpp"

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

/// An instrument as read from a sound pack or an SFZ file, before its audio is loaded. Both readers
/// produce this; the player loads it (docs/PLAYER.md). Not real-time safe.
namespace baccan::core {

struct InstrumentZone {
    std::filesystem::path file; ///< absolute
    SampleZone zone;            ///< positions in frames of the file
    SampleCredit credit;
    bool loop_from_file = false; ///< no loop was given: the file's `smpl` loop applies
    bool root_from_file = false; ///< no root key was given: the file's note applies
};

/// Parameter values by the player's parameter slug ("release", "tone", ...), normalized.
using NamedValues = std::vector<std::pair<std::string, float>>;

struct InstrumentData {
    SoundReference reference; ///< `presets` is filled when loading (ids instead of names)
    std::vector<InstrumentZone> zones;
    NamedValues defaults;
    std::vector<std::pair<std::string, NamedValues>> presets;
};

} // namespace baccan::core

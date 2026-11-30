#pragma once

#include "core/instrument_source.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

/// Import of a subset of the SFZ format (docs/PLAYER.md lists it). What is not reproduced is always
/// reported: unknown opcodes and headers, and every region that is left out, with the reason.
/// SFZ files are files other people wrote: samples and includes are looked for next to them only.
/// Not real-time safe.
namespace baccan::core {

/// How far above the program's own folder its samples and includes may lie ("../Samples/x.wav").
inline constexpr int kSfzMaxLevelsUp = 3;

struct SfzIssue {
    enum class Kind {
        NotReproduced, ///< an opcode or header that changes the sound elsewhere
        LeftOut,       ///< regions that are not loaded
        AsDefault,     ///< a condition judged at its starting value
        NoEffect,      ///< labels and the like
    };
    Kind kind = Kind::NotReproduced;
    std::string what;       ///< the opcode, header or reason
    std::size_t count = 0;  ///< opcodes or regions concerned
    std::string first;      ///< "file line N" of the first one
};

struct SfzReport {
    std::size_t regions = 0; ///< in the program
    std::size_t loaded = 0;
    std::vector<SfzIssue> issues; ///< by kind, then name

    [[nodiscard]] const SfzIssue* find(std::string_view what) const noexcept;
    /// One readable line per issue.
    [[nodiscard]] std::vector<std::string> lines() const;
};

/// The instrument of an SFZ program. Nullopt, with the reason in `error`, when the file cannot be
/// read or no region can be played; `report` is filled either way. Credits come from files next to
/// the library (`find_library_credits`); the reference's `notes` are the report's lines.
[[nodiscard]] std::optional<InstrumentData> import_sfz(const std::filesystem::path& file, SfzReport* report = nullptr,
                                                       std::string* error = nullptr);

/// What the files around `file` say about who made it: a `credits.json` (the credits block of a pack
/// manifest), a library list `CREDITS.json` or a `SOURCE.json`, looked for in its folder and up to
/// ten above. Fields nobody states stay empty: nothing is guessed.
[[nodiscard]] SoundReference find_library_credits(const std::filesystem::path& file);

/// A sound's credits as the credit of one of its samples.
[[nodiscard]] SampleCredit credit_of_reference(const SoundReference& reference);

/// The credit a sample file gets from the library it sits in (`find_library_credits`); empty for a
/// file no library speaks for.
[[nodiscard]] SampleCredit library_credit(const std::filesystem::path& file);

} // namespace baccan::core

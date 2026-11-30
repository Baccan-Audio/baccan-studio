#pragma once

#include "core/command_bus.hpp"
#include "core/project_model.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// Analysis of samples for Baccan Sampler (docs/SAMPLER.md): the root key from the pitch tracker of
/// Baccan Tune, slicing at transients or beats, and the MIDI clip that plays the slices back.
/// Offline: allocates and takes time, never call it from the audio thread.
namespace baccan::core {

struct RootEstimate {
    int key = 60;            ///< nearest MIDI note
    float cents = 0.0F;      ///< how far above (+) or below (-) that note the sample sounds
    float confidence = 0.0F; ///< 0..1
};

/// Longest stretch of audio the root detection looks at.
inline constexpr double kRootDetectSeconds = 8.0;

/// The pitch of frames [from, to) (at most the first `kRootDetectSeconds`); nullopt when the audio
/// has no stable pitch (drums, noise, silence, or a chord).
[[nodiscard]] std::optional<RootEstimate> detect_root_key(const AudioClipBuffer& buffer, std::uint64_t from,
                                                          std::uint64_t to);

/// Detects the pitch of a zone's audio and sets its root key and tune so that the root key plays in
/// tune. False, changing nothing, when no pitch is found.
bool apply_detected_root(SampleSlotModel& zone);

enum class SliceMethod : std::uint8_t {
    Transients, ///< where hits and notes start
    Beats,      ///< every `beats_per_slice` beats at `bpm`
    Equal,      ///< `count` parts of equal length
};
[[nodiscard]] const char* slice_method_slug(SliceMethod method) noexcept; ///< "transients", ...
[[nodiscard]] std::optional<SliceMethod> parse_slice_method(std::string_view slug) noexcept;

struct SliceOptions {
    SliceMethod method = SliceMethod::Transients;
    double sensitivity = 0.5; ///< Transients: 0 (only the strongest) .. 1 (every small onset)
    double bpm = 0.0;         ///< Beats: the tempo of the audio
    double beats_per_slice = 1.0;
    int count = 16;           ///< Equal
    double min_ms = 50.0;     ///< shortest slice
};

/// The first frame of every slice of [from, to), ascending and starting at `from`; at most
/// `max_slices` (for transients the strongest are kept).
[[nodiscard]] std::vector<std::uint64_t> find_slices(const AudioClipBuffer& buffer, std::uint64_t from,
                                                     std::uint64_t to, const SliceOptions& options,
                                                     std::size_t max_slices);

struct SliceZoneOptions {
    int base_key = 36;     ///< the key of the first slice
    bool one_shot = true;  ///< a slice plays to its end whatever the note length
    bool cut_self = true;  ///< a new slice stops the previous one (choke group 1)
};

/// One zone per slice of `source` (a loaded zone), on consecutive keys from `base_key`, each played
/// at its own pitch. `end`: one past the last frame of the last slice.
[[nodiscard]] std::vector<SampleSlotModel> make_slice_zones(const SampleSlotModel& source,
                                                            const std::vector<std::uint64_t>& starts,
                                                            std::uint64_t end, const SliceZoneOptions& options);

/// The MIDI clip that plays slice zones in their original order and timing at `source_bpm` (so at
/// another project tempo the loop follows it), starting at `start_beat`.
[[nodiscard]] SamplerMidiClip make_slice_clip(const std::vector<SampleSlotModel>& zones, double source_bpm,
                                              double start_beat, const std::string& name);

} // namespace baccan::core

#pragma once

#include "core/project_model.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// Zones of Baccan Sampler in the project (docs/SAMPLER.md): limits, loading and the ready-made
/// mappings the UI, MCP and CLI share. Not real-time safe.
namespace baccan::core {

inline constexpr float kZoneMinGainDb = -48.0F;
inline constexpr float kZoneMaxGainDb = 24.0F;
/// What a zone can hold at all: instrument files level quiet recordings by far more than the
/// sampler's own controls offer.
inline constexpr float kZoneGainFloorDb = -144.0F;
inline constexpr float kZoneGainCeilingDb = 64.0F;
inline constexpr float kZoneMaxTuneCents = 4800.0F;
inline constexpr float kZoneMaxCrossfadeMs = 1000.0F;
/// Id of a zone that is not in a project yet (`CommandBus::set_sampler_zone` gives it one).
inline constexpr std::uint32_t kNewZone = 0xFFFFFFFFU;

/// The four points of a zone as the sampler plays them, resolved against a sample of `frames`
/// frames: `start < end <= frames` and `start <= loop_start < loop_end <= end`.
struct ZonePoints {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::uint64_t loop_start = 0;
    std::uint64_t loop_end = 0;
    bool operator==(const ZonePoints&) const = default;
};
/// Inline: the sampler device uses it and is also compiled into the standalone effect plugin, which
/// does not link the core library.
[[nodiscard]] inline ZonePoints resolve_zone_points(const SampleZone& zone, std::uint64_t frames) noexcept {
    ZonePoints p;
    if (frames == 0) {
        return p;
    }
    p.end = zone.end == 0 || zone.end > frames ? frames : zone.end;
    p.start = std::min(zone.start, p.end - 1);
    p.loop_end = zone.loop_end == 0 || zone.loop_end > p.end ? p.end : zone.loop_end;
    p.loop_end = std::max(p.loop_end, p.start + 1);
    p.loop_start = std::clamp(zone.loop_start, p.start, p.loop_end - 1);
    return p;
}

/// Brings every field into its range (key and velocity ranges ordered, finite values). With
/// `frames` > 0 the points are resolved against the sample; "the end" stays stored as 0.
void sanitize_zone(SampleZone& zone, std::uint64_t frames) noexcept;

/// The lowest zone id the device does not use; nullopt when the sampler is full.
[[nodiscard]] std::optional<std::uint32_t> free_zone_id(const DeviceInstanceModel& device) noexcept;

/// Decodes each file once: zones that play the same file share one buffer.
class SampleCache {
public:
    /// Fills `slot.source` / `slot.buffer` for `slot.audio_path` (relative to `base_dir`). False
    /// when the file cannot be read.
    bool load(SampleSlotModel& slot, const std::filesystem::path& base_dir = {});
    /// Makes already loaded zones of `device` available without reading their files again.
    void adopt(const DeviceInstanceModel& device);

private:
    std::map<std::string, std::shared_ptr<const AudioClipBuffer>> buffers_;
};

inline constexpr float kZoneMaxStageSeconds = 100.0F; ///< of a zone's own envelope
inline constexpr std::size_t kSoundTextLength = 200;
inline constexpr std::size_t kSoundLongTextLength = 500;
inline constexpr std::size_t kSoundMaxNotes = 100;
/// Decoded audio one sampler or player holds at most, loaded from a pack, an SFZ file or a project.
inline constexpr std::size_t kMaxInstrumentAudioBytes = std::size_t{4} << 30U;
/// kMaxInstrumentAudioBytes, or what a test set.
[[nodiscard]] std::size_t instrument_audio_budget() noexcept;
void set_instrument_audio_budget_for_tests(std::size_t bytes) noexcept;

/// Bounds and cleans the texts of a sound reference (they come from files other people wrote).
void sanitize_sound(SoundReference& sound);

/// Longest forward loop covering a whole file that is taken to be one cycle of a waveform.
inline constexpr std::uint64_t kSingleCycleFrames = 8192;

/// The root key (and tune) a file states about itself, in its WAV `smpl` chunk: for a single-cycle
/// waveform the pitch of its loop, otherwise the unity note when it is not one of the defaults (0,
/// 60, 69). False, changing nothing, when the file says nothing usable.
bool apply_root_from_file(SampleSlotModel& zone);

/// A zone for `file` mapped across the whole keyboard (root C4), with its audio decoded and the
/// forward loop of its `smpl` chunk, if it has one; `missing()` is true when the file cannot be
/// read.
[[nodiscard]] SampleSlotModel make_sampler_zone(const std::filesystem::path& file, SampleCache* cache = nullptr);

/// The first and one-past-last frame of [from, to) louder than `threshold_db`; nullopt when the
/// whole range is quieter.
struct FrameSpan {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
};
[[nodiscard]] std::optional<FrameSpan> signal_bounds(const AudioClipBuffer& buffer, std::uint64_t from,
                                                     std::uint64_t to, float threshold_db);

/// Sets `zone.start` / `zone.end` around the sound (auto trim), keeping a short run-in. False when
/// the sample is silent.
bool auto_trim_zone(SampleSlotModel& slot, float threshold_db = -50.0F);

/// "C4" for MIDI note 60 ("C#4", ... "G9").
[[nodiscard]] std::string note_name(int midi_note);
/// A MIDI note given as a number ("60") or a name ("C4", "f#3", "Bb2").
[[nodiscard]] std::optional<int> parse_note(std::string_view text) noexcept;

/// How the zones of a sampler are laid out, which decides the editor's starting view.
enum class SamplerLayout : std::uint8_t {
    Classic, ///< at most one zone
    Slices,  ///< one-key zones cut from one file
    Zones,   ///< anything else (multisample)
};
[[nodiscard]] SamplerLayout sampler_layout(const DeviceInstanceModel& device) noexcept;

/// Puts the fields of `given` that say something over `credit`.
void overlay_credit(SampleCredit& credit, const SampleCredit& given);

/// The credit of audio made from other audio: the authors, sources and licences of every credited
/// sample played by the instruments of `track_ids` (empty: every track), each listed once, after `made` ("Resampled in Baccan Studio").
[[nodiscard]] SampleCredit combined_credit(const ProjectModel& project, const std::vector<std::uint32_t>& track_ids,
                                           const std::string& made);
/// The credit some sample of the project gives the file at `audio_path`; empty when none does.
[[nodiscard]] SampleCredit credit_of_file(const ProjectModel& project, const std::string& audio_path);
/// The distinct non-empty credits of an instrument's samples, in order of first use.
[[nodiscard]] std::vector<SampleCredit> instrument_credits(const DeviceInstanceModel& device);

/// Gives every zone a key range that reaches half way to the neighbouring root keys (multisample
/// mapping): zones with the same root share the same range. Zones keep their velocity ranges.
void spread_key_ranges(std::vector<SampleSlotModel>& zones);
/// Moves the start of a slice to `frame` of its file; the slice before it, when it ended there, ends
/// there now. The frame is kept after that slice's start and before this one's end. Returns the frame
/// the slice starts at; nullopt when there is no such zone or it has no audio.
std::optional<std::uint64_t> move_slice_start(std::vector<SampleSlotModel>& zones, std::uint32_t zone_id,
                                              std::uint64_t frame);

} // namespace baccan::core

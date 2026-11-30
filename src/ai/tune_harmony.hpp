// Baccan Tune - harmony tools (stage 5): suggest a key and chords for a clip's melody and create the
// harmony voices as new audio tracks. Shared by the pitch editor and the `tune_*` MCP tools, so both
// do exactly the same thing. The interval math is in `tune/harmony.hpp`.
//
// Main thread only (it reads the ProjectModel and goes through the CommandBus); it allocates.
#pragma once

#include "audio/tune_render.hpp"
#include "core/command_bus.hpp"
#include "tune/harmony.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::ai {

inline constexpr std::size_t kMaxHarmonyVoices = 8;
inline constexpr float kMinHarmonyGainDb = -60.0F;
inline constexpr float kMaxHarmonyGainDb = 12.0F;
inline constexpr float kMaxHarmonyTimingMs = 100.0F;
inline constexpr float kMaxHarmonyDetuneCents = 50.0F;
/// An analysed chord less sure than this (or only implied by a melody) is not followed.
inline constexpr double kMinHarmonyChordConfidence = 0.4;

/// One voice to create.
struct HarmonyVoice {
    tune::HarmonyInterval interval;
    float gain_db = -6.0F; ///< fader of the new track, relative to the source track's
    float pan = 0.0F;      ///< -1 left .. +1 right
    float formant_cents = 0.0F;
    std::string name; ///< in the track name; empty = the interval ("third above")
};

struct HarmonyPreset {
    const char* slug;
    const char* name;
    std::vector<HarmonyVoice> voices;
};
[[nodiscard]] const std::vector<HarmonyPreset>& harmony_presets();
[[nodiscard]] const HarmonyPreset* find_harmony_preset(std::string_view slug);

// ---- Suggestion ----------------------------------------------------------------------------------

enum class HarmonyKeySource : std::uint8_t {
    Project = 0, ///< `core::analyze_harmony` on the project's MIDI
    ClipScale,   ///< the scale chosen for the clip in the pitch editor
    Melody,      ///< `core::analyze_harmony` on the clip's own notes
};
[[nodiscard]] const char* harmony_key_source_id(HarmonyKeySource source) noexcept; ///< "project", ...
[[nodiscard]] const char* harmony_key_source_text(HarmonyKeySource source) noexcept;

struct HarmonyKey {
    tune::Scale scale;
    HarmonyKeySource source = HarmonyKeySource::Project;
    double confidence = 0.0; ///< of the analysis, 0..1 (1 for the clip's own scale)
};

/// A chord that will be followed.
struct HarmonyChord {
    tune::ChordRegion region; ///< source seconds of the clip, heard pitch classes
    std::string symbol;       ///< "Dm"
    double start_beat = 0.0;  ///< on the timeline
    double length_beats = 0.0;
};

struct HarmonySuggestion {
    /// Candidate keys, best first: the project's, then the clip's scale, then the melody's. Empty
    /// when none can be named: the user has to choose.
    std::vector<HarmonyKey> keys;
    std::vector<HarmonyChord> chords; ///< from the project's MIDI, where the clip plays
    std::vector<std::string> warnings;

    [[nodiscard]] const HarmonyKey* suggested() const noexcept { return keys.empty() ? nullptr : &keys.front(); }
    [[nodiscard]] std::string progression() const; ///< "Dm  Bb  F"
};

/// What to suggest for the audio clip `clip_id`; `lead` is its effective edit (the clip's own, else
/// the analysis seed; null skips what needs the melody). Reads the model only.
[[nodiscard]] HarmonySuggestion suggest_harmony(const core::ProjectModel& project, std::uint32_t track_id,
                                                std::uint32_t clip_id, const tune::PitchEdit* lead);

// ---- Creation ------------------------------------------------------------------------------------

struct HarmonyRequest {
    std::vector<HarmonyVoice> voices;
    /// The key of the voices, a seven-note scale. Required by voices that move by steps of the key;
    /// without it, voices that move in parallel keep the melody's scale.
    std::optional<tune::Scale> key;
    bool follow_chords = true;
    float timing_ms = 12.0F;  ///< random timing of each note edge, at most this
    float pitch_cents = 8.0F; ///< random detune of each note, at most this
    std::uint64_t seed = 1;
    bool group = false; ///< route the voices into a new Group track (one fader for the stack)
};

struct HarmonyVoiceResult {
    std::uint32_t track_id = 0;
    std::uint32_t clip_id = 0;
    std::string track_name;
    HarmonyVoice voice;
    std::size_t chord_adjusted = 0; ///< notes moved to fit a chord
};

struct HarmonyResult {
    std::string error_code; ///< empty on success
    std::string error;
    std::uint32_t group_track_id = 0;
    std::vector<HarmonyVoiceResult> voices;
    std::size_t notes = 0;  ///< notes of the melody
    std::size_t chords = 0; ///< chords followed

    [[nodiscard]] bool ok() const noexcept { return error_code.empty(); }
};

/// Creates the voices as one undo step ("Create Harmony Track(s)"). `seed` is the unedited edit of
/// the analysis, used when the clip has no edit yet (the source clip is never changed). On failure
/// nothing changes: error codes `bad_request`, `not_an_audio_clip`, `not_analysed`, `no_notes`,
/// `bad_key`, `rejected`.
[[nodiscard]] HarmonyResult create_harmony(core::CommandBus& bus, std::uint32_t track_id, std::uint32_t clip_id,
                                           const core::CommandBus::PitchSeed& seed, const HarmonyRequest& request);

// ---- Progress ------------------------------------------------------------------------------------

/// How far the live renderer is with a set of voices (it renders one clip after the other).
struct HarmonyRenderProgress {
    std::size_t total = 0;
    std::size_t ready = 0;
    std::size_t failed = 0;
    float progress = 0.0F; ///< of all of them together, 0..1
    [[nodiscard]] bool pending() const noexcept { return ready + failed < total; }
};
[[nodiscard]] HarmonyRenderProgress
harmony_render_progress(const audio::TuneRenderService& renderer,
                        const std::vector<std::pair<std::uint32_t, std::uint32_t>>& clips);

} // namespace baccan::ai

// The harmony of a project, or of a selection of it: key, chords and what they were read from.
//
// Gathers the MIDI notes of a ProjectModel for `harmony_analysis`. Read-only: it never mutates the
// project and needs no CommandBus. It allocates and must be called from the thread that owns the
// model (UI / MCP dispatch), never from the audio thread.
#pragma once

#include "core/harmony_analysis.hpp"
#include "core/project_model.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace baccan::core {

/// What to analyse. Both lists empty = the whole project. Otherwise the union of every clip of the
/// listed tracks and the listed clips.
struct HarmonySelection {
    std::vector<std::uint32_t> track_ids;
    std::vector<std::uint32_t> clip_ids;

    [[nodiscard]] bool empty() const noexcept { return track_ids.empty() && clip_ids.empty(); }
};

/// One clip that was looked at.
struct HarmonySource {
    std::uint32_t track_id = 0;
    std::string track;
    std::uint32_t clip_id = 0;
    std::string clip;
    int notes = 0;        ///< MIDI notes heard inside the clip
    bool used = false;    ///< part of the key / chord analysis
    std::string excluded; ///< why not used: "drums", "audio", "muted", "empty"; else empty
};

/// A stretch of one key, only reported when the key changes.
struct HarmonyKeyRegion {
    int first_bar = 1; ///< project bar number (1-based)
    int bars = 0;
    std::string key;
    MusicalKey tonality; ///< `key` as data
};

struct ProjectHarmony {
    /// "D minor", "Bb major", "F# minor"; empty when no key can be named (never invented).
    std::string key;
    std::optional<MusicalKey> tonality; ///< `key` as data; empty without a key
    double key_confidence = 0.0;        ///< 0..1
    std::string alternative_key;        ///< runner-up (the relative key when ambiguous); may be empty
    bool relative_ambiguity = false;
    std::vector<ChordSpan> chords; ///< absolute project beats; `bar` counts from `first_bar`
    std::string progression;       ///< one entry per analysed bar: "Dm | Dm | Bb | F"
    std::string roman_progression; ///< relative to the key: "i | i | VI | III"
    double chord_confidence = 0.0;
    bool monophonic = false;
    std::vector<HarmonyKeyRegion> key_sections;
    double start_beat = 0.0; ///< analysed range, aligned to bars
    double end_beat = 0.0;
    int first_bar = 1;      ///< project bar number of `start_beat`
    int selection_bars = 0; ///< analysed bars (entries of `progression`)
    int note_count = 0;
    bool explicit_selection = false;
    std::vector<std::string> instruments; ///< names of the tracks that were analysed
    std::vector<HarmonySource> sources;
    std::vector<std::string> warnings;

    /// The resource `baccan://analysis/harmony`.
    [[nodiscard]] nlohmann::json to_json() const;
};

/// Key and chords come from the MIDI notes of the selected clips. Left out, each with a warning:
/// drum tracks, audio clips (not analysed yet) and, with no selection, muted tracks. A selection
/// that matches nothing yields a result without key or chords and a warning - never the whole
/// project.
[[nodiscard]] ProjectHarmony analyze_project_harmony(const ProjectModel& project,
                                                     const HarmonySelection& selection = {});

/// A track whose notes are drum hits, not pitches: a drum instrument (plugin id containing "drum"),
/// or a track named like one (MIDI import keeps no channel 10, only names such as "Channel 10").
[[nodiscard]] bool is_drum_track(const TrackModel& track);

} // namespace baccan::core

// Baccan Tune - "Send notes to vocoder" (0.2): the notes of a pitch-corrected clip become a MIDI
// clip on a track with a Baccan Vocoder keyed from the voice, so the vocoder's synth sings exactly
// the corrected melody with that voice, no live MIDI needed. Shared by the pitch editor and the
// `tune_send_to_vocoder` MCP tool, so both do exactly the same thing.
//
// Main thread only (it reads the ProjectModel and goes through the CommandBus); it allocates.
#pragma once

#include "core/command_bus.hpp"
#include "core/project_model.hpp"
#include "core/tempo_map.hpp"
#include "tune/edit.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace baccan::ai {

struct VocoderRequest {
    bool mute_voice = true; ///< mute the voice track: only the vocoder is heard (it still hears the voice)
    int octave = 0;         ///< added to every note, -2..+2 octaves
};

struct VocoderResult {
    std::string error_code; ///< empty on success
    std::string error;
    std::uint32_t track_id = 0;    ///< the vocoder's track
    std::uint32_t clip_id = 0;     ///< its MIDI clip
    std::uint32_t instance_id = 0; ///< the Baccan Vocoder insert
    bool created = false;          ///< false: the clip's earlier vocoder track got the new notes
    std::size_t notes = 0;

    [[nodiscard]] bool ok() const noexcept { return error_code.empty(); }
};

/// The notes a clip plays, as MIDI notes in beats from the clip's start: each note's corrected
/// pitch (what is heard, varispeed included, rounded to the nearest semitone) over its time on the
/// Timeline. Notes outside the clip's window or turned all the way down are left out; overlapping
/// notes of the same pitch are trimmed so that each is released before the next starts.
[[nodiscard]] std::vector<core::MidiNote> vocoder_notes(const core::ClipModel& clip, const core::TempoMap& tempo,
                                                        const tune::PitchEdit& edit, int octave = 0);

/// "Send notes to vocoder" as one undo step. `seed` is the unedited edit of the analysis, used when
/// the clip has no edit yet. Sending again from the same clip updates the notes of the track made
/// the first time. On failure nothing changes: error codes `bad_request`, `not_an_audio_clip`,
/// `not_analysed`, `no_notes`, `rejected`.
[[nodiscard]] VocoderResult send_to_vocoder(core::CommandBus& bus, std::uint32_t track_id, std::uint32_t clip_id,
                                            const core::CommandBus::PitchSeed& seed, const VocoderRequest& request);

} // namespace baccan::ai

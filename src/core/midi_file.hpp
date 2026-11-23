#pragma once

#include "core/project_model.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace baccan::core {

/// Standard MIDI File (SMF format 0 / 1) content reduced to what the project uses (M25 stage 2):
/// notes per track, tempo and time-signature events. Controllers and pitch bend are added in stage 4.
struct MidiFileNote {
    std::uint64_t start_tick = 0;
    std::uint64_t length_tick = 0;
    std::uint8_t pitch = 60;
    std::uint8_t velocity = 100;
    std::uint8_t channel = 0;
};

/// One controller or pitch-bend message (value normalized to [0, 1]; pitch bend 0.5 = centre).
struct MidiFileController {
    std::uint64_t tick = 0;
    ControllerKind kind = ControllerKind::CC;
    std::uint8_t number = 1;
    std::uint8_t channel = 0;
    float value = 0.0F;
};

struct MidiFileTrack {
    std::string name;
    std::vector<MidiFileNote> notes;
    std::vector<MidiFileController> controllers; ///< CC 0..119 and pitch bend (M25 stage 4)
    int program = -1; ///< first program change, -1 = none
};

struct MidiFileTempo {
    std::uint64_t tick = 0;
    std::uint32_t microseconds_per_quarter = 500000;
};

struct MidiFileSignature {
    std::uint64_t tick = 0;
    std::uint8_t numerator = 4;
    std::uint8_t denominator = 4;
};

struct MidiFile {
    std::uint16_t ppq = 480; ///< ticks per quarter note
    std::vector<MidiFileTempo> tempos;
    std::vector<MidiFileSignature> signatures;
    std::vector<MidiFileTrack> tracks;
};

/// Parses an SMF. Format 0 files are split into one track per channel. SMPTE time division and
/// anything that is not a MIDI file are rejected (`error` says why). Never reads past `data`.
[[nodiscard]] std::optional<MidiFile> parse_midi_file(std::span<const std::uint8_t> data,
                                                      std::string* error = nullptr);

/// Serializes `file` as SMF format 1: a conductor track (tempo, signature) followed by one track per
/// entry of `file.tracks`.
[[nodiscard]] std::vector<std::uint8_t> write_midi_file(const MidiFile& file);

/// What an import brings into a project, in project units (beats are quarter notes).
struct MidiImportTrack {
    std::string name;
    std::vector<MidiNote> notes; ///< `start_beat` relative to the song start
    std::vector<ControllerLane> controllers; ///< beats relative to the song start (point ids 0)
};
struct MidiImportTempo {
    double base_bpm = 120.0;
    std::vector<TempoPoint> points;
    std::uint8_t num = 4;
    std::uint8_t den = 4;
    std::vector<SignaturePoint> signatures;
};
struct MidiImport {
    std::vector<MidiImportTrack> tracks;
    MidiImportTempo tempo;
    bool has_tempo = false; ///< the file carried tempo or signature events
};

/// Converts a parsed file to project units (ticks / ppq = beats; microseconds per quarter -> BPM).
[[nodiscard]] MidiImport midi_file_to_import(const MidiFile& file);

/// Builds the SMF of a project: tempo map and signatures in the conductor track, one track per
/// Instrument track that has MIDI clips (clips placed on the song timeline; ramps are written as
/// a fine staircase). Glide, frozen audio and everything that is not a note are not exported.
[[nodiscard]] MidiFile project_to_midi_file(const ProjectModel& project);

} // namespace baccan::core

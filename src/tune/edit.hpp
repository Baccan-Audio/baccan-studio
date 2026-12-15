// Baccan Tune - the non-destructive pitch / time edit of a recording.
//
// A `PitchEdit` is the list of notes found by the analysis plus what the user changed about each of
// them. Everything here is plain data and pure functions, shared by the editor window (stage 2), the
// renderer (stage 3) and the harmony tools (stage 5), so all of them agree on what an edit means.
//
// Time base: every time is in **seconds of the source recording** (the audio file), independent of
// where the clip sits on the timeline, its trim, the tempo or its playback rate. `source_start_s` /
// `source_end_s` say which audio a note comes from; `start_s` / `end_s` say where it plays in the
// edited audio (the same time base, equal to the source times until the user moves the note).
#pragma once

#include "tune/detection.hpp"
#include "tune/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::tune {

// ---- Scales --------------------------------------------------------------------------------------

enum class ScaleType : std::uint8_t {
    Chromatic = 0,
    Major,
    NaturalMinor,
    HarmonicMinor,
    MelodicMinor,
    Dorian,
    Phrygian,
    Lydian,
    Mixolydian,
    Locrian,
    MajorPentatonic,
    MinorPentatonic,
    Blues,
};
inline constexpr int kScaleTypeCount = 13;

/// A key (root pitch class) and a scale type.
struct Scale {
    std::uint8_t key = 0; ///< 0 = C .. 11 = B
    ScaleType type = ScaleType::Chromatic;

    /// Bit n set: pitch class n (0 = C) belongs to the scale.
    [[nodiscard]] std::uint16_t mask() const noexcept;
    [[nodiscard]] bool contains(int midi) const noexcept;
    /// The scale pitch (whole MIDI number) nearest to `midi`; exact ties go down.
    [[nodiscard]] int nearest(double midi) const noexcept;
    /// The pitch `degrees` scale steps above (below when negative) the scale pitch nearest `midi`.
    [[nodiscard]] int step(double midi, int degrees) const noexcept;
    /// Scale steps from the scale pitch nearest `from` to the one nearest `to`.
    [[nodiscard]] int degrees_between(double from, double to) const noexcept;

    bool operator==(const Scale&) const = default;
};

[[nodiscard]] const char* scale_type_name(ScaleType type) noexcept; ///< "Natural minor"
[[nodiscard]] const char* scale_type_slug(ScaleType type) noexcept; ///< "natural_minor"
[[nodiscard]] std::optional<ScaleType> parse_scale_type(std::string_view text) noexcept;
[[nodiscard]] const char* pitch_class_name(int pitch_class) noexcept; ///< "C", "C#", ...
/// "C", "c#", "Db" ...
[[nodiscard]] std::optional<int> parse_pitch_class(std::string_view text) noexcept;
/// "A4", or with cents "A4 +12" (60 = C4).
[[nodiscard]] std::string note_name(double midi, bool with_cents = false);
/// "A4", "C#3", "Bb2 -15" or a plain MIDI number such as "69.5".
[[nodiscard]] std::optional<double> parse_note_name(std::string_view text) noexcept;

// ---- Notes ---------------------------------------------------------------------------------------

inline constexpr double kMinNoteSeconds = 0.02;
inline constexpr float kMaxOffsetCents = 4800.0F;
inline constexpr float kMaxFormantCents = 2400.0F;
inline constexpr float kMinNoteGainDb = -60.0F; ///< this value mutes the note
inline constexpr float kMaxNoteGainDb = 24.0F;
inline constexpr float kMaxModulationScale = 2.0F;

struct EditNote {
    std::uint32_t id = 0; ///< unique inside its PitchEdit

    // ---- What the analysis found (the user does not change these) --------------------------------
    double source_start_s = 0.0;
    double source_end_s = 0.0;
    double detected_midi = 60.0;     ///< median pitch of the source audio (60.0 = C4)
    float vibrato_rate_hz = 0.0F;    ///< 0 = none found
    float vibrato_depth_cents = 0.0F;
    float drift_cents = 0.0F;        ///< net pitch change over the note
    float level_db = -120.0F;
    float confidence = 0.0F;
    bool is_glide = false;

    // ---- What the user changed -------------------------------------------------------------------
    double start_s = 0.0;            ///< where the note plays (== source_start_s when not moved)
    double end_s = 0.0;
    float offset_cents = 0.0F;       ///< pitch shift of the note's centre
    float correction = 0.0F;         ///< 0..1: pull of the shifted centre towards the scale
    float drift_scale = 1.0F;        ///< 0 removes the slow pitch drift, 1 keeps it, 2 doubles it
    float vibrato_scale = 1.0F;      ///< 0 removes the vibrato, 1 keeps it, 2 doubles it
    float formant_cents = 0.0F;      ///< formant shift, independent of the pitch
    float gain_db = 0.0F;
    /// "Robotic" (hard tune): the pitch is held exactly on the note and jumps to the next one, with no
    /// glide; drift and vibrato are ignored.
    bool hard = false;
    /// An "unpitched" block: audio (a short, spoken or noisy word, a consonant, a breath) that can be
    /// moved, split and changed in level but is never re-pitched. Its pitch fields stay neutral
    /// (`sanitize` keeps them so); `convert_to_note` turns it into a note.
    bool unpitched = false;

    [[nodiscard]] float drift_amount() const noexcept { return hard ? 0.0F : drift_scale; }
    [[nodiscard]] float vibrato_amount() const noexcept { return hard ? 0.0F : vibrato_scale; }
    [[nodiscard]] double duration_s() const noexcept { return end_s - start_s; }
    [[nodiscard]] double source_duration_s() const noexcept { return source_end_s - source_start_s; }
    [[nodiscard]] bool is_moved() const noexcept;
    [[nodiscard]] bool is_unedited() const noexcept;
    /// Back to what was detected (pitch, modulation, formant, gain). Timing is left alone.
    void reset_sound() noexcept;

    bool operator==(const EditNote&) const = default;
};

struct PitchEdit {
    Scale scale;                       ///< used by `correction` and by scale snapping
    DetectionSettings detection;       ///< how the notes were detected (Normal unless the user changed it)
    double source_duration_s = 0.0;    ///< length of the source recording
    std::vector<EditNote> notes;       ///< ordered in time (source and output); outputs never overlap
    std::uint32_t next_note_id = 1;

    [[nodiscard]] const EditNote* find(std::uint32_t id) const noexcept;
    [[nodiscard]] EditNote* find(std::uint32_t id) noexcept;
    [[nodiscard]] std::optional<std::size_t> index_of(std::uint32_t id) const noexcept;
    /// No note was changed: the audio would come out as it went in.
    [[nodiscard]] bool is_identity() const noexcept;

    bool operator==(const PitchEdit&) const = default;
};

/// The pitch curve of the source recording: frame k is centred on k * hop_s (source seconds).
struct PitchContour {
    double hop_s = 0.0;
    std::vector<PitchFrame> frames;
};

/// The unedited PitchEdit for an analysis. `time_scale` converts the analysed buffer's seconds into
/// source seconds (not 1 when a time-stretched rendering was analysed).
[[nodiscard]] PitchEdit make_pitch_edit(const std::vector<Note>& notes, double source_duration_s,
                                        double time_scale = 1.0);

/// Repairs data read from a file: order, ranges, overlaps, unique ids.
void sanitize(PitchEdit& edit);

// ---- Pitch ---------------------------------------------------------------------------------------

/// The pitch (source MIDI) the note's centre is moved to: detected + offset, then pulled towards the
/// scale by `correction`. `transpose` is what playback adds on top (semitones; varispeed clips), so
/// that the scale applies to what is heard.
[[nodiscard]] double target_midi(const EditNote& note, const Scale& scale, double transpose = 0.0) noexcept;

/// Moves the centre to exactly `midi` (source pitch) and clears the correction.
void set_target_midi(EditNote& note, double midi) noexcept;

enum class SnapMode : std::uint8_t { Off = 0, Semitone, Scale };

/// Result of dragging the notes `originals` (their state when the drag started) by `delta_semitones`,
/// measured on the note `anchor_id`. Semitone snap moves everything by whole semitones, scale snap by
/// scale degrees; both land every note on the grid / scale. A zero delta changes nothing.
[[nodiscard]] std::vector<EditNote> drag_pitch(const std::vector<EditNote>& originals,
                                               std::uint32_t anchor_id, double delta_semitones,
                                               SnapMode snap, const Scale& scale, double transpose = 0.0);

/// Sets the pitch-correction amount and / or removes drift (0..1) for `ids` (empty = every note).
/// Returns true if anything changed.
bool correct_notes(PitchEdit& edit, const std::vector<std::uint32_t>& ids,
                   std::optional<float> amount, std::optional<float> drift_removal = std::nullopt);

// ---- Styles --------------------------------------------------------------------------------------

/// Ready-made sounds for notes (the editor's "Style" menu and MCP).
enum class Style : std::uint8_t { AsSung = 0, Gentle, Tight, Robot, Monotone, Deeper, Brighter };
inline constexpr int kStyleCount = 7;
[[nodiscard]] const char* style_name(Style style) noexcept; ///< "Robot (hard tune)"
[[nodiscard]] const char* style_slug(Style style) noexcept; ///< "robot"
[[nodiscard]] const char* style_help(Style style) noexcept;
[[nodiscard]] std::optional<Style> parse_style(std::string_view slug) noexcept;
/// Applies `style` to the notes `ids` (empty = every note). "As sung" restores pitch, modulation,
/// formant and level; Gentle, Tight and Robot set how strongly the notes are corrected (pitch moves
/// are kept); Monotone puts them all on one pitch of the scale; Deeper and Brighter change the voice
/// colour only. Timing is never touched. `transpose` as in `target_midi`. True if anything changed.
bool apply_style(PitchEdit& edit, const std::vector<std::uint32_t>& ids, Style style, double transpose = 0.0);

// ---- Time ----------------------------------------------------------------------------------------

/// Moves the notes `ids` together by `delta_s`, as far as the other notes and the recording allow.
bool move_notes(PitchEdit& edit, const std::vector<std::uint32_t>& ids, double delta_s);
/// Moves one edge of a note. A neighbour that touches that edge moves its edge with it.
bool set_note_start(PitchEdit& edit, std::uint32_t id, double start_s);
bool set_note_end(PitchEdit& edit, std::uint32_t id, double end_s);

// ---- Structure -----------------------------------------------------------------------------------

/// Splits a note at the output time `at_s`; returns the id of the new right-hand note (0 if the cut
/// is outside the note or too close to an edge). With a contour each half gets its own detected pitch;
/// the offset is kept, so the sound does not change.
std::uint32_t split_note(PitchEdit& edit, std::uint32_t id, double at_s,
                         const PitchContour* contour = nullptr);
/// Merges notes that follow each other (two or more, no other note between them) into the first one,
/// which keeps its id; returns it (0 = not mergeable).
std::uint32_t merge_notes(PitchEdit& edit, const std::vector<std::uint32_t>& ids,
                          const PitchContour* contour = nullptr);
/// Puts the notes `ids` (empty = all) back to the detected pitch, level and timing (timing as far as
/// the neighbours allow). Returns true if anything changed.
bool reset_notes(PitchEdit& edit, const std::vector<std::uint32_t>& ids);

/// One stretch of the output covered by a clip, with the edit that clip carries (null = unedited).
struct EditWindow {
    const PitchEdit* edit = nullptr;
    double from_s = 0.0;
    double to_s = 0.0;
};
/// The edit of several clips joined into one (they play one after the other, `windows` in order):
/// each window keeps its own notes; a note cut between two windows with different settings stays cut.
/// Returns nullopt when no window has an edit.
[[nodiscard]] std::optional<PitchEdit> compose_edits(const std::vector<EditWindow>& windows);

/// Median pitch of the voiced frames in [from_s, to_s) (source seconds).
[[nodiscard]] std::optional<double> median_pitch(const PitchContour& contour, double from_s, double to_s);

// ---- Audio without a note, added notes and boundaries ---------------------------------------------

/// Audio the analysis gave no note: either stored in the edit as an unpitched note (`stored`, with
/// its id) or found in the contour, not yet part of the edit (`id` 0). Times as in `EditNote`.
struct UnpitchedBlock {
    std::uint32_t id = 0;
    double source_start_s = 0.0;
    double source_end_s = 0.0;
    double start_s = 0.0;
    double end_s = 0.0;
    float gain_db = 0.0F;
    bool stored = false;

    [[nodiscard]] double duration_s() const noexcept { return end_s - start_s; }
};

/// Every unpitched block of the edit, in output order: the stored unpitched notes and the audible
/// stretches of the contour that no note of the edit covers (`find_unpitched_regions` with the edit's
/// detection settings), mapped to output time.
[[nodiscard]] std::vector<UnpitchedBlock> unpitched_blocks(const PitchContour& contour, const PitchEdit& edit);

/// Stores the found block that contains the source time `source_s` as an unpitched note and returns
/// its id (an already stored one returns its id unchanged; 0 when no block is there).
std::uint32_t store_unpitched(PitchEdit& edit, const PitchContour& contour, double source_s);

/// The voiced frames of [from_s, to_s) (source seconds) are enough to re-pitch: at least 3 of them and
/// a fifth of the frames, or fewer that agree within a semitone. Returns their median pitch.
[[nodiscard]] std::optional<double> reliable_pitch(const PitchContour& contour, double from_s, double to_s);

struct AddNoteResult {
    std::uint32_t id = 0;   ///< 0 = nothing added
    bool pitched = false;   ///< false: no reliable pitch, an unpitched block was added instead
    std::string message;    ///< why nothing (or only a block) was added
};
/// Adds a note over the output span [from_s, to_s) (cut to the gap between the pitched notes around
/// `from_s`; unpitched blocks under it give way). With a reliable pitch it is a note at `midi` (the
/// detected pitch when not given); without one it is an unpitched block.
AddNoteResult add_note(PitchEdit& edit, const PitchContour& contour, double from_s, double to_s,
                       std::optional<double> midi = std::nullopt);

/// Turns an unpitched block into a note at `midi` (the detected pitch when not given). False, with
/// the reason in `why`, when the block has no reliable pitch.
bool convert_to_note(PitchEdit& edit, const PitchContour& contour, std::uint32_t id, std::optional<double> midi,
                     std::string* why = nullptr);

enum class NoteEdge : std::uint8_t { Start = 0, End };
/// Moves a note's start or end to the output time `t` WITHOUT moving audio: the note takes in (or
/// gives back) the audio next to it, and its time map stays as it was. A neighbour sharing the edge
/// gives up or takes the same audio; an unpitched block in the way is shortened or removed. The
/// detected pitch is measured again; an edited note keeps the pitch it was moved to. True if changed.
bool set_note_boundary(PitchEdit& edit, std::uint32_t id, NoteEdge edge, double t,
                       const PitchContour* contour = nullptr);

/// What survives of the user's edits when a clip is analysed again with other settings.
struct RebaseResult {
    PitchEdit edit;                    ///< the new notes, with the edits that still match applied
    std::size_t kept = 0;              ///< edited notes carried over
    std::vector<std::uint32_t> lost;   ///< ids (in `old`) of edited notes with no single match
};
/// Carries the edits of `old` over to `seed` (a new analysis of the same recording): an edited note
/// is kept when exactly one new note covers most of it and it covers most of that note; it keeps its
/// target pitch, modulation, formant, level and its move in time. An edited unpitched block stays a
/// block where the new notes leave most of it free, else it passes its move and level to the one
/// new note that matches it the same way.
/// The scale is kept, the detection comes from `seed`, ids of new notes start at old.next_note_id.
[[nodiscard]] RebaseResult rebase_edit(const PitchEdit& old, const PitchEdit& seed);

// ---- Curves and the time map (editor overlay and renderer) ---------------------------------------

/// A note's pitch curve split into a slow part (drift) and a fast part (vibrato, jitter), both in
/// semitones around the note's detected pitch. Frame i is the contour frame `first_frame + i`.
/// Depends only on the analysis and the note's source range, not on the user's edits.
struct NoteContour {
    std::size_t first_frame = 0;
    std::vector<float> drift;
    std::vector<float> modulation;
    std::vector<std::uint8_t> voiced;

    [[nodiscard]] std::size_t size() const noexcept { return drift.size(); }
    /// Edited pitch (source MIDI) of frame i for a note centred on `target` with these scales.
    [[nodiscard]] double pitch(std::size_t i, double target, float drift_scale,
                               float vibrato_scale) const noexcept {
        return target + static_cast<double>(drift_scale * drift[i] + vibrato_scale * modulation[i]);
    }
};
[[nodiscard]] NoteContour decompose_note(const PitchContour& contour, const EditNote& note);

/// Breakpoint of the source -> output time warp.
struct TimeAnchor {
    double source_s = 0.0;
    double output_s = 0.0;
};
/// Piecewise-linear map from (0, 0) to (duration, duration) through every note edge: moved notes are
/// stretched into place and the material between them fills the gaps, so the rendered audio has the
/// same length and alignment as the source.
[[nodiscard]] std::vector<TimeAnchor> time_map(const PitchEdit& edit);
[[nodiscard]] double source_to_output(const std::vector<TimeAnchor>& map, double source_s) noexcept;
[[nodiscard]] double output_to_source(const std::vector<TimeAnchor>& map, double output_s) noexcept;

/// What the renderer has to do with one source frame.
struct EditFrame {
    double source_s = 0.0;
    double output_s = 0.0;
    float source_midi = 0.0F;     ///< detected pitch (0 when unvoiced)
    float shift_semitones = 0.0F; ///< pitch shift to apply (0 when unvoiced or outside a note)
    float formant_cents = 0.0F;
    float gain_db = 0.0F;
    std::uint32_t note_id = 0;    ///< 0 = between notes
    bool voiced = false;
};
[[nodiscard]] std::vector<EditFrame> edit_frames(const PitchContour& contour, const PitchEdit& edit,
                                                 double transpose = 0.0);

/// The span of output time whose audio differs between two edits of the same recording (for a live
/// preview that re-renders only that part), or nullopt when they sound the same.
[[nodiscard]] std::optional<std::pair<double, double>>
dirty_range(const PitchEdit& before, const PitchEdit& after, double transpose = 0.0);

} // namespace baccan::tune

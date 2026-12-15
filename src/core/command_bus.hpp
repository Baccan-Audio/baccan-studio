#pragma once

#include "core/clip_tempo.hpp"
#include "core/midi_file.hpp"
#include "core/project_model.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::core {

/// A MIDI clip written together with a set of sampler zones (slicing), in the same undo step.
struct SamplerMidiClip {
    std::string name;
    double start_beat = 0.0;
    double length_beats = 4.0;
    std::vector<MidiNote> notes; ///< times relative to the clip; ids are assigned
};

/// Central command dispatcher for all `ProjectModel` mutations with full Undo/Redo history and
/// thread-safe background submission queue (AGENTS.md invariant #3, SPEC §4.3 CB-1..CB-3).
class CommandBus {
public:
    using ProjectMutation = std::function<bool(ProjectModel&)>;
    using ChangeListener = std::function<void(const ProjectModel&)>;

    static constexpr std::size_t kMaxUndoHistory = 256;
    /// Audio that only the undo / redo history still holds (sounds replaced, audio edited away) is
    /// kept below this: past it the oldest steps go, never the newest one (AUDIT_2 M2).
    static constexpr std::uint64_t kMaxUndoAudioBytes = 4ULL << 30U;

    explicit CommandBus(ProjectModel initial_model = {});
    CommandBus(const CommandBus&) = delete;
    CommandBus& operator=(const CommandBus&) = delete;
    CommandBus(CommandBus&&) = delete;
    CommandBus& operator=(CommandBus&&) = delete;
    ~CommandBus() = default;

    /// Read-only access to the authoritative `ProjectModel`.
    [[nodiscard]] const ProjectModel& model() const noexcept { return model_; }

    /// Replaces the entire project (e.g. on project file load) and clears Undo/Redo history.
    void reset_model(ProjectModel new_model);

    /// Monotonic counter bumped on every model change (execute, undo, redo, reset). The UI
    /// compares it with the value recorded at the last save to derive the "modified" flag (M20).
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    /// Counts the projects held: bumped by `reset_model`, so ids kept across it can be dropped.
    [[nodiscard]] std::uint64_t project_generation() const noexcept { return generation_; }

    /// Registers a listener invoked on the main thread after any execute, undo, redo or reset.
    void set_change_listener(ChangeListener listener);

    /// Main thread: executes an arbitrary undoable mutation on `ProjectModel`.
    /// When `coalesce_key != 0`, consecutive commands with the same key merge into one undo step.
    bool execute(std::string description, const ProjectMutation& mutate,
                 std::uint64_t coalesce_key = 0);

    /// Breaks any active drag-coalescing chain (call on mouse button release).
    void break_coalescing() noexcept { last_coalesce_key_ = 0; }
    /// True while the latest step came from a coalescing command (a drag in progress): a change
    /// listener may then defer expensive work for a few milliseconds.
    [[nodiscard]] bool coalescing() const noexcept { return last_coalesce_key_ != 0; }

    /// Any thread (e.g. MCP server): queues a command to be executed on the main thread (CB-3).
    void enqueue_async(std::string description, ProjectMutation mutate);

    /// Main thread: executes all commands queued via `enqueue_async()`. Returns count executed.
    std::size_t drain_async_queue();

    // ---- Undo / Redo --------------------------------------------------------------------------
    [[nodiscard]] bool can_undo() const noexcept { return !undo_stack_.empty(); }
    [[nodiscard]] bool can_redo() const noexcept { return !redo_stack_.empty(); }
    [[nodiscard]] std::string_view undo_description() const noexcept;
    /// What each step of the undo (or redo) history does, the next one to be taken first.
    [[nodiscard]] std::vector<std::string> history(bool redo) const {
        std::vector<std::string> out;
        const std::vector<UndoEntry>& stack = redo ? redo_stack_ : undo_stack_;
        for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
            out.push_back(it->description);
        }
        return out;
    }
    [[nodiscard]] std::string_view redo_description() const noexcept;
    [[nodiscard]] std::size_t undo_count() const noexcept { return undo_stack_.size(); }
    [[nodiscard]] std::size_t redo_count() const noexcept { return redo_stack_.size(); }
    /// Bytes of decoded audio held only by the undo / redo history.
    [[nodiscard]] std::uint64_t undo_audio_bytes() const noexcept { return history_audio_bytes_; }
    /// Steps dropped so far because the history held too much audio; the UI tells the user.
    [[nodiscard]] std::uint64_t undo_steps_dropped_for_memory() const noexcept { return dropped_for_memory_; }
    /// For tests: another budget than kMaxUndoAudioBytes.
    void set_undo_audio_budget(std::uint64_t bytes) noexcept { undo_audio_budget_ = bytes; }

    bool undo();
    bool redo();

    // ---- Typed High-Level Commands (UI, MCP & Extensions) -------------------------------------

    std::uint32_t create_track(TrackCategory kind, std::string name,
                               std::uint32_t color_rgba = 0xE0A030FF,
                               std::string_view default_instrument_id = "builtin.basic_synth");
    bool remove_track(std::uint32_t track_id);
    /// M24: creates a Group track where the first of `track_ids` is and routes them all into it
    /// (one undo step). Returns the new Group's id, or 0 if no track could be grouped.
    std::uint32_t group_tracks(const std::vector<std::uint32_t>& track_ids, std::string name,
                               std::uint32_t color_rgba = 0x9A6FD0FF);
    bool rename_track(std::uint32_t track_id, std::string new_name);
    /// Sets the project title (one undo step). Rejects an empty title and an unchanged one.
    bool set_project_title(std::string title);

    /// `track_id == 0` targets the Master bus strip.
    /// M25 automation recording: called (on the calling thread, right after the edit succeeded)
    /// for every fader, pan, send-level and device-parameter edit of a Source / Group / Aux track,
    /// with the value in automation units. The observer must not call back into the bus.
    struct ParamEdit {
        AutomationTargetKind kind = AutomationTargetKind::StripGain;
        std::uint32_t track_id = 0;
        int slot_index = -1;
        std::uint32_t param_id = 0;
        float normalized = 0.0F;
    };
    void set_edit_observer(std::function<void(const ParamEdit&)> observer) {
        edit_observer_ = std::move(observer);
    }
    /// Tells the observer about an edit made through `execute()` directly (e.g. a tool that changes
    /// several things in one step). Ignored for the Master (track 0).
    void notify_edit(AutomationTargetKind kind, std::uint32_t track_id, int slot_index,
                     std::uint32_t param_id, float normalized);

    bool set_strip_gain_db(std::uint32_t track_id, float gain_db, bool coalesce = false);
    bool set_strip_pan(std::uint32_t track_id, float pan, bool coalesce = false);
    bool set_strip_mute(std::uint32_t track_id, bool mute);
    bool set_strip_solo(std::uint32_t track_id, bool solo);
    bool set_track_armed(std::uint32_t track_id, bool armed);
    /// M17: recording input of an Audio track (engine input index, mono/stereo, monitoring).
    /// M24: routes a Source / Group track's output to a Group track (0 = Master). Rejects loops
    /// and non-Group targets (D-016).
    bool set_track_output(std::uint32_t track_id, std::uint32_t output_track_id);
    /// M24 freeze: the track plays `rendered_clips` (audio rendered after its instrument and
    /// inserts, before its fader) and its clips and devices are locked until `unfreeze_track`.
    bool freeze_track(std::uint32_t track_id, std::vector<ClipModel> rendered_clips);
    bool unfreeze_track(std::uint32_t track_id);
    /// Render in place (M24 "bounce"): adds an Audio track right below `track_id` (same name +
    /// " (render)", its fader, pan, output, sends and their automation, no inserts) holding
    /// `rendered_clip`, in one undo step. With `rendered_clip_ids` empty the whole track was
    /// rendered and the original is muted; otherwise only those clips are muted.
    std::uint32_t bounce_track(std::uint32_t track_id, ClipModel rendered_clip,
                               const std::vector<std::uint32_t>& rendered_clip_ids = {});

    /// M24: keys the FX insert at (`track_id`, `slot_index`) (track 0 = Master) from a Source
    /// track's signal; `key_track_id` 0 = back to the insert's own input. The device must exist.
    bool set_sidechain(std::uint32_t track_id, int slot_index, std::uint32_t key_track_id);
    bool set_track_input(std::uint32_t track_id, int first_channel, bool stereo, bool monitor);

    bool configure_send(std::uint32_t source_track_id, std::size_t send_index,
                        std::uint32_t aux_track_id, float gain_db, bool pre_fader, bool enabled,
                        bool coalesce = false);

    /// `slot_index == -1` targets the Instrument slot; `0..3` targets FX Insert slots.
    /// Empty `plugin_id` removes the device from the slot.
    bool load_device(std::uint32_t track_id, int slot_index, std::string_view plugin_id);

    // ---- The preset player (docs/PLAYER.md) -----------------------------------------------------
    /// Gives the player on `track_id` an instrument: its zones (ids in order), where it comes from
    /// and every parameter value. Loads of one track with nothing else in between are one undo step
    /// (back to what was there before the first). False, changing nothing, when the track's
    /// instrument is not a player, the track is frozen or there are no or too many zones.
    bool set_player_instrument(std::uint32_t track_id, std::vector<SampleSlotModel> zones, SoundReference sound,
                               const std::vector<std::pair<std::uint32_t, float>>& params);
    /// A preset put in a slot in one undo step: a new device (fresh instance id) of `plugin_id` with
    /// `params` and the opaque `state_b64`, which the engine loads when it creates the plugin. `track_id` 0
    /// with a `new_track_name` (instrument slot only) creates an Instrument track for it; `track_id` 0
    /// otherwise means the Master's inserts. Returns the track id (0: the Master), nothing on failure:
    /// no such track or slot, a frozen track, an instrument slot on a track without one.
    std::optional<std::uint32_t> install_device(std::uint32_t track_id, int slot_index, const std::string& plugin_id,
                                 std::vector<std::pair<std::uint32_t, float>> params, std::string state_b64,
                                 const std::string& description, const std::string& new_track_name = {});
    /// A new instrument track with a player holding that instrument. Returns its id, 0 on failure.
    std::uint32_t create_player_track(std::string name, std::vector<SampleSlotModel> zones, SoundReference sound,
                                      const std::vector<std::pair<std::uint32_t, float>>& params);
    /// The parameters the project sets on the device in that slot (-1 = instrument; track 0: the
    /// Master's inserts). Empty if there is no device.
    [[nodiscard]] std::vector<std::pair<std::uint32_t, float>> device_params(std::uint32_t track_id,
                                                                             int slot_index) const;
    /// Replaces them: whatever is not listed is no longer set by the project. One undo step; false if
    /// there is no device.
    bool replace_device_params(std::uint32_t track_id, int slot_index,
                               std::vector<std::pair<std::uint32_t, float>> params, std::string description);
    bool set_device_param(std::uint32_t track_id, int slot_index, std::uint32_t param_id,
                          float normalized_value, bool coalesce = false);
    bool set_device_params_batch(
        std::uint32_t track_id, int slot_index,
        const std::vector<std::pair<std::uint32_t, float>>& params_batch,
        std::string description = "Batch Change Device Parameters");

    // ---- Editor frame: bypass and A/B compare (command_bus_editor.cpp) -----------------------
    /// Bypasses an effect insert (or turns it back on): one undo step. False for an instrument, an
    /// empty slot, a frozen track or no change.
    bool set_device_bypass(std::uint32_t track_id, int slot_index, bool bypassed);
    /// A/B compare: makes the other setting the current one, one undo step. `current_full` is every
    /// parameter the device holds now (the project lists only those it set); the first switch makes
    /// the other setting a copy of this one, so nothing changes until it is edited.
    bool compare_switch(std::uint32_t track_id, int slot_index,
                        const std::vector<std::pair<std::uint32_t, float>>& current_full);
    /// A/B compare: copies the current setting over the other one, one undo step.
    bool compare_copy(std::uint32_t track_id, int slot_index,
                      const std::vector<std::pair<std::uint32_t, float>>& current_full);

    // ---- Sample slots (drum pads, ROADMAP M29) ----------------------------------
    /// Assigns (or replaces) the audio of one pad of the drum machine on `track_id`, one undo step.
    /// `sample` carries the decoded audio (`make_sample_slot`). False, changing nothing, when the
    /// track has no drum machine or is frozen, the pad is out of range or the audio is missing.
    bool set_sample_slot(std::uint32_t track_id, SampleSlotModel sample);
    /// Removes the sample of a pad, so that its synth voice plays again. False if there was none.
    bool clear_sample_slot(std::uint32_t track_id, std::uint32_t slot);

    // ---- Baccan Sampler zones (docs/SAMPLER.md) ------------------------------------------------
    /// Adds (`zone.slot == kNewZone`, `core/sampler_zones.hpp`) or replaces one zone; the zone
    /// carries its decoded audio (`make_sampler_zone`). Returns its id; nullopt, changing nothing,
    /// when the track has no sampler, is frozen, the sampler is full or nothing would change.
    std::optional<std::uint32_t> set_sampler_zone(std::uint32_t track_id, SampleSlotModel zone,
                                                  std::uint64_t coalesce_key = 0);
    bool remove_sampler_zone(std::uint32_t track_id, std::uint32_t zone_id);
    /// Credits the samples in `slots` of the track's instrument (sampler zones or drum pads), one
    /// undo step. False when nothing changes.
    bool set_sample_credits(std::uint32_t track_id, const std::vector<std::uint32_t>& slots, SampleCredit credit);
    /// Replaces every zone, optionally adding a MIDI clip. Zones keep their ids; new ones get the
    /// lowest free ids in the order given. A non-zero `coalesce_key` merges the steps of one drag.
    bool set_sampler_zones(std::uint32_t track_id, std::vector<SampleSlotModel> zones, std::string description,
                           const std::optional<SamplerMidiClip>& midi = std::nullopt,
                           std::uint64_t coalesce_key = 0);
    /// A new Instrument track with a sampler holding `zones`; its id, 0 on failure.
    std::uint32_t create_sampler_track(std::string name, std::vector<SampleSlotModel> zones,
                                       const std::optional<SamplerMidiClip>& midi = std::nullopt);

    bool set_transport_bpm(double bpm, bool coalesce = false);
    /// M25: adds one Instrument track (Baccan Basic Synth) with one MIDI clip per imported track and,
    /// when `replace_tempo` and the file had tempo / signature events, replaces the project's tempo
    /// map. One undo step. Returns the new track ids (empty if there was nothing to import).
    std::vector<std::uint32_t> import_midi(const MidiImport& imported, bool replace_tempo);

    /// M25 MIDI learn: binds a controller to a parameter (replacing the target's previous mapping)
    /// and removes mappings. Targets use the automation identity (see `MidiMappingModel`).
    std::uint32_t add_midi_mapping(std::uint8_t cc, int channel, AutomationTargetKind kind,
                                   std::uint32_t track_id, int slot_index, std::uint32_t param_id);
    bool remove_midi_mapping(std::uint32_t mapping_id);
    bool clear_midi_mappings();

    /// M25 tempo map (D-017). Beat 0 edits the base tempo; `ramp` moves the tempo linearly to the
    /// next point. A point at an existing beat is replaced.
    bool set_tempo_point(double beat, double bpm, bool ramp = false);
    bool delete_tempo_point(double beat);
    bool move_tempo_point(double from_beat, double to_beat, bool coalesce = false);
    /// Moves a point and changes its tempo in one step (drag in the tempo strip); `from_beat` 0
    /// edits the base tempo.
    bool update_tempo_point(double from_beat, double to_beat, double bpm, bool coalesce = false);
    /// Time-signature change at the bar containing `beat` (snapped to its start); beat 0 edits the
    /// initial signature. Denominators 1, 2, 4, 8, 16, 32; numerator 1..32.
    bool set_signature_point(double beat, std::uint8_t num, std::uint8_t den);
    bool delete_signature_point(double beat);
    bool set_transport_loop(bool enabled, double start_beats, double end_beats,
                            bool coalesce = false);

    // ---- Markers (M14) -------------------------------------------------------------------------
    /// Adds a marker; returns its id (0 on failure). Markers stay sorted by beat.
    std::uint32_t add_marker(double beat, std::string name, std::uint32_t color_rgba = 0xE0A030FF);
    /// Moves / renames / recolours a marker. `coalesce` merges consecutive drags into one step.
    bool update_marker(std::uint32_t marker_id, double beat, std::string name,
                       std::uint32_t color_rgba, bool coalesce = false);
    bool delete_marker(std::uint32_t marker_id);

    /// 0.2: sets the project's video (path, Timeline start, offset into the file, opacity).
    /// Refused when the path is empty or nothing changes. `coalesce` merges a drag into one step.
    bool set_video(VideoModel video, bool coalesce = false);
    /// Removes the project's video; false if there is none.
    bool clear_video();

    /// 0.2 Teleprompter (docs/LYRICS.md). Replaces the song text: one line per non-empty line of
    /// `text`. Lines that stay keep their timing; new ones go after the line before them (at
    /// `start_beat` when the song had no lyrics), `line_beats` long. Empty text removes them all.
    bool set_lyrics_text(std::string_view text, double start_beat, double line_beats = 4.0);
    /// Adds one line; returns its id (0 on failure: empty text).
    std::uint32_t add_lyric_line(double start_beat, double length_beats, std::string text);
    /// Moves, resizes or rewrites a line (empty `text` keeps it). `coalesce` merges a drag.
    bool update_lyric_line(std::uint32_t line_id, double start_beat, double length_beats, std::string text,
                           bool coalesce = false);
    /// Tap sync: starts line `line_id` at `beat` and, when `end_line_id` is set (the line tapped
    /// before it), ends that line there, so each line lasts until the next is tapped. One undo step.
    bool tap_lyric_line(std::uint32_t line_id, double beat, std::uint32_t end_line_id = 0);
    bool delete_lyric_line(std::uint32_t line_id);
    bool clear_lyrics();

    std::uint32_t create_midi_clip(std::uint32_t track_id, std::string name, double start_beat,
                                   double length_beats, std::vector<MidiNote> initial_notes = {},
                                   std::vector<ControllerLane> initial_controllers = {});
    std::uint32_t create_audio_clip(std::uint32_t track_id, std::string name, double start_beat,
                                    double length_beats, std::string audio_path,
                                    std::shared_ptr<const AudioClipBuffer> audio_buffer,
                                    double source_offset_beats = 0.0, double playback_rate = 1.0,
                                    bool preserve_pitch = true, SourceTempo source_tempo = {},
                                    bool follow_tempo = false);
    /// A track and the clip created on it.
    struct NewAudioTrackResult {
        std::uint32_t track_id = 0;
        std::uint32_t clip_id = 0;
    };
    /// One Baccan Tune harmony voice (see `create_harmony_tracks`).
    struct HarmonyTrackSpec {
        std::string track_name;
        std::string clip_name;
        std::uint32_t color_rgba = 0xE0A030FF;
        float gain_db = -6.0F; ///< added to the source track's fader
        float pan = 0.0F;      ///< of the voice's strip, -1..1
        std::shared_ptr<const tune::PitchEdit> pitch_edit;
    };
    struct HarmonyTracksResult {
        std::uint32_t group_track_id = 0; ///< 0 without a group
        std::vector<NewAudioTrackResult> voices;
    };
    /// Baccan Tune harmony voices: for each spec a new Audio track right after `track_id` holding a
    /// copy of the audio clip `clip_id` (same audio, position, trim, speed, gain and fades) that
    /// carries the spec's pitch edit. The voices get the source track's output and sends (not its
    /// inserts or automation). With a non-empty `group_name` they are routed into a new Group track
    /// that takes the source's output. One undo step; the source is not changed. The result has no
    /// voices (and nothing changes) when there is no such audio clip or a spec has no edit.
    HarmonyTracksResult create_harmony_tracks(std::uint32_t track_id, std::uint32_t clip_id,
                                              const std::vector<HarmonyTrackSpec>& specs,
                                              const std::string& group_name = {});
    /// Where Baccan Tune's notes went (see `vocoder_notes_track`).
    struct VocoderTrackResult {
        std::uint32_t track_id = 0;    ///< the vocoder's Instrument track
        std::uint32_t clip_id = 0;     ///< its MIDI clip with the notes
        std::uint32_t instance_id = 0; ///< the Baccan Vocoder insert
        bool created = false;          ///< false: an earlier vocoder track of this clip was updated
    };
    /// Baccan Tune "Send notes to vocoder": the notes of audio clip `clip_id` (`notes`, clip-relative
    /// beats) become a MIDI clip named `clip_name` at the clip's position on an Instrument track that
    /// carries a Baccan Vocoder (synth carrier) keyed from `track_id`, so the vocoder sings the
    /// corrected notes with that voice. A track made earlier for the same clip (an Instrument track
    /// with a vocoder keyed from `track_id` and a MIDI clip of that name) gets the new notes instead
    /// of a second track. `mute_voice` mutes the voice track (the vocoder still hears it). One undo
    /// step. Nothing changes (track_id 0 in the result) when there is no such audio clip.
    VocoderTrackResult vocoder_notes_track(std::uint32_t track_id, std::uint32_t clip_id, std::vector<MidiNote> notes,
                                           const std::string& track_name, const std::string& clip_name,
                                           bool mute_voice);
    bool move_resize_clip(std::uint32_t track_id, std::uint32_t clip_id, double new_start_beat,
                          double new_length_beats, bool coalesce = false);
    bool delete_clip(std::uint32_t track_id, std::uint32_t clip_id);

    // ---- Clip and track editing (M22) ----------------------------------------------------------
    /// Splits a clip at the absolute timeline beat `at_beat` (strictly inside the clip). Returns the
    /// id of the new right-hand clip (0 on failure). MIDI notes crossing the cut are truncated on
    /// the left and continue as a new note at the start of the right clip; audio clips keep their
    /// source continuity (`source_offset_beats` advances by the cut position times the rate); the
    /// left clip loses its fade-out and the right clip its fade-in.
    /// `margin_beats`: how close to either edge a cut may be (the Audio Editor cuts at any sample).
    std::uint32_t split_clip(std::uint32_t track_id, std::uint32_t clip_id, double at_beat,
                             double margin_beats = kSplitMarginBeats);
    static constexpr double kSplitMarginBeats = 0.0625;
    /// Joins clips of one track into the first (leftmost) clip, which keeps its id; returns that id
    /// (0 on failure, nothing changes). MIDI clips of any position merge into one clip spanning
    /// from the earliest start to the latest end (notes keep their timeline position, gaps stay
    /// empty). Audio clips merge only when they are seamless continuations of each other (same
    /// source and settings, touching on the timeline and in the source - e.g. after a split);
    /// merging different sources would need a bounce and is refused. Fades: first clip's fade-in,
    /// last clip's fade-out. One undo step.
    std::uint32_t merge_clips(std::uint32_t track_id, const std::vector<std::uint32_t>& clip_ids);
    /// "Merge all" for a track: MIDI clips become one clip; audio clips join every seamless run.
    /// Returns how many clips disappeared (0 = nothing to merge, nothing changes). One undo step.
    int merge_track_clips(std::uint32_t track_id);
    /// Renames a clip.
    bool rename_clip(std::uint32_t track_id, std::uint32_t clip_id, std::string name);
    /// Moves the left edge of a clip (the right edge stays): audio advances `source_offset_beats`
    /// (never before the start of the source), MIDI notes shift and are cut at the new start.
    bool trim_clip_start(std::uint32_t track_id, std::uint32_t clip_id, double new_start_beat,
                         bool coalesce = false);
    /// New audio for an audio clip (see `replace_clip_audio`).
    struct ClipAudioReplacement {
        std::uint32_t track_id = 0;
        std::uint32_t clip_id = 0;
        std::string audio_path;
        std::shared_ptr<const AudioClipBuffer> source; ///< at its own speed (the stretch is applied again)
    };
    /// Points audio clips at other audio of the same length (e.g. a mono conversion), keeping their
    /// position, trim, speed, gain, fades and pitch edits. Clips on frozen tracks are left alone. One
    /// undo step; false when no clip changed.
    bool replace_clip_audio(std::string description, const std::vector<ClipAudioReplacement>& replacements);
    // ---- Audio Editor (command_bus_audio_edit.cpp) -------------------------------------------
    /// New audio for one audio clip together with the part of it the clip plays.
    struct ClipAudioEdit {
        std::uint32_t track_id = 0;
        std::uint32_t clip_id = 0;
        std::string audio_path;
        std::shared_ptr<const AudioClipBuffer> source; ///< at its own speed
        double source_offset_beats = 0.0;
        double length_beats = 0.0;
        std::shared_ptr<const tune::PitchEdit> pitch_edit;
        std::optional<SourceTempo> source_tempo; ///< of the new audio (D-022); unset: unchanged
    };
    /// One undo step; false when there is no such audio clip or its track is frozen.
    bool edit_clip_audio(std::string description, const ClipAudioEdit& edit);
    /// Position, length, source offset and fades of an audio clip at once (sample-accurate trim:
    /// no minimum length beyond being positive). One undo step.
    bool set_clip_window(std::string description, std::uint32_t track_id, std::uint32_t clip_id,
                         double start_beat, double length_beats, double source_offset_beats,
                         double fade_in_beats, double fade_out_beats);
    /// Splits a clip at several timeline beats as one undo step. Returns the new clips from left to
    /// right (empty: a cut was not inside the clip, nothing changed).
    std::vector<std::uint32_t> split_clip_at(std::string description, std::uint32_t track_id,
                                             std::uint32_t clip_id, std::vector<double> beats);

    /// Audio clip gain (dB, -60..+24) and fades (beats, each at most the clip length).
    bool set_clip_audio_params(std::uint32_t track_id, std::uint32_t clip_id, float gain_db,
                               double fade_in_beats, double fade_out_beats, bool coalesce = false);
    /// Quantizes the start of MIDI notes (`note_ids` empty = all notes) towards the grid;
    /// `strength` 0..1 moves the note that fraction of the way. One undo step.
    bool quantize_notes(std::uint32_t track_id, std::uint32_t clip_id,
                        const std::vector<std::uint32_t>& note_ids, double grid_beats,
                        float strength = 1.0F);
    /// Moves a Source or Aux track to `to_index` within its own group (Source tracks stay before
    /// Aux tracks).
    bool move_track(std::uint32_t track_id, std::size_t to_index);
    /// Duplicates a Source track (instrument, effects with their state, clips, automation, sends)
    /// right after the original as "<name> (copy)". Returns the new track id (0 on failure; Aux
    /// tracks cannot be duplicated).
    /// `live_states` (slot -1 = instrument, 0..3 = inserts → base64 plugin state) replace the states
    /// stored in the model, which are only refreshed at save time: pass them so the copy carries the
    /// plugins' *current* settings (see `AudioGraph::capture_track_plugin_states`).
    std::uint32_t duplicate_track(std::uint32_t track_id,
                                  const std::vector<std::pair<int, std::string>>& live_states = {});
    bool set_track_color(std::uint32_t track_id, std::uint32_t color_rgba);

    /// Batch clip reference used by Timeline multi-selection.
    struct ClipRef {
        std::uint32_t track_id = 0;
        std::uint32_t clip_id = 0;
        double start_beat = 0.0; ///< New start for `move_clips` (ignored by `delete_clips`)
    };
    /// Moves several clips in one undo step (`coalesce` merges consecutive drag frames).
    bool move_clips(const std::vector<ClipRef>& clips, bool coalesce = false);
    bool delete_clips(const std::vector<ClipRef>& clips);
    /// A clip's new place: the track it goes to and its start.
    struct ClipMove {
        std::uint32_t track_id = 0;
        std::uint32_t clip_id = 0;
        std::uint32_t to_track_id = 0;
        double start_beat = 0.0;
    };
    /// Moves clips in time and between tracks in one undo step; they keep their ids. False, changing
    /// nothing, when a clip or track is missing or a clip's kind does not fit its destination.
    bool relocate_clips(const std::vector<ClipMove>& moves);
    /// Copies clips onto the same tracks, shifted by `offset_beats` (<= 0: right after the
    /// selection). One undo step; returns references to the new clips (with their start beats).
    std::vector<ClipRef> duplicate_clips(const std::vector<ClipRef>& clips, double offset_beats = 0.0);
    /// Clipboard item: a clip copied from `track_id` (UI clipboard, MCP `clip_paste`).
    struct PasteItem {
        std::uint32_t track_id = 0;
        ClipModel clip;
    };
    /// Pastes copies of `items` keeping their relative positions, the earliest one at `at_beat`.
    /// Each clip goes to its own track, or all to `target_track_id` when non-zero; a clip is
    /// skipped when the track kind does not fit (MIDI → Instrument, audio → Audio). One undo step.
    std::vector<ClipRef> paste_clips(const std::vector<PasteItem>& items, double at_beat,
                                     std::uint32_t target_track_id = 0);

    // ---- Audio clips and the project tempo (D-022, command_bus_tempo.cpp) ----------------------
    /// Applies `change` (follow the tempo, keep the pitch, source tempo) to audio clips in one undo
    /// step, see `apply_clip_tempo_change`. Other clips and clips of frozen tracks are left alone.
    /// Returns how many clips changed (0: none, nothing stored).
    int set_clips_tempo(const std::vector<ClipRef>& clips, const ClipTempoChange& change);
    /// Mutes or unmutes clips (one undo step); clips of frozen tracks are left alone. Returns how
    /// many changed.
    std::size_t set_clips_muted(const std::vector<ClipRef>& clips, bool muted);

    std::uint32_t add_midi_note(std::uint32_t track_id, std::uint32_t clip_id, std::uint8_t pitch,
                                std::uint8_t velocity, double start_beat, double length_beats);
    bool update_midi_note(std::uint32_t track_id, std::uint32_t clip_id, std::uint32_t note_id,
                          std::uint8_t pitch, std::uint8_t velocity, double start_beat,
                          double length_beats, bool coalesce = false);
    bool delete_midi_note(std::uint32_t track_id, std::uint32_t clip_id, std::uint32_t note_id);

    // ---- Batch MIDI note editing (multi-selection, single undo step) ---------------------------
    /// Adds `notes` (their `note_id` is ignored and reassigned). Returns the new IDs in order.
    std::vector<std::uint32_t> add_midi_notes(std::uint32_t track_id, std::uint32_t clip_id,
                                              const std::vector<MidiNote>& notes,
                                              std::string description = "Add MIDI Notes");
    /// Replaces pitch/velocity/start/length of every note whose `note_id` matches. When
    /// `coalesce` is true, consecutive calls on the same clip merge into one undo step (drags).
    bool update_midi_notes(std::uint32_t track_id, std::uint32_t clip_id,
                           const std::vector<MidiNote>& notes, bool coalesce = false,
                           std::string description = "Edit MIDI Notes");
    /// M25 controller lanes of a MIDI clip. `set_controller_lane` replaces the whole curve (an
    /// empty `points` removes the lane); points are (beat relative to the clip, value 0..1).
    bool set_controller_lane(std::uint32_t track_id, std::uint32_t clip_id, ControllerKind kind,
                             std::uint8_t number, const std::vector<std::pair<double, float>>& points);
    /// Adds (or, within 1/64 beat of an existing point, replaces) a point; returns its id (0 = failed).
    std::uint32_t add_controller_point(std::uint32_t track_id, std::uint32_t clip_id,
                                       ControllerKind kind, std::uint8_t number, double beat,
                                       float value, bool coalesce = false);
    bool move_controller_point(std::uint32_t track_id, std::uint32_t clip_id, ControllerKind kind,
                               std::uint8_t number, std::uint32_t point_id, double beat, float value,
                               bool coalesce = false);
    bool delete_controller_point(std::uint32_t track_id, std::uint32_t clip_id, ControllerKind kind,
                                 std::uint8_t number, std::uint32_t point_id);
    bool delete_midi_notes(std::uint32_t track_id, std::uint32_t clip_id,
                           const std::vector<std::uint32_t>& note_ids);

    // ---- Baccan Tune: non-destructive pitch edits of audio clips (command_bus_tune.cpp) ---------
    // A clip has no edit until the first change: `seed` is the unedited edit made from the analysis,
    // used (and stored in the same undo step) when the clip has none yet. Every command returns
    // false and stores nothing when it would change nothing. With `coalesce`, consecutive calls on
    // one clip merge into one undo step (drags and sliders; call `break_coalescing` on release).
    using PitchSeed = std::shared_ptr<const tune::PitchEdit>;
    using PitchMutation = std::function<bool(tune::PitchEdit&)>;
    enum class PitchGesture : std::uint8_t { None = 0, Notes, Scale, Correct, Boundary };
    bool edit_pitch(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                    std::string description, const PitchMutation& mutate,
                    PitchGesture coalesce = PitchGesture::None);
    /// Replaces the notes whose id matches (times are validated against their neighbours).
    bool update_pitch_notes(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                            const std::vector<tune::EditNote>& notes, bool coalesce = false);
    /// Splits a note at `at_s` (output time, source seconds); returns the new note's id (0 = failed).
    std::uint32_t split_pitch_note(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                   std::uint32_t note_id, double at_s,
                                   const tune::PitchContour* contour = nullptr);
    /// Merges neighbouring notes into the first; returns its id (0 = failed).
    std::uint32_t merge_pitch_notes(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                    const std::vector<std::uint32_t>& note_ids,
                                    const tune::PitchContour* contour = nullptr);
    /// "Correct pitch": pull `note_ids` (empty = all) towards the scale by `amount` (0..1) and / or
    /// remove `drift_removal` (0..1) of their drift; optionally choose the scale in the same step.
    bool correct_pitch(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                       const std::vector<std::uint32_t>& note_ids, std::optional<float> amount,
                       std::optional<float> drift_removal = std::nullopt,
                       std::optional<tune::Scale> scale = std::nullopt, bool coalesce = false);
    bool set_pitch_scale(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                         tune::Scale scale);
    /// Puts `note_ids` (empty = all) back to the detected pitch and timing.
    bool reset_pitch_notes(std::uint32_t track_id, std::uint32_t clip_id,
                           const std::vector<std::uint32_t>& note_ids);
    /// Removes the clip's pitch edit altogether (notes are taken from the analysis again, with the
    /// Normal detection settings).
    bool clear_pitch_edit(std::uint32_t track_id, std::uint32_t clip_id);
    /// Replaces the clip's edit by `edit`: the result of analysing it again with other detection
    /// settings (`tune::rebase_edit`), which carries those settings. "Change Note Detection".
    bool set_pitch_detection(std::uint32_t track_id, std::uint32_t clip_id,
                             std::shared_ptr<const tune::PitchEdit> edit);
    /// Stores the audio without a note at `source_s` as an unpitched block, so it can be edited;
    /// returns its id (also when it was stored already; 0 = no such audio). With `coalesce` it joins
    /// the undo step of the drag that follows.
    std::uint32_t store_unpitched_block(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                        const tune::PitchContour& contour, double source_s,
                                        PitchGesture coalesce = PitchGesture::None);
    /// "Add note" over the output span [from_s, to_s) (tune::add_note); `result.id` 0 = refused.
    tune::AddNoteResult add_pitch_note(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                       const tune::PitchContour& contour, double from_s, double to_s,
                                       std::optional<double> midi = std::nullopt);
    /// Turns an unpitched block into a note (tune::convert_to_note); `why` says why not.
    bool convert_unpitched_block(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                 const tune::PitchContour& contour, std::uint32_t block_id,
                                 std::optional<double> midi = std::nullopt, std::string* why = nullptr);
    /// Moves a note's start or end without moving audio (tune::set_note_boundary).
    bool set_pitch_note_boundary(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                 std::uint32_t note_id, tune::NoteEdge edge, double t,
                                 const tune::PitchContour* contour = nullptr, bool coalesce = false);

    // ---- Automation Lanes (M6) ----------------------------------------------------------------
    std::uint32_t create_automation_lane(std::uint32_t track_id, AutomationTargetKind target_kind,
                                         int slot_index = -1, std::uint32_t param_id = 0);
    bool remove_automation_lane(std::uint32_t track_id, std::uint32_t lane_id);
    /// Removes every lane of a track (`track_id` 0 = of every track) in one undo step.
    /// Returns how many lanes were removed.
    std::size_t remove_all_automation(std::uint32_t track_id);
    bool set_automation_lane_enabled(std::uint32_t track_id, std::uint32_t lane_id, bool enabled);
    std::uint32_t add_automation_point(std::uint32_t track_id, std::uint32_t lane_id, double beat,
                                       float normalized_value);
    bool move_automation_point(std::uint32_t track_id, std::uint32_t lane_id,
                               std::uint32_t point_id, double new_beat, float new_value,
                               bool coalesce = false);
    bool delete_automation_point(std::uint32_t track_id, std::uint32_t lane_id,
                                 std::uint32_t point_id);
    std::uint32_t set_automation_lane_points(std::uint32_t track_id,
                                             AutomationTargetKind target_kind, int slot_index,
                                             std::uint32_t param_id,
                                             const std::vector<std::pair<double, float>>& points,
                                             bool enabled = true);

private:
    std::uint64_t revision_ = 0;
    std::uint64_t generation_ = 0;

    struct UndoEntry {
        std::string description;
        std::uint64_t coalesce_key = 0;
        ProjectModel before;
        ProjectModel after;
        /// True while this step is the top of the undo history and `after` was not copied yet:
        /// the step's end state is then `model_` itself (drag coalescing, see execute()).
        bool after_is_model = false;
        /// Audio held by `before` or by `after` but not both, sorted: anything only the history
        /// holds is in one of these lists.
        std::vector<const AudioClipBuffer*> changed_audio;
    };
    static std::vector<const AudioClipBuffer*> changed_audio(const ProjectModel& before, const ProjectModel& after);
    /// Copies the model into the top undo step's `after` if that step still shares it.
    void settle_top_entry();
    /// Recounts `history_audio_bytes_` and drops the oldest undo steps above the budget.
    void trim_history_audio();

    struct QueuedCommand {
        std::string description;
        ProjectMutation mutate;
    };

    void notify_listener();
    std::function<void(const ParamEdit&)> edit_observer_;

    ProjectModel model_;
    std::vector<UndoEntry> undo_stack_;
    std::vector<UndoEntry> redo_stack_;
    std::uint64_t last_coalesce_key_ = 0;
    ChangeListener listener_;
    std::uint64_t undo_audio_budget_ = kMaxUndoAudioBytes;
    std::uint64_t history_audio_bytes_ = 0;
    std::uint64_t dropped_for_memory_ = 0;

    std::mutex async_mutex_;
    std::vector<QueuedCommand> async_queue_;
};

} // namespace baccan::core

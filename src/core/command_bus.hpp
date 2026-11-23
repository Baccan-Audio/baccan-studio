#pragma once

#include "core/midi_file.hpp"
#include "core/project_model.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::core {

/// Central command dispatcher for all `ProjectModel` mutations with full Undo/Redo history and
/// thread-safe background submission queue (AGENTS.md invariant #3, SPEC §4.3 CB-1..CB-3).
class CommandBus {
public:
    using ProjectMutation = std::function<bool(ProjectModel&)>;
    using ChangeListener = std::function<void(const ProjectModel&)>;

    static constexpr std::size_t kMaxUndoHistory = 256;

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

    /// Registers a listener invoked on the main thread after any execute, undo, redo or reset.
    void set_change_listener(ChangeListener listener);

    /// Main thread: executes an arbitrary undoable mutation on `ProjectModel`.
    /// When `coalesce_key != 0`, consecutive commands with the same key merge into one undo step.
    bool execute(std::string description, const ProjectMutation& mutate,
                 std::uint64_t coalesce_key = 0);

    /// Breaks any active drag-coalescing chain (call on mouse button release).
    void break_coalescing() noexcept { last_coalesce_key_ = 0; }

    /// Any thread (e.g. MCP server): queues a command to be executed on the main thread (CB-3).
    void enqueue_async(std::string description, ProjectMutation mutate);

    /// Main thread: executes all commands queued via `enqueue_async()`. Returns count executed.
    std::size_t drain_async_queue();

    // ---- Undo / Redo --------------------------------------------------------------------------
    [[nodiscard]] bool can_undo() const noexcept { return !undo_stack_.empty(); }
    [[nodiscard]] bool can_redo() const noexcept { return !redo_stack_.empty(); }
    [[nodiscard]] std::string_view undo_description() const noexcept;
    [[nodiscard]] std::string_view redo_description() const noexcept;
    [[nodiscard]] std::size_t undo_count() const noexcept { return undo_stack_.size(); }
    [[nodiscard]] std::size_t redo_count() const noexcept { return redo_stack_.size(); }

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
    /// M24 bounce in place: adds an Audio track next to `track_id` (same name + " (bounce)", fader,
    /// pan, output and sends) holding `rendered_clip`, and mutes the original. Returns the new id.
    std::uint32_t bounce_track(std::uint32_t track_id, ClipModel rendered_clip);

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
    bool set_device_param(std::uint32_t track_id, int slot_index, std::uint32_t param_id,
                          float normalized_value, bool coalesce = false);
    bool set_device_params_batch(
        std::uint32_t track_id, int slot_index,
        const std::vector<std::pair<std::uint32_t, float>>& params_batch,
        std::string description = "Batch Change Device Parameters");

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

    std::uint32_t create_midi_clip(std::uint32_t track_id, std::string name, double start_beat,
                                   double length_beats, std::vector<MidiNote> initial_notes = {});
    std::uint32_t create_audio_clip(std::uint32_t track_id, std::string name, double start_beat,
                                    double length_beats, std::string audio_path,
                                    std::shared_ptr<const AudioClipBuffer> audio_buffer,
                                    double source_offset_beats = 0.0, double playback_rate = 1.0,
                                    bool preserve_pitch = true);
    bool move_resize_clip(std::uint32_t track_id, std::uint32_t clip_id, double new_start_beat,
                          double new_length_beats, bool coalesce = false);
    bool delete_clip(std::uint32_t track_id, std::uint32_t clip_id);

    // ---- Clip and track editing (M22) ----------------------------------------------------------
    /// Splits a clip at the absolute timeline beat `at_beat` (strictly inside the clip). Returns the
    /// id of the new right-hand clip (0 on failure). MIDI notes crossing the cut are truncated on
    /// the left and continue as a new note at the start of the right clip; audio clips keep their
    /// source continuity (`source_offset_beats` advances by the cut position times the rate); the
    /// left clip loses its fade-out and the right clip its fade-in.
    std::uint32_t split_clip(std::uint32_t track_id, std::uint32_t clip_id, double at_beat);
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

    // ---- Automation Lanes (M6) ----------------------------------------------------------------
    std::uint32_t create_automation_lane(std::uint32_t track_id, AutomationTargetKind target_kind,
                                         int slot_index = -1, std::uint32_t param_id = 0);
    bool remove_automation_lane(std::uint32_t track_id, std::uint32_t lane_id);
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

    struct UndoEntry {
        std::string description;
        std::uint64_t coalesce_key = 0;
        ProjectModel before;
        ProjectModel after;
    };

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

    std::mutex async_mutex_;
    std::vector<QueuedCommand> async_queue_;
};

} // namespace baccan::core

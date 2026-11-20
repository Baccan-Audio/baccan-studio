#pragma once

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
    bool rename_track(std::uint32_t track_id, std::string new_name);

    /// `track_id == 0` targets the Master bus strip.
    bool set_strip_gain_db(std::uint32_t track_id, float gain_db, bool coalesce = false);
    bool set_strip_pan(std::uint32_t track_id, float pan, bool coalesce = false);
    bool set_strip_mute(std::uint32_t track_id, bool mute);
    bool set_strip_solo(std::uint32_t track_id, bool solo);
    bool set_track_armed(std::uint32_t track_id, bool armed);
    /// M17: recording input of an Audio track (engine input index, mono/stereo, monitoring).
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

    /// Batch clip reference used by Timeline multi-selection.
    struct ClipRef {
        std::uint32_t track_id = 0;
        std::uint32_t clip_id = 0;
        double start_beat = 0.0; ///< New start for `move_clips` (ignored by `delete_clips`)
    };
    /// Moves several clips in one undo step (`coalesce` merges consecutive drag frames).
    bool move_clips(const std::vector<ClipRef>& clips, bool coalesce = false);
    bool delete_clips(const std::vector<ClipRef>& clips);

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

    ProjectModel model_;
    std::vector<UndoEntry> undo_stack_;
    std::vector<UndoEntry> redo_stack_;
    std::uint64_t last_coalesce_key_ = 0;
    ChangeListener listener_;

    std::mutex async_mutex_;
    std::vector<QueuedCommand> async_queue_;
};

} // namespace baccan::core

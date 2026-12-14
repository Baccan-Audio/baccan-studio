#include "core/command_bus.hpp"
#include "core/lyrics.hpp"

#include "core/audio_stretch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <optional>
#include <vector>
#include <utility>

namespace baccan::core {

namespace {

std::uint64_t make_coalesce_key(std::uint8_t tag, std::uint32_t a, std::uint32_t b = 0) noexcept {
    return (static_cast<std::uint64_t>(tag) << 56U) | (static_cast<std::uint64_t>(a) << 24U) |
           static_cast<std::uint64_t>(b & 0xFFFFFFU);
}

std::vector<std::pair<std::uint32_t, float>> default_params_for_builtin(std::string_view plugin_id,
                                                                        bool is_on_aux) {
    if (plugin_id == "builtin.basic_synth") {
        return {
            {0, 0.34F}, {1, 0.50F}, {2, 0.50F}, {3, 0.72F}, {4, 0.25F},  {5, 0.70F},
            {6, 0.08F}, {7, 0.35F}, {8, 0.65F}, {9, 0.30F}, {10, 0.70F}, {11, 0.70F},
        };
    }
    if (plugin_id == "builtin.delay") {
        return {
            {0, 0.35F},
            {1, 0.42F},
            {2, 0.65F},
            {3, is_on_aux ? 1.0F : 0.35F},
        };
    }
    if (plugin_id == "builtin.reverb") {
        return {
            {0, 0.75F},
            {1, 0.40F},
            {2, 1.00F},
            {3, is_on_aux ? 1.0F : 0.30F},
        };
    }
    return {};
}

/// Every decoded audio buffer a project holds (clips, frozen clips, sample slots), sorted, once;
/// the zones of the player banks in `skip` are left out.
std::vector<const AudioClipBuffer*> audio_of(const ProjectModel& project,
                                             const std::vector<const void*>& skip = {}) {
    std::vector<const AudioClipBuffer*> out;
    const auto device = [&out, &skip](const std::optional<DeviceInstanceModel>& d) {
        if (d.has_value() && !(d->bank != nullptr && std::ranges::binary_search(skip, d->bank.get()))) {
            for (const SampleSlotModel& s : d->slots()) {
                out.push_back(s.source.get());
                out.push_back(s.buffer.get());
            }
        }
    };
    for (const TrackModel& t : project.tracks) {
        for (const std::vector<ClipModel>* clips : {&t.clips, &t.frozen_clips}) {
            for (const ClipModel& c : *clips) {
                out.push_back(c.audio_buffer.get());
                out.push_back(c.unstretched_audio.get());
            }
        }
        device(t.instrument);
        std::ranges::for_each(t.inserts, device);
    }
    std::ranges::for_each(project.master.inserts, device);
    std::ranges::sort(out);
    out.erase(std::unique(out.begin(), out.end()), out.end());
    std::erase(out, nullptr);
    return out;
}

/// The player banks a project holds, sorted.
std::vector<const void*> banks_of(const ProjectModel& project) {
    std::vector<const void*> out;
    const auto device = [&out](const std::optional<DeviceInstanceModel>& d) {
        if (d.has_value() && d->bank != nullptr) {
            out.push_back(d->bank.get());
        }
    };
    for (const TrackModel& t : project.tracks) {
        device(t.instrument);
        std::ranges::for_each(t.inserts, device);
    }
    std::ranges::sort(out);
    return out;
}

std::uint64_t bytes_of(const AudioClipBuffer& b) noexcept {
    return (static_cast<std::uint64_t>(b.samples_l.size()) + b.samples_r.size()) * sizeof(float);
}

} // namespace

std::vector<const AudioClipBuffer*> CommandBus::changed_audio(const ProjectModel& before, const ProjectModel& after) {
    // A bank both hold is the same audio on both sides (banks never change): not walked (a knob
    // turned on a player with thousands of zones stays cheap).
    const std::vector<const void*> banks_before = banks_of(before);
    const std::vector<const void*> banks_after = banks_of(after);
    std::vector<const void*> shared;
    std::ranges::set_intersection(banks_before, banks_after, std::back_inserter(shared));
    const std::vector<const AudioClipBuffer*> a = audio_of(before, shared);
    const std::vector<const AudioClipBuffer*> b = audio_of(after, shared);
    std::vector<const AudioClipBuffer*> out;
    std::ranges::set_symmetric_difference(a, b, std::back_inserter(out));
    return out;
}

void CommandBus::trim_history_audio() {
    std::optional<std::vector<const AudioClipBuffer*>> current; // made only when needed
    const auto count = [&]() {
        std::vector<const AudioClipBuffer*> held;
        for (const std::vector<UndoEntry>* stack : {&undo_stack_, &redo_stack_}) {
            for (const UndoEntry& e : *stack) {
                held.insert(held.end(), e.changed_audio.begin(), e.changed_audio.end());
            }
        }
        std::ranges::sort(held);
        held.erase(std::unique(held.begin(), held.end()), held.end());
        std::uint64_t bytes = 0;
        if (!held.empty() && !current.has_value()) {
            current = audio_of(model_);
        }
        for (const AudioClipBuffer* b : held) {
            if (!std::ranges::binary_search(*current, b)) {
                bytes += bytes_of(*b);
            }
        }
        return bytes;
    };
    history_audio_bytes_ = count();
    while (history_audio_bytes_ > undo_audio_budget_ && undo_stack_.size() > 1) {
        undo_stack_.erase(undo_stack_.begin()); // the oldest; the newest step always stays
        ++dropped_for_memory_;
        history_audio_bytes_ = count();
    }
}

CommandBus::CommandBus(ProjectModel initial_model)
    : model_(std::move(initial_model)) {
}

void CommandBus::reset_model(ProjectModel new_model) {
    model_ = std::move(new_model);
    ++generation_;
    undo_stack_.clear();
    redo_stack_.clear();
    history_audio_bytes_ = 0;
    last_coalesce_key_ = 0;
    notify_listener();
}

void CommandBus::set_change_listener(ChangeListener listener) {
    listener_ = std::move(listener);
}

void CommandBus::notify_listener() {
    ++revision_;
    if (listener_) {
        listener_(model_);
    }
}

namespace {

/// M24: a frozen track keeps its clips, instrument and inserts as they were when it was frozen, so
/// the rendered audio stays valid. Anything that changes them on a track that is frozen before and
/// after the edit is refused (unfreezing, or deleting the track, are not).
bool violates_freeze_lock(const ProjectModel& before, const ProjectModel& after) {
    for (const TrackModel& was : before.tracks) {
        if (!was.frozen) {
            continue;
        }
        const TrackModel* now = after.find_track(was.track_id);
        if (now == nullptr || !now->frozen) {
            continue;
        }
        // A deleted key track clears the sidechain of inserts that listened to it: that does not
        // invalidate the rendered audio, so keys are not part of the lock.
        auto devices = [](const TrackModel& t) {
            auto inserts = t.inserts;
            for (auto& ins : inserts) {
                if (ins.has_value()) {
                    ins->sidechain_track_id = 0;
                }
            }
            return inserts;
        };
        if (now->clips != was.clips || now->instrument != was.instrument ||
            devices(*now) != devices(was) || now->frozen_clips != was.frozen_clips) {
            return true;
        }
    }
    return false;
}

} // namespace

bool CommandBus::execute(std::string description, const ProjectMutation& mutate,
                         std::uint64_t coalesce_key) {
    if (!mutate) {
        return false;
    }
    ProjectModel candidate = model_;
    if (!mutate(candidate)) {
        return false;
    }
    if (violates_freeze_lock(model_, candidate)) {
        return false;
    }
    keep_natural_source_offsets(model_, candidate); // D-022: a tempo edit does not move trimmed audio

    if (coalesce_key != 0 && coalesce_key == last_coalesce_key_ && !undo_stack_.empty() &&
        undo_stack_.back().coalesce_key == coalesce_key) {
        UndoEntry& back = undo_stack_.back();
        back.description = std::move(description);
        back.changed_audio = changed_audio(back.before, candidate);
        // A drag sends one command per mouse move: the step's end state is the model itself,
        // copied into `after` only when the step leaves the top of the history (one copy per
        // drag instead of one per move).
        model_ = std::move(candidate);
        back.after_is_model = true;
        back.after = ProjectModel{};
        redo_stack_.clear();
        trim_history_audio();
        notify_listener();
        return true;
    }

    settle_top_entry();
    UndoEntry entry;
    entry.description = std::move(description);
    entry.coalesce_key = coalesce_key;
    entry.before = std::move(model_);
    model_ = candidate;
    entry.after = std::move(candidate);
    entry.changed_audio = changed_audio(entry.before, entry.after);

    if (undo_stack_.size() >= kMaxUndoHistory) {
        undo_stack_.erase(undo_stack_.begin());
    }
    undo_stack_.push_back(std::move(entry));
    redo_stack_.clear();
    trim_history_audio();
    last_coalesce_key_ = coalesce_key;
    notify_listener();
    return true;
}

void CommandBus::enqueue_async(std::string description, ProjectMutation mutate) {
    const std::scoped_lock lock(async_mutex_);
    async_queue_.push_back(QueuedCommand{std::move(description), std::move(mutate)});
}

std::size_t CommandBus::drain_async_queue() {
    std::vector<QueuedCommand> local;
    {
        const std::scoped_lock lock(async_mutex_);
        if (async_queue_.empty()) {
            return 0;
        }
        local.swap(async_queue_);
    }
    std::size_t executed = 0;
    for (QueuedCommand& cmd : local) {
        if (execute(std::move(cmd.description), cmd.mutate, 0)) {
            ++executed;
        }
    }
    return executed;
}

std::string_view CommandBus::undo_description() const noexcept {
    return undo_stack_.empty() ? std::string_view{}
                               : std::string_view{undo_stack_.back().description};
}

std::string_view CommandBus::redo_description() const noexcept {
    return redo_stack_.empty() ? std::string_view{}
                               : std::string_view{redo_stack_.back().description};
}

void CommandBus::settle_top_entry() {
    if (!undo_stack_.empty() && undo_stack_.back().after_is_model) {
        undo_stack_.back().after = model_;
        undo_stack_.back().after_is_model = false;
    }
}

bool CommandBus::undo() {
    if (undo_stack_.empty()) {
        return false;
    }
    UndoEntry entry = std::move(undo_stack_.back());
    undo_stack_.pop_back();
    if (entry.after_is_model) { // the model is about to change: keep its state for redo
        entry.after = std::move(model_);
        entry.after_is_model = false;
    }
    model_ = entry.before;
    redo_stack_.push_back(std::move(entry));
    trim_history_audio(); // what only the history holds changed with the current state
    last_coalesce_key_ = 0;
    notify_listener();
    return true;
}

bool CommandBus::redo() {
    if (redo_stack_.empty()) {
        return false;
    }
    UndoEntry entry = std::move(redo_stack_.back());
    redo_stack_.pop_back();
    model_ = entry.after;
    undo_stack_.push_back(std::move(entry));
    trim_history_audio(); // what only the history holds changed with the current state
    last_coalesce_key_ = 0;
    notify_listener();
    return true;
}

// -------------------------------------------------------------------------------------------------
// Typed Commands
// -------------------------------------------------------------------------------------------------

namespace {

/// Appends a new track (Source / Group before the first Aux, Aux at the end) with the default
/// disabled sends and returns its id. Shared by `create_track` and `group_tracks`.
std::uint32_t append_track(ProjectModel& proj, TrackCategory kind, const std::string& name,
                           std::uint32_t color_rgba, const std::string& inst_id) {
    TrackModel trk;
    trk.track_id = proj.next_track_id++;
    trk.kind = kind;
    trk.name = name;
    trk.color_rgba = color_rgba;
    if (kind == TrackCategory::Instrument && !inst_id.empty()) {
        trk.instrument = DeviceInstanceModel{proj.next_instance_id++, inst_id,
                                             default_params_for_builtin(inst_id, false), ""};
    }
    // Wire default disabled sends to existing Aux tracks on new Source / Group tracks.
    if (kind != TrackCategory::Aux) {
        for (const TrackModel& existing : proj.tracks) {
            if (existing.kind == TrackCategory::Aux) {
                trk.sends.push_back(SendModel{existing.track_id, false, -6.0F, false});
            }
        }
    } else {
        // Append a send slot targeting this new Aux track on all existing Source / Group tracks.
        for (TrackModel& existing : proj.tracks) {
            if (existing.kind != TrackCategory::Aux) {
                existing.sends.push_back(SendModel{trk.track_id, false, -6.0F, false});
            }
        }
    }
    const std::uint32_t id = trk.track_id;
    if (kind != TrackCategory::Aux) {
        const auto first_aux = std::ranges::find_if(
            proj.tracks, [](const TrackModel& t) { return t.kind == TrackCategory::Aux; });
        proj.tracks.insert(first_aux, std::move(trk));
    } else {
        proj.tracks.push_back(std::move(trk));
    }
    return id;
}

} // namespace

namespace detail {
std::uint32_t append_instrument_track(ProjectModel& project, const std::string& name,
                                      std::string_view instrument_id) {
    return append_track(project, TrackCategory::Instrument, name, 0x4FB3A6FF, std::string(instrument_id));
}
} // namespace detail

std::uint32_t CommandBus::create_track(TrackCategory kind, std::string name,
                                       std::uint32_t color_rgba,
                                       std::string_view default_instrument_id) {
    std::uint32_t created_id = 0;
    const std::string inst_id{default_instrument_id};
    const bool ok = execute("Create Track '" + name + "'", [&](ProjectModel& proj) {
        created_id = append_track(proj, kind, name, color_rgba, inst_id);
        return true;
    });
    return ok ? created_id : 0;
}

std::uint32_t CommandBus::group_tracks(const std::vector<std::uint32_t>& track_ids,
                                       std::string name, std::uint32_t color_rgba) {
    std::uint32_t created_id = 0;
    const bool ok = execute("Group Tracks", [&](ProjectModel& proj) {
        std::vector<std::uint32_t> members;
        for (const std::uint32_t id : track_ids) {
            const TrackModel* t = proj.find_track(id);
            if (t != nullptr && t->can_route_output() &&
                std::ranges::find(members, id) == members.end()) {
                members.push_back(id);
            }
        }
        if (members.empty()) {
            return false;
        }
        // The new Group sits where the first member was and inherits a destination every member
        // shared (so grouping tracks that already feed one Group nests the new Group inside it).
        std::size_t first_pos = proj.tracks.size();
        for (std::size_t i = 0; i < proj.tracks.size(); ++i) {
            if (std::ranges::find(members, proj.tracks[i].track_id) != members.end()) {
                first_pos = std::min(first_pos, i);
            }
        }
        const std::uint32_t shared = proj.find_track(members.front())->output_track_id;
        const bool same_output = std::ranges::all_of(members, [&](std::uint32_t id) {
            return proj.find_track(id)->output_track_id == shared;
        });

        const std::uint32_t gid = append_track(proj, TrackCategory::Group, name, color_rgba, "");
        // `append_track` placed it before the first Aux: move it to the first member's position.
        const auto git = std::ranges::find_if(
            proj.tracks, [gid](const TrackModel& t) { return t.track_id == gid; });
        TrackModel group = std::move(*git);
        proj.tracks.erase(git);
        group.output_track_id = same_output ? shared : 0U;
        proj.tracks.insert(proj.tracks.begin() + static_cast<std::ptrdiff_t>(first_pos),
                           std::move(group));
        for (const std::uint32_t id : members) {
            proj.find_track(id)->output_track_id = gid;
        }
        created_id = gid;
        return true;
    });
    return ok ? created_id : 0;
}

bool CommandBus::remove_track(std::uint32_t track_id) {
    return execute("Delete Track", [track_id](ProjectModel& proj) {
        const auto it = std::ranges::find_if(
            proj.tracks, [track_id](const TrackModel& t) { return t.track_id == track_id; });
        if (it == proj.tracks.end()) {
            return false;
        }
        // M24: whatever fed a deleted Group now feeds the Group's own destination (one undo step)
        const std::uint32_t inherited_output = it->output_track_id;
        proj.tracks.erase(it);
        std::erase_if(proj.midi_mappings, [track_id](const MidiMappingModel& m) { return m.track_id == track_id; });
        for (TrackModel& t : proj.tracks) {
            std::erase_if(t.sends,
                          [track_id](const SendModel& s) { return s.aux_track_id == track_id; });
            if (t.output_track_id == track_id) {
                t.output_track_id = inherited_output;
            }
            // M24: inserts keyed from the deleted Source go back to their own signal
            for (auto& ins : t.inserts) {
                if (ins.has_value() && ins->sidechain_track_id == track_id) {
                    ins->sidechain_track_id = 0;
                }
            }
        }
        for (auto& ins : proj.master.inserts) {
            if (ins.has_value() && ins->sidechain_track_id == track_id) {
                ins->sidechain_track_id = 0;
            }
        }
        return true;
    });
}

bool CommandBus::rename_track(std::uint32_t track_id, std::string new_name) {
    if (new_name.empty()) {
        return false;
    }
    return execute("Rename Track", [track_id, name = std::move(new_name)](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || trk->name == name) {
            return false;
        }
        trk->name = name;
        return true;
    });
}

bool CommandBus::set_project_title(std::string title) {
    if (title.empty()) {
        return false;
    }
    return execute("Rename Project", [title = std::move(title)](ProjectModel& proj) {
        if (proj.title == title) {
            return false;
        }
        proj.title = title;
        return true;
    });
}

void CommandBus::notify_edit(AutomationTargetKind kind, std::uint32_t track_id, int slot_index,
                             std::uint32_t param_id, float normalized) {
    if (edit_observer_ && track_id != 0) {
        edit_observer_(ParamEdit{kind, track_id, slot_index, param_id, normalized});
    }
}

bool CommandBus::set_strip_gain_db(std::uint32_t track_id, float gain_db, bool coalesce) {
    const float clamped = std::clamp(gain_db, -60.0F, 6.0F);
    const std::uint64_t key = coalesce ? make_coalesce_key(1, track_id) : 0;
    const bool done = execute(
        "Set Fader Gain",
        [track_id, clamped](ProjectModel& proj) {
            if (track_id == 0) {
                proj.master.strip.gain_db = clamped;
                return true;
            }
            TrackModel* trk = proj.find_track(track_id);
            if (trk == nullptr) {
                return false;
            }
            trk->strip.gain_db = clamped;
            return true;
        },
        key);
    if (done) {
        notify_edit(AutomationTargetKind::StripGain, track_id, -1, 0, gain_db_to_automation_norm(clamped));
    }
    return done;
}

bool CommandBus::set_strip_pan(std::uint32_t track_id, float pan, bool coalesce) {
    const float clamped = std::clamp(pan, -1.0F, 1.0F);
    const std::uint64_t key = coalesce ? make_coalesce_key(2, track_id) : 0;
    const bool done = execute(
        "Set Pan",
        [track_id, clamped](ProjectModel& proj) {
            if (track_id == 0) {
                proj.master.strip.pan = clamped;
                return true;
            }
            TrackModel* trk = proj.find_track(track_id);
            if (trk == nullptr) {
                return false;
            }
            trk->strip.pan = clamped;
            return true;
        },
        key);
    if (done) {
        notify_edit(AutomationTargetKind::StripPan, track_id, -1, 0, pan_to_automation_norm(clamped));
    }
    return done;
}

bool CommandBus::set_strip_mute(std::uint32_t track_id, bool mute) {
    return execute("Toggle Mute", [track_id, mute](ProjectModel& proj) {
        if (track_id == 0) {
            proj.master.strip.mute = mute;
            return true;
        }
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr) {
            return false;
        }
        trk->strip.mute = mute;
        return true;
    });
}

bool CommandBus::set_strip_solo(std::uint32_t track_id, bool solo) {
    return execute("Toggle Solo", [track_id, solo](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || trk->kind == TrackCategory::Aux) {
            return false;
        }
        trk->strip.solo = solo;
        return true;
    });
}

bool CommandBus::set_track_armed(std::uint32_t track_id, bool armed) {
    return execute("Toggle Record Arm", [track_id, armed](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        // Audio tracks record their input, Instrument tracks record the MIDI played live (M22).
        if (trk == nullptr || !trk->is_source() || trk->frozen) {
            return false;
        }
        trk->armed = armed;
        return true;
    });
}

bool CommandBus::set_track_output(std::uint32_t track_id, std::uint32_t output_track_id) {
    return execute("Set Track Output", [=](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || !proj.can_route_to(track_id, output_track_id) ||
            trk->output_track_id == output_track_id) {
            return false;
        }
        trk->output_track_id = output_track_id;
        return true;
    });
}

bool CommandBus::freeze_track(std::uint32_t track_id, std::vector<ClipModel> rendered_clips) {
    return execute("Freeze Track", [&](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || !trk->is_source() || trk->frozen || trk->clips.empty()) {
            return false;
        }
        for (ClipModel& c : rendered_clips) {
            c.clip_id = proj.next_clip_id++;
            c.kind = ClipKind::Audio;
        }
        trk->frozen = true;
        trk->armed = false;
        trk->frozen_clips = std::move(rendered_clips);
        return true;
    });
}

bool CommandBus::unfreeze_track(std::uint32_t track_id) {
    return execute("Unfreeze Track", [track_id](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || !trk->frozen) {
            return false;
        }
        trk->frozen = false;
        trk->frozen_clips.clear();
        return true;
    });
}

std::uint32_t CommandBus::bounce_track(std::uint32_t track_id, ClipModel rendered_clip,
                                       const std::vector<std::uint32_t>& rendered_clip_ids) {
    std::uint32_t created = 0;
    const bool ok = execute("Render in Place", [&](ProjectModel& proj) {
        TrackModel* src = proj.find_track(track_id);
        if (src == nullptr || !src->is_source() || src->frozen || rendered_clip.audio_buffer == nullptr) {
            return false;
        }
        for (const std::uint32_t id : rendered_clip_ids) {
            if (proj.find_clip(track_id, id) == nullptr) {
                return false;
            }
        }
        TrackModel copy;
        copy.track_id = proj.next_track_id++;
        copy.kind = TrackCategory::Audio;
        copy.name = src->name + " (render)";
        copy.color_rgba = src->color_rgba;
        copy.strip = src->strip;
        copy.strip.mute = false;
        copy.output_track_id = src->output_track_id;
        copy.sends = src->sends;
        // The render is taken before the fader: what moves fader, pan and sends goes with it.
        // Instrument and insert automation is already in the audio.
        for (AutomationLane lane : src->automation_lanes) {
            if (lane.target_kind == AutomationTargetKind::DeviceParam) {
                continue;
            }
            lane.lane_id = proj.next_lane_id++;
            for (AutomationPoint& point : lane.points) {
                point.point_id = proj.next_point_id++;
            }
            copy.automation_lanes.push_back(std::move(lane));
        }
        rendered_clip.clip_id = proj.next_clip_id++;
        rendered_clip.kind = ClipKind::Audio;
        rendered_clip.muted = false;
        copy.clips.push_back(std::move(rendered_clip));
        created = copy.track_id;
        // What was rendered goes silent so that the sound is not doubled.
        if (rendered_clip_ids.empty()) {
            src->strip.mute = true;
        } else {
            for (const std::uint32_t id : rendered_clip_ids) {
                proj.find_clip(track_id, id)->muted = true;
            }
        }
        const auto it = std::ranges::find_if(
            proj.tracks, [track_id](const TrackModel& t) { return t.track_id == track_id; });
        proj.tracks.insert(it + 1, std::move(copy));
        return true;
    });
    return ok ? created : 0;
}

std::size_t CommandBus::set_clips_muted(const std::vector<ClipRef>& clips, bool muted) {
    std::size_t changed = 0;
    const bool ok = execute(muted ? "Mute Clips" : "Unmute Clips", [&](ProjectModel& proj) {
        for (const ClipRef& ref : clips) {
            const TrackModel* track = proj.find_track(ref.track_id);
            ClipModel* clip = proj.find_clip(ref.track_id, ref.clip_id);
            if (track != nullptr && !track->frozen && clip != nullptr && clip->muted != muted) {
                clip->muted = muted;
                ++changed;
            }
        }
        return changed > 0;
    });
    return ok ? changed : 0;
}

bool CommandBus::set_sidechain(std::uint32_t track_id, int slot_index,
                               std::uint32_t key_track_id) {
    return execute("Set Sidechain", [=](ProjectModel& proj) {
        if (slot_index < 0 || std::cmp_greater_equal(slot_index, TrackModel::kMaxInserts)) {
            return false;
        }
        std::optional<DeviceInstanceModel>* slot = nullptr;
        if (track_id == 0) {
            slot = &proj.master.inserts[static_cast<std::size_t>(slot_index)];
        } else if (TrackModel* trk = proj.find_track(track_id); trk != nullptr) {
            slot = &trk->inserts[static_cast<std::size_t>(slot_index)];
        }
        if (slot == nullptr || !slot->has_value()) {
            return false;
        }
        if (key_track_id != 0 && !proj.can_sidechain(track_id, key_track_id)) {
            return false;
        }
        if ((*slot)->sidechain_track_id == key_track_id) {
            return false;
        }
        (*slot)->sidechain_track_id = key_track_id;
        return true;
    });
}

bool CommandBus::set_track_input(std::uint32_t track_id, int first_channel, bool stereo,
                                 bool monitor) {
    return execute("Set Track Input", [=](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || trk->kind != TrackCategory::Audio) {
            return false;
        }
        const TrackInputModel next{std::clamp(first_channel, 0, 7), stereo && first_channel < 7,
                                   monitor};
        if (trk->input == next) {
            return false;
        }
        trk->input = next;
        return true;
    });
}

bool CommandBus::configure_send(std::uint32_t source_track_id, std::size_t send_index,
                                std::uint32_t aux_track_id, float gain_db, bool pre_fader,
                                bool enabled, bool coalesce) {
    const float clamped_db = std::clamp(gain_db, -60.0F, 6.0F);
    const std::uint64_t key =
        coalesce ? make_coalesce_key(3, source_track_id, static_cast<std::uint32_t>(send_index))
                 : 0;
    const bool done = execute(
        "Configure Aux Send",
        [=](ProjectModel& proj) {
            TrackModel* src = proj.find_track(source_track_id);
            if (src == nullptr || src->kind == TrackCategory::Aux) {
                return false;
            }
            if (aux_track_id != 0) {
                const TrackModel* aux = proj.find_track(aux_track_id);
                if (aux == nullptr || aux->kind != TrackCategory::Aux) {
                    return false;
                }
            }
            if (send_index >= src->sends.size()) {
                src->sends.resize(send_index + 1);
            }
            src->sends[send_index] = SendModel{aux_track_id, enabled, clamped_db, pre_fader};
            return true;
        },
        key);
    if (done && aux_track_id != 0) {
        notify_edit(AutomationTargetKind::SendGain, source_track_id, static_cast<int>(send_index), 0,
                    gain_db_to_automation_norm(clamped_db));
    }
    return done;
}

bool CommandBus::load_device(std::uint32_t track_id, int slot_index, std::string_view plugin_id) {
    const std::string pid{plugin_id};
    return execute("Load Device", [track_id, slot_index, pid](ProjectModel& proj) {
        if (track_id == 0) {
            if (slot_index < 0 || std::cmp_greater_equal(slot_index, MasterModel::kMaxInserts)) {
                return false;
            }
            auto& slot = proj.master.inserts[static_cast<std::size_t>(slot_index)];
            if (pid.empty()) {
                slot.reset();
            } else {
                slot = DeviceInstanceModel{proj.next_instance_id++, pid,
                                           default_params_for_builtin(pid, false), ""};
            }
            return true;
        }
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr) {
            return false;
        }
        if (slot_index == -1) {
            if (trk->kind != TrackCategory::Instrument) {
                return false;
            }
            if (pid.empty()) {
                trk->instrument.reset();
            } else {
                trk->instrument = DeviceInstanceModel{proj.next_instance_id++, pid,
                                                      default_params_for_builtin(pid, false), ""};
            }
            return true;
        }
        if (slot_index >= 0 && std::cmp_less(slot_index, TrackModel::kMaxInserts)) {
            auto& slot = trk->inserts[static_cast<std::size_t>(slot_index)];
            const bool is_aux = (trk->kind == TrackCategory::Aux);
            if (pid.empty()) {
                slot.reset();
            } else {
                slot = DeviceInstanceModel{proj.next_instance_id++, pid,
                                           default_params_for_builtin(pid, is_aux), ""};
            }
            return true;
        }
        return false;
    });
}

bool CommandBus::set_device_param(std::uint32_t track_id, int slot_index, std::uint32_t param_id,
                                  float normalized_value, bool coalesce) {
    const float clamped = std::clamp(normalized_value, 0.0F, 1.0F);
    const auto slot_bits = static_cast<std::uint32_t>((slot_index + 1) & 0xFF);
    const std::uint64_t key =
        coalesce ? make_coalesce_key(4, track_id, (slot_bits << 16U) | (param_id & 0xFFFFU)) : 0;

    const bool done = execute(
        "Change Device Parameter",
        [=](ProjectModel& proj) {
            std::optional<DeviceInstanceModel>* slot_ptr = nullptr;
            if (track_id == 0) {
                if (slot_index >= 0 && std::cmp_less(slot_index, MasterModel::kMaxInserts)) {
                    slot_ptr = &proj.master.inserts[static_cast<std::size_t>(slot_index)];
                }
            } else if (TrackModel* trk = proj.find_track(track_id); trk != nullptr) {
                if (slot_index == -1) {
                    slot_ptr = &trk->instrument;
                } else if (slot_index >= 0 &&
                           std::cmp_less(slot_index, TrackModel::kMaxInserts)) {
                    slot_ptr = &trk->inserts[static_cast<std::size_t>(slot_index)];
                }
            }
            if (slot_ptr == nullptr || !slot_ptr->has_value()) {
                return false;
            }
            auto& params = (*slot_ptr)->params;
            for (auto& [id, val] : params) {
                if (id == param_id) {
                    val = clamped;
                    return true;
                }
            }
            params.emplace_back(param_id, clamped);
            return true;
        },
        key);
    if (done) {
        notify_edit(AutomationTargetKind::DeviceParam, track_id, slot_index, param_id, clamped);
    }
    return done;
}

bool CommandBus::set_device_params_batch(
    std::uint32_t track_id, int slot_index,
    const std::vector<std::pair<std::uint32_t, float>>& params_batch,
    std::string description) {
    if (params_batch.empty()) {
        return false;
    }
    return execute(
        std::move(description),
        [track_id, slot_index, params_batch](ProjectModel& proj) {
            std::optional<DeviceInstanceModel>* slot_ptr = nullptr;
            if (track_id == 0) {
                if (slot_index >= 0 && std::cmp_less(slot_index, MasterModel::kMaxInserts)) {
                    slot_ptr = &proj.master.inserts[static_cast<std::size_t>(slot_index)];
                }
            } else if (TrackModel* trk = proj.find_track(track_id); trk != nullptr) {
                if (slot_index == -1) {
                    slot_ptr = &trk->instrument;
                } else if (slot_index >= 0 &&
                           std::cmp_less(slot_index, TrackModel::kMaxInserts)) {
                    slot_ptr = &trk->inserts[static_cast<std::size_t>(slot_index)];
                }
            }
            if (slot_ptr == nullptr || !slot_ptr->has_value()) {
                return false;
            }
            auto& params = (*slot_ptr)->params;
            for (const auto& [param_id, raw_val] : params_batch) {
                const float clamped = std::clamp(raw_val, 0.0F, 1.0F);
                bool found = false;
                for (auto& [id, val] : params) {
                    if (id == param_id) {
                        val = clamped;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    params.emplace_back(param_id, clamped);
                }
            }
            return true;
        },
        0);
}

bool CommandBus::set_transport_bpm(double bpm, bool coalesce) {
    // The BPM field edits the tempo at beat 0 (D-017)
    const double clamped = std::clamp(bpm, kMinTempoBpm, kMaxTempoBpm);
    const std::uint64_t key = coalesce ? make_coalesce_key(5, 0) : 0;
    return execute(
        "Set Tempo BPM",
        [clamped](ProjectModel& proj) {
            proj.transport.bpm = clamped;
            return true;
        },
        key);
}

std::vector<std::uint32_t> CommandBus::import_midi(const MidiImport& imported, bool replace_tempo) {
    std::vector<std::uint32_t> created;
    const bool ok = execute("Import MIDI File", [&](ProjectModel& proj) {
        created.clear();
        if (imported.tracks.empty()) {
            return false;
        }
        if (replace_tempo && imported.has_tempo) {
            TransportModel& t = proj.transport;
            t.bpm = std::clamp(imported.tempo.base_bpm, kMinTempoBpm, kMaxTempoBpm);
            t.tempo_points = imported.tempo.points;
            t.time_sig_num = imported.tempo.num;
            t.time_sig_den = imported.tempo.den;
            t.signature_points = imported.tempo.signatures;
            const TempoMap normalised = t.tempo_map();
            t.tempo_points = normalised.tempo_points();
            t.signature_points = normalised.signature_points();
        }
        const TempoMap map = proj.transport.tempo_map();
        static constexpr std::array<std::uint32_t, 8> kColors{0xE0A030FFU, 0x4EA378FFU, 0x3A7BD5FFU, 0x9A6FD0FFU,
                                                              0xE04A4AFFU, 0x2EC4C4FFU, 0xD46AB0FFU, 0xB0B0B0FFU};
        for (std::size_t i = 0; i < imported.tracks.size(); ++i) {
            const MidiImportTrack& src = imported.tracks[i];
            if (src.notes.empty()) {
                continue;
            }
            const std::string name = src.name.empty() ? "MIDI " + std::to_string(i + 1) : src.name;
            const std::uint32_t tid = append_track(proj, TrackCategory::Instrument, name,
                                                   kColors[created.size() % kColors.size()], "builtin.basic_synth");
            ClipModel clip;
            clip.clip_id = proj.next_clip_id++;
            clip.kind = ClipKind::Midi;
            clip.name = name;
            clip.start_beat = 0.0;
            double end = 0.0;
            for (const MidiNote& n : src.notes) {
                MidiNote m = n;
                m.note_id = proj.next_note_id++;
                end = std::max(end, m.start_beat + m.length_beats);
                clip.notes.push_back(m);
            }
            for (ControllerLane lane : src.controllers) {
                for (ControllerPoint& pt : lane.points) {
                    pt.point_id = proj.next_point_id++;
                }
                if (!lane.points.empty()) {
                    clip.controllers.push_back(std::move(lane));
                }
            }
            // whole bars, at least one
            const int last_bar = map.bar_at(end - 1e-9).bar;
            clip.length_beats = std::max(map.beat_of_bar(last_bar + 1), map.beat_of_bar(2));
            proj.find_track(tid)->clips.push_back(std::move(clip));
            created.push_back(tid);
        }
        return !created.empty();
    });
    return ok ? created : std::vector<std::uint32_t>{};
}

std::uint32_t CommandBus::add_midi_mapping(std::uint8_t cc, int channel, AutomationTargetKind kind,
                                           std::uint32_t track_id, int slot_index,
                                           std::uint32_t param_id) {
    std::uint32_t id = 0;
    const bool ok = execute("Learn MIDI Control", [&](ProjectModel& proj) {
        if (cc > 127 || channel < -1 || channel > 15) {
            return false;
        }
        if (track_id != 0 && proj.find_track(track_id) == nullptr) {
            return false;
        }
        MidiMappingModel m;
        m.cc = cc;
        m.channel = static_cast<std::int8_t>(channel);
        m.kind = kind;
        m.track_id = track_id;
        m.slot_index = slot_index;
        m.param_id = kind == AutomationTargetKind::DeviceParam ? param_id : 0U;
        // one mapping per parameter: the new controller replaces the old one
        std::erase_if(proj.midi_mappings, [&](const MidiMappingModel& e) { return e.same_target(m); });
        m.mapping_id = proj.next_mapping_id++;
        id = m.mapping_id;
        proj.midi_mappings.push_back(m);
        return true;
    });
    return ok ? id : 0;
}

bool CommandBus::remove_midi_mapping(std::uint32_t mapping_id) {
    return execute("Forget MIDI Mapping", [mapping_id](ProjectModel& proj) {
        return std::erase_if(proj.midi_mappings, [mapping_id](const MidiMappingModel& m) { return m.mapping_id == mapping_id; }) > 0;
    });
}

bool CommandBus::clear_midi_mappings() {
    return execute("Clear MIDI Mappings", [](ProjectModel& proj) {
        if (proj.midi_mappings.empty()) {
            return false;
        }
        proj.midi_mappings.clear();
        return true;
    });
}

bool CommandBus::set_tempo_point(double beat, double bpm, bool ramp) {
    const double clamped = std::clamp(bpm, kMinTempoBpm, kMaxTempoBpm);
    return execute("Set Tempo Point", [=](ProjectModel& proj) {
        if (!(beat >= 0.0)) {
            return false;
        }
        if (beat < 1e-6) { // beat 0 is the base tempo
            if (proj.transport.bpm == clamped) {
                return false;
            }
            proj.transport.bpm = clamped;
            return true;
        }
        auto& pts = proj.transport.tempo_points;
        auto it = std::ranges::find_if(pts, [beat](const TempoPoint& p) { return std::fabs(p.beat - beat) < 1e-6; });
        if (it != pts.end()) {
            if (it->bpm == clamped && it->ramp == ramp) {
                return false;
            }
            it->bpm = clamped;
            it->ramp = ramp;
        } else {
            pts.push_back({beat, clamped, ramp});
        }
        pts = proj.transport.tempo_map().tempo_points();
        return true;
    });
}

bool CommandBus::delete_tempo_point(double beat) {
    return execute("Delete Tempo Point", [beat](ProjectModel& proj) {
        auto& pts = proj.transport.tempo_points;
        const auto n = std::erase_if(pts, [beat](const TempoPoint& p) { return std::fabs(p.beat - beat) < 1e-6; });
        return n > 0;
    });
}

bool CommandBus::move_tempo_point(double from_beat, double to_beat, bool coalesce) {
    const std::uint64_t key = coalesce ? make_coalesce_key(8, 0) : 0;
    return execute(
        "Move Tempo Point",
        [=](ProjectModel& proj) {
            auto& pts = proj.transport.tempo_points;
            auto it = std::ranges::find_if(pts, [from_beat](const TempoPoint& p) { return std::fabs(p.beat - from_beat) < 1e-6; });
            if (it == pts.end() || !(to_beat > 0.0) ||
                std::ranges::any_of(pts, [&](const TempoPoint& p) { return &p != &*it && std::fabs(p.beat - to_beat) < 1e-6; })) {
                return false;
            }
            it->beat = to_beat;
            pts = proj.transport.tempo_map().tempo_points();
            return true;
        },
        key);
}

bool CommandBus::update_tempo_point(double from_beat, double to_beat, double bpm, bool coalesce) {
    const double clamped = std::clamp(bpm, kMinTempoBpm, kMaxTempoBpm);
    const std::uint64_t key = coalesce ? make_coalesce_key(9, 0) : 0;
    return execute(
        "Edit Tempo Point",
        [=](ProjectModel& proj) {
            if (from_beat < 1e-6) { // the base tempo cannot move
                if (proj.transport.bpm == clamped) {
                    return false;
                }
                proj.transport.bpm = clamped;
                return true;
            }
            auto& pts = proj.transport.tempo_points;
            auto it = std::ranges::find_if(pts, [from_beat](const TempoPoint& p) { return std::fabs(p.beat - from_beat) < 1e-6; });
            if (it == pts.end() || !(to_beat > 0.0) ||
                std::ranges::any_of(pts, [&](const TempoPoint& p) { return &p != &*it && std::fabs(p.beat - to_beat) < 1e-6; })) {
                return false;
            }
            if (it->beat == to_beat && it->bpm == clamped) {
                return false;
            }
            it->beat = to_beat;
            it->bpm = clamped;
            pts = proj.transport.tempo_map().tempo_points();
            return true;
        },
        key);
}

bool CommandBus::set_signature_point(double beat, std::uint8_t num, std::uint8_t den) {
    static constexpr std::array<std::uint8_t, 6> kDens{1, 2, 4, 8, 16, 32};
    if (num < 1 || num > 32 || std::ranges::find(kDens, den) == kDens.end()) {
        return false;
    }
    return execute("Set Time Signature", [=](ProjectModel& proj) {
        if (!(beat >= 0.0)) {
            return false;
        }
        TransportModel& t = proj.transport;
        if (beat < 1e-6) {
            if (t.time_sig_num == num && t.time_sig_den == den) {
                return false;
            }
            t.time_sig_num = num;
            t.time_sig_den = den;
        } else {
            // snap to the start of the bar that contains `beat` under the signatures before it
            const TempoMap before(t.bpm, {}, t.time_sig_num, t.time_sig_den,
                                  [&] {
                                      std::vector<SignaturePoint> prev;
                                      for (const SignaturePoint& s : t.signature_points) {
                                          if (s.beat < beat - 1e-6) {
                                              prev.push_back(s);
                                          }
                                      }
                                      return prev;
                                  }());
            const double start = before.bar_start_at(beat);
            if (start < 1e-6) {
                return false; // inside bar 1: use beat 0
            }
            auto& sigs = t.signature_points;
            auto it = std::ranges::find_if(sigs, [start](const SignaturePoint& s) { return std::fabs(s.beat - start) < 1e-6; });
            if (it != sigs.end()) {
                if (it->num == num && it->den == den) {
                    return false;
                }
                it->num = num;
                it->den = den;
            } else {
                sigs.push_back({start, num, den});
            }
        }
        t.signature_points = t.tempo_map().signature_points();
        return true;
    });
}

bool CommandBus::delete_signature_point(double beat) {
    return execute("Delete Time Signature", [beat](ProjectModel& proj) {
        auto& sigs = proj.transport.signature_points;
        const auto n = std::erase_if(sigs, [beat](const SignaturePoint& s) { return std::fabs(s.beat - beat) < 1e-6; });
        if (n > 0) {
            sigs = proj.transport.tempo_map().signature_points();
        }
        return n > 0;
    });
}

bool CommandBus::set_transport_loop(bool enabled, double start_beats, double end_beats,
                                    bool coalesce) {
    const double s = std::max(0.0, start_beats);
    const double e = std::max(s + 0.25, end_beats);
    const std::uint64_t key = coalesce ? make_coalesce_key(6, 0) : 0;
    return execute(
        "Set Loop Region",
        [=](ProjectModel& proj) {
            proj.transport.loop_enabled = enabled;
            proj.transport.loop_start_beats = s;
            proj.transport.loop_end_beats = e;
            return true;
        },
        key);
}

std::uint32_t CommandBus::add_marker(double beat, std::string name, std::uint32_t color_rgba) {
    std::uint32_t created = 0;
    const bool ok = execute("Add Marker '" + name + "'", [&](ProjectModel& proj) {
        MarkerModel m;
        m.marker_id = proj.next_marker_id++;
        m.beat = std::max(0.0, beat);
        m.name = name.empty() ? "Marker " + std::to_string(m.marker_id) : name;
        m.color_rgba = color_rgba;
        created = m.marker_id;
        proj.markers.push_back(std::move(m));
        std::ranges::stable_sort(proj.markers, {}, &MarkerModel::beat);
        return true;
    });
    return ok ? created : 0;
}

bool CommandBus::update_marker(std::uint32_t marker_id, double beat, std::string name,
                               std::uint32_t color_rgba, bool coalesce) {
    const std::uint64_t key = coalesce ? make_coalesce_key(11, marker_id) : 0;
    return execute(
        "Edit Marker",
        [&](ProjectModel& proj) {
            MarkerModel* m = proj.find_marker(marker_id);
            if (m == nullptr) {
                return false;
            }
            m->beat = std::max(0.0, beat);
            if (!name.empty()) {
                m->name = name;
            }
            m->color_rgba = color_rgba;
            std::ranges::stable_sort(proj.markers, {}, &MarkerModel::beat);
            return true;
        },
        key);
}

bool CommandBus::delete_marker(std::uint32_t marker_id) {
    return execute("Delete Marker", [marker_id](ProjectModel& proj) {
        return std::erase_if(proj.markers, [marker_id](const MarkerModel& m) {
                   return m.marker_id == marker_id;
               }) > 0;
    });
}

bool CommandBus::set_video(VideoModel video, bool coalesce) {
    if (video.path.empty()) {
        return false;
    }
    video.start_beat = std::isfinite(video.start_beat) ? std::max(0.0, video.start_beat) : 0.0;
    video.offset_seconds = std::isfinite(video.offset_seconds) ? std::max(0.0, video.offset_seconds) : 0.0;
    video.opacity = std::isfinite(video.opacity) ? std::clamp(video.opacity, 0.0F, 1.0F) : 1.0F;
    const std::uint64_t key = coalesce ? make_coalesce_key(31, 1) : 0;
    const bool replacing = model().video.has_value() && model().video->path != video.path;
    return execute(
        model().video.has_value() && !replacing ? "Edit Video" : "Load Video",
        [&](ProjectModel& proj) {
            if (proj.video == video) {
                return false;
            }
            proj.video = video;
            return true;
        },
        key);
}

bool CommandBus::clear_video() {
    return execute("Remove Video", [](ProjectModel& proj) {
        if (!proj.video.has_value()) {
            return false;
        }
        proj.video.reset();
        return true;
    });
}

bool CommandBus::set_lyrics_text(std::string_view text, double start_beat, double line_beats) {
    const std::vector<std::string> new_text = split_lyrics_text(text);
    return execute(model().lyrics.empty() ? "Paste Lyrics" : "Edit Lyrics", [&](ProjectModel& proj) {
        std::uint32_t next = proj.next_lyric_id;
        std::vector<LyricLineModel> lines = retext_lyrics(proj.lyrics, new_text, start_beat, line_beats, next);
        if (lines == proj.lyrics) {
            return false;
        }
        proj.lyrics = std::move(lines);
        proj.next_lyric_id = next;
        return true;
    });
}

std::uint32_t CommandBus::add_lyric_line(double start_beat, double length_beats, std::string text) {
    std::vector<std::string> parts = split_lyrics_text(text);
    if (parts.empty()) {
        return 0;
    }
    std::uint32_t created = 0;
    const bool ok = execute("Add Lyric Line", [&](ProjectModel& proj) {
        LyricLineModel l;
        l.line_id = proj.next_lyric_id++;
        l.start_beat = start_beat;
        l.length_beats = length_beats;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            l.text += (i > 0 ? " " : "") + parts[i];
        }
        created = l.line_id;
        proj.lyrics.push_back(std::move(l));
        sanitize_lyrics(proj.lyrics);
        return true;
    });
    return ok ? created : 0;
}

bool CommandBus::update_lyric_line(std::uint32_t line_id, double start_beat, double length_beats, std::string text,
                                   bool coalesce) {
    const std::uint64_t key = coalesce ? make_coalesce_key(47, line_id) : 0;
    std::string clean;
    for (const std::string& part : split_lyrics_text(text)) {
        clean += (clean.empty() ? "" : " ") + part;
    }
    return execute(
        "Edit Lyric Line",
        [&](ProjectModel& proj) {
            LyricLineModel* l = proj.find_lyric_line(line_id);
            if (l == nullptr) {
                return false;
            }
            LyricLineModel next = *l;
            next.start_beat = start_beat;
            next.length_beats = length_beats;
            if (!clean.empty()) {
                next.text = clean;
            }
            std::vector<LyricLineModel> one{next};
            sanitize_lyrics(one);
            if (one.front() == *l) {
                return false;
            }
            *l = one.front();
            sanitize_lyrics(proj.lyrics);
            return true;
        },
        key);
}

bool CommandBus::tap_lyric_line(std::uint32_t line_id, double beat, std::uint32_t end_line_id) {
    if (!std::isfinite(beat)) {
        return false;
    }
    beat = std::max(0.0, beat);
    return execute("Sync Lyric Line", [&](ProjectModel& proj) {
        const auto it = std::ranges::find(proj.lyrics, line_id, &LyricLineModel::line_id);
        if (it == proj.lyrics.end()) {
            return false;
        }
        if (LyricLineModel* prev = proj.find_lyric_line(end_line_id);
            prev != nullptr && prev->line_id != line_id && prev->start_beat < beat) {
            prev->length_beats = beat - prev->start_beat;
        }
        it->start_beat = beat; // keeps its length until the next tap ends it
        sanitize_lyrics(proj.lyrics);
        return true;
    });
}

bool CommandBus::delete_lyric_line(std::uint32_t line_id) {
    return execute("Delete Lyric Line", [line_id](ProjectModel& proj) {
        return std::erase_if(proj.lyrics, [line_id](const LyricLineModel& l) { return l.line_id == line_id; }) > 0;
    });
}

bool CommandBus::clear_lyrics() {
    return execute("Remove Lyrics", [](ProjectModel& proj) {
        if (proj.lyrics.empty()) {
            return false;
        }
        proj.lyrics.clear();
        return true;
    });
}

std::uint32_t CommandBus::create_midi_clip(std::uint32_t track_id, std::string name,
                                           double start_beat, double length_beats,
                                           std::vector<MidiNote> initial_notes,
                                           std::vector<ControllerLane> initial_controllers) {
    std::uint32_t created_id = 0;
    const bool ok = execute("Create MIDI Clip", [&](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || trk->kind != TrackCategory::Instrument) {
            return false;
        }
        ClipModel clip;
        clip.clip_id = proj.next_clip_id++;
        clip.kind = ClipKind::Midi;
        clip.name = std::move(name);
        clip.start_beat = std::max(0.0, start_beat);
        clip.length_beats = std::max(0.25, length_beats);
        for (MidiNote note : initial_notes) {
            if (note.note_id == 0) {
                note.note_id = proj.next_note_id++;
            } else {
                proj.next_note_id = std::max(proj.next_note_id, note.note_id + 1); // keep ids unique
            }
            clip.notes.push_back(note);
        }
        for (ControllerLane lane : initial_controllers) { // M26: controllers recorded with the take
            if (lane.points.empty()) {
                continue;
            }
            if (lane.kind != ControllerKind::CC) {
                lane.number = 0;
            }
            for (ControllerPoint& pt : lane.points) {
                pt.point_id = proj.next_point_id++;
                pt.value = std::clamp(pt.value, 0.0F, 1.0F);
            }
            std::ranges::stable_sort(lane.points, {}, &ControllerPoint::beat);
            clip.controllers.push_back(std::move(lane));
        }
        created_id = clip.clip_id;
        trk->clips.push_back(std::move(clip));
        return true;
    });
    return ok ? created_id : 0;
}

std::uint32_t CommandBus::create_audio_clip(std::uint32_t track_id, std::string name,
                                            double start_beat, double length_beats,
                                            std::string audio_path,
                                            std::shared_ptr<const AudioClipBuffer> audio_buffer,
                                            double source_offset_beats, double playback_rate,
                                            bool preserve_pitch, SourceTempo source_tempo,
                                            bool follow_tempo) {
    std::uint32_t created_id = 0;
    const bool ok = execute("Create Audio Clip", [&](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || trk->kind != TrackCategory::Audio) {
            return false;
        }
        ClipModel clip;
        clip.clip_id = proj.next_clip_id++;
        clip.kind = ClipKind::Audio;
        clip.name = std::move(name);
        clip.start_beat = std::max(0.0, start_beat);
        clip.length_beats = std::max(0.25, length_beats);
        clip.audio_path = std::move(audio_path);
        clip.source_offset_beats = std::max(0.0, source_offset_beats);
        clip.playback_rate = playback_rate;
        clip.preserve_pitch = preserve_pitch;
        clip.source_tempo = std::move(source_tempo);
        clip.follow_tempo = follow_tempo && clip.source_tempo.known();
        prepare_clip_audio(clip, audio_buffer); // time-stretch rendering when needed (M16)
        created_id = clip.clip_id;
        trk->clips.push_back(std::move(clip));
        return true;
    });
    return ok ? created_id : 0;
}

CommandBus::HarmonyTracksResult CommandBus::create_harmony_tracks(std::uint32_t track_id, std::uint32_t clip_id,
                                                                  const std::vector<HarmonyTrackSpec>& specs,
                                                                  const std::string& group_name) {
    HarmonyTracksResult result;
    if (specs.empty() ||
        std::ranges::any_of(specs, [](const HarmonyTrackSpec& s) { return s.pitch_edit == nullptr; })) {
        return result;
    }
    const bool ok = execute(
        specs.size() == 1 ? "Create Harmony Track" : "Create Harmony Tracks", [&](ProjectModel& proj) {
            result = {};
            const TrackModel* found = proj.find_track(track_id);
            const ClipModel* found_clip = proj.find_clip(track_id, clip_id);
            if (found == nullptr || found_clip == nullptr || found_clip->kind != ClipKind::Audio ||
                found_clip->audio_buffer == nullptr) {
                return false;
            }
            // Copies: adding tracks moves the originals.
            const TrackModel source = *found;
            const ClipModel clip = *found_clip;
            std::uint32_t after = track_id;
            // New tracks go right after the source, in order.
            const auto place = [&proj, &after](std::uint32_t id) {
                const auto by_id = [](std::uint32_t wanted) {
                    return [wanted](const TrackModel& t) { return t.track_id == wanted; };
                };
                const auto it = std::ranges::find_if(proj.tracks, by_id(id));
                TrackModel moved = std::move(*it);
                proj.tracks.erase(it);
                const auto anchor = std::ranges::find_if(proj.tracks, by_id(after));
                proj.tracks.insert(anchor + 1, std::move(moved));
                after = id;
            };
            std::uint32_t output = source.output_track_id;
            if (!group_name.empty()) {
                const std::uint32_t gid =
                    append_track(proj, TrackCategory::Group, group_name, source.color_rgba, "");
                proj.find_track(gid)->output_track_id = output;
                place(gid);
                result.group_track_id = gid;
                output = gid;
            }
            for (const HarmonyTrackSpec& spec : specs) {
                const std::uint32_t tid =
                    append_track(proj, TrackCategory::Audio, spec.track_name, spec.color_rgba, "");
                TrackModel* voice = proj.find_track(tid);
                voice->strip.gain_db = std::clamp(source.strip.gain_db + spec.gain_db, -60.0F, 6.0F);
                voice->strip.pan = std::clamp(spec.pan, -1.0F, 1.0F);
                voice->output_track_id = output;
                voice->sends = source.sends;
                voice->input = source.input;
                voice->input.monitor = false;
                ClipModel copy = clip;
                copy.clip_id = proj.next_clip_id++;
                copy.name = spec.clip_name;
                copy.pitch_edit = spec.pitch_edit;
                result.voices.push_back({tid, copy.clip_id});
                voice->clips.push_back(std::move(copy));
                place(tid);
            }
            return true;
        });
    if (!ok) {
        result = {};
    }
    return result;
}

CommandBus::VocoderTrackResult CommandBus::vocoder_notes_track(std::uint32_t track_id, std::uint32_t clip_id,
                                                               std::vector<MidiNote> notes,
                                                               const std::string& track_name,
                                                               const std::string& clip_name, bool mute_voice) {
    VocoderTrackResult result;
    const bool ok = execute("Send Notes to Vocoder", [&](ProjectModel& proj) {
        result = {};
        const TrackModel* source = proj.find_track(track_id);
        const ClipModel* voice_clip = proj.find_clip(track_id, clip_id);
        if (source == nullptr || voice_clip == nullptr || voice_clip->kind != ClipKind::Audio ||
            !source->is_source()) {
            return false;
        }
        const double start_beat = voice_clip->start_beat;
        const double length_beats = voice_clip->length_beats;
        const std::uint32_t color = source->color_rgba;
        for (MidiNote& n : notes) {
            n.note_id = proj.next_note_id++; // note ids are unique in the project
        }

        // An earlier vocoder track of this clip: same key track, same clip name.
        const auto keyed_vocoder = [track_id](const TrackModel& t) -> const DeviceInstanceModel* {
            for (const auto& ins : t.inserts) {
                if (ins.has_value() && ins->plugin_id == "baccan.vocoder" && ins->sidechain_track_id == track_id) {
                    return &*ins;
                }
            }
            return nullptr;
        };
        for (TrackModel& t : proj.tracks) {
            const DeviceInstanceModel* vocoder = keyed_vocoder(t);
            if (t.kind != TrackCategory::Instrument || vocoder == nullptr) {
                continue;
            }
            for (ClipModel& c : t.clips) {
                if (c.kind == ClipKind::Midi && c.name == clip_name) {
                    c.start_beat = start_beat;
                    c.length_beats = length_beats;
                    c.notes = std::move(notes);
                    result = {t.track_id, c.clip_id, vocoder->instance_id, false};
                    break;
                }
            }
            if (result.track_id != 0) {
                break;
            }
        }

        if (result.track_id == 0) {
            const std::uint32_t tid = append_track(proj, TrackCategory::Instrument, track_name, color, "");
            TrackModel* trk = proj.find_track(tid);
            DeviceInstanceModel vocoder{proj.next_instance_id++, "baccan.vocoder", {}, ""};
            vocoder.sidechain_track_id = track_id;
            trk->inserts[0] = vocoder;
            ClipModel clip;
            clip.clip_id = proj.next_clip_id++;
            clip.kind = ClipKind::Midi;
            clip.name = clip_name;
            clip.start_beat = start_beat;
            clip.length_beats = length_beats;
            clip.notes = std::move(notes);
            result = {tid, clip.clip_id, vocoder.instance_id, true};
            trk->clips.push_back(std::move(clip));
            // Right after the voice track.
            const auto it = std::ranges::find_if(proj.tracks, [tid](const TrackModel& t) { return t.track_id == tid; });
            TrackModel moved = std::move(*it);
            proj.tracks.erase(it);
            const auto anchor =
                std::ranges::find_if(proj.tracks, [track_id](const TrackModel& t) { return t.track_id == track_id; });
            proj.tracks.insert(anchor + 1, std::move(moved));
        }
        if (mute_voice) {
            proj.find_track(track_id)->strip.mute = true;
        }
        return true;
    });
    if (!ok) {
        result = {};
    }
    return result;
}

bool CommandBus::move_resize_clip(std::uint32_t track_id, std::uint32_t clip_id,
                                  double new_start_beat, double new_length_beats, bool coalesce) {
    const double s = std::max(0.0, new_start_beat);
    const double len = std::max(0.25, new_length_beats);
    const std::uint64_t key = coalesce ? make_coalesce_key(7, track_id, clip_id) : 0;
    return execute(
        "Move/Resize Clip",
        [=](ProjectModel& proj) {
            ClipModel* clip = proj.find_clip(track_id, clip_id);
            if (clip == nullptr) {
                return false;
            }
            clip->start_beat = s;
            clip->length_beats = len;
            return true;
        },
        key);
}

bool CommandBus::delete_clip(std::uint32_t track_id, std::uint32_t clip_id) {
    return execute("Delete Clip", [track_id, clip_id](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr) {
            return false;
        }
        const auto erased = std::erase_if(
            trk->clips, [clip_id](const ClipModel& c) { return c.clip_id == clip_id; });
        return erased > 0;
    });
}

bool CommandBus::move_clips(const std::vector<ClipRef>& clips, bool coalesce) {
    if (clips.empty()) {
        return false;
    }
    const std::uint64_t key = coalesce ? make_coalesce_key(10, 0, 0) : 0;
    return execute(
        clips.size() > 1 ? "Move Clips" : "Move Clip",
        [clips](ProjectModel& proj) {
            bool changed = false;
            for (const ClipRef& ref : clips) {
                if (ClipModel* c = proj.find_clip(ref.track_id, ref.clip_id); c != nullptr) {
                    c->start_beat = std::max(0.0, ref.start_beat);
                    changed = true;
                }
            }
            return changed;
        },
        key);
}

bool CommandBus::delete_clips(const std::vector<ClipRef>& clips) {
    if (clips.empty()) {
        return false;
    }
    return execute(clips.size() > 1 ? "Delete Clips" : "Delete Clip", [clips](ProjectModel& proj) {
        bool changed = false;
        for (const ClipRef& ref : clips) {
            if (TrackModel* trk = proj.find_track(ref.track_id); trk != nullptr) {
                const auto id = ref.clip_id;
                if (std::erase_if(trk->clips,
                                  [id](const ClipModel& c) { return c.clip_id == id; }) > 0) {
                    changed = true;
                }
            }
        }
        return changed;
    });
}

std::uint32_t CommandBus::add_midi_note(std::uint32_t track_id, std::uint32_t clip_id,
                                        std::uint8_t pitch, std::uint8_t velocity,
                                        double start_beat, double length_beats) {
    std::uint32_t created_id = 0;
    const bool ok = execute("Add MIDI Note", [&](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->kind != ClipKind::Midi) {
            return false;
        }
        MidiNote note;
        note.note_id = proj.next_note_id++;
        note.pitch = std::min<std::uint8_t>(pitch, 127);
        note.velocity = std::clamp<std::uint8_t>(velocity, 1, 127);
        note.start_beat = std::max(0.0, start_beat);
        note.length_beats = std::max(0.0625, length_beats);
        created_id = note.note_id;
        clip->notes.push_back(note);
        return true;
    });
    return ok ? created_id : 0;
}

bool CommandBus::update_midi_note(std::uint32_t track_id, std::uint32_t clip_id,
                                  std::uint32_t note_id, std::uint8_t pitch, std::uint8_t velocity,
                                  double start_beat, double length_beats, bool coalesce) {
    const std::uint64_t key = coalesce ? make_coalesce_key(8, clip_id, note_id) : 0;
    return execute(
        "Edit MIDI Note",
        [=](ProjectModel& proj) {
            ClipModel* clip = proj.find_clip(track_id, clip_id);
            if (clip == nullptr || clip->kind != ClipKind::Midi) {
                return false;
            }
            for (MidiNote& n : clip->notes) {
                if (n.note_id == note_id) {
                    n.pitch = std::min<std::uint8_t>(pitch, 127);
                    n.velocity = std::clamp<std::uint8_t>(velocity, 1, 127);
                    n.start_beat = std::max(0.0, start_beat);
                    n.length_beats = std::max(0.0625, length_beats);
                    return true;
                }
            }
            return false;
        },
        key);
}

namespace {

ControllerLane* find_controller_lane(ClipModel& clip, ControllerKind kind, std::uint8_t number) {
    for (ControllerLane& lane : clip.controllers) {
        if (lane.same_target(kind, number)) {
            return &lane;
        }
    }
    return nullptr;
}

} // namespace

bool CommandBus::set_controller_lane(std::uint32_t track_id, std::uint32_t clip_id,
                                     ControllerKind kind, std::uint8_t number,
                                     const std::vector<std::pair<double, float>>& points) {
    return execute("Set Controller Curve", [&](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->kind != ClipKind::Midi) {
            return false;
        }
        const std::uint8_t num = kind != ControllerKind::CC ? 0 : std::min<std::uint8_t>(number, 127);
        ControllerLane* lane = find_controller_lane(*clip, kind, num);
        if (points.empty()) {
            if (lane == nullptr) {
                return false;
            }
            std::erase_if(clip->controllers, [&](const ControllerLane& l) { return l.same_target(kind, num); });
            return true;
        }
        if (lane == nullptr) {
            clip->controllers.push_back({kind, num, {}});
            lane = &clip->controllers.back();
        }
        lane->points.clear();
        for (const auto& [beat, value] : points) {
            lane->points.push_back({proj.next_point_id++, std::max(0.0, beat), std::clamp(value, 0.0F, 1.0F)});
        }
        std::ranges::stable_sort(lane->points, {}, &ControllerPoint::beat);
        return true;
    });
}

std::uint32_t CommandBus::add_controller_point(std::uint32_t track_id, std::uint32_t clip_id,
                                               ControllerKind kind, std::uint8_t number, double beat,
                                               float value, bool coalesce) {
    std::uint32_t id = 0;
    const std::uint64_t key = coalesce ? make_coalesce_key(10, clip_id, (static_cast<std::uint32_t>(kind) << 8U) | number) : 0;
    const bool ok = execute(
        "Add Controller Point",
        [&](ProjectModel& proj) {
            ClipModel* clip = proj.find_clip(track_id, clip_id);
            if (clip == nullptr || clip->kind != ClipKind::Midi) {
                return false;
            }
            const std::uint8_t num = kind != ControllerKind::CC ? 0 : std::min<std::uint8_t>(number, 127);
            ControllerLane* lane = find_controller_lane(*clip, kind, num);
            if (lane == nullptr) {
                clip->controllers.push_back({kind, num, {}});
                lane = &clip->controllers.back();
            }
            const double b = std::max(0.0, beat);
            const float v = std::clamp(value, 0.0F, 1.0F);
            for (ControllerPoint& p : lane->points) {
                if (std::fabs(p.beat - b) < 1.0 / 64.0) {
                    p.value = v;
                    id = p.point_id;
                    return true;
                }
            }
            lane->points.push_back({proj.next_point_id++, b, v});
            id = lane->points.back().point_id;
            std::ranges::stable_sort(lane->points, {}, &ControllerPoint::beat);
            return true;
        },
        key);
    return ok ? id : 0;
}

bool CommandBus::move_controller_point(std::uint32_t track_id, std::uint32_t clip_id,
                                       ControllerKind kind, std::uint8_t number,
                                       std::uint32_t point_id, double beat, float value, bool coalesce) {
    const std::uint64_t key = coalesce ? make_coalesce_key(11, clip_id, point_id) : 0;
    return execute(
        "Move Controller Point",
        [=](ProjectModel& proj) {
            ClipModel* clip = proj.find_clip(track_id, clip_id);
            if (clip == nullptr || clip->kind != ClipKind::Midi) {
                return false;
            }
            ControllerLane* lane = find_controller_lane(*clip, kind, number);
            if (lane == nullptr) {
                return false;
            }
            for (ControllerPoint& p : lane->points) {
                if (p.point_id == point_id) {
                    p.beat = std::max(0.0, beat);
                    p.value = std::clamp(value, 0.0F, 1.0F);
                    std::ranges::stable_sort(lane->points, {}, &ControllerPoint::beat);
                    return true;
                }
            }
            return false;
        },
        key);
}

bool CommandBus::delete_controller_point(std::uint32_t track_id, std::uint32_t clip_id,
                                         ControllerKind kind, std::uint8_t number,
                                         std::uint32_t point_id) {
    return execute("Delete Controller Point", [=](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->kind != ClipKind::Midi) {
            return false;
        }
        ControllerLane* lane = find_controller_lane(*clip, kind, number);
        if (lane == nullptr) {
            return false;
        }
        const auto n = std::erase_if(lane->points, [point_id](const ControllerPoint& p) { return p.point_id == point_id; });
        if (n > 0 && lane->points.empty()) {
            std::erase_if(clip->controllers, [&](const ControllerLane& l) { return l.same_target(kind, number); });
        }
        return n > 0;
    });
}

bool CommandBus::delete_midi_note(std::uint32_t track_id, std::uint32_t clip_id,
                                  std::uint32_t note_id) {
    return execute("Delete MIDI Note", [=](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->kind != ClipKind::Midi) {
            return false;
        }
        const auto erased = std::erase_if(
            clip->notes, [note_id](const MidiNote& n) { return n.note_id == note_id; });
        return erased > 0;
    });
}

std::vector<std::uint32_t> CommandBus::add_midi_notes(std::uint32_t track_id,
                                                      std::uint32_t clip_id,
                                                      const std::vector<MidiNote>& notes,
                                                      std::string description) {
    std::vector<std::uint32_t> created;
    if (notes.empty()) {
        return created;
    }
    const bool ok = execute(std::move(description), [&](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->kind != ClipKind::Midi) {
            return false;
        }
        created.clear();
        for (const MidiNote& src : notes) {
            MidiNote note = src;
            note.note_id = proj.next_note_id++;
            note.pitch = std::min<std::uint8_t>(note.pitch, 127);
            note.velocity = std::clamp<std::uint8_t>(note.velocity, 1, 127);
            note.start_beat = std::max(0.0, note.start_beat);
            note.length_beats = std::max(0.0625, note.length_beats);
            note.bend_start = std::clamp(note.bend_start, -kMaxGlideSemitones, kMaxGlideSemitones);
            note.bend_end = std::clamp(note.bend_end, -kMaxGlideSemitones, kMaxGlideSemitones);
            created.push_back(note.note_id);
            clip->notes.push_back(note);
        }
        return true;
    });
    if (!ok) {
        created.clear();
    }
    return created;
}

bool CommandBus::update_midi_notes(std::uint32_t track_id, std::uint32_t clip_id,
                                   const std::vector<MidiNote>& notes, bool coalesce,
                                   std::string description) {
    if (notes.empty()) {
        return false;
    }
    const std::uint64_t key = coalesce ? make_coalesce_key(9, clip_id, 0) : 0;
    return execute(
        std::move(description),
        [notes, track_id, clip_id](ProjectModel& proj) {
            ClipModel* clip = proj.find_clip(track_id, clip_id);
            if (clip == nullptr || clip->kind != ClipKind::Midi) {
                return false;
            }
            bool changed = false;
            for (MidiNote& n : clip->notes) {
                for (const MidiNote& upd : notes) {
                    if (upd.note_id == n.note_id) {
                        n.pitch = std::min<std::uint8_t>(upd.pitch, 127);
                        n.velocity = std::clamp<std::uint8_t>(upd.velocity, 1, 127);
                        n.start_beat = std::max(0.0, upd.start_beat);
                        n.length_beats = std::max(0.0625, upd.length_beats);
                        n.bend_start = std::clamp(upd.bend_start, -kMaxGlideSemitones, kMaxGlideSemitones);
                        n.bend_end = std::clamp(upd.bend_end, -kMaxGlideSemitones, kMaxGlideSemitones);
                        changed = true;
                        break;
                    }
                }
            }
            return changed;
        },
        key);
}

bool CommandBus::delete_midi_notes(std::uint32_t track_id, std::uint32_t clip_id,
                                   const std::vector<std::uint32_t>& note_ids) {
    if (note_ids.empty()) {
        return false;
    }
    return execute("Delete MIDI Notes", [note_ids, track_id, clip_id](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->kind != ClipKind::Midi) {
            return false;
        }
        const auto erased = std::erase_if(clip->notes, [&note_ids](const MidiNote& n) {
            return std::ranges::find(note_ids, n.note_id) != note_ids.end();
        });
        return erased > 0;
    });
}

std::uint32_t CommandBus::create_automation_lane(std::uint32_t track_id,
                                                 AutomationTargetKind target_kind, int slot_index,
                                                 std::uint32_t param_id) {
    std::uint32_t result_id = 0;
    const bool ok = execute("Create Automation Lane", [&](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr) {
            return false;
        }
        for (AutomationLane& existing : trk->automation_lanes) {
            if (existing.target_kind == target_kind && existing.slot_index == slot_index &&
                existing.param_id == param_id) {
                existing.enabled = true;
                existing.expanded = true;
                result_id = existing.lane_id;
                return true;
            }
        }
        AutomationLane lane;
        lane.lane_id = proj.next_lane_id++;
        lane.target_kind = target_kind;
        lane.slot_index = slot_index;
        lane.param_id = param_id;
        lane.enabled = true;
        lane.expanded = true;
        result_id = lane.lane_id;
        trk->automation_lanes.push_back(std::move(lane));
        return true;
    });
    return ok ? result_id : 0;
}

bool CommandBus::remove_automation_lane(std::uint32_t track_id, std::uint32_t lane_id) {
    return execute("Remove Automation Lane", [track_id, lane_id](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr) {
            return false;
        }
        const auto erased = std::erase_if(
            trk->automation_lanes, [lane_id](const AutomationLane& l) { return l.lane_id == lane_id; });
        return erased > 0;
    });
}

std::size_t CommandBus::remove_all_automation(std::uint32_t track_id) {
    std::size_t removed = 0;
    const bool ok = execute("Delete All Automation", [track_id, &removed](ProjectModel& proj) {
        for (TrackModel& trk : proj.tracks) {
            if (track_id == 0 || trk.track_id == track_id) {
                removed += trk.automation_lanes.size();
                trk.automation_lanes.clear();
            }
        }
        return removed > 0;
    });
    return ok ? removed : 0;
}

bool CommandBus::set_automation_lane_enabled(std::uint32_t track_id, std::uint32_t lane_id,
                                             bool enabled) {
    return execute("Toggle Automation Lane", [track_id, lane_id, enabled](ProjectModel& proj) {
        AutomationLane* lane = proj.find_automation_lane(track_id, lane_id);
        if (lane == nullptr) {
            return false;
        }
        lane->enabled = enabled;
        return true;
    });
}

std::uint32_t CommandBus::add_automation_point(std::uint32_t track_id, std::uint32_t lane_id,
                                               double beat, float normalized_value) {
    std::uint32_t created_id = 0;
    const double clamped_beat = std::max(0.0, beat);
    const float clamped_val = std::clamp(normalized_value, 0.0F, 1.0F);
    const bool ok = execute("Add Automation Point", [&](ProjectModel& proj) {
        AutomationLane* lane = proj.find_automation_lane(track_id, lane_id);
        if (lane == nullptr) {
            return false;
        }
        AutomationPoint pt;
        pt.point_id = proj.next_point_id++;
        pt.beat = clamped_beat;
        pt.value = clamped_val;
        created_id = pt.point_id;
        lane->points.push_back(pt);
        std::ranges::sort(lane->points, [](const AutomationPoint& a, const AutomationPoint& b) {
            return a.beat < b.beat;
        });
        return true;
    });
    return ok ? created_id : 0;
}

bool CommandBus::move_automation_point(std::uint32_t track_id, std::uint32_t lane_id,
                                       std::uint32_t point_id, double new_beat, float new_value,
                                       bool coalesce) {
    const double clamped_beat = std::max(0.0, new_beat);
    const float clamped_val = std::clamp(new_value, 0.0F, 1.0F);
    const std::uint64_t key = coalesce ? make_coalesce_key(9, lane_id, point_id) : 0;
    return execute(
        "Move Automation Point",
        [=](ProjectModel& proj) {
            AutomationLane* lane = proj.find_automation_lane(track_id, lane_id);
            if (lane == nullptr) {
                return false;
            }
            for (AutomationPoint& pt : lane->points) {
                if (pt.point_id == point_id) {
                    pt.beat = clamped_beat;
                    pt.value = clamped_val;
                    std::ranges::sort(lane->points,
                                      [](const AutomationPoint& a, const AutomationPoint& b) {
                                          return a.beat < b.beat;
                                      });
                    return true;
                }
            }
            return false;
        },
        key);
}

bool CommandBus::delete_automation_point(std::uint32_t track_id, std::uint32_t lane_id,
                                         std::uint32_t point_id) {
    return execute("Delete Automation Point", [=](ProjectModel& proj) {
        AutomationLane* lane = proj.find_automation_lane(track_id, lane_id);
        if (lane == nullptr) {
            return false;
        }
        const auto erased = std::erase_if(
            lane->points, [point_id](const AutomationPoint& p) { return p.point_id == point_id; });
        return erased > 0;
    });
}

std::uint32_t CommandBus::set_automation_lane_points(
    std::uint32_t track_id, AutomationTargetKind target_kind, int slot_index,
    std::uint32_t param_id, const std::vector<std::pair<double, float>>& points, bool enabled) {
    std::uint32_t result_id = 0;
    const bool ok = execute("Set Automation Curve", [&](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr) {
            return false;
        }
        AutomationLane* lane_ptr = nullptr;
        for (AutomationLane& existing : trk->automation_lanes) {
            if (existing.target_kind == target_kind && existing.slot_index == slot_index &&
                existing.param_id == param_id) {
                lane_ptr = &existing;
                break;
            }
        }
        if (lane_ptr == nullptr) {
            AutomationLane lane;
            lane.lane_id = proj.next_lane_id++;
            lane.target_kind = target_kind;
            lane.slot_index = slot_index;
            lane.param_id = param_id;
            lane.expanded = true;
            trk->automation_lanes.push_back(std::move(lane));
            lane_ptr = &trk->automation_lanes.back();
        }
        lane_ptr->enabled = enabled;
        lane_ptr->points.clear();
        lane_ptr->points.reserve(points.size());
        for (const auto& [beat, val] : points) {
            AutomationPoint pt;
            pt.point_id = proj.next_point_id++;
            pt.beat = std::max(0.0, beat);
            pt.value = std::clamp(val, 0.0F, 1.0F);
            lane_ptr->points.push_back(pt);
        }
        std::ranges::sort(lane_ptr->points, [](const AutomationPoint& a, const AutomationPoint& b) {
            return a.beat < b.beat;
        });
        result_id = lane_ptr->lane_id;
        return true;
    });
    return ok ? result_id : 0;
}

} // namespace baccan::core

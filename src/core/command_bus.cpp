#include "core/command_bus.hpp"

#include "core/audio_stretch.hpp"

#include <algorithm>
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

} // namespace

CommandBus::CommandBus(ProjectModel initial_model)
    : model_(std::move(initial_model)) {
}

void CommandBus::reset_model(ProjectModel new_model) {
    model_ = std::move(new_model);
    undo_stack_.clear();
    redo_stack_.clear();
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

bool CommandBus::execute(std::string description, const ProjectMutation& mutate,
                         std::uint64_t coalesce_key) {
    if (!mutate) {
        return false;
    }
    ProjectModel candidate = model_;
    if (!mutate(candidate)) {
        return false;
    }

    if (coalesce_key != 0 && coalesce_key == last_coalesce_key_ && !undo_stack_.empty() &&
        undo_stack_.back().coalesce_key == coalesce_key) {
        model_ = candidate;
        undo_stack_.back().after = std::move(candidate);
        undo_stack_.back().description = std::move(description);
        redo_stack_.clear();
        notify_listener();
        return true;
    }

    UndoEntry entry;
    entry.description = std::move(description);
    entry.coalesce_key = coalesce_key;
    entry.before = std::move(model_);
    model_ = candidate;
    entry.after = std::move(candidate);

    if (undo_stack_.size() >= kMaxUndoHistory) {
        undo_stack_.erase(undo_stack_.begin());
    }
    undo_stack_.push_back(std::move(entry));
    redo_stack_.clear();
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

bool CommandBus::undo() {
    if (undo_stack_.empty()) {
        return false;
    }
    UndoEntry entry = std::move(undo_stack_.back());
    undo_stack_.pop_back();
    model_ = entry.before;
    redo_stack_.push_back(std::move(entry));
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
    last_coalesce_key_ = 0;
    notify_listener();
    return true;
}

// -------------------------------------------------------------------------------------------------
// Typed Commands
// -------------------------------------------------------------------------------------------------

std::uint32_t CommandBus::create_track(TrackCategory kind, std::string name,
                                       std::uint32_t color_rgba,
                                       std::string_view default_instrument_id) {
    std::uint32_t created_id = 0;
    const std::string inst_id{default_instrument_id};
    const bool ok = execute("Create Track '" + name + "'", [&](ProjectModel& proj) {
        TrackModel trk;
        trk.track_id = proj.next_track_id++;
        trk.kind = kind;
        trk.name = name;
        trk.color_rgba = color_rgba;
        if (kind == TrackCategory::Instrument && !inst_id.empty()) {
            trk.instrument = DeviceInstanceModel{proj.next_instance_id++, inst_id,
                                                 default_params_for_builtin(inst_id, false), ""};
        }
        // Wire default disabled sends to existing Aux tracks on new Source tracks.
        if (kind != TrackCategory::Aux) {
            for (const TrackModel& existing : proj.tracks) {
                if (existing.kind == TrackCategory::Aux) {
                    trk.sends.push_back(SendModel{existing.track_id, false, -6.0F, false});
                }
            }
        } else {
            // Append a send slot targeting this new Aux track on all existing Source tracks.
            for (TrackModel& existing : proj.tracks) {
                if (existing.kind != TrackCategory::Aux) {
                    existing.sends.push_back(SendModel{trk.track_id, false, -6.0F, false});
                }
            }
        }
        created_id = trk.track_id;
        if (kind != TrackCategory::Aux) {
            const auto first_aux = std::ranges::find_if(
                proj.tracks, [](const TrackModel& t) { return t.kind == TrackCategory::Aux; });
            proj.tracks.insert(first_aux, std::move(trk));
        } else {
            proj.tracks.push_back(std::move(trk));
        }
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
        proj.tracks.erase(it);
        for (TrackModel& t : proj.tracks) {
            std::erase_if(t.sends,
                          [track_id](const SendModel& s) { return s.aux_track_id == track_id; });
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

bool CommandBus::set_strip_gain_db(std::uint32_t track_id, float gain_db, bool coalesce) {
    const float clamped = std::clamp(gain_db, -60.0F, 6.0F);
    const std::uint64_t key = coalesce ? make_coalesce_key(1, track_id) : 0;
    return execute(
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
}

bool CommandBus::set_strip_pan(std::uint32_t track_id, float pan, bool coalesce) {
    const float clamped = std::clamp(pan, -1.0F, 1.0F);
    const std::uint64_t key = coalesce ? make_coalesce_key(2, track_id) : 0;
    return execute(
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
        if (trk == nullptr || trk->kind != TrackCategory::Audio) {
            return false;
        }
        trk->armed = armed;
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
    return execute(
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

    return execute(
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
    const double clamped = std::clamp(bpm, 20.0, 999.0);
    const std::uint64_t key = coalesce ? make_coalesce_key(5, 0) : 0;
    return execute(
        "Set Tempo BPM",
        [clamped](ProjectModel& proj) {
            proj.transport.bpm = clamped;
            return true;
        },
        key);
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

std::uint32_t CommandBus::create_midi_clip(std::uint32_t track_id, std::string name,
                                           double start_beat, double length_beats,
                                           std::vector<MidiNote> initial_notes) {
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
            }
            clip.notes.push_back(note);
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
                                            bool preserve_pitch) {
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
        prepare_clip_audio(clip, audio_buffer); // time-stretch rendering when needed (M16)
        created_id = clip.clip_id;
        trk->clips.push_back(std::move(clip));
        return true;
    });
    return ok ? created_id : 0;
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

// M22: clip and track editing commands of the CommandBus.
#include "core/command_bus.hpp"

#include "core/audio_stretch.hpp"
#include "core/pitch_edit.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

namespace baccan::core {

namespace {

constexpr double kMinClipBeats = 0.25;
constexpr double kMinCutMargin = 0.0625;

std::uint64_t key_for(std::uint8_t tag, std::uint32_t a, std::uint32_t b = 0) noexcept {
    return (static_cast<std::uint64_t>(tag) << 56U) | (static_cast<std::uint64_t>(a) << 24U) |
           static_cast<std::uint64_t>(b & 0xFFFFFFU);
}

double source_rate(const ClipModel& clip) noexcept {
    return std::clamp(clip.playback_rate, 0.05, 20.0);
}

/// Gives every note of `clip` a fresh id (notes copied into another clip).
void renumber_notes(ClipModel& clip, ProjectModel& proj) {
    for (MidiNote& n : clip.notes) {
        n.note_id = proj.next_note_id++;
    }
}

bool kind_fits(ClipKind kind, TrackCategory track) {
    return (kind == ClipKind::Midi && track == TrackCategory::Instrument) ||
           (kind == ClipKind::Audio && track == TrackCategory::Audio);
}

/// True when `b` plays on exactly where `a` stops (same source and settings, touching on the
/// timeline and in the source file), so the two can be rejoined without any audible change.
bool audio_continues(const ClipModel& a, const ClipModel& b, const TempoMap& map) noexcept {
    if (a.kind != ClipKind::Audio || b.kind != ClipKind::Audio) {
        return false;
    }
    // Same file (clips loaded from disk hold separate buffer objects of the same file).
    if (a.audio_path != b.audio_path || (a.audio_path.empty() && a.audio_buffer != b.audio_buffer) ||
        a.preserve_pitch != b.preserve_pitch ||
        std::fabs(a.playback_rate - b.playback_rate) > 1e-9 || a.gain_db != b.gain_db) {
        return false;
    }
    const double a_end = a.start_beat + a.length_beats;
    if (clip_follows_tempo(a) || clip_follows_tempo(b)) { // D-022: offsets are beats of the source
        return clip_follows_tempo(a) == clip_follows_tempo(b) && a.source_tempo == b.source_tempo &&
               std::fabs(a_end - b.start_beat) < 1e-4 &&
               std::fabs(a.source_offset_beats + a.length_beats - b.source_offset_beats) < 1e-4;
    }
    // Real-time playback (D-017): the source advances with the timeline's seconds, measured in beats
    // at the base tempo.
    const double a_src_end =
        a.source_offset_beats + map.base_beats_between(a.start_beat, a_end) * source_rate(a);
    return std::fabs(a_end - b.start_beat) < 1e-4 && std::fabs(a_src_end - b.source_offset_beats) < 1e-4;
}

/// Splits every controller lane of `left` at `d` (clip-relative): the right clip gets the points from
/// the cut on (shifted) plus a point at 0 holding the value at the cut so the controller state
/// carries over; the left clip keeps the points before the cut plus one at the cut.
void split_controllers(ClipModel& left, ClipModel& right, double d, ProjectModel& proj) {
    right.controllers.clear();
    for (ControllerLane& lane : left.controllers) {
        const std::optional<float> at_cut = lane.value_at(d);
        ControllerLane r{lane.kind, lane.number, {}};
        std::vector<ControllerPoint> keep;
        for (const ControllerPoint& p : lane.points) {
            if (p.beat < d - 1e-9) {
                keep.push_back(p);
            } else {
                ControllerPoint moved = p;
                moved.point_id = proj.next_point_id++;
                moved.beat = p.beat - d;
                r.points.push_back(moved);
            }
        }
        if (at_cut.has_value()) {
            if (r.points.empty() || r.points.front().beat > 1e-9) {
                r.points.insert(r.points.begin(), {proj.next_point_id++, 0.0, *at_cut});
            }
            if (!keep.empty() && !lane.points.empty() && lane.points.back().beat >= d - 1e-9) {
                keep.push_back({proj.next_point_id++, d, *at_cut}); // the left clip ends on the cut value
            }
        }
        lane.points = std::move(keep);
        if (!r.points.empty()) {
            right.controllers.push_back(std::move(r));
        }
    }
    std::erase_if(left.controllers, [](const ControllerLane& l) { return l.points.empty(); });
}

/// Baccan Tune: the pitch edit of audio clips merged into one. Notes are anchored to the source
/// audio, so each clip keeps its own notes for the part it plays (see `tune::compose_edits`).
std::shared_ptr<const tune::PitchEdit> merged_pitch_edit(const std::vector<ClipModel>& clips,
                                                         const std::vector<std::size_t>& idx,
                                                         const TempoMap& map) {
    const std::shared_ptr<const tune::PitchEdit>& first = clips[idx.front()].pitch_edit;
    const bool shared = std::ranges::all_of(idx, [&](std::size_t i) { return clips[i].pitch_edit == first; });
    if (shared) {
        return first; // e.g. rejoining an untouched split
    }
    std::vector<tune::EditWindow> windows;
    for (const std::size_t i : idx) {
        const ClipTuneMap m = clip_tune_map(clips[i], map);
        windows.push_back({clips[i].pitch_edit.get(), m.window_start(), m.window_end()});
    }
    auto composed = tune::compose_edits(windows);
    return composed.has_value() ? std::make_shared<const tune::PitchEdit>(std::move(*composed)) : nullptr;
}

/// Merges the clips at `idx` (indices into `clips`, any order) into the leftmost one; the others
/// are removed. The caller has checked that the merge is allowed.
void merge_into_first(ProjectModel& proj, std::vector<ClipModel>& clips, std::vector<std::size_t> idx) {
    std::ranges::sort(idx, [&](std::size_t a, std::size_t b) {
        return clips[a].start_beat < clips[b].start_beat;
    });
    ClipModel merged = clips[idx.front()];
    double end = merged.start_beat + merged.length_beats;
    for (std::size_t k = 1; k < idx.size(); ++k) {
        end = std::max(end, clips[idx[k]].start_beat + clips[idx[k]].length_beats);
    }
    merged.length_beats = end - merged.start_beat;
    if (merged.kind == ClipKind::Midi) {
        for (std::size_t k = 1; k < idx.size(); ++k) {
            const ClipModel& c = clips[idx[k]];
            const double shift = c.start_beat - merged.start_beat;
            for (MidiNote n : c.notes) {
                n.note_id = proj.next_note_id++;
                n.start_beat += shift;
                merged.notes.push_back(n);
            }
            for (const ControllerLane& lane : c.controllers) { // controller curves join by lane
                ControllerLane* dst = nullptr;
                for (ControllerLane& m : merged.controllers) {
                    if (m.same_target(lane.kind, lane.number)) {
                        dst = &m;
                    }
                }
                if (dst == nullptr) {
                    merged.controllers.push_back({lane.kind, lane.number, {}});
                    dst = &merged.controllers.back();
                }
                for (ControllerPoint p : lane.points) {
                    p.point_id = proj.next_point_id++;
                    p.beat += shift;
                    dst->points.push_back(p);
                }
                std::ranges::stable_sort(dst->points, {}, &ControllerPoint::beat);
            }
        }
        std::ranges::stable_sort(merged.notes, [](const MidiNote& a, const MidiNote& b) {
            return a.start_beat < b.start_beat;
        });
        // Undo what a split does to a held note: a note that stops exactly at a clip boundary and
        // a same-pitch, same-velocity note that starts there are one note again.
        for (std::size_t k = 1; k < idx.size(); ++k) {
            const double boundary = clips[idx[k]].start_beat - merged.start_beat;
            for (std::size_t a = 0; a < merged.notes.size(); ++a) {
                MidiNote& head = merged.notes[a];
                if (head.start_beat >= boundary - 1e-9 ||
                    std::fabs(head.start_beat + head.length_beats - boundary) > 1e-6) {
                    continue;
                }
                for (std::size_t b = 0; b < merged.notes.size(); ++b) {
                    const MidiNote& tail = merged.notes[b];
                    if (b != a && tail.pitch == head.pitch && tail.velocity == head.velocity &&
                        std::fabs(tail.start_beat - boundary) < 1e-6) {
                        // Rejoin only when the glide runs on in a straight line across the cut.
                        const double total = tail.start_beat + tail.length_beats - head.start_beat;
                        const float joined_end = tail.bend_end;
                        const float expected = head.bend_start +
                                               static_cast<float>((joined_end - head.bend_start) *
                                                                  (head.length_beats / total));
                        if (std::fabs(expected - head.bend_end) > 1e-3F ||
                            std::fabs(tail.bend_start - head.bend_end) > 1e-3F) {
                            continue;
                        }
                        head.bend_end = joined_end;
                        head.length_beats = total;
                        merged.notes.erase(merged.notes.begin() + static_cast<std::ptrdiff_t>(b));
                        if (b < a) {
                            --a;
                        }
                        break;
                    }
                }
            }
        }
    } else {
        merged.pitch_edit = merged_pitch_edit(clips, idx, proj.transport.tempo_map());
        merged.fade_out_beats = clips[idx.back()].fade_out_beats;
        merged.fade_in_beats = std::min(merged.fade_in_beats, merged.length_beats);
        merged.fade_out_beats = std::min(merged.fade_out_beats, merged.length_beats - merged.fade_in_beats);
    }
    std::vector<std::size_t> gone(idx.begin() + 1, idx.end());
    std::ranges::sort(gone, std::greater<>());
    clips[idx.front()] = std::move(merged);
    for (std::size_t g : gone) {
        clips.erase(clips.begin() + static_cast<std::ptrdiff_t>(g));
    }
}

} // namespace

std::uint32_t CommandBus::merge_clips(std::uint32_t track_id, const std::vector<std::uint32_t>& clip_ids) {
    std::uint32_t result = 0;
    const bool ok = execute("Merge Clips", [&](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || clip_ids.size() < 2) {
            return false;
        }
        std::vector<std::size_t> idx;
        for (std::uint32_t id : clip_ids) {
            const auto it = std::ranges::find_if(trk->clips, [&](const ClipModel& c) { return c.clip_id == id; });
            if (it == trk->clips.end()) {
                return false;
            }
            const auto pos = static_cast<std::size_t>(it - trk->clips.begin());
            if (std::ranges::find(idx, pos) == idx.end()) {
                idx.push_back(pos);
            }
        }
        if (idx.size() < 2) {
            return false;
        }
        std::ranges::sort(idx, [&](std::size_t a, std::size_t b) {
            return trk->clips[a].start_beat < trk->clips[b].start_beat;
        });
        for (std::size_t k = 0; k < idx.size(); ++k) {
            if (trk->clips[idx[k]].kind != trk->clips[idx[0]].kind ||
                trk->clips[idx[k]].muted != trk->clips[idx[0]].muted) {
                return false;
            }
            if (k > 0 && trk->clips[idx[0]].kind == ClipKind::Audio &&
                !audio_continues(trk->clips[idx[k - 1]], trk->clips[idx[k]], proj.transport.tempo_map())) {
                return false;
            }
        }
        result = trk->clips[idx.front()].clip_id;
        merge_into_first(proj, trk->clips, idx);
        return true;
    });
    return ok ? result : 0;
}

int CommandBus::merge_track_clips(std::uint32_t track_id) {
    int removed = 0;
    const bool ok = execute("Merge All Clips", [&](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || trk->clips.size() < 2) {
            return false;
        }
        std::vector<std::size_t> order(trk->clips.size());
        for (std::size_t i = 0; i < order.size(); ++i) {
            order[i] = i;
        }
        std::ranges::sort(order, [&](std::size_t a, std::size_t b) {
            return trk->clips[a].start_beat < trk->clips[b].start_beat;
        });
        // Group into runs of clips to merge (MIDI: all in one; audio: seamless continuations).
        std::vector<std::vector<std::uint32_t>> groups;
        std::vector<std::size_t> run;
        for (std::size_t pos : order) {
            const ClipModel& c = trk->clips[pos];
            if (!run.empty()) {
                const ClipModel& prev = trk->clips[run.back()];
                const bool join = c.kind == prev.kind && c.muted == prev.muted &&
                                  (c.kind == ClipKind::Midi || audio_continues(prev, c, proj.transport.tempo_map()));
                if (!join) {
                    run.clear();
                    groups.emplace_back();
                }
            } else {
                groups.emplace_back();
            }
            run.push_back(pos);
            groups.back().push_back(c.clip_id);
        }
        for (const auto& g : groups) {
            if (g.size() < 2) {
                continue;
            }
            std::vector<std::size_t> idx;
            for (std::uint32_t id : g) {
                idx.push_back(static_cast<std::size_t>(
                    std::ranges::find_if(trk->clips, [&](const ClipModel& c) { return c.clip_id == id; }) -
                    trk->clips.begin()));
            }
            merge_into_first(proj, trk->clips, idx);
            removed += static_cast<int>(g.size()) - 1;
        }
        return removed > 0;
    });
    return ok ? removed : 0;
}

std::uint32_t CommandBus::split_clip(std::uint32_t track_id, std::uint32_t clip_id, double at_beat,
                                     double margin_beats) {
    std::uint32_t new_id = 0;
    const bool ok = execute("Split Clip", [&](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr) {
            return false;
        }
        const auto it = std::ranges::find_if(trk->clips, [&](const ClipModel& c) { return c.clip_id == clip_id; });
        if (it == trk->clips.end()) {
            return false;
        }
        ClipModel& left = *it;
        const double start = left.start_beat;
        const double end = start + left.length_beats;
        if (at_beat <= start + margin_beats || at_beat >= end - margin_beats) {
            return false;
        }
        const double d = at_beat - start;
        ClipModel right = left;
        right.clip_id = proj.next_clip_id++;
        right.start_beat = at_beat;
        right.length_beats = end - at_beat;
        left.length_beats = d;
        if (left.kind == ClipKind::Midi) {
            split_controllers(left, right, d, proj);
            std::vector<MidiNote> left_notes;
            right.notes.clear();
            for (const MidiNote& n : left.notes) {
                const double n_end = n.start_beat + n.length_beats;
                if (n.start_beat >= d) {
                    MidiNote moved = n;
                    moved.note_id = proj.next_note_id++;
                    moved.start_beat = n.start_beat - d;
                    right.notes.push_back(moved);
                } else if (n_end > d) {
                    MidiNote kept = n;
                    kept.length_beats = d - n.start_beat;
                    // A glide keeps its slope: each half covers its share of the curve.
                    const float bend_at_cut = n.bend_at((d - n.start_beat) / n.length_beats);
                    kept.bend_end = bend_at_cut;
                    left_notes.push_back(kept);
                    MidiNote tail = n; // the held note continues in the right clip
                    tail.note_id = proj.next_note_id++;
                    tail.start_beat = 0.0;
                    tail.length_beats = n_end - d;
                    tail.bend_start = bend_at_cut;
                    right.notes.push_back(tail);
                } else {
                    left_notes.push_back(n);
                }
            }
            left.notes = std::move(left_notes);
        } else {
            right.source_offset_beats =
                left.source_offset_beats +
                (clip_follows_tempo(left)
                     ? d // D-022: one source beat per timeline beat
                     : proj.transport.tempo_map().base_beats_between(start, at_beat) * source_rate(left));
            left.fade_out_beats = 0.0;
            right.fade_in_beats = 0.0;
            left.fade_in_beats = std::min(left.fade_in_beats, left.length_beats);
            right.fade_out_beats = std::min(right.fade_out_beats, right.length_beats);
        }
        new_id = right.clip_id;
        trk->clips.insert(it + 1, std::move(right));
        return true;
    });
    return ok ? new_id : 0;
}

bool CommandBus::rename_clip(std::uint32_t track_id, std::uint32_t clip_id, std::string name) {
    if (name.empty()) {
        return false;
    }
    return execute("Rename Clip", [&](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->name == name) {
            return false;
        }
        clip->name = name;
        return true;
    });
}

bool CommandBus::trim_clip_start(std::uint32_t track_id, std::uint32_t clip_id,
                                 double new_start_beat, bool coalesce) {
    return execute(
        "Trim Clip",
        [=](ProjectModel& proj) {
            ClipModel* clip = proj.find_clip(track_id, clip_id);
            if (clip == nullptr) {
                return false;
            }
            const double end = clip->start_beat + clip->length_beats;
            double target = std::clamp(new_start_beat, 0.0, end - kMinClipBeats);
            const bool followed = clip_follows_tempo(*clip);
            if (followed) { // D-022: one source beat per timeline beat, none before the first sample
                target = std::max(target, clip->start_beat - clip->source_offset_beats);
            } else if (clip->kind == ClipKind::Audio) {
                // Cannot extend before the first sample of the source.
                const TempoMap map = proj.transport.tempo_map();
                const double rate = source_rate(*clip);
                const double source_seconds = clip->source_offset_beats * 60.0 / map.base_bpm() / rate;
                const double min_start = map.beat_at_seconds(map.seconds_at(clip->start_beat) - source_seconds);
                target = std::max(target, min_start);
            }
            const double delta = target - clip->start_beat;
            if (std::fabs(delta) < 1e-9) {
                return false;
            }
            const double source_delta =
                followed ? delta
                         : proj.transport.tempo_map().base_beats_between(clip->start_beat, target) * source_rate(*clip);
            clip->start_beat = target;
            clip->length_beats = end - target;
            if (clip->kind == ClipKind::Audio) {
                clip->source_offset_beats =
                    std::max(0.0, clip->source_offset_beats + source_delta);
                clip->fade_in_beats = std::min(clip->fade_in_beats, clip->length_beats);
                clip->fade_out_beats =
                    std::min(clip->fade_out_beats, clip->length_beats - clip->fade_in_beats);
            } else {
                if (delta > 0.0) { // the left part is gone: the curve starts from its value at the new edge
                    for (ControllerLane& lane : clip->controllers) {
                        const std::optional<float> at_edge = lane.value_at(delta);
                        std::vector<ControllerPoint> kept_pts;
                        for (ControllerPoint p : lane.points) {
                            if (p.beat >= delta - 1e-9) {
                                p.beat -= delta;
                                kept_pts.push_back(p);
                            }
                        }
                        if (at_edge.has_value() && (kept_pts.empty() || kept_pts.front().beat > 1e-9)) {
                            kept_pts.insert(kept_pts.begin(), {proj.next_point_id++, 0.0, *at_edge});
                        }
                        lane.points = std::move(kept_pts);
                    }
                } else {
                    for (ControllerLane& lane : clip->controllers) {
                        for (ControllerPoint& p : lane.points) {
                            p.beat -= delta; // the clip grew to the left
                        }
                    }
                }
                std::vector<MidiNote> kept;
                for (MidiNote n : clip->notes) {
                    n.start_beat -= delta;
                    if (n.start_beat < 0.0) {
                        if (n.has_glide() && n.length_beats > 1e-9) {
                            n.bend_start = n.bend_at(-n.start_beat / n.length_beats);
                        }
                        n.length_beats += n.start_beat;
                        n.start_beat = 0.0;
                    }
                    if (n.length_beats > 1e-6) {
                        kept.push_back(n);
                    }
                }
                clip->notes = std::move(kept);
            }
            return true;
        },
        coalesce ? key_for(12, track_id, clip_id) : 0);
}

bool CommandBus::replace_clip_audio(std::string description,
                                    const std::vector<ClipAudioReplacement>& replacements) {
    return execute(std::move(description), [&replacements](ProjectModel& proj) {
        bool changed = false;
        for (const ClipAudioReplacement& r : replacements) {
            const TrackModel* track = proj.find_track(r.track_id);
            ClipModel* clip = proj.find_clip(r.track_id, r.clip_id);
            if (track == nullptr || track->frozen || clip == nullptr || clip->kind != ClipKind::Audio ||
                r.source == nullptr) {
                continue;
            }
            clip->audio_path = r.audio_path;
            prepare_clip_audio(*clip, r.source);
            changed = true;
        }
        return changed;
    });
}

bool CommandBus::set_clip_audio_params(std::uint32_t track_id, std::uint32_t clip_id, float gain_db,
                                       double fade_in_beats, double fade_out_beats, bool coalesce) {
    return execute(
        "Clip Gain / Fades",
        [=](ProjectModel& proj) {
            ClipModel* clip = proj.find_clip(track_id, clip_id);
            if (clip == nullptr || clip->kind != ClipKind::Audio) {
                return false;
            }
            const float g = std::clamp(gain_db, -60.0F, 24.0F);
            const double fi = std::clamp(fade_in_beats, 0.0, clip->length_beats);
            const double fo = std::clamp(fade_out_beats, 0.0, clip->length_beats - fi);
            if (g == clip->gain_db && fi == clip->fade_in_beats && fo == clip->fade_out_beats) {
                return false;
            }
            clip->gain_db = g;
            clip->fade_in_beats = fi;
            clip->fade_out_beats = fo;
            return true;
        },
        coalesce ? key_for(13, track_id, clip_id) : 0);
}

bool CommandBus::quantize_notes(std::uint32_t track_id, std::uint32_t clip_id,
                                const std::vector<std::uint32_t>& note_ids, double grid_beats,
                                float strength) {
    if (grid_beats <= 1e-6) {
        return false;
    }
    const double s = std::clamp(static_cast<double>(strength), 0.0, 1.0);
    return execute("Quantize Notes", [=, &note_ids](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->kind != ClipKind::Midi) {
            return false;
        }
        bool changed = false;
        for (MidiNote& n : clip->notes) {
            if (!note_ids.empty() && std::ranges::find(note_ids, n.note_id) == note_ids.end()) {
                continue;
            }
            const double target = std::round(n.start_beat / grid_beats) * grid_beats;
            double moved = n.start_beat + (target - n.start_beat) * s;
            moved = std::clamp(moved, 0.0, std::max(0.0, clip->length_beats - kMinCutMargin));
            if (std::fabs(moved - n.start_beat) > 1e-9) {
                n.start_beat = moved;
                changed = true;
            }
        }
        return changed;
    });
}

bool CommandBus::move_track(std::uint32_t track_id, std::size_t to_index) {
    return execute("Move Track", [=](ProjectModel& proj) {
        auto& tracks = proj.tracks;
        const auto cur = std::ranges::find_if(tracks, [=](const TrackModel& t) { return t.track_id == track_id; });
        if (cur == tracks.end()) {
            return false;
        }
        const bool aux = cur->kind == TrackCategory::Aux;
        // The group (Source or Aux) must be contiguous: first / last positions.
        std::size_t first = tracks.size();
        std::size_t last = 0;
        std::size_t count = 0;
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            if ((tracks[i].kind == TrackCategory::Aux) == aux) {
                first = std::min(first, i);
                last = i;
                ++count;
            }
        }
        if (count == 0 || last - first + 1 != count) {
            return false;
        }
        const auto from = static_cast<std::size_t>(cur - tracks.begin());
        const std::size_t to = first + std::min(to_index, count - 1);
        if (to == from) {
            return false;
        }
        if (to < from) {
            std::rotate(tracks.begin() + static_cast<std::ptrdiff_t>(to),
                        tracks.begin() + static_cast<std::ptrdiff_t>(from),
                        tracks.begin() + static_cast<std::ptrdiff_t>(from) + 1);
        } else {
            std::rotate(tracks.begin() + static_cast<std::ptrdiff_t>(from),
                        tracks.begin() + static_cast<std::ptrdiff_t>(from) + 1,
                        tracks.begin() + static_cast<std::ptrdiff_t>(to) + 1);
        }
        return true;
    });
}

std::uint32_t CommandBus::duplicate_track(std::uint32_t track_id,
                                          const std::vector<std::pair<int, std::string>>& live_states) {
    std::uint32_t new_id = 0;
    const bool ok = execute("Duplicate Track", [&](ProjectModel& proj) {
        const auto it = std::ranges::find_if(proj.tracks, [=](const TrackModel& t) { return t.track_id == track_id; });
        if (it == proj.tracks.end() || it->kind == TrackCategory::Aux) {
            return false;
        }
        TrackModel copy = *it;
        copy.track_id = proj.next_track_id++;
        copy.name += " (copy)";
        copy.armed = false;
        for (const auto& [slot, state] : live_states) {
            if (slot == -1 && copy.instrument.has_value()) {
                copy.instrument->state_b64 = state;
            } else if (slot >= 0 && static_cast<std::size_t>(slot) < copy.inserts.size() &&
                       copy.inserts[static_cast<std::size_t>(slot)].has_value()) {
                copy.inserts[static_cast<std::size_t>(slot)]->state_b64 = state;
            }
        }
        if (copy.instrument.has_value()) {
            copy.instrument->instance_id = proj.next_instance_id++;
        }
        for (auto& slot : copy.inserts) {
            if (slot.has_value()) {
                slot->instance_id = proj.next_instance_id++;
            }
        }
        for (ClipModel& c : copy.clips) {
            c.clip_id = proj.next_clip_id++;
            renumber_notes(c, proj);
        }
        for (AutomationLane& lane : copy.automation_lanes) {
            lane.lane_id = proj.next_lane_id++;
            for (AutomationPoint& p : lane.points) {
                p.point_id = proj.next_point_id++;
            }
        }
        new_id = copy.track_id;
        proj.tracks.insert(it + 1, std::move(copy));
        return true;
    });
    return ok ? new_id : 0;
}

bool CommandBus::set_track_color(std::uint32_t track_id, std::uint32_t color_rgba) {
    return execute("Track Colour", [=](ProjectModel& proj) {
        TrackModel* trk = proj.find_track(track_id);
        if (trk == nullptr || trk->color_rgba == color_rgba) {
            return false;
        }
        trk->color_rgba = color_rgba;
        return true;
    });
}

std::vector<CommandBus::ClipRef> CommandBus::duplicate_clips(const std::vector<ClipRef>& clips,
                                                             double offset_beats) {
    std::vector<ClipRef> made;
    if (clips.empty()) {
        return made;
    }
    const bool done = execute(clips.size() > 1 ? "Duplicate Clips" : "Duplicate Clip", [&](ProjectModel& proj) {
        made.clear();
        double lo = 1e18;
        double hi = 0.0;
        for (const ClipRef& r : clips) {
            if (const ClipModel* c = proj.find_clip(r.track_id, r.clip_id)) {
                lo = std::min(lo, c->start_beat);
                hi = std::max(hi, c->start_beat + c->length_beats);
            }
        }
        if (hi <= lo) {
            return false;
        }
        const double shift = offset_beats > 0.0 ? offset_beats : hi - lo;
        for (const ClipRef& r : clips) {
            TrackModel* trk = proj.find_track(r.track_id);
            const ClipModel* src = proj.find_clip(r.track_id, r.clip_id);
            if (trk == nullptr || src == nullptr) {
                continue;
            }
            ClipModel copy = *src;
            copy.clip_id = proj.next_clip_id++;
            copy.start_beat = src->start_beat + shift;
            renumber_notes(copy, proj);
            made.push_back(ClipRef{r.track_id, copy.clip_id, copy.start_beat});
            trk->clips.push_back(std::move(copy));
        }
        return !made.empty();
    });
    if (!done) { // refused (a frozen track): nothing was made
        made.clear();
    }
    return made;
}

std::vector<CommandBus::ClipRef> CommandBus::paste_clips(const std::vector<PasteItem>& items,
                                                         double at_beat,
                                                         std::uint32_t target_track_id) {
    std::vector<ClipRef> made;
    if (items.empty()) {
        return made;
    }
    const bool done = execute(items.size() > 1 ? "Paste Clips" : "Paste Clip", [&](ProjectModel& proj) {
        made.clear();
        double base = 1e18;
        for (const PasteItem& it : items) {
            base = std::min(base, it.clip.start_beat);
        }
        for (const PasteItem& it : items) {
            TrackModel* trk = proj.find_track(target_track_id != 0 ? target_track_id : it.track_id);
            if (trk == nullptr || !kind_fits(it.clip.kind, trk->kind)) {
                continue;
            }
            ClipModel copy = it.clip;
            copy.clip_id = proj.next_clip_id++;
            copy.start_beat = std::max(0.0, at_beat + (it.clip.start_beat - base));
            renumber_notes(copy, proj);
            made.push_back(ClipRef{trk->track_id, copy.clip_id, copy.start_beat});
            trk->clips.push_back(std::move(copy));
        }
        return !made.empty();
    });
    if (!done) { // refused (a frozen track): nothing was made
        made.clear();
    }
    return made;
}

bool CommandBus::relocate_clips(const std::vector<ClipMove>& moves) {
    if (moves.empty()) {
        return false;
    }
    return execute(moves.size() > 1 ? "Move Clips" : "Move Clip", [&moves](ProjectModel& proj) {
        for (const ClipMove& move : moves) { // all or nothing
            const ClipModel* clip = proj.find_clip(move.track_id, move.clip_id);
            const TrackModel* to = proj.find_track(move.to_track_id);
            if (clip == nullptr || to == nullptr || !kind_fits(clip->kind, to->kind)) {
                return false;
            }
        }
        bool changed = false;
        for (const ClipMove& move : moves) {
            ClipModel* clip = proj.find_clip(move.track_id, move.clip_id);
            const double start = std::max(0.0, move.start_beat);
            if (move.to_track_id == move.track_id) {
                changed = changed || clip->start_beat != start;
                clip->start_beat = start;
                continue;
            }
            ClipModel moved = std::move(*clip);
            moved.start_beat = start;
            std::erase_if(proj.find_track(move.track_id)->clips,
                          [&move](const ClipModel& c) { return c.clip_id == move.clip_id; });
            proj.find_track(move.to_track_id)->clips.push_back(std::move(moved));
            changed = true;
        }
        return changed;
    });
}

} // namespace baccan::core

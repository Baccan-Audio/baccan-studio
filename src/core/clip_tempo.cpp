#include "core/clip_tempo.hpp"

#include "core/audio_stretch.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <vector>

namespace baccan::core {

namespace {

constexpr double kMinFollowedBeats = 0.0625;
/// Two positions closer than this (seconds, about one sample at 48 kHz) are the same position.
constexpr double kSameSecond = 2e-5;
constexpr double kCutBeats = 1e-6; ///< width of the flat step that starts a map cut inside a ramp

/// The speed of a clip that does not follow the tempo, as `clip_read_params` applies it.
double natural_rate(const ClipModel& clip) noexcept {
    const double rate = std::clamp(clip.playback_rate, 0.25, 4.0);
    return std::fabs(rate - 1.0) < 1e-4 ? 1.0 : rate;
}

/// True when the tempo of `map` is the same everywhere in [a, b].
bool constant_between(const TempoMap& map, double a, double b) noexcept {
    const double bpm = map.bpm_at(a);
    const auto same = [&](double beat) { return std::fabs(map.bpm_at(beat) - bpm) < 1e-9; };
    for (const TempoPoint& p : map.tempo_points()) {
        // a step or a ramp shows at a point inside the range, or at the end of the range
        if (p.beat > a && p.beat < b && !(same(p.beat) && same(p.beat - 1e-7))) {
            return false;
        }
    }
    return same(std::max(a, b - 1e-7));
}

double audio_seconds(const AudioClipBuffer* audio) noexcept {
    return audio != nullptr && audio->sample_rate > 0
               ? static_cast<double>(audio->frame_count()) / static_cast<double>(audio->sample_rate)
               : 0.0;
}

} // namespace

bool clip_follows_tempo(const ClipModel& clip) noexcept {
    return clip.kind == ClipKind::Audio && clip.follow_tempo && clip.source_tempo.known();
}

ClipTimeline::ClipTimeline(const ClipModel& clip, const TempoMap& project)
    : project_(project), follows_(clip_follows_tempo(clip)), start_beat_(clip.start_beat),
      start_s_(project.seconds_at(clip.start_beat)) {
    if (follows_) {
        source_ = clip.source_tempo.map();
        offset_beats_ = clip.source_offset_beats;
    } else {
        offset_s_ = clip.source_offset_beats * 60.0 / project.base_bpm();
        rate_ = natural_rate(clip);
    }
}

double ClipTimeline::source_at_timeline(double timeline_s, std::size_t& hint) const noexcept {
    if (!follows_) {
        return offset_s_ + (timeline_s - start_s_) * rate_;
    }
    const double beat = project_.beat_at_seconds(timeline_s, hint);
    return source_.seconds_at(offset_beats_ + (beat - start_beat_));
}

double ClipTimeline::source_at_beat(double beat) const noexcept {
    return follows_ ? source_.seconds_at(offset_beats_ + (beat - start_beat_))
                    : source_at_timeline(project_.seconds_at(beat));
}

double ClipTimeline::timeline_at_source(double source_s) const noexcept {
    if (!follows_) {
        return start_s_ + (source_s - offset_s_) / rate_;
    }
    return project_.seconds_at(start_beat_ + (source_.beat_at_seconds(source_s) - offset_beats_));
}

ClipWarp::ClipWarp(const ClipModel& clip, const TempoMap& project, double source_seconds) {
    duration_s_ = std::max(0.0, source_seconds);
    if (!clip_follows_tempo(clip)) {
        return;
    }
    source_ = clip.source_tempo.map();
    project_ = project;
    anchor_beat_ = clip.start_beat - clip.source_offset_beats;
    anchor_s_ = project_.seconds_at(anchor_beat_);
    const double beats = source_.beat_at_seconds(duration_s_);
    const bool constant = constant_between(source_, 0.0, beats) &&
                          constant_between(project_, anchor_beat_, anchor_beat_ + beats);
    ratio_ = constant ? project_.bpm_at(anchor_beat_) / source_.base_bpm() : 0.0;
}

double ClipWarp::output_at_source(double source_s, std::size_t& hint) const noexcept {
    if (ratio_ > 0.0) {
        return source_s / ratio_;
    }
    return project_.seconds_at(anchor_beat_ + source_.beat_at_seconds(source_s, hint)) - anchor_s_;
}

double ClipWarp::source_at_output(double output_s) const noexcept {
    if (ratio_ > 0.0) {
        return output_s * ratio_;
    }
    return source_.seconds_at(project_.beat_at_seconds(anchor_s_ + output_s) - anchor_beat_);
}

bool ClipWarp::identity() const noexcept {
    if (ratio_ > 0.0) {
        return std::fabs(ratio_ - 1.0) < 1e-7;
    }
    // Compare where either tempo changes, and half way between those places (ramps bend there).
    const auto same = [this](double s) { return std::fabs(output_at_source(s) - s) < kSameSecond; };
    std::vector<double> places{0.0, duration_s_}; // not real-time: only called while compiling
    for (const TempoPoint& p : source_.tempo_points()) {
        places.push_back(source_.seconds_at(p.beat));
    }
    for (const TempoPoint& p : project_.tempo_points()) {
        places.push_back(source_.seconds_at(p.beat - anchor_beat_));
    }
    std::erase_if(places, [this](double s) { return s < 0.0 || s > duration_s_; });
    std::ranges::sort(places);
    for (std::size_t i = 0; i < places.size(); ++i) {
        if (!same(places[i]) || (i + 1 < places.size() && !same(0.5 * (places[i] + places[i + 1])))) {
            return false;
        }
    }
    return true;
}

bool ClipWarp::same_as(const ClipWarp& other) const noexcept {
    if (std::fabs(duration_s_ - other.duration_s_) > 1e-9) {
        return false;
    }
    if (ratio_ > 0.0 || other.ratio_ > 0.0) {
        return ratio_ > 0.0 && other.ratio_ > 0.0 && std::fabs(ratio_ - other.ratio_) < 1e-9;
    }
    return std::fabs(anchor_beat_ - other.anchor_beat_) < 1e-9 && source_.base_bpm() == other.source_.base_bpm() &&
           source_.tempo_points() == other.source_.tempo_points() && project_.base_bpm() == other.project_.base_bpm() &&
           project_.tempo_points() == other.project_.tempo_points();
}

SourceTempo source_tempo_from_project(const TempoMap& project, double zero_s, double duration_s, double rate) {
    rate = std::clamp(rate, 0.01, 100.0);
    const double first = project.beat_at_seconds(zero_s); // timeline beat of source second 0
    const double last = project.beat_at_seconds(zero_s + std::max(0.0, duration_s) / rate);
    const auto scaled = [rate](double bpm) { return std::clamp(bpm / rate, kMinTempoBpm, kMaxTempoBpm); };

    SourceTempo out;
    out.bpm = scaled(project.bpm_at(first + kCutBeats));
    const std::vector<TempoPoint>& points = project.tempo_points();
    const auto next = std::ranges::find_if(points, [&](const TempoPoint& p) { return p.beat > first + kCutBeats; });
    // The audio starts inside a ramp: go on ramping to the next point (the first tempo of a map
    // cannot ramp, so it takes one very short step).
    if (next != points.end() && next != points.begin() && std::prev(next)->ramp) {
        out.points.push_back({kCutBeats, scaled(project.bpm_at(first + kCutBeats)), true});
    }
    for (auto it = next; it != points.end(); ++it) {
        const bool ramping_to_here = !out.points.empty() && out.points.back().ramp;
        if (it->beat >= last && !ramping_to_here) {
            break;
        }
        out.points.push_back({it->beat - first, scaled(it->bpm), it->ramp});
        if (it->beat >= last) {
            break;
        }
    }
    return out;
}

SourceTempo edited_source_tempo(const SourceTempo& tempo, double cut_s, double begin_s, double removed_s,
                                double inserted_s) {
    if (!tempo.known() || tempo.points.empty()) {
        return tempo;
    }
    constexpr double kToTheEnd = 1e7; // seconds: past any audio, so that every later change is kept
    SourceTempo cut = cut_s > 0.0 ? source_tempo_from_project(tempo.map(), cut_s, kToTheEnd) : tempo;
    if (!(removed_s > 0.0) && !(inserted_s > 0.0)) {
        return cut;
    }
    const TempoMap map = cut.map();
    const double at = map.beat_at_seconds(begin_s);
    const double bpm = map.bpm_at(at);
    const SourceTempo rest = source_tempo_from_project(map, begin_s + removed_s, kToTheEnd);
    if (at <= kCutBeats && !(inserted_s > 0.0)) {
        return rest; // the audio now starts with what followed
    }

    SourceTempo out;
    double joined = std::max(0.0, inserted_s) * bpm / 60.0; // beat at which the rest follows
    if (at > kCutBeats) {
        out.bpm = cut.bpm;
        std::ranges::copy_if(cut.points, std::back_inserter(out.points),
                             [at](const TempoPoint& p) { return p.beat < at - kCutBeats; });
        out.points.push_back({at, bpm, false}); // a ramp running into this place ends where it did
        joined += at;
        joined = std::max(joined, at + kCutBeats);
    } else {
        out.bpm = bpm;
        joined = std::max(joined, kCutBeats);
    }
    out.points.push_back({joined, rest.bpm, false});
    for (const TempoPoint& p : rest.points) {
        out.points.push_back({joined + p.beat, p.bpm, p.ramp});
    }
    return out;
}

void follow_project_tempo_from_start(ClipModel& clip, const TempoMap& project) {
    const double start_s = project.seconds_at(clip.start_beat);
    double seconds = audio_seconds(clip.audio_buffer.get());
    if (!(seconds > 0.0)) {
        seconds = project.seconds_at(clip.start_beat + clip.length_beats) - start_s;
    }
    clip.source_tempo = source_tempo_from_project(project, start_s, seconds);
    clip.follow_tempo = true;
    clip.playback_rate = 1.0;
    clip.source_offset_beats = 0.0;
}

bool apply_clip_tempo_change(ClipModel& clip, const TempoMap& project, const ClipTempoChange& change) {
    if (clip.kind != ClipKind::Audio || change.empty()) {
        return false;
    }
    const bool followed = clip_follows_tempo(clip);
    const double rate = followed ? 1.0 : natural_rate(clip);
    const bool rendered = rate != 1.0 && clip.preserve_pitch; // `audio_buffer` is a stretched copy
    const std::shared_ptr<const AudioClipBuffer> source = rendered ? clip.unstretched_audio : clip.audio_buffer;

    SourceTempo tempo = clip.source_tempo;
    if (change.source_bpm.has_value()) {
        if (!std::isfinite(*change.source_bpm) || !(*change.source_bpm > 0.0)) {
            return false;
        }
        tempo = SourceTempo{std::clamp(*change.source_bpm, kMinTempoBpm, kMaxTempoBpm), {}};
    }
    const bool tempo_changed = !(tempo == clip.source_tempo);
    const bool follow = change.follow_tempo.value_or(followed);
    const bool keep_pitch = change.preserve_pitch.value_or(clip.preserve_pitch);
    const bool pitch_changed = keep_pitch != clip.preserve_pitch;
    const bool original_speed = change.follow_tempo == false && (followed || rate != 1.0);
    if (!tempo_changed && follow == followed && !pitch_changed && !original_speed) {
        return false;
    }
    if (rendered && source == nullptr && (follow || original_speed || pitch_changed)) {
        return false; // the audio before the stretch is gone
    }

    // The part of the source the clip plays now.
    const ClipTimeline before(clip, project);
    const double s0 = before.source_at_beat(clip.start_beat);
    const double s1 = before.source_at_beat(clip.start_beat + clip.length_beats);

    ClipModel next = clip;
    next.preserve_pitch = keep_pitch;
    next.source_tempo = tempo;
    double length = clip.length_beats;
    if (follow) {
        const double start_s = project.seconds_at(clip.start_beat);
        const double zero_s = start_s - s0 / rate; // timeline second of source second 0, as it plays now
        const bool derived = !next.source_tempo.known();
        if (derived) {
            next.source_tempo = source_tempo_from_project(
                project, zero_s, std::max(audio_seconds(source.get()), s1), rate);
        }
        if (!followed || tempo_changed) {
            double offset = 0.0;
            if (derived) { // the same beats of the timeline, so the length stays
                offset = clip.start_beat - project.beat_at_seconds(zero_s);
            } else {
                const TempoMap map = next.source_tempo.map();
                offset = map.beat_at_seconds(s0);
                // A take from before the clip knew its tempo: its beats, counted at that tempo, end
                // where the file ends. Then they are the take's own beats and stay, although at the
                // project's tempo the clip has been cutting the take short (or running past it).
                const double file_s = audio_seconds(source.get());
                const bool whole_take = !followed && rate == 1.0 && file_s > 0.0 &&
                                        std::fabs(map.seconds_at(offset + clip.length_beats) - file_s) < 0.03;
                if (!whole_take) {
                    length = std::max(kMinFollowedBeats, map.beat_at_seconds(s1) - offset);
                }
            }
            next.source_offset_beats = offset < 1e-9 ? 0.0 : offset;
            next.follow_tempo = true;
            next.playback_rate = 1.0;
            next.audio_buffer = source;
            next.unstretched_audio = source;
        }
    } else if (followed || original_speed) {
        next.follow_tempo = false;
        next.playback_rate = 1.0;
        next.source_offset_beats = std::max(0.0, s0) * project.base_bpm() / 60.0;
        length = std::max(kMinFollowedBeats,
                          project.beat_at_seconds(project.seconds_at(clip.start_beat) + (s1 - s0)) - clip.start_beat);
        next.audio_buffer = source;
        next.unstretched_audio = source;
    } else if (pitch_changed && rate != 1.0) {
        prepare_clip_audio(next, source); // a clip with its own speed: stretched or not, anew
    }

    if (std::fabs(length - clip.length_beats) > 1e-6) {
        const double factor = length / std::max(1e-9, clip.length_beats);
        next.length_beats = length;
        next.fade_in_beats = std::min(next.fade_in_beats * factor, length);
        next.fade_out_beats = std::min(next.fade_out_beats * factor, length - next.fade_in_beats);
    }
    clip = std::move(next);
    return true;
}

void keep_natural_source_offsets(const ProjectModel& before, ProjectModel& after) {
    const double was = before.transport.tempo_map().base_bpm();
    const double now = after.transport.tempo_map().base_bpm();
    if (was == now) {
        return;
    }
    const auto rebase = [&](const std::vector<ClipModel>& old_clips, std::vector<ClipModel>& clips) {
        for (ClipModel& c : clips) {
            if (c.kind != ClipKind::Audio || clip_follows_tempo(c) || c.source_offset_beats == 0.0) {
                continue;
            }
            const auto old = std::ranges::find_if(old_clips, [&](const ClipModel& o) { return o.clip_id == c.clip_id; });
            // Only clips the edit left alone: one that came with the edit is already in the new unit.
            if (old != old_clips.end() && old->source_offset_beats == c.source_offset_beats &&
                !clip_follows_tempo(*old)) {
                c.source_offset_beats *= now / was;
            }
        }
    };
    for (TrackModel& t : after.tracks) {
        if (const TrackModel* old = before.find_track(t.track_id)) {
            rebase(old->clips, t.clips);
            rebase(old->frozen_clips, t.frozen_clips);
        }
    }
}

} // namespace baccan::core

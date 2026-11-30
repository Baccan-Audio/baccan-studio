// Audio Editor commands of the CommandBus.
#include "core/command_bus.hpp"

#include "core/audio_stretch.hpp"

#include <algorithm>
#include <cmath>

namespace baccan::core {

bool CommandBus::edit_clip_audio(std::string description, const ClipAudioEdit& edit) {
    return execute(std::move(description), [&edit](ProjectModel& proj) {
        const TrackModel* track = proj.find_track(edit.track_id);
        ClipModel* clip = proj.find_clip(edit.track_id, edit.clip_id);
        if (track == nullptr || track->frozen || clip == nullptr || clip->kind != ClipKind::Audio ||
            edit.source == nullptr || !(edit.length_beats > 0.0) || !std::isfinite(edit.length_beats)) {
            return false;
        }
        clip->audio_path = edit.audio_path;
        clip->source_offset_beats = std::max(0.0, edit.source_offset_beats);
        clip->length_beats = edit.length_beats;
        clip->fade_in_beats = std::clamp(clip->fade_in_beats, 0.0, clip->length_beats);
        clip->fade_out_beats = std::clamp(clip->fade_out_beats, 0.0, clip->length_beats - clip->fade_in_beats);
        clip->pitch_edit = edit.pitch_edit;
        if (edit.source_tempo.has_value()) {
            clip->source_tempo = *edit.source_tempo;
        }
        prepare_clip_audio(*clip, edit.source); // time-stretch again for a stretched clip
        return true;
    });
}

bool CommandBus::set_clip_window(std::string description, std::uint32_t track_id, std::uint32_t clip_id,
                                 double start_beat, double length_beats, double source_offset_beats,
                                 double fade_in_beats, double fade_out_beats) {
    return execute(std::move(description), [=](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->kind != ClipKind::Audio || !(length_beats > 0.0) ||
            !std::isfinite(start_beat) || !std::isfinite(length_beats)) {
            return false;
        }
        const double fade_in = std::clamp(fade_in_beats, 0.0, length_beats);
        const double fade_out = std::clamp(fade_out_beats, 0.0, length_beats - fade_in);
        const double start = std::max(0.0, start_beat);
        const double offset = std::max(0.0, source_offset_beats);
        if (start == clip->start_beat && length_beats == clip->length_beats &&
            offset == clip->source_offset_beats && fade_in == clip->fade_in_beats &&
            fade_out == clip->fade_out_beats) {
            return false;
        }
        clip->start_beat = start;
        clip->length_beats = length_beats;
        clip->source_offset_beats = offset;
        clip->fade_in_beats = fade_in;
        clip->fade_out_beats = fade_out;
        return true;
    });
}

std::vector<std::uint32_t> CommandBus::split_clip_at(std::string description, std::uint32_t track_id,
                                                     std::uint32_t clip_id, std::vector<double> beats) {
    // The cuts are made on a copy of the project with the ordinary split, then taken over at once.
    CommandBus scratch(model_);
    std::ranges::sort(beats);
    std::vector<std::uint32_t> pieces;
    std::uint32_t current = clip_id;
    for (const double beat : beats) {
        current = scratch.split_clip(track_id, current, beat, 1e-9);
        if (current == 0U) {
            return {};
        }
        pieces.push_back(current);
    }
    if (pieces.empty() || !execute(std::move(description), [&scratch](ProjectModel& proj) {
            proj = scratch.model();
            return true;
        })) {
        return {};
    }
    return pieces;
}

} // namespace baccan::core

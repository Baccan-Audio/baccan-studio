#include "ai/tune_vocoder.hpp"

#include "core/pitch_edit.hpp"

#include <algorithm>
#include <cmath>

namespace baccan::ai {

namespace tune = baccan::tune;

namespace {

VocoderResult refuse(const char* code, std::string message) {
    VocoderResult out;
    out.error_code = code;
    out.error = std::move(message);
    return out;
}

} // namespace

std::vector<core::MidiNote> vocoder_notes(const core::ClipModel& clip, const core::TempoMap& tempo,
                                          const tune::PitchEdit& edit, int octave) {
    const core::ClipTuneMap map = core::clip_tune_map(clip, tempo);
    std::vector<core::MidiNote> notes;
    for (const tune::EditNote& n : edit.notes) {
        const double from = std::max(n.start_s, map.window_start());
        const double to = std::min(n.end_s, map.window_end());
        if (to - from <= 1e-6 || n.unpitched || n.gain_db <= tune::kMinNoteGainDb) {
            continue;
        }
        const double heard = tune::target_midi(n, edit.scale, map.transpose_semitones) + map.transpose_semitones +
                             12.0 * std::clamp(octave, -2, 2);
        core::MidiNote m;
        m.pitch = static_cast<std::uint8_t>(std::clamp(std::lround(heard), 0L, 127L));
        // Louder notes a little harder: 64..127 over -40..0 dB of the detected level plus the edit.
        const double level = static_cast<double>(n.level_db + n.gain_db);
        m.velocity = static_cast<std::uint8_t>(std::clamp(std::lround(127.0 + 63.0 * level / 40.0), 64L, 127L));
        m.start_beat = std::max(0.0, map.beat_at_source(tempo, from) - clip.start_beat);
        const double end_beat = std::min(clip.length_beats, map.beat_at_source(tempo, to) - clip.start_beat);
        m.length_beats = end_beat - m.start_beat;
        if (m.length_beats > 1e-3) {
            notes.push_back(m);
        }
    }
    std::ranges::sort(notes, [](const core::MidiNote& a, const core::MidiNote& b) {
        return a.start_beat < b.start_beat || (a.start_beat == b.start_beat && a.pitch < b.pitch);
    });
    // A note of a pitch must end before the next note of that pitch starts (else its note-off would
    // cut the next one).
    for (std::size_t i = 0; i < notes.size(); ++i) {
        for (std::size_t j = i + 1; j < notes.size(); ++j) {
            if (notes[j].pitch == notes[i].pitch) {
                const double room = notes[j].start_beat - notes[i].start_beat;
                notes[i].length_beats = std::min(notes[i].length_beats, std::max(1e-3, room - 1e-3));
                break;
            }
        }
    }
    return notes;
}

VocoderResult send_to_vocoder(core::CommandBus& bus, std::uint32_t track_id, std::uint32_t clip_id,
                              const core::CommandBus::PitchSeed& seed, const VocoderRequest& request) {
    if (request.octave < -2 || request.octave > 2) {
        return refuse("bad_request", "octave is -2..2.");
    }
    const core::ProjectModel& project = bus.model();
    const core::TrackModel* track = project.find_track(track_id);
    const core::ClipModel* clip = project.find_clip(track_id, clip_id);
    if (track == nullptr || clip == nullptr || clip->kind != core::ClipKind::Audio || clip->audio_buffer == nullptr) {
        return refuse("not_an_audio_clip", "There is no such audio clip (or its file is missing).");
    }
    const std::shared_ptr<const tune::PitchEdit> edit = clip->pitch_edit != nullptr ? clip->pitch_edit : seed;
    if (edit == nullptr) {
        return refuse("not_analysed", "The clip has no notes yet: analyse it first.");
    }
    std::vector<core::MidiNote> notes = vocoder_notes(*clip, project.transport.tempo_map(), *edit, request.octave);
    if (notes.empty()) {
        return refuse("no_notes", "The clip plays no note to send.");
    }
    const std::size_t count = notes.size();
    const core::CommandBus::VocoderTrackResult made = bus.vocoder_notes_track(
        track_id, clip_id, std::move(notes), track->name + " (vocoder)", clip->name + " (notes)", request.mute_voice);
    if (made.track_id == 0) {
        return refuse("rejected", "The project refused the change.");
    }
    VocoderResult out;
    out.track_id = made.track_id;
    out.clip_id = made.clip_id;
    out.instance_id = made.instance_id;
    out.created = made.created;
    out.notes = count;
    return out;
}

} // namespace baccan::ai

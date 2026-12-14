#include "core/project_model.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace baccan::core {

namespace {

bool floats_close(float a, float b, float eps = 1e-4F) noexcept {
    return std::fabs(a - b) <= eps;
}

bool doubles_close(double a, double b, double eps = 1e-6) noexcept {
    return std::fabs(a - b) <= eps;
}

} // namespace

bool ClipModel::operator==(const ClipModel& other) const noexcept {
    if (clip_id != other.clip_id || kind != other.kind || name != other.name ||
        !doubles_close(start_beat, other.start_beat) ||
        !doubles_close(length_beats, other.length_beats) || audio_path != other.audio_path ||
        !doubles_close(source_offset_beats, other.source_offset_beats) ||
        !doubles_close(playback_rate, other.playback_rate) ||
        preserve_pitch != other.preserve_pitch || muted != other.muted ||
        follow_tempo != other.follow_tempo || !(source_tempo == other.source_tempo) ||
        !floats_close(gain_db, other.gain_db) ||
        !doubles_close(fade_in_beats, other.fade_in_beats) ||
        !doubles_close(fade_out_beats, other.fade_out_beats) ||
        notes.size() != other.notes.size() || controllers.size() != other.controllers.size()) {
        return false;
    }
    if (pitch_edit != other.pitch_edit &&
        (pitch_edit == nullptr || other.pitch_edit == nullptr || !(*pitch_edit == *other.pitch_edit))) {
        return false;
    }
    for (std::size_t l = 0; l < controllers.size(); ++l) {
        const ControllerLane& a = controllers[l];
        const ControllerLane& b = other.controllers[l];
        if (a.kind != b.kind || a.number != b.number || a.points.size() != b.points.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.points.size(); ++i) {
            if (a.points[i].point_id != b.points[i].point_id ||
                !doubles_close(a.points[i].beat, b.points[i].beat) ||
                !floats_close(a.points[i].value, b.points[i].value)) {
                return false;
            }
        }
    }
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const MidiNote& a = notes[i];
        const MidiNote& b = other.notes[i];
        if (a.note_id != b.note_id || a.pitch != b.pitch || a.velocity != b.velocity ||
            !doubles_close(a.start_beat, b.start_beat) ||
            !doubles_close(a.length_beats, b.length_beats) ||
            !floats_close(a.bend_start, b.bend_start) || !floats_close(a.bend_end, b.bend_end)) {
            return false;
        }
    }
    return true;
}

TrackModel* ProjectModel::find_track(std::uint32_t track_id) noexcept {
    for (TrackModel& t : tracks) {
        if (t.track_id == track_id) {
            return &t;
        }
    }
    return nullptr;
}

const TrackModel* ProjectModel::find_track(std::uint32_t track_id) const noexcept {
    for (const TrackModel& t : tracks) {
        if (t.track_id == track_id) {
            return &t;
        }
    }
    return nullptr;
}

ClipModel* ProjectModel::find_clip(std::uint32_t track_id, std::uint32_t clip_id) noexcept {
    TrackModel* track = find_track(track_id);
    if (track == nullptr) {
        return nullptr;
    }
    for (ClipModel& c : track->clips) {
        if (c.clip_id == clip_id) {
            return &c;
        }
    }
    return nullptr;
}

const ClipModel* ProjectModel::find_clip(std::uint32_t track_id,
                                         std::uint32_t clip_id) const noexcept {
    const TrackModel* track = find_track(track_id);
    if (track == nullptr) {
        return nullptr;
    }
    for (const ClipModel& c : track->clips) {
        if (c.clip_id == clip_id) {
            return &c;
        }
    }
    return nullptr;
}

float evaluate_automation_lane(const AutomationLane& lane, double beat) noexcept {
    if (lane.points.empty()) {
        return 0.5F;
    }
    if (beat <= lane.points.front().beat) {
        return std::clamp(lane.points.front().value, 0.0F, 1.0F);
    }
    if (beat >= lane.points.back().beat) {
        return std::clamp(lane.points.back().value, 0.0F, 1.0F);
    }
    for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
        const AutomationPoint& p0 = lane.points[i];
        const AutomationPoint& p1 = lane.points[i + 1];
        if (beat >= p0.beat && beat <= p1.beat) {
            const double span = p1.beat - p0.beat;
            if (span <= 1e-9) {
                return std::clamp(p1.value, 0.0F, 1.0F);
            }
            const auto t = static_cast<float>((beat - p0.beat) / span);
            return std::clamp(p0.value + t * (p1.value - p0.value), 0.0F, 1.0F);
        }
    }
    return std::clamp(lane.points.back().value, 0.0F, 1.0F);
}

AutomationLane* ProjectModel::find_automation_lane(std::uint32_t track_id,
                                                   std::uint32_t lane_id) noexcept {
    TrackModel* track = find_track(track_id);
    if (track == nullptr) {
        return nullptr;
    }
    for (AutomationLane& lane : track->automation_lanes) {
        if (lane.lane_id == lane_id) {
            return &lane;
        }
    }
    return nullptr;
}

const AutomationLane* ProjectModel::find_automation_lane(std::uint32_t track_id,
                                                         std::uint32_t lane_id) const noexcept {
    const TrackModel* track = find_track(track_id);
    if (track == nullptr) {
        return nullptr;
    }
    for (const AutomationLane& lane : track->automation_lanes) {
        if (lane.lane_id == lane_id) {
            return &lane;
        }
    }
    return nullptr;
}

MarkerModel* ProjectModel::find_marker(std::uint32_t marker_id) noexcept {
    for (MarkerModel& m : markers) {
        if (m.marker_id == marker_id) {
            return &m;
        }
    }
    return nullptr;
}

LyricLineModel* ProjectModel::find_lyric_line(std::uint32_t line_id) noexcept {
    for (LyricLineModel& l : lyrics) {
        if (l.line_id == line_id) {
            return &l;
        }
    }
    return nullptr;
}

const LyricLineModel* ProjectModel::find_lyric_line(std::uint32_t line_id) const noexcept {
    for (const LyricLineModel& l : lyrics) {
        if (l.line_id == line_id) {
            return &l;
        }
    }
    return nullptr;
}

const MarkerModel* ProjectModel::find_marker(std::uint32_t marker_id) const noexcept {
    for (const MarkerModel& m : markers) {
        if (m.marker_id == marker_id) {
            return &m;
        }
    }
    return nullptr;
}

bool ProjectModel::operator==(const ProjectModel& other) const noexcept {
    if (format_version != other.format_version || title != other.title ||
        !doubles_close(transport.bpm, other.transport.bpm) ||
        transport.time_sig_num != other.transport.time_sig_num ||
        transport.time_sig_den != other.transport.time_sig_den ||
        midi_mappings != other.midi_mappings || video != other.video || lyrics != other.lyrics ||
        transport.tempo_points != other.transport.tempo_points ||
        transport.signature_points != other.transport.signature_points ||
        transport.loop_enabled != other.transport.loop_enabled ||
        !doubles_close(transport.loop_start_beats, other.transport.loop_start_beats) ||
        !doubles_close(transport.loop_end_beats, other.transport.loop_end_beats) ||
        !floats_close(master.strip.gain_db, other.master.strip.gain_db) ||
        !floats_close(master.strip.pan, other.master.strip.pan) ||
        master.strip.mute != other.master.strip.mute || tracks.size() != other.tracks.size() ||
        markers.size() != other.markers.size()) {
        return false;
    }
    for (std::size_t i = 0; i < markers.size(); ++i) {
        const MarkerModel& a = markers[i];
        const MarkerModel& b = other.markers[i];
        if (a.marker_id != b.marker_id || !doubles_close(a.beat, b.beat) || a.name != b.name ||
            a.color_rgba != b.color_rgba) {
            return false;
        }
    }

    for (std::size_t i = 0; i < tracks.size(); ++i) {
        const TrackModel& a = tracks[i];
        const TrackModel& b = other.tracks[i];
        if (a.track_id != b.track_id || a.kind != b.kind || a.name != b.name ||
            a.color_rgba != b.color_rgba || !floats_close(a.strip.gain_db, b.strip.gain_db) ||
            !floats_close(a.strip.pan, b.strip.pan) || a.strip.mute != b.strip.mute ||
            a.strip.solo != b.strip.solo || a.instrument.has_value() != b.instrument.has_value() ||
            !(a.input == b.input) || a.armed != b.armed ||
            a.sends.size() != b.sends.size() || a.clips.size() != b.clips.size() ||
            a.automation_lanes.size() != b.automation_lanes.size()) {
            return false;
        }
        if (a.instrument.has_value()) {
            if (a.instrument->plugin_id != b.instrument->plugin_id ||
                a.instrument->params.size() != b.instrument->params.size()) {
                return false;
            }
            for (std::size_t p = 0; p < a.instrument->params.size(); ++p) {
                if (a.instrument->params[p].first != b.instrument->params[p].first ||
                    !floats_close(a.instrument->params[p].second, b.instrument->params[p].second)) {
                    return false;
                }
            }
        }
        for (std::size_t s = 0; s < a.sends.size(); ++s) {
            if (a.sends[s].aux_track_id != b.sends[s].aux_track_id ||
                a.sends[s].enabled != b.sends[s].enabled ||
                !floats_close(a.sends[s].gain_db, b.sends[s].gain_db) ||
                a.sends[s].pre_fader != b.sends[s].pre_fader) {
                return false;
            }
        }
        for (std::size_t c = 0; c < a.clips.size(); ++c) {
            if (!(a.clips[c] == b.clips[c])) {
                return false;
            }
        }
        for (std::size_t l = 0; l < a.automation_lanes.size(); ++l) {
            const AutomationLane& la = a.automation_lanes[l];
            const AutomationLane& lb = b.automation_lanes[l];
            if (la.lane_id != lb.lane_id || la.target_kind != lb.target_kind ||
                la.slot_index != lb.slot_index || la.param_id != lb.param_id ||
                la.enabled != lb.enabled || la.points.size() != lb.points.size()) {
                return false;
            }
            for (std::size_t k = 0; k < la.points.size(); ++k) {
                if (la.points[k].point_id != lb.points[k].point_id ||
                    !doubles_close(la.points[k].beat, lb.points[k].beat) ||
                    !floats_close(la.points[k].value, lb.points[k].value)) {
                    return false;
                }
            }
        }
    }
    return true;
}

ProjectModel make_first_playable_demo_project() {
    ProjectModel proj;
    proj.title = "Baccan First Playable Demo";
    proj.transport.bpm = 120.0;
    proj.transport.time_sig_num = 4;
    proj.transport.time_sig_den = 4;
    proj.transport.loop_enabled = true;
    proj.transport.loop_start_beats = 0.0;
    proj.transport.loop_end_beats = 16.0;

    // Track 1: Lead Synth (Instrument)
    TrackModel lead;
    lead.track_id = proj.next_track_id++; // 1
    lead.kind = TrackCategory::Instrument;
    lead.name = "Lead Synth";
    lead.color_rgba = 0xE0A030FF;
    lead.strip.gain_db = -1.5F;
    lead.strip.pan = -0.10F;
    lead.instrument = DeviceInstanceModel{proj.next_instance_id++,
                                          "builtin.basic_synth",
                                          {
                                              {0, 0.34F},  // Saw
                                              {1, 0.50F},  // 0 oct
                                              {2, 0.52F},  // +4 ct
                                              {3, 0.74F},  // Cutoff ~3.2 kHz
                                              {4, 0.28F},  // Resonance 28%
                                              {5, 0.72F},  // Filter Env +44%
                                              {6, 0.04F},  // Fast attack
                                              {7, 0.32F},  // Decay
                                              {8, 0.65F},  // Sustain
                                              {9, 0.28F},  // Release
                                              {10, 0.72F}, // Gain
                                              {11, 0.70F}, // Vel Sens
                                          },
                                          ""};

    // Track 2: Pluck Chords (Instrument)
    TrackModel pluck;
    pluck.track_id = proj.next_track_id++; // 2
    pluck.kind = TrackCategory::Instrument;
    pluck.name = "Pluck Chords";
    pluck.color_rgba = 0x4EA3D9FF;
    pluck.strip.gain_db = -3.0F;
    pluck.strip.pan = 0.15F;
    pluck.instrument = DeviceInstanceModel{proj.next_instance_id++,
                                           "builtin.basic_synth",
                                           {
                                               {0, 0.60F},  // Square
                                               {1, 0.50F},  // 0 oct
                                               {2, 0.48F},  // -4 ct
                                               {3, 0.64F},  // Cutoff ~1.6 kHz
                                               {4, 0.20F},  // Resonance 20%
                                               {5, 0.75F},  // Snappy filter env
                                               {6, 0.02F},  // Fast attack
                                               {7, 0.20F},  // Short decay
                                               {8, 0.25F},  // Low sustain
                                               {9, 0.25F},  // Release
                                               {10, 0.68F}, // Gain
                                               {11, 0.75F}, // Vel Sens
                                           },
                                           ""};

    // Track 3: Aux Reverb (Aux)
    TrackModel aux_rev;
    aux_rev.track_id = proj.next_track_id++; // 3
    aux_rev.kind = TrackCategory::Aux;
    aux_rev.name = "Aux Reverb";
    aux_rev.color_rgba = 0x408CE6FF;
    aux_rev.strip.gain_db = -2.0F;
    aux_rev.inserts[0] = DeviceInstanceModel{proj.next_instance_id++,
                                             "builtin.reverb",
                                             {
                                                 {0, 0.78F}, // Room Size
                                                 {1, 0.38F}, // Damping
                                                 {2, 1.00F}, // Stereo Width
                                                 {3, 1.00F}, // 100 % wet on Aux
                                             },
                                             ""};

    // Track 4: Aux Delay (Aux)
    TrackModel aux_dly;
    aux_dly.track_id = proj.next_track_id++; // 4
    aux_dly.kind = TrackCategory::Aux;
    aux_dly.name = "Aux Delay";
    aux_dly.color_rgba = 0x7A68C8FF;
    aux_dly.strip.gain_db = -4.0F;
    aux_dly.inserts[0] = DeviceInstanceModel{proj.next_instance_id++,
                                             "builtin.delay",
                                             {
                                                 {0, 0.43F}, // ~375 ms dotted-eighth delay
                                                 {1, 0.40F}, // Feedback
                                                 {2, 0.65F}, // High-Cut
                                                 {3, 1.00F}, // 100 % wet on Aux
                                             },
                                             ""};

    // Wire Sends: Lead -> Aux Reverb (-5 dB) & Aux Delay (-9 dB)
    lead.sends.push_back(SendModel{aux_rev.track_id, true, -5.0F, false});
    lead.sends.push_back(SendModel{aux_dly.track_id, true, -9.0F, false});

    // Wire Sends: Pluck -> Aux Reverb (-7 dB) & Aux Delay (-6 dB)
    pluck.sends.push_back(SendModel{aux_rev.track_id, true, -7.0F, false});
    pluck.sends.push_back(SendModel{aux_dly.track_id, true, -6.0F, false});

    // Lead Melody MIDI Clip (4 bars = 16 beats: A minor / F / C / G motif)
    ClipModel lead_clip;
    lead_clip.clip_id = proj.next_clip_id++;
    lead_clip.kind = ClipKind::Midi;
    lead_clip.name = "Baccan Lead Motif";
    lead_clip.start_beat = 0.0;
    lead_clip.length_beats = 16.0;

    struct RawNote {
        std::uint8_t pitch;
        std::uint8_t vel;
        double start;
        double len;
    };
    constexpr std::array<RawNote, 16> kLeadNotes{{
        // Bar 1 (Am): A4 - C5 - E5 - G5 - E5
        {69, 105, 0.0, 0.75},
        {72, 100, 1.0, 0.75},
        {76, 112, 2.0, 1.25},
        {79, 98, 3.5, 0.45},
        // Bar 2 (F): F5 - E5 - C5 - A4
        {77, 110, 4.0, 1.25},
        {76, 100, 5.5, 0.45},
        {72, 102, 6.0, 0.90},
        {69, 95, 7.0, 0.90},
        // Bar 3 (C): G4 - C5 - E5 - G5
        {67, 102, 8.0, 0.75},
        {72, 106, 9.0, 0.75},
        {76, 114, 10.0, 1.25},
        {79, 118, 11.5, 0.45},
        // Bar 4 (G): D5 - B4 - G4 - A4
        {74, 110, 12.0, 1.25},
        {71, 100, 13.5, 0.45},
        {67, 98, 14.0, 0.90},
        {69, 108, 15.0, 0.95},
    }};
    for (const RawNote& rn : kLeadNotes) {
        lead_clip.notes.push_back(
            MidiNote{proj.next_note_id++, rn.pitch, rn.vel, rn.start, rn.len});
    }
    lead.clips.push_back(std::move(lead_clip));

    // Pluck Chords MIDI Clip (4 bars = 16 beats: Am - F - C - G progression)
    ClipModel chord_clip;
    chord_clip.clip_id = proj.next_clip_id++;
    chord_clip.kind = ClipKind::Midi;
    chord_clip.name = "Harmonic Progression";
    chord_clip.start_beat = 0.0;
    chord_clip.length_beats = 16.0;

    constexpr std::array<std::array<std::uint8_t, 3>, 4> kChords{{
        {{57, 60, 64}}, // Am (A3, C4, E4)
        {{53, 57, 60}}, // F  (F3, A3, C4)
        {{48, 55, 60}}, // C  (C3, G3, C4)
        {{55, 59, 62}}, // G  (G3, B3, D4)
    }};
    for (std::size_t bar = 0; bar < kChords.size(); ++bar) {
        const double bar_start = static_cast<double>(bar) * 4.0;
        // Rhythmic chord stabs at beat 0, 1.5, 3.0 of each bar
        for (const double offset : {0.0, 1.5, 3.0}) {
            const double len = (offset < 2.5) ? 1.0 : 0.85;
            for (const std::uint8_t pitch : kChords[bar]) {
                chord_clip.notes.push_back(
                    MidiNote{proj.next_note_id++, pitch, 88, bar_start + offset, len});
            }
        }
    }
    pluck.clips.push_back(std::move(chord_clip));

    proj.tracks.push_back(std::move(lead));
    proj.tracks.push_back(std::move(pluck));
    proj.tracks.push_back(std::move(aux_rev));
    proj.tracks.push_back(std::move(aux_dly));
    return proj;
}

} // namespace baccan::core

namespace baccan::core {

bool ProjectModel::can_route_to(std::uint32_t track_id, std::uint32_t output_id) const noexcept {
    const TrackModel* src = find_track(track_id);
    if (src == nullptr || !src->can_route_output()) {
        return false;
    }
    if (output_id == 0) {
        return true;
    }
    if (output_id == track_id) {
        return false;
    }
    const TrackModel* dst = find_track(output_id);
    if (dst == nullptr || dst->kind != TrackCategory::Group) {
        return false;
    }
    // Walk the existing output chain of the target: reaching `track_id` would close a loop.
    std::uint32_t cur = output_id;
    for (std::size_t guard = 0; cur != 0 && guard <= tracks.size(); ++guard) {
        if (cur == track_id) {
            return false;
        }
        const TrackModel* t = find_track(cur);
        cur = t != nullptr ? t->output_track_id : 0;
    }
    return true;
}

bool ProjectModel::can_sidechain(std::uint32_t track_id, std::uint32_t key_track_id) const noexcept {
    if (key_track_id == 0 || key_track_id == track_id) {
        return false;
    }
    const TrackModel* key = find_track(key_track_id);
    if (key == nullptr || !key->is_source()) {
        return false;
    }
    if (track_id == 0) {
        return true; // Master inserts run after every Source
    }
    const TrackModel* consumer = find_track(track_id);
    if (consumer == nullptr) {
        return false;
    }
    if (!consumer->is_source()) {
        return true; // Groups and Aux run after every Source
    }
    // Source <- Source: reject when `track_id` is already (transitively) a key of `key_track_id`.
    std::vector<std::uint32_t> pending{key_track_id};
    std::vector<std::uint32_t> seen;
    while (!pending.empty()) {
        const std::uint32_t cur = pending.back();
        pending.pop_back();
        if (std::ranges::find(seen, cur) != seen.end()) {
            continue;
        }
        seen.push_back(cur);
        const TrackModel* t = find_track(cur);
        if (t == nullptr) {
            continue;
        }
        for (const auto& ins : t->inserts) {
            if (ins.has_value() && ins->sidechain_track_id != 0) {
                if (ins->sidechain_track_id == track_id) {
                    return false;
                }
                pending.push_back(ins->sidechain_track_id);
            }
        }
    }
    return true;
}

bool ProjectModel::sanitize_routing() noexcept {
    bool changed = false;
    for (TrackModel& t : tracks) {
        if (t.frozen && !t.is_source()) {
            t.frozen = false;
            t.frozen_clips.clear();
            changed = true;
        }
    }
    // Sidechain keys (checked per insert against the keys that remain)
    for (TrackModel& t : tracks) {
        for (auto& ins : t.inserts) {
            if (ins.has_value() && ins->sidechain_track_id != 0 &&
                !can_sidechain(t.track_id, ins->sidechain_track_id)) {
                ins->sidechain_track_id = 0;
                changed = true;
            }
        }
    }
    for (auto& ins : master.inserts) {
        if (ins.has_value() && ins->sidechain_track_id != 0 && !can_sidechain(0, ins->sidechain_track_id)) {
            ins->sidechain_track_id = 0;
            changed = true;
        }
    }
    for (TrackModel& t : tracks) {
        if (t.output_track_id == 0) {
            continue;
        }
        const TrackModel* dst = find_track(t.output_track_id);
        if (!t.can_route_output() || dst == nullptr || dst->kind != TrackCategory::Group ||
            t.output_track_id == t.track_id) {
            t.output_track_id = 0;
            changed = true;
        }
    }
    // Break loops: a chain longer than the track count never reaches the Master.
    for (TrackModel& t : tracks) {
        std::uint32_t cur = t.output_track_id;
        std::size_t steps = 0;
        while (cur != 0 && steps <= tracks.size()) {
            const TrackModel* n = find_track(cur);
            cur = n != nullptr ? n->output_track_id : 0;
            ++steps;
        }
        if (cur != 0) {
            t.output_track_id = 0;
            changed = true;
        }
    }
    return changed;
}

} // namespace baccan::core

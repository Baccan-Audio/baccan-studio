#include "core/pitch_edit.hpp"

#include "core/audio_stretch.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace baccan::core {

using nlohmann::json;

double ClipTuneMap::window_start() const noexcept {
    return std::clamp(offset_s, 0.0, source_duration_s);
}

double ClipTuneMap::window_end() const noexcept {
    return std::clamp(offset_s + clip_length_s * rate, window_start(), source_duration_s);
}

ClipTuneMap clip_tune_map(const ClipModel& clip, const TempoMap& map) {
    ClipTuneMap m;
    m.clip_start_s = map.seconds_at(clip.start_beat);
    m.clip_length_s = std::max(0.0, map.seconds_at(clip.start_beat + clip.length_beats) - m.clip_start_s);
    if (clip_follows_tempo(clip)) { // D-022: the source itself, at the speed the tempo asks for
        m.follow = std::make_shared<const ClipTimeline>(clip, map);
        m.offset_s = m.follow->source_at_beat(clip.start_beat);
        const double end_s = m.follow->source_at_beat(clip.start_beat + clip.length_beats);
        const double rate = m.clip_length_s > 1e-9 ? (end_s - m.offset_s) / m.clip_length_s : 1.0;
        m.rate = rate > 1e-6 && std::fabs(rate - 1.0) >= 1e-6 ? rate : 1.0;
        m.transpose_semitones = clip.preserve_pitch ? 0.0 : 12.0 * std::log2(m.rate);
        if (clip.audio_buffer != nullptr && clip.audio_buffer->sample_rate > 0) {
            m.source_duration_s = static_cast<double>(clip.audio_buffer->frame_count()) /
                                  static_cast<double>(clip.audio_buffer->sample_rate);
        }
        return m;
    }
    const ClipReadParams read = clip_read_params(clip);
    const bool varispeed = read.read_rate != 1.0;
    m.rate = std::clamp(clip.playback_rate, 0.25, 4.0);
    if (std::fabs(m.rate - 1.0) < 1e-4) {
        m.rate = 1.0; // as clip_read_params does
    }
    m.buffer_scale = varispeed ? 1.0 : m.rate;
    m.transpose_semitones = varispeed ? 12.0 * std::log2(m.rate) : 0.0;
    m.offset_s = read.offset_beats_in_buffer * 60.0 / map.base_bpm() * m.buffer_scale;
    if (clip.audio_buffer != nullptr && clip.audio_buffer->sample_rate > 0) {
        m.source_duration_s = static_cast<double>(clip.audio_buffer->frame_count()) /
                              static_cast<double>(clip.audio_buffer->sample_rate) * m.buffer_scale;
    }
    return m;
}

tune::Scale tune_scale_of(const MusicalKey& key) noexcept {
    return {static_cast<std::uint8_t>(((key.tonic_pc % 12) + 12) % 12),
            key.mode == KeyMode::Minor ? tune::ScaleType::NaturalMinor : tune::ScaleType::Major};
}

std::uint16_t chord_pitch_mask(const ChordSpan& chord) noexcept {
    if (chord.no_chord) {
        return 0;
    }
    std::array<int, 4> tones{0, 4, 7, -1};
    switch (chord.quality) {
    case ChordQuality::Major: break;
    case ChordQuality::Minor: tones = {0, 3, 7, -1}; break;
    case ChordQuality::Diminished: tones = {0, 3, 6, -1}; break;
    case ChordQuality::Sus2: tones = {0, 2, 7, -1}; break;
    case ChordQuality::Sus4: tones = {0, 5, 7, -1}; break;
    case ChordQuality::Major7: tones = {0, 4, 7, 11}; break;
    case ChordQuality::Minor7: tones = {0, 3, 7, 10}; break;
    case ChordQuality::Dominant7: tones = {0, 4, 7, 10}; break;
    case ChordQuality::HalfDiminished7: tones = {0, 3, 6, 10}; break;
    case ChordQuality::Diminished7: tones = {0, 3, 6, 9}; break;
    }
    unsigned mask = 0;
    for (const int tone : tones) {
        if (tone >= 0) {
            mask |= 1U << static_cast<unsigned>((((chord.root_pc + tone) % 12) + 12) % 12);
        }
    }
    return static_cast<std::uint16_t>(mask);
}

json pitch_edit_to_json(const tune::PitchEdit& edit) {
    json notes = json::array();
    for (const tune::EditNote& n : edit.notes) {
        json j{
            {"id", n.id},
            {"start_s", n.source_start_s},
            {"end_s", n.source_end_s},
            {"pitch", n.detected_midi},
        };
        if (n.is_moved()) {
            j["out_start_s"] = n.start_s;
            j["out_end_s"] = n.end_s;
        }
        const auto put = [&j](const char* key, float value, float fallback) {
            if (value != fallback) {
                j[key] = value;
            }
        };
        put("offset_cents", n.offset_cents, 0.0F);
        put("correction", n.correction, 0.0F);
        put("drift", n.drift_scale, 1.0F);
        put("vibrato", n.vibrato_scale, 1.0F);
        put("formant_cents", n.formant_cents, 0.0F);
        put("gain_db", n.gain_db, 0.0F);
        // What the analysis measured, for the inspector.
        put("vibrato_hz", n.vibrato_rate_hz, 0.0F);
        put("vibrato_cents", n.vibrato_depth_cents, 0.0F);
        put("drift_cents", n.drift_cents, 0.0F);
        put("level_db", n.level_db, -120.0F);
        put("confidence", n.confidence, 0.0F);
        if (n.is_glide) {
            j["glide"] = true;
        }
        if (n.hard) {
            j["hard"] = true;
        }
        if (n.unpitched) {
            j["unpitched"] = true;
        }
        notes.push_back(std::move(j));
    }
    json out{{"duration_s", edit.source_duration_s}, {"next_id", edit.next_note_id}, {"notes", std::move(notes)}};
    if (!(edit.scale == tune::Scale{})) {
        out["key"] = edit.scale.key;
        out["scale"] = tune::scale_type_slug(edit.scale.type);
    }
    if (!edit.detection.is_default()) { // older projects (and Normal) have none
        out["detection"] = detection_to_json(edit.detection);
    }
    return out;
}

json detection_to_json(const tune::DetectionSettings& d) {
    // Every value is written (the preset name is informational), so a later change of a preset's
    // values never changes the notes of a saved project.
    json out = json::object();
    const float values[] = {d.min_note_seconds, d.unvoiced_bias, d.min_level_db, d.split_cents,
                            d.merge_cents,      d.edge_extend_seconds, d.edge_level_db};
    out["preset"] = tune::detection_preset_slug(tune::preset_of(d));
    for (int i = 0; i < tune::kDetectionFieldCount; ++i) {
        out[tune::detection_field_slug(i)] = values[i];
    }
    return out;
}

tune::DetectionSettings detection_from_json(const json& in, tune::DetectionSettings base) {
    if (!in.is_object()) {
        return base;
    }
    if (const auto it = in.find("preset"); it != in.end() && it->is_string()) {
        if (const auto p = tune::parse_detection_preset(it->get<std::string>());
            p.has_value() && *p != tune::DetectionPreset::Custom) {
            base = tune::detection_preset(*p);
        }
    }
    float* fields[] = {&base.min_note_seconds, &base.unvoiced_bias, &base.min_level_db, &base.split_cents,
                       &base.merge_cents,      &base.edge_extend_seconds, &base.edge_level_db};
    for (int i = 0; i < tune::kDetectionFieldCount; ++i) {
        const auto it = in.find(tune::detection_field_slug(i));
        if (it != in.end() && it->is_number()) {
            *fields[i] = static_cast<float>(std::clamp(it->get<double>(), -1e6, 1e6));
        }
    }
    return tune::clamp(base);
}

std::shared_ptr<const tune::PitchEdit> pitch_edit_from_json(const json& in) {
    if (!in.is_object()) {
        return nullptr;
    }
    // Wrong types are read as the default: a hand-edited file must never stop the project loading.
    const auto number = [](const json& j, const char* key, double fallback) {
        const auto it = j.find(key);
        return it != j.end() && it->is_number() ? it->get<double>() : fallback;
    };
    const auto small = [&number](const json& j, const char* key, double fallback) {
        return static_cast<float>(std::clamp(number(j, key, fallback), -1e9, 1e9));
    };
    const auto id_of = [&number](const json& j, const char* key) {
        return static_cast<std::uint32_t>(std::clamp(number(j, key, 0.0), 0.0, 4.0e9));
    };
    auto edit = std::make_shared<tune::PitchEdit>();
    edit->source_duration_s = number(in, "duration_s", 0.0);
    edit->scale.key = static_cast<std::uint8_t>(std::clamp(number(in, "key", 0.0), 0.0, 11.0));
    if (const auto it = in.find("scale"); it != in.end() && it->is_string()) {
        edit->scale.type = tune::parse_scale_type(it->get<std::string>()).value_or(tune::ScaleType::Chromatic);
    }
    edit->next_note_id = std::max(1U, id_of(in, "next_id"));
    if (const auto it = in.find("detection"); it != in.end()) {
        edit->detection = detection_from_json(*it, tune::DetectionSettings{});
    }
    if (const auto it = in.find("notes"); it != in.end() && it->is_array()) {
        for (const json& j : *it) {
            if (!j.is_object()) {
                continue;
            }
            tune::EditNote n;
            n.id = id_of(j, "id");
            n.source_start_s = number(j, "start_s", 0.0);
            n.source_end_s = number(j, "end_s", 0.0);
            n.detected_midi = number(j, "pitch", 60.0);
            n.start_s = number(j, "out_start_s", n.source_start_s);
            n.end_s = number(j, "out_end_s", n.source_end_s);
            n.offset_cents = small(j, "offset_cents", 0.0);
            n.correction = small(j, "correction", 0.0);
            n.drift_scale = small(j, "drift", 1.0);
            n.vibrato_scale = small(j, "vibrato", 1.0);
            n.formant_cents = small(j, "formant_cents", 0.0);
            n.gain_db = small(j, "gain_db", 0.0);
            n.vibrato_rate_hz = small(j, "vibrato_hz", 0.0);
            n.vibrato_depth_cents = small(j, "vibrato_cents", 0.0);
            n.drift_cents = small(j, "drift_cents", 0.0);
            n.level_db = small(j, "level_db", -120.0);
            n.confidence = small(j, "confidence", 0.0);
            const auto glide = j.find("glide");
            n.is_glide = glide != j.end() && glide->is_boolean() && glide->get<bool>();
            const auto hard = j.find("hard");
            n.hard = hard != j.end() && hard->is_boolean() && hard->get<bool>();
            const auto unpitched = j.find("unpitched");
            n.unpitched = unpitched != j.end() && unpitched->is_boolean() && unpitched->get<bool>();
            edit->notes.push_back(n);
        }
    }
    tune::sanitize(*edit);
    return edit;
}

} // namespace baccan::core

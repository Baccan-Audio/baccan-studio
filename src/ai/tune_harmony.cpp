#include "ai/tune_harmony.hpp"

#include "core/pitch_edit.hpp"
#include "core/project_harmony.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>

namespace baccan::ai {

namespace tune = baccan::tune;

namespace {

constexpr std::array<std::uint32_t, kMaxHarmonyVoices> kVoiceColors{
    0x4FA3E0FFU, 0x9A6FD0FFU, 0x5CC08AFFU, 0xE07A5FFFU, 0x3FC1C9FFU, 0xD96BA0FFU, 0xB5C95AFFU, 0x7C8CE0FFU};

tune::HarmonyInterval steps(int amount) {
    return {tune::IntervalKind::Diatonic, amount};
}

HarmonyResult refuse(const char* code, std::string message) {
    HarmonyResult out;
    out.error_code = code;
    out.error = std::move(message);
    return out;
}

/// The key the melody itself suggests, from the notes the clip plays.
std::optional<core::KeyEstimate> melody_key(const core::ClipModel& clip, const core::TempoMap& tempo,
                                            const core::ClipTuneMap& map, const tune::PitchEdit& lead) {
    std::vector<core::MidiNote> notes;
    for (const tune::EditNote& n : lead.notes) {
        const double from = std::max(n.start_s, map.window_start());
        const double to = std::min(n.end_s, map.window_end());
        if (to - from <= 1e-6 || n.unpitched || n.gain_db <= tune::kMinNoteGainDb) {
            continue;
        }
        const double heard =
            tune::target_midi(n, lead.scale, map.transpose_semitones) + map.transpose_semitones;
        core::MidiNote m;
        m.note_id = n.id;
        m.pitch = static_cast<std::uint8_t>(std::clamp(std::lround(heard), 0L, 127L));
        m.start_beat = std::max(0.0, map.beat_at_source(tempo, from) - clip.start_beat);
        m.length_beats = std::max(1e-3, map.beat_at_source(tempo, to) - clip.start_beat - m.start_beat);
        notes.push_back(m);
    }
    if (notes.empty()) {
        return std::nullopt;
    }
    return core::analyze_harmony(notes, tempo.beats_per_bar_at(clip.start_beat)).key;
}

} // namespace

const std::vector<HarmonyPreset>& harmony_presets() {
    // Interval, level, pan, formant.
    static const std::vector<HarmonyPreset> kPresets{
        {"third_above", "Third above", {{steps(2), -6.0F, 0.25F, 0.0F, {}}}},
        {"third_below", "Third below", {{steps(-2), -6.0F, -0.25F, 0.0F, {}}}},
        {"third_and_fifth",
         "Third and fifth above",
         {{steps(2), -6.0F, -0.35F, 0.0F, {}}, {steps(4), -8.0F, 0.35F, 0.0F, {}}}},
        {"wide",
         "Third above, fifth below",
         {{steps(2), -7.0F, 0.4F, 0.0F, {}}, {steps(-4), -7.0F, -0.4F, 0.0F, {}}}},
        {"choir",
         "Small choir",
         {{steps(2), -8.0F, -0.5F, 60.0F, {}},
          {steps(4), -10.0F, 0.5F, 100.0F, {}},
          {steps(-7), -9.0F, 0.0F, -120.0F, {}}}},
        {"octaves", "Octaves", {{steps(-7), -8.0F, 0.0F, 0.0F, {}}, {steps(7), -12.0F, 0.0F, 0.0F, {}}}},
        {"doubles",
         "Doubled lead",
         {{steps(0), -7.0F, -0.7F, 80.0F, "double left"}, {steps(0), -7.0F, 0.7F, -80.0F, "double right"}}},
    };
    return kPresets;
}

const HarmonyPreset* find_harmony_preset(std::string_view slug) {
    for (const HarmonyPreset& p : harmony_presets()) {
        if (slug == p.slug) {
            return &p;
        }
    }
    return nullptr;
}

const char* harmony_key_source_id(HarmonyKeySource source) noexcept {
    switch (source) {
    case HarmonyKeySource::Project: return "project";
    case HarmonyKeySource::ClipScale: return "clip_scale";
    case HarmonyKeySource::Melody: return "melody";
    }
    return "project";
}

const char* harmony_key_source_text(HarmonyKeySource source) noexcept {
    switch (source) {
    case HarmonyKeySource::Project: return "from the project's MIDI";
    case HarmonyKeySource::ClipScale: return "the clip's scale";
    case HarmonyKeySource::Melody: return "from this melody";
    }
    return "";
}

std::string HarmonySuggestion::progression() const {
    std::string out;
    for (const HarmonyChord& c : chords) {
        if (!out.empty()) {
            out += "  ";
        }
        out += c.symbol;
    }
    return out;
}

HarmonySuggestion suggest_harmony(const core::ProjectModel& project, std::uint32_t track_id, std::uint32_t clip_id,
                                  const tune::PitchEdit* lead) {
    HarmonySuggestion out;
    const core::ClipModel* clip = project.find_clip(track_id, clip_id);
    if (clip == nullptr || clip->kind != core::ClipKind::Audio) {
        out.warnings.emplace_back("there is no such audio clip");
        return out;
    }
    const core::TempoMap tempo = project.transport.tempo_map();
    const core::ClipTuneMap map = core::clip_tune_map(*clip, tempo);
    const auto add = [&out](tune::Scale scale, HarmonyKeySource source, double confidence) {
        if (std::none_of(out.keys.begin(), out.keys.end(), [&](const HarmonyKey& k) { return k.scale == scale; })) {
            out.keys.push_back({scale, source, confidence});
        }
    };

    // The project's analysed key and chords (MIDI clips; drums and muted tracks left out).
    const core::ProjectHarmony context = core::analyze_project_harmony(project);
    if (context.tonality.has_value()) {
        core::MusicalKey key = *context.tonality;
        if (context.key_sections.size() == 2 &&
            tempo.bar_at(clip->start_beat).bar >= context.key_sections[1].first_bar) {
            key = context.key_sections[1].tonality; // the clip starts after the key change
        }
        add(core::tune_scale_of(key), HarmonyKeySource::Project, context.key_confidence);
    } else {
        out.warnings.emplace_back("the project has no MIDI that names a key");
    }
    if (lead != nullptr && tune::is_seven_note(lead->scale.type)) {
        add(lead->scale, HarmonyKeySource::ClipScale, 1.0);
    }
    if (lead != nullptr) {
        if (const auto estimate = melody_key(*clip, tempo, map, *lead); estimate && estimate->key) {
            add(core::tune_scale_of(*estimate->key), HarmonyKeySource::Melody, estimate->confidence);
        }
    }

    for (const core::ChordSpan& span : context.chords) {
        const std::uint16_t mask = core::chord_pitch_mask(span);
        if (mask == 0 || span.implied || span.confidence < kMinHarmonyChordConfidence) {
            continue;
        }
        HarmonyChord chord;
        chord.region = {map.source_at_beat(tempo, span.start_beat),
                        map.source_at_beat(tempo, span.start_beat + span.length_beats), mask};
        if (chord.region.to_s <= map.window_start() || chord.region.from_s >= map.window_end()) {
            continue;
        }
        chord.symbol = span.symbol;
        chord.start_beat = span.start_beat;
        chord.length_beats = span.length_beats;
        out.chords.push_back(std::move(chord));
    }
    if (out.chords.empty()) {
        out.warnings.emplace_back("no clear chords in the project's MIDI under this clip");
    }
    return out;
}

HarmonyResult create_harmony(core::CommandBus& bus, std::uint32_t track_id, std::uint32_t clip_id,
                             const core::CommandBus::PitchSeed& seed, const HarmonyRequest& request) {
    if (request.voices.empty() || request.voices.size() > kMaxHarmonyVoices) {
        return refuse("bad_request", "Give 1 to " + std::to_string(kMaxHarmonyVoices) + " voices.");
    }
    for (const HarmonyVoice& v : request.voices) {
        if (!tune::is_valid(v.interval)) {
            return refuse("bad_request", "An interval is out of range (two octaves).");
        }
        if (!(v.gain_db >= kMinHarmonyGainDb && v.gain_db <= kMaxHarmonyGainDb) ||
            !(v.pan >= -1.0F && v.pan <= 1.0F) ||
            !(std::fabs(v.formant_cents) <= tune::kMaxFormantCents)) {
            return refuse("bad_request", "A voice's level (-60..12 dB), pan (-1..1) or formant is out of range.");
        }
    }
    if (!(request.timing_ms >= 0.0F && request.timing_ms <= kMaxHarmonyTimingMs) ||
        !(request.pitch_cents >= 0.0F && request.pitch_cents <= kMaxHarmonyDetuneCents)) {
        return refuse("bad_request", "timing_ms is 0..100 and pitch_cents 0..50.");
    }
    if (request.key.has_value() && request.key->key > 11) {
        return refuse("bad_key", "The key is out of range.");
    }
    const core::ProjectModel& project = bus.model();
    const core::TrackModel* track = project.find_track(track_id);
    const core::ClipModel* clip = project.find_clip(track_id, clip_id);
    if (track == nullptr || clip == nullptr || clip->kind != core::ClipKind::Audio || clip->audio_buffer == nullptr) {
        return refuse("not_an_audio_clip", "There is no such audio clip (or its file is missing).");
    }
    const std::shared_ptr<const tune::PitchEdit> lead = clip->pitch_edit != nullptr ? clip->pitch_edit : seed;
    if (lead == nullptr) {
        return refuse("not_analysed", "The clip has no notes yet: analyse it first.");
    }
    const core::TempoMap tempo = project.transport.tempo_map();
    const core::ClipTuneMap map = core::clip_tune_map(*clip, tempo);
    if (std::none_of(lead->notes.begin(), lead->notes.end(), [&](const tune::EditNote& n) {
            return n.end_s > map.window_start() + 1e-6 && n.start_s < map.window_end() - 1e-6;
        })) {
        return refuse("no_notes", "The clip plays no note to harmonise.");
    }
    const bool needs_key = std::any_of(request.voices.begin(), request.voices.end(),
                                       [](const HarmonyVoice& v) { return !v.interval.is_parallel(); });
    if (needs_key && !(request.key.has_value() && tune::is_seven_note(request.key->type))) {
        return refuse("bad_key",
                      "Thirds, fifths and other steps of the key need a seven-note scale (major, minor or a mode).");
    }

    tune::HarmonyContext context;
    context.key = request.key.value_or(lead->scale);
    context.transpose = map.transpose_semitones;
    context.rate = map.rate;
    context.seed = request.seed;
    if (request.follow_chords) {
        for (const HarmonyChord& c : suggest_harmony(project, track_id, clip_id, nullptr).chords) {
            context.chords.push_back(c.region);
        }
    }
    std::vector<tune::HarmonyVoiceSettings> settings;
    settings.reserve(request.voices.size());
    for (const HarmonyVoice& v : request.voices) {
        settings.push_back({v.interval, v.formant_cents, request.timing_ms, request.pitch_cents});
    }
    std::vector<tune::HarmonyVoiceEdit> edits = tune::make_harmony_voices(*lead, context, settings);

    std::vector<core::CommandBus::HarmonyTrackSpec> specs;
    for (std::size_t i = 0; i < edits.size(); ++i) {
        const HarmonyVoice& voice = request.voices[i];
        std::string label = voice.name;
        if (label.empty()) {
            label = tune::interval_name(voice.interval);
            label.front() = static_cast<char>(std::tolower(static_cast<unsigned char>(label.front())));
        }
        core::CommandBus::HarmonyTrackSpec spec;
        spec.track_name = track->name + " (" + label + ")";
        spec.clip_name = clip->name + " (" + label + ")";
        spec.color_rgba = kVoiceColors[i % kVoiceColors.size()];
        spec.gain_db = voice.gain_db;
        spec.pan = voice.pan;
        spec.pitch_edit = std::make_shared<const tune::PitchEdit>(std::move(edits[i].edit));
        specs.push_back(std::move(spec));
    }

    HarmonyResult out;
    out.notes = lead->notes.size();
    out.chords = context.chords.size();
    // The command replaces the model, so nothing read from it above is used after this.
    const std::string group = request.group ? track->name + " harmony" : std::string{};
    const core::CommandBus::HarmonyTracksResult made = bus.create_harmony_tracks(track_id, clip_id, specs, group);
    if (made.voices.size() != specs.size()) {
        return refuse("rejected", "The project did not accept the new tracks.");
    }
    out.group_track_id = made.group_track_id;
    for (std::size_t i = 0; i < made.voices.size(); ++i) {
        out.voices.push_back({made.voices[i].track_id, made.voices[i].clip_id, specs[i].track_name, request.voices[i],
                              edits[i].chord_adjusted});
    }
    return out;
}

HarmonyRenderProgress harmony_render_progress(const audio::TuneRenderService& renderer,
                                              const std::vector<std::pair<std::uint32_t, std::uint32_t>>& clips) {
    HarmonyRenderProgress out;
    out.total = clips.size();
    float sum = 0.0F;
    for (const auto& [track, clip] : clips) {
        const audio::TuneRenderStatus s = renderer.status(track, clip);
        if (s.pending()) {
            sum += s.state == audio::TuneRenderState::Rendering ? s.progress : 0.0F;
        } else {
            sum += 1.0F;
            if (s.state == audio::TuneRenderState::Failed) {
                ++out.failed;
            } else {
                ++out.ready;
            }
        }
    }
    out.progress = clips.empty() ? 1.0F : sum / static_cast<float>(clips.size());
    return out;
}

} // namespace baccan::ai

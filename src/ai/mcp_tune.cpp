#include "ai/mcp_tune.hpp"

#include "ai/tune_harmony.hpp"
#include "ai/tune_vocoder.hpp"
#include "core/pitch_edit.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <vector>

namespace baccan::ai {

using nlohmann::json;
namespace tune = baccan::tune;

namespace {

constexpr const char* kDetectionKeys[] = {"min_note_seconds", "unvoiced_bias", "min_level_db", "split_cents",
                                          "merge_cents", "edge_extend_seconds", "edge_level_db"};

TuneReply fail(const std::string& code, const std::string& message, const std::string& hint = {}) {
    return {json{{"ok", false}, {"error", {{"code", code}, {"message", message}, {"hint", hint}}}}, true};
}

// ---- Arguments (a wrong type is reported, never thrown) -----------------------------------------

std::optional<std::uint32_t> uint_arg(const json& a, const char* key) {
    const auto it = a.find(key);
    if (it == a.end() || !it->is_number_integer()) {
        return std::nullopt;
    }
    const auto v = it->get<std::int64_t>();
    return v >= 0 && v <= 0xFFFFFFFFLL ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(v)) : std::nullopt;
}

std::optional<double> number_arg(const json& a, const char* key) {
    const auto it = a.find(key);
    if (it == a.end() || !it->is_number()) {
        return std::nullopt;
    }
    const double v = it->get<double>();
    return std::isfinite(v) && std::fabs(v) < 1e9 ? std::optional<double>(v) : std::nullopt;
}

bool bool_arg(const json& a, const char* key) {
    const auto it = a.find(key);
    return it != a.end() && it->is_boolean() && it->get<bool>();
}

/// `note_ids` (array) and / or `note_id`.
std::vector<std::uint32_t> ids_arg(const json& a) {
    std::vector<std::uint32_t> ids;
    if (const auto it = a.find("note_ids"); it != a.end() && it->is_array()) {
        for (const json& v : *it) {
            if (v.is_number_integer() && v.get<std::int64_t>() > 0) {
                ids.push_back(static_cast<std::uint32_t>(v.get<std::int64_t>()));
            }
        }
    }
    if (const auto one = uint_arg(a, "note_id")) {
        ids.push_back(*one);
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

// ---- The clip a call is about --------------------------------------------------------------------

struct Target {
    std::uint32_t track_id = 0;
    std::uint32_t clip_id = 0;
    const core::ClipModel* clip = nullptr;
    core::ClipTuneMap map;
    audio::TuneStatus analysis;
    /// The edit in effect: the clip's own, else the unedited one from the analysis, else null.
    std::shared_ptr<const tune::PitchEdit> edit;
    std::shared_ptr<const tune::PitchEdit> seed;
    tune::DetectionSettings detection; ///< the clip's (Normal without an edit)

    [[nodiscard]] const tune::PitchContour* contour() const {
        return analysis.result != nullptr ? &analysis.result->contour : nullptr;
    }
};

std::optional<Target> find_target(std::uint32_t track_id, std::uint32_t clip_id, TuneContext& ctx) {
    const core::ClipModel* clip = ctx.bus.model().find_clip(track_id, clip_id);
    if (clip == nullptr || clip->kind != core::ClipKind::Audio || clip->audio_buffer == nullptr) {
        return std::nullopt;
    }
    Target t;
    t.track_id = track_id;
    t.clip_id = clip_id;
    t.clip = clip;
    t.map = core::clip_tune_map(*clip, ctx.bus.model().transport.tempo_map());
    t.detection = clip->pitch_edit != nullptr ? clip->pitch_edit->detection : tune::DetectionSettings{};
    t.analysis = ctx.service.status(clip->audio_buffer, t.map.buffer_scale, t.detection);
    t.seed = t.analysis.result != nullptr ? t.analysis.result->seed : nullptr;
    t.edit = clip->pitch_edit != nullptr ? clip->pitch_edit : t.seed;
    return t;
}

json analysis_json(const audio::TuneStatus& s) {
    json out{{"state", audio::tune_state_name(s.state)}, {"progress", s.progress}};
    if (s.state == audio::TuneState::Ready) {
        out["from_cache"] = s.from_disk_cache;
    }
    if (!s.error.empty()) {
        out["error"] = s.error;
    }
    return out;
}

/// How far the engine's audio is behind the clip's current edit.
json render_json(const Target& t, const TuneContext& ctx) {
    audio::TuneRenderStatus s;
    if (ctx.renderer != nullptr) {
        s = ctx.renderer->status(t.track_id, t.clip_id);
    } else if (audio::clip_needs_tune_render(*t.clip)) {
        s.state = audio::TuneRenderState::Ready; // rendered when the engine synchronised
        s.progress = 1.0F;
    }
    json out{{"state", audio::tune_render_state_name(s.state)}, {"progress", s.progress},
             {"up_to_date", !s.pending() && s.state != audio::TuneRenderState::Failed}};
    if (!s.error.empty()) {
        out["error"] = s.error;
    }
    return out;
}

json note_json(const Target& t, const tune::EditNote& n, const core::TempoMap& tempo) {
    const double transpose = t.map.transpose_semitones;
    const double heard = tune::target_midi(n, t.edit->scale, transpose) + transpose;
    const bool in_clip = n.end_s > t.map.window_start() + 1e-6 && n.start_s < t.map.window_end() - 1e-6;
    json out{
        {"id", n.id},
        {"note_id", n.id}, // the name the tools take
        {"name", tune::note_name(heard, true)},
        {"pitch", heard},
        {"detected_pitch", n.detected_midi + transpose},
        {"offset_cents", n.offset_cents},
        {"correction", n.correction},
        {"drift", n.drift_scale},
        {"vibrato", n.vibrato_scale},
        {"hard", n.hard},
        {"formant_cents", n.formant_cents},
        {"gain_db", n.gain_db},
        {"start_s", n.start_s},
        {"end_s", n.end_s},
        {"source_start_s", n.source_start_s},
        {"source_end_s", n.source_end_s},
        {"start_beat", t.map.beat_at_source(tempo, n.start_s)},
        {"end_beat", t.map.beat_at_source(tempo, n.end_s)},
        {"in_clip", in_clip},
        {"edited", !n.is_unedited()},
        {"vibrato_hz", n.vibrato_rate_hz},
        {"vibrato_cents", n.vibrato_depth_cents},
        {"drift_cents", n.drift_cents},
        {"confidence", n.confidence},
    };
    if (n.is_glide) {
        out["glide"] = true;
    }
    if (n.unpitched) { // audio without a reliable pitch: time and level only
        out["unpitched"] = true;
        out["name"] = "unpitched";
        out["pitch"] = nullptr;
    }
    return out;
}

json block_json(const Target& t, const tune::UnpitchedBlock& b, const core::TempoMap& tempo) {
    return json{{"block_id", b.id},
                {"stored", b.stored},
                {"start_s", b.start_s},
                {"end_s", b.end_s},
                {"source_start_s", b.source_start_s},
                {"source_end_s", b.source_end_s},
                {"start_beat", t.map.beat_at_source(tempo, b.start_s)},
                {"end_beat", t.map.beat_at_source(tempo, b.end_s)},
                {"gain_db", b.gain_db},
                {"in_clip", b.end_s > t.map.window_start() + 1e-6 && b.start_s < t.map.window_end() - 1e-6}};
}

json blocks_json(const Target& t, const core::TempoMap& tempo, bool all) {
    json out = json::array();
    if (t.edit == nullptr || t.contour() == nullptr) {
        return out;
    }
    for (const tune::UnpitchedBlock& b : tune::unpitched_blocks(*t.contour(), *t.edit)) {
        json j = block_json(t, b, tempo);
        if (all || j["in_clip"].get<bool>()) {
            out.push_back(std::move(j));
        }
    }
    return out;
}

json clip_json(const Target& t, TuneContext& ctx, bool all, const std::vector<std::uint32_t>& only = {}) {
    const core::TempoMap tempo = ctx.bus.model().transport.tempo_map();
    json out{
        {"ok", true},
        {"track_id", t.track_id},
        {"clip_id", t.clip_id},
        {"clip_name", t.clip->name},
        {"analysis", analysis_json(t.analysis)},
        {"render", render_json(t, ctx)},
        {"edited", t.clip->pitch_edit != nullptr},
        {"detection", core::detection_to_json(t.detection)},
        {"time",
         {{"unit", "source seconds"},
          {"clip_window", json::array({t.map.window_start(), t.map.window_end()})},
          {"source_duration_s", t.map.source_duration_s},
          {"rate", t.map.rate},
          {"transpose_semitones", t.map.transpose_semitones}}},
    };
    json notes = json::array();
    if (t.edit != nullptr) {
        out["scale"] = {{"key", tune::pitch_class_name(t.edit->scale.key)},
                        {"type", tune::scale_type_slug(t.edit->scale.type)}};
        for (const tune::EditNote& n : t.edit->notes) {
            const bool wanted = only.empty() || std::find(only.begin(), only.end(), n.id) != only.end();
            json j = note_json(t, n, tempo);
            if (wanted && (all || !only.empty() || j["in_clip"].get<bool>())) {
                notes.push_back(std::move(j));
            }
        }
    } else {
        out["hint"] = "No notes yet: call tune_analyze, then read again until analysis.state is ready.";
    }
    out["notes"] = std::move(notes);
    // Audio with no note: stored blocks (also in notes, unpitched=true) and found ones (block_id 0).
    out["unpitched"] = blocks_json(t, tempo, all);
    return out;
}

/// The reply of an editing tool: the notes as they are now.
TuneReply edited_reply(const Target& before, TuneContext& ctx, const std::vector<std::uint32_t>& ids,
                       json extra = json::object()) {
    const auto now = find_target(before.track_id, before.clip_id, ctx);
    if (!now.has_value()) {
        return fail("clip_gone", "The clip no longer exists.");
    }
    json out = clip_json(*now, ctx, false, ids);
    out.update(extra);
    return {std::move(out), false};
}

TuneReply not_analysed(const Target& t) {
    return fail("not_analysed", std::string("The clip has no notes yet (analysis ") +
                                    audio::tune_state_name(t.analysis.state) + ").",
                "Call tune_analyze and poll baccan://tune/{track_id}/{clip_id} until analysis.state is ready.");
}

TuneReply unchanged(TuneContext& ctx, const Target& t) {
    const core::TrackModel* trk = ctx.bus.model().find_track(t.track_id);
    if (trk != nullptr && trk->frozen) {
        return fail("track_frozen", "The track is frozen.", "Unfreeze it first (track_unfreeze).");
    }
    return fail("no_change", "Nothing changed (the values are already set, or the edit is not possible).");
}

std::optional<tune::Scale> scale_arg(const json& a, tune::Scale current, std::string& error) {
    bool given = false;
    if (const auto it = a.find("key"); it != a.end()) {
        std::optional<int> pc;
        if (it->is_string()) {
            pc = tune::parse_pitch_class(it->get<std::string>());
        } else if (it->is_number_integer() && it->get<int>() >= 0 && it->get<int>() <= 11) {
            pc = it->get<int>();
        }
        if (!pc.has_value()) {
            error = "key must be a note name (\"C\", \"F#\", \"Bb\") or 0..11";
            return std::nullopt;
        }
        current.key = static_cast<std::uint8_t>(*pc);
        given = true;
    }
    if (const auto it = a.find("scale"); it != a.end()) {
        const auto type = it->is_string() ? tune::parse_scale_type(it->get<std::string>()) : std::nullopt;
        if (!type.has_value()) {
            error = "unknown scale (chromatic, major, natural_minor, harmonic_minor, melodic_minor, dorian, "
                    "phrygian, lydian, mixolydian, locrian, major_pentatonic, minor_pentatonic, blues)";
            return std::nullopt;
        }
        current.type = *type;
        given = true;
    }
    return given ? std::optional<tune::Scale>(current) : std::nullopt;
}

TuneReply set_note(const json& args, const Target& t, TuneContext& ctx) {
    const std::vector<std::uint32_t> ids = ids_arg(args);
    if (ids.empty()) {
        return fail("bad_request", "note_id or note_ids is required");
    }
    for (const std::uint32_t id : ids) {
        if (t.edit->find(id) == nullptr) {
            return fail("unknown_note", "There is no note " + std::to_string(id) + " in this clip.");
        }
    }
    static constexpr std::array<const char*, 9> kPitchFields{
        "pitch", "offset_cents", "transpose_semitones", "scale_steps", "correction", "drift", "vibrato",
        "formant_cents", "hard"};
    for (const std::uint32_t id : ids) {
        if (t.edit->find(id)->unpitched &&
            std::any_of(kPitchFields.begin(), kPitchFields.end(), [&](const char* k) { return args.contains(k); })) {
            return fail("unpitched", "Note " + std::to_string(id) + " is an unpitched block: only its timing and level "
                        "change.", "Convert it first: tune_edit_unpitched with convert=true (needs a reliable pitch).");
        }
    }
    const auto start = number_arg(args, "start_s");
    const auto end = number_arg(args, "end_s");
    if ((start || end) && ids.size() != 1) {
        return fail("bad_request", "start_s / end_s apply to one note; use move_s for several");
    }
    std::optional<double> pitch;
    if (const auto it = args.find("pitch"); it != args.end()) {
        if (it->is_number()) {
            const double v = it->get<double>();
            pitch = v >= 0.0 && v <= 127.0 ? std::optional<double>(v) : std::nullopt;
        } else if (it->is_string()) {
            pitch = tune::parse_note_name(it->get<std::string>());
        }
        if (!pitch.has_value()) {
            return fail("bad_request", "pitch must be a MIDI number (0..127) or a note name such as \"A4\" or \"C#3 -20\"");
        }
    }
    static constexpr std::array<const char*, 14> kFields{
        "pitch", "offset_cents", "transpose_semitones", "scale_steps", "correction", "drift", "vibrato",
        "formant_cents", "gain_db", "start_s", "end_s", "move_s", "reset", "hard"};
    if (std::none_of(kFields.begin(), kFields.end(), [&](const char* k) { return args.contains(k); })) {
        return fail("bad_request", "Nothing to set.");
    }
    const double transpose = t.map.transpose_semitones;
    const bool changed = ctx.bus.edit_pitch(
        t.track_id, t.clip_id, t.seed, ids.size() > 1 ? "Edit Pitch Notes" : "Edit Pitch Note",
        [&](tune::PitchEdit& edit) {
            if (bool_arg(args, "reset")) {
                (void)tune::reset_notes(edit, ids);
            }
            for (const std::uint32_t id : ids) {
                tune::EditNote* n = edit.find(id);
                if (n == nullptr) {
                    continue;
                }
                if (pitch) {
                    tune::set_target_midi(*n, *pitch - transpose);
                }
                if (const auto v = number_arg(args, "offset_cents")) {
                    n->offset_cents = static_cast<float>(*v);
                }
                if (const auto v = number_arg(args, "transpose_semitones")) {
                    n->offset_cents += static_cast<float>(*v * 100.0);
                }
                if (const auto v = number_arg(args, "scale_steps")) {
                    const double heard = tune::target_midi(*n, edit.scale, transpose) + transpose;
                    const int steps = static_cast<int>(std::clamp(std::round(*v), -100.0, 100.0));
                    tune::set_target_midi(*n, edit.scale.step(heard, steps) - transpose);
                }
                if (const auto v = number_arg(args, "correction")) {
                    n->correction = static_cast<float>(*v);
                }
                if (const auto v = number_arg(args, "drift")) {
                    n->drift_scale = static_cast<float>(*v);
                }
                if (const auto v = number_arg(args, "vibrato")) {
                    n->vibrato_scale = static_cast<float>(*v);
                }
                if (const auto v = number_arg(args, "formant_cents")) {
                    n->formant_cents = static_cast<float>(*v);
                }
                if (const auto v = number_arg(args, "gain_db")) {
                    n->gain_db = static_cast<float>(*v);
                }
                if (const auto it = args.find("hard"); it != args.end() && it->is_boolean()) {
                    n->hard = it->get<bool>();
                }
            }
            if (const auto v = number_arg(args, "move_s")) {
                (void)tune::move_notes(edit, ids, *v);
            }
            if (start) {
                (void)tune::set_note_start(edit, ids.front(), *start);
            }
            if (end) {
                (void)tune::set_note_end(edit, ids.front(), *end);
            }
            tune::sanitize(edit); // clamps the values
            return true;
        });
    return changed ? edited_reply(t, ctx, ids) : unchanged(ctx, t);
}

// ---- Detection settings, audio without a note, boundaries ------------------------------------------

/// A MIDI number or a note name ("A4", "C#3 -20") as heard.
std::optional<double> pitch_arg(const json& args, const char* key, bool& bad) {
    bad = false;
    const auto it = args.find(key);
    if (it == args.end()) {
        return std::nullopt;
    }
    std::optional<double> pitch;
    if (it->is_number()) {
        const double v = it->get<double>();
        pitch = v >= 0.0 && v <= 127.0 ? std::optional<double>(v) : std::nullopt;
    } else if (it->is_string()) {
        pitch = tune::parse_note_name(it->get<std::string>());
    }
    bad = !pitch.has_value();
    return pitch;
}

/// `<name>_s` (source seconds) or `<name>_beat` (timeline beats).
std::optional<double> time_arg(const json& args, const std::string& name, const Target& t, TuneContext& ctx) {
    if (const auto v = number_arg(args, (name + "_s").c_str())) {
        return v;
    }
    if (const auto beat = number_arg(args, (name + "_beat").c_str())) {
        return t.map.source_at_beat(ctx.bus.model().transport.tempo_map(), *beat);
    }
    return std::nullopt;
}

/// The detection settings a call asks for (`sensitivity` and / or `detection`), nullopt = none given.
std::optional<tune::DetectionSettings> detection_arg(const json& args, const Target& t, std::string& error) {
    const auto sens = args.find("sensitivity");
    const auto det = args.find("detection");
    if (sens == args.end() && det == args.end()) {
        return std::nullopt;
    }
    tune::DetectionSettings out = t.detection;
    if (sens != args.end()) {
        const auto p = sens->is_string() ? tune::parse_detection_preset(sens->get<std::string>()) : std::nullopt;
        if (!p.has_value() || *p == tune::DetectionPreset::Custom) {
            error = "sensitivity must be strict, normal or sensitive";
            return std::nullopt;
        }
        out = tune::detection_preset(*p);
    }
    if (det != args.end()) {
        if (!det->is_object()) {
            error = "detection must be an object (preset, min_note_seconds, unvoiced_bias, min_level_db, split_cents, "
                    "merge_cents, edge_extend_seconds, edge_level_db)";
            return std::nullopt;
        }
        for (const auto& [key, value] : det->items()) {
            const bool known = key == "preset" || std::any_of(std::begin(kDetectionKeys), std::end(kDetectionKeys),
                                                              [&](const char* k) { return key == k; });
            if (!known || (key != "preset" && !value.is_number())) {
                error = "unknown or non-numeric detection setting: " + key;
                return std::nullopt;
            }
        }
        out = core::detection_from_json(*det, out);
    }
    return tune::clamp(out);
}

TuneReply analyze_reply(const json& args, const Target& t, TuneContext& ctx) {
    std::string error;
    const auto wanted = detection_arg(args, t, error);
    if (!error.empty()) {
        return fail("bad_request", error);
    }
    const bool force = bool_arg(args, "force");
    const std::string poll = "baccan://tune/" + std::to_string(t.track_id) + "/" + std::to_string(t.clip_id);
    if (!wanted.has_value() || *wanted == t.detection) {
        const audio::TuneStatus s = ctx.service.request(t.clip->audio_buffer, t.map.buffer_scale, force, t.detection);
        json out{{"ok", s.state != audio::TuneState::Failed}, {"track_id", t.track_id}, {"clip_id", t.clip_id},
                 {"analysis", analysis_json(s)}, {"detection", core::detection_to_json(t.detection)},
                 {"next", "Poll " + poll + " until analysis.state is ready."}};
        if (s.result != nullptr) {
            out["note_count"] = s.result->seed->notes.size();
        }
        if (s.state == audio::TuneState::Failed) {
            out["error"] = {{"code", "analysis_failed"}, {"message", s.error}, {"hint", ""}};
        }
        return {std::move(out), s.state == audio::TuneState::Failed};
    }
    // Other settings: analyse with them in the background, apply once ready (a second call).
    const audio::TuneStatus s = ctx.service.request(t.clip->audio_buffer, t.map.buffer_scale, force, *wanted);
    if (s.state == audio::TuneState::Failed) {
        return fail("analysis_failed", s.error.empty() ? std::string("The analysis failed.") : s.error);
    }
    if (s.state != audio::TuneState::Ready || s.result == nullptr) {
        return {json{{"ok", true},
                     {"track_id", t.track_id},
                     {"clip_id", t.clip_id},
                     {"applied", false},
                     {"analysis", analysis_json(s)},
                     {"detection", core::detection_to_json(*wanted)},
                     {"next", "Analysing with these settings in the background (tune_cancel stops it). Call tune_analyze "
                              "again with the same settings once it is ready to apply them."}},
                false};
    }
    tune::RebaseResult r;
    if (t.clip->pitch_edit != nullptr) {
        r = tune::rebase_edit(*t.clip->pitch_edit, *s.result->seed);
    } else {
        r.edit = *s.result->seed;
    }
    if (!r.lost.empty() && !bool_arg(args, "discard_lost")) {
        json out = fail("edits_lost",
                        std::to_string(r.lost.size()) + " edited note(s) have no match in the new notes and would be "
                        "lost; nothing was changed.",
                        "Pass discard_lost=true to apply anyway (undoable), or keep the current settings.")
                       .payload;
        out["lost_note_ids"] = r.lost;
        out["kept"] = r.kept;
        return {std::move(out), true};
    }
    const std::size_t before = t.edit != nullptr ? t.edit->notes.size() : 0;
    if (!ctx.bus.set_pitch_detection(t.track_id, t.clip_id, std::make_shared<const tune::PitchEdit>(r.edit))) {
        return unchanged(ctx, t);
    }
    return edited_reply(t, ctx, {},
                        {{"applied", true}, {"kept", r.kept}, {"lost_note_ids", r.lost},
                         {"notes_before", before}, {"note_count", r.edit.notes.size()}});
}

TuneReply add_note_reply(const json& args, const Target& t, TuneContext& ctx) {
    const auto from = time_arg(args, "start", t, ctx);
    const auto to = time_arg(args, "end", t, ctx);
    if (!from || !to) {
        return fail("bad_request", "start_s and end_s (source seconds) or start_beat and end_beat are required");
    }
    bool bad = false;
    const auto pitch = pitch_arg(args, "pitch", bad);
    if (bad) {
        return fail("bad_request", "pitch must be a MIDI number (0..127) or a note name such as \"A4\"");
    }
    if (t.contour() == nullptr) {
        return not_analysed(t);
    }
    const std::optional<double> midi =
        pitch.has_value() ? std::optional<double>(*pitch - t.map.transpose_semitones) : std::nullopt;
    const tune::AddNoteResult r = ctx.bus.add_pitch_note(t.track_id, t.clip_id, t.seed, *t.contour(), *from, *to, midi);
    if (r.id == 0) {
        const core::TrackModel* trk = ctx.bus.model().find_track(t.track_id);
        if (trk != nullptr && trk->frozen) {
            return unchanged(ctx, t);
        }
        return fail("not_added", r.message.empty() ? std::string("No note could be added there.") : r.message);
    }
    json extra{{"note_id", r.id}, {"pitched", r.pitched}};
    if (!r.message.empty()) {
        extra["message"] = r.message;
    }
    return edited_reply(t, ctx, {r.id}, std::move(extra));
}

TuneReply boundary_reply(const json& args, const Target& t, TuneContext& ctx) {
    const auto note = uint_arg(args, "note_id");
    const auto at = time_arg(args, "at", t, ctx);
    const auto edge = args.find("edge");
    if (!note || !at || edge == args.end() || !edge->is_string() ||
        (edge->get<std::string>() != "start" && edge->get<std::string>() != "end")) {
        return fail("bad_request", "note_id, edge (\"start\" or \"end\") and at_s (or at_beat) are required");
    }
    if (t.edit->find(*note) == nullptr) {
        return fail("unknown_note", "There is no note " + std::to_string(*note) + " in this clip.");
    }
    const tune::NoteEdge e = edge->get<std::string>() == "start" ? tune::NoteEdge::Start : tune::NoteEdge::End;
    if (!ctx.bus.set_pitch_note_boundary(t.track_id, t.clip_id, t.seed, *note, e, *at, t.contour())) {
        return unchanged(ctx, t);
    }
    return edited_reply(t, ctx, {*note});
}

TuneReply edit_unpitched_reply(const json& args, const Target& t, TuneContext& ctx) {
    if (t.contour() == nullptr) {
        return not_analysed(t);
    }
    const auto id = uint_arg(args, "block_id");
    const auto at = number_arg(args, "at_s");
    if ((!id || *id == 0) && !at) {
        return fail("bad_request", "block_id (a stored block) or at_s (a time inside the block) is required");
    }
    const std::vector<tune::UnpitchedBlock> blocks = tune::unpitched_blocks(*t.contour(), *t.edit);
    const tune::UnpitchedBlock* block = nullptr;
    for (const tune::UnpitchedBlock& b : blocks) {
        if ((id && *id != 0 && b.id == *id) || (!(id && *id != 0) && at && *at >= b.start_s && *at < b.end_s)) {
            block = &b;
        }
    }
    if (block == nullptr) {
        return fail("unknown_block", "There is no unpitched block there.",
                    "tune_get_notes lists them under unpitched (block_id 0 = not stored yet: address it with at_s).");
    }
    const auto move = number_arg(args, "move_s");
    const auto gain = number_arg(args, "gain_db");
    const auto split = number_arg(args, "split_at_s");
    const bool convert = bool_arg(args, "convert");
    bool bad = false;
    const auto pitch = pitch_arg(args, "pitch", bad);
    if (bad) {
        return fail("bad_request", "pitch must be a MIDI number (0..127) or a note name such as \"A4\"");
    }
    if (pitch && !convert) {
        return fail("unpitched", "An unpitched block has no pitch to set.", "Add convert=true to make it a note.");
    }
    if (!move && !gain && !split && !convert) {
        return fail("bad_request", "Give move_s, gain_db, split_at_s and / or convert.");
    }
    const double source_mid = 0.5 * (block->source_start_s + block->source_end_s);
    std::uint32_t stored = block->id;
    std::uint32_t created = 0;
    std::string why;
    const std::optional<double> midi =
        pitch.has_value() ? std::optional<double>(*pitch - t.map.transpose_semitones) : std::nullopt;
    const bool changed = ctx.bus.edit_pitch(t.track_id, t.clip_id, t.seed, "Edit Unpitched Audio", [&](tune::PitchEdit& edit) {
        stored = tune::store_unpitched(edit, *t.contour(), source_mid);
        if (stored == 0) {
            return false;
        }
        if (gain) {
            edit.find(stored)->gain_db = static_cast<float>(*gain);
        }
        if (move) {
            (void)tune::move_notes(edit, {stored}, *move);
        }
        if (convert && !tune::convert_to_note(edit, *t.contour(), stored, midi, &why)) {
            return false;
        }
        if (split) {
            created = tune::split_note(edit, stored, *split, t.contour());
        }
        tune::sanitize(edit);
        return true;
    });
    if (!why.empty()) {
        return fail("no_pitch", why, "It can still be moved, split and changed in level.");
    }
    if (!changed) {
        return unchanged(ctx, t);
    }
    json extra{{"block_id", stored}, {"converted", convert}};
    if (created != 0) {
        extra["new_block_id"] = created;
    }
    std::vector<std::uint32_t> ids{stored};
    if (created != 0) {
        ids.push_back(created);
    }
    return edited_reply(t, ctx, ids, std::move(extra));
}

// ---- Harmony (stage 5) ---------------------------------------------------------------------------

json key_json(const tune::Scale& scale) {
    return {{"key", tune::pitch_class_name(scale.key)}, {"scale", tune::scale_type_slug(scale.type)}};
}

json voice_json(const HarmonyVoice& v) {
    return {{"interval", tune::interval_slug(v.interval)},
            {"gain_db", v.gain_db},
            {"pan", v.pan},
            {"formant_cents", v.formant_cents}};
}

TuneReply suggest_harmony_reply(const Target& t, TuneContext& ctx) {
    const HarmonySuggestion s = suggest_harmony(ctx.bus.model(), t.track_id, t.clip_id, t.edit.get());
    json keys = json::array();
    for (const HarmonyKey& k : s.keys) {
        json j = key_json(k.scale);
        j["source"] = harmony_key_source_id(k.source);
        j["confidence"] = k.confidence;
        keys.push_back(std::move(j));
    }
    json chords = json::array();
    for (const HarmonyChord& c : s.chords) {
        json notes = json::array();
        for (int pc = 0; pc < 12; ++pc) {
            if ((c.region.mask & (1U << static_cast<unsigned>(pc))) != 0U) {
                notes.push_back(tune::pitch_class_name(pc));
            }
        }
        chords.push_back({{"symbol", c.symbol},
                          {"start_beat", c.start_beat},
                          {"length_beats", c.length_beats},
                          {"pitch_classes", std::move(notes)}});
    }
    json presets = json::array();
    for (const HarmonyPreset& p : harmony_presets()) {
        json voices = json::array();
        for (const HarmonyVoice& v : p.voices) {
            voices.push_back(voice_json(v));
        }
        presets.push_back({{"preset", p.slug}, {"name", p.name}, {"voices", std::move(voices)}});
    }
    json intervals = json::array({"unison"});
    for (int i = 1; i <= tune::kMaxDiatonicInterval; ++i) {
        intervals.push_back(tune::interval_slug({tune::IntervalKind::Diatonic, i}));
        intervals.push_back(tune::interval_slug({tune::IntervalKind::Diatonic, -i}));
    }
    json out{{"ok", true},
             {"track_id", t.track_id},
             {"clip_id", t.clip_id},
             {"analysis", analysis_json(t.analysis)},
             {"suggested", keys.empty() ? json(nullptr) : keys.front()},
             {"keys", keys},
             {"chords", std::move(chords)},
             {"progression", s.progression()},
             {"presets", std::move(presets)},
             {"intervals", std::move(intervals)},
             {"warnings", s.warnings}};
    if (t.edit == nullptr) {
        out["hint"] = "Call tune_analyze first: tune_create_harmony needs the clip's notes.";
    }
    return {std::move(out), false};
}

/// The `voices` array or the `preset` of tune_create_harmony.
std::optional<std::vector<HarmonyVoice>> voices_arg(const json& args, std::string& error) {
    const auto preset = args.find("preset");
    const auto list = args.find("voices");
    if ((preset == args.end()) == (list == args.end())) {
        error = "Give either preset or voices.";
        return std::nullopt;
    }
    if (preset != args.end()) {
        const HarmonyPreset* p =
            preset->is_string() ? find_harmony_preset(preset->get<std::string>()) : nullptr;
        if (p == nullptr) {
            error = "Unknown preset (see tune_suggest_harmony).";
            return std::nullopt;
        }
        return p->voices;
    }
    if (!list->is_array() || list->empty() || list->size() > kMaxHarmonyVoices) {
        error = "voices must be a list of 1 to " + std::to_string(kMaxHarmonyVoices) + " voices.";
        return std::nullopt;
    }
    std::vector<HarmonyVoice> out;
    for (const json& item : *list) {
        const json v = item.is_string() ? json{{"interval", item}} : item;
        if (!v.is_object()) {
            error = "A voice is an interval name or an object.";
            return std::nullopt;
        }
        HarmonyVoice voice;
        const int given = static_cast<int>(v.contains("interval")) + static_cast<int>(v.contains("steps")) +
                          static_cast<int>(v.contains("semitones"));
        std::optional<tune::HarmonyInterval> interval;
        if (given == 1 && v.contains("interval") && v["interval"].is_string()) {
            interval = tune::parse_interval(v["interval"].get<std::string>());
        } else if (given == 1) {
            const bool steps = v.contains("steps");
            const json& n = v[steps ? "steps" : "semitones"];
            if (n.is_number_integer() && std::abs(n.get<double>()) <= 100.0) {
                const tune::HarmonyInterval candidate{
                    steps ? tune::IntervalKind::Diatonic : tune::IntervalKind::Semitones, n.get<int>()};
                interval = tune::is_valid(candidate) ? std::optional(candidate) : std::nullopt;
            }
        }
        if (!interval) {
            error = "Each voice needs one of interval (\"third_up\", \"fifth_down\", \"octave_up\", \"unison\", "
                    "\"+4st\"), steps (-14..14) or semitones (-24..24).";
            return std::nullopt;
        }
        voice.interval = *interval;
        for (const auto& [name, field] : {std::pair<const char*, float*>{"gain_db", &voice.gain_db},
                                          {"pan", &voice.pan},
                                          {"formant_cents", &voice.formant_cents}}) {
            if (v.contains(name)) {
                const auto value = number_arg(v, name);
                if (!value) {
                    error = std::string(name) + " must be a number";
                    return std::nullopt;
                }
                *field = static_cast<float>(*value);
            }
        }
        if (const auto it = v.find("name"); it != v.end() && it->is_string()) {
            voice.name = it->get<std::string>().substr(0, 48);
        }
        out.push_back(std::move(voice));
    }
    return out;
}

TuneReply send_to_vocoder_reply(const json& args, const Target& t, TuneContext& ctx) {
    VocoderRequest request;
    if (const auto it = args.find("mute_voice"); it != args.end()) {
        if (!it->is_boolean()) {
            return fail("bad_request", "mute_voice must be true or false");
        }
        request.mute_voice = it->get<bool>();
    }
    if (args.contains("octave")) {
        const auto value = number_arg(args, "octave");
        if (!value || *value != std::floor(*value) || *value < -2.0 || *value > 2.0) {
            return fail("bad_request", "octave must be a whole number from -2 to 2");
        }
        request.octave = static_cast<int>(*value);
    }
    if (t.edit == nullptr) {
        return not_analysed(t);
    }
    const VocoderResult result = send_to_vocoder(ctx.bus, t.track_id, t.clip_id, t.seed, request);
    if (!result.ok()) {
        return fail(result.error_code, result.error);
    }
    const core::TrackModel* made = ctx.bus.model().find_track(result.track_id);
    json out{{"ok", true},
             {"track_id", t.track_id},
             {"clip_id", t.clip_id},
             {"vocoder",
              {{"track_id", result.track_id},
               {"track_name", made != nullptr ? made->name : std::string()},
               {"clip_id", result.clip_id},
               {"instance_id", result.instance_id},
               {"created", result.created},
               {"notes", result.notes},
               {"voice_muted", request.mute_voice}}},
             {"next", "Play the song: the vocoder sings these notes with this voice. Shape it with plugin_set_param "
                      "on instance_id (Bands, Formant, Wave, ...); call again after more edits to update the notes."}};
    return {std::move(out), false};
}

TuneReply create_harmony_reply(const json& args, const Target& t, TuneContext& ctx) {
    HarmonyRequest request;
    std::string error;
    auto voices = voices_arg(args, error);
    if (!voices) {
        return fail("bad_request", error);
    }
    request.voices = std::move(*voices);
    for (const auto& [name, field] : {std::pair<const char*, float*>{"timing_ms", &request.timing_ms},
                                      {"pitch_cents", &request.pitch_cents}}) {
        if (args.contains(name)) {
            const auto value = number_arg(args, name);
            if (!value) {
                return fail("bad_request", std::string(name) + " must be a number");
            }
            *field = static_cast<float>(*value);
        }
    }
    for (const auto& [name, field] : {std::pair<const char*, bool*>{"follow_chords", &request.follow_chords},
                                      {"group", &request.group}}) {
        if (const auto it = args.find(name); it != args.end()) {
            if (!it->is_boolean()) {
                return fail("bad_request", std::string(name) + " must be true or false");
            }
            *field = it->get<bool>();
        }
    }
    if (args.contains("seed")) {
        const auto value = uint_arg(args, "seed");
        if (!value) {
            return fail("bad_request", "seed must be a whole number from 0");
        }
        request.seed = *value;
    }

    // The key: as given, else the suggestion.
    const HarmonySuggestion suggestion = suggest_harmony(ctx.bus.model(), t.track_id, t.clip_id, t.edit.get());
    const HarmonyKey* suggested = suggestion.suggested();
    const bool explicit_key = args.contains("key") || args.contains("scale");
    const bool whole_key = args.contains("key") && args.contains("scale");
    const auto chosen = scale_arg(args, suggested != nullptr ? suggested->scale : tune::Scale{0, tune::ScaleType::Major},
                                  error);
    if (!error.empty()) {
        return fail("bad_request", error);
    }
    if (t.edit == nullptr) {
        return not_analysed(t);
    }
    const bool needs_key = std::any_of(request.voices.begin(), request.voices.end(),
                                       [](const HarmonyVoice& v) { return !v.interval.is_parallel(); });
    if (suggested == nullptr && !whole_key && (explicit_key || needs_key)) {
        return fail("no_key", "No key can be suggested for this clip.", "Give key and scale.");
    }
    if (explicit_key) {
        request.key = *chosen;
    } else if (suggested != nullptr) {
        request.key = suggested->scale;
    }

    const HarmonyResult result = create_harmony(ctx.bus, t.track_id, t.clip_id, t.seed, request);
    if (!result.ok()) {
        return fail(result.error_code, result.error);
    }
    json made = json::array();
    for (const HarmonyVoiceResult& v : result.voices) {
        json j = voice_json(v.voice);
        j["track_id"] = v.track_id;
        j["clip_id"] = v.clip_id;
        j["track_name"] = v.track_name;
        j["notes_fitted_to_chords"] = v.chord_adjusted;
        if (const auto voice = find_target(v.track_id, v.clip_id, ctx)) {
            j["render"] = render_json(*voice, ctx);
        }
        made.push_back(std::move(j));
    }
    json key; // null: parallel voices and no key to name
    if (request.key.has_value()) {
        key = key_json(*request.key);
        key["source"] = explicit_key ? "argument" : harmony_key_source_id(suggested->source);
    }
    json out{{"ok", true},
             {"track_id", t.track_id},
             {"clip_id", t.clip_id},
             {"key", std::move(key)},
             {"notes", result.notes},
             {"chords_followed", result.chords},
             {"voices", std::move(made)},
             {"next", "The voices are rendered one after the other: read tune_get_notes of each until "
                      "render.up_to_date is true. Until then a voice plays the melody unchanged. One undo removes "
                      "all of them."}};
    if (result.group_track_id != 0) {
        out["group_track_id"] = result.group_track_id;
    }
    return {std::move(out), false};
}

json tool(const char* name, const char* description, json properties, json required) {
    properties["track_id"] = {{"type", "integer"}};
    properties["clip_id"] = {{"type", "integer"}, {"description", "An audio clip"}};
    required.insert(required.begin(), {"track_id", "clip_id"});
    return json{
        {"name", name},
        {"description", description},
        {"inputSchema", {{"type", "object"}, {"required", std::move(required)}, {"properties", std::move(properties)}}},
    };
}

} // namespace

void append_tune_tools(json& tools) {
    const json integer{{"type", "integer"}};
    const json number{{"type", "number"}};
    const json ids{{"type", "array"}, {"items", integer}};
    const json text{{"type", "string"}};
    const json boolean{{"type", "boolean"}};
    const json detection{
        {"type", "object"},
        {"description", "Advanced detection settings (each optional): preset (strict|normal|sensitive), "
                        "min_note_seconds 0.02..0.5, unvoiced_bias 0.005..4 (lower = more audio counts as sung; it "
                        "starts to matter below about 0.05), min_level_db -90..-20, split_cents 20..300, merge_cents "
                        "10..290, edge_extend_seconds 0..0.2, edge_level_db 3..40."}};
    tools.push_back(tool("tune_analyze",
        "Baccan Tune: starts the background pitch analysis (monophonic voice / bass / lead) of an audio clip and returns "
        "at once. Poll baccan://tune/{track_id}/{clip_id} until analysis.state is ready. Results are cached; "
        "force re-analyses. Without settings it does not change the project. With sensitivity (strict | normal | "
        "sensitive; normal = the default detection) and / or detection, the clip is analysed with those settings in "
        "the background; call again with the same settings once ready to apply them (one undo step, saved with the "
        "project). Edited notes that still match keep their edits; if some would be lost nothing changes (error "
        "edits_lost with lost_note_ids) unless discard_lost=true.",
        {{"force", boolean}, {"sensitivity", text}, {"detection", detection}, {"discard_lost", boolean}},
        json::array()));
    tools.push_back(tool("tune_add_note",
        "Baccan Tune \"add note\": a new note over start_s..end_s (source seconds as in tune_get_notes; or "
        "start_beat..end_beat), cut to the gap between the notes around start_s; unpitched blocks under it give way. "
        "pitch (MIDI number or name, as heard) sets its pitch, else the detected one. Where the audio has no reliable "
        "pitch an unpitched block is added instead (pitched=false, message says so): it can be moved, split and "
        "changed in level only. One undo step.",
        {{"start_s", number}, {"end_s", number}, {"start_beat", number}, {"end_beat", number},
         {"pitch", {{"type", json::array({"number", "string"})}}}},
        json::array()));
    tools.push_back(tool("tune_set_boundary",
        "Baccan Tune: moves a note's start or end (edge) to at_s (source seconds) or at_beat WITHOUT moving audio: the "
        "note takes in or gives back the audio next to it (e.g. the consonant before a syllable), so later moves and "
        "pitch changes include it. A note sharing that edge gives the audio up (or takes it); an unpitched block in "
        "the way is shortened. Not the same as tune_set_note start_s / end_s, which stretch audio. One undo step.",
        {{"note_id", integer}, {"edge", text}, {"at_s", number}, {"at_beat", number}},
        json::array({"note_id", "edge"})));
    tools.push_back(tool("tune_unpitched",
        "Baccan Tune: the clip's unpitched blocks, audible audio with no note (short or spoken words, consonants, "
        "breaths): block_id (0 = found but not stored yet), start_s / end_s, beats, gain_db. all=true includes "
        "blocks outside the part the clip plays. Read only.",
        {{"all", boolean}}, json::array()));
    tools.push_back(tool("tune_edit_unpitched",
        "Baccan Tune: edits one unpitched block, given by block_id or by at_s (a time inside it): move_s moves it in "
        "time (as far as its neighbours allow), gain_db sets its level, split_at_s cuts it in two, convert=true turns "
        "it into a note (with pitch, else the detected one; refused with no_pitch when it has no reliable pitch). "
        "No pitch change otherwise. One undo step.",
        {{"block_id", integer}, {"at_s", number}, {"move_s", number}, {"gain_db", number}, {"split_at_s", number},
         {"convert", boolean}, {"pitch", {{"type", json::array({"number", "string"})}}}},
        json::array()));
    tools.push_back(tool("tune_get_notes",
        "Baccan Tune: the notes of an audio clip (detected pitch, edits, times in source seconds and timeline beats). "
        "all=true includes notes outside the part the clip plays. render.up_to_date says whether playback already "
        "has the current edit (edits are rendered in the background; export and freeze always include them). "
        "Does not start an analysis.",
        {{"all", boolean}}, json::array()));
    tools.push_back(tool("tune_set_note",
        "Baccan Tune: edits one or more notes (one undo step). pitch = target as heard (MIDI number or name, e.g. "
        "\"A4\"); offset_cents = shift from the detected pitch; transpose_semitones / scale_steps move relative; "
        "correction 0..1 pulls to the scale; drift and vibrato 0..2 (1 = original); formant_cents; gain_db; "
        "hard=true holds the pitch exactly on the note with instant jumps (robotic autotune); "
        "start_s / end_s (one note, a touching neighbour follows) or move_s in source seconds; reset=true first "
        "restores the notes. The edit is heard on the timeline once rendered (render.state in the reply).",
        {{"note_id", integer}, {"note_ids", ids}, {"pitch", {{"type", json::array({"number", "string"})}}},
         {"offset_cents", number}, {"transpose_semitones", number}, {"scale_steps", integer}, {"correction", number},
         {"drift", number}, {"vibrato", number}, {"formant_cents", number}, {"gain_db", number},
         {"start_s", number}, {"end_s", number}, {"move_s", number}, {"reset", boolean}, {"hard", boolean}},
        json::array()));
    tools.push_back(tool("tune_split_note",
        "Baccan Tune: splits a note in two at at_s (source seconds) or at_beat (timeline). The sound does not change. "
        "Returns new_note_id.",
        {{"note_id", integer}, {"at_s", number}, {"at_beat", number}}, json::array({"note_id"})));
    tools.push_back(tool("tune_merge_notes",
        "Baccan Tune: merges neighbouring notes (two or more) into the first one.",
        {{"note_ids", ids}}, json::array({"note_ids"})));
    tools.push_back(tool("tune_correct",
        "Baccan Tune \"correct pitch\": pulls notes (note_ids; omit = all) towards the scale by amount 0..1 and / or "
        "removes drift 0..1; key (\"C\"..\"B\") and scale choose the scale in the same undo step. style applies a "
        "ready-made sound instead of amount / drift: as_sung, gentle, tight, robot (hard autotune), monotone, "
        "deeper, brighter.",
        {{"note_ids", ids}, {"amount", number}, {"drift", number}, {"key", text}, {"scale", text}, {"style", text}},
        json::array()));
    tools.push_back(tool("tune_reset",
        "Baccan Tune: restores note_ids to the detected pitch and timing; without note_ids removes every pitch edit "
        "of the clip (notes come from the analysis again). One undo step.",
        {{"note_ids", ids}}, json::array()));
    tools.push_back(tool("tune_cancel",
        "Baccan Tune: cancels the clip's queued or running analysis, also one started with other detection settings.",
        {{"sensitivity", text}, {"detection", detection}}, json::array()));
    tools.push_back(tool("tune_suggest_harmony",
        "Baccan Tune: what to base harmony voices of a clip on (read only): the suggested key (from the project's "
        "MIDI, else the clip's scale, else the melody), the other candidates, the chords the voices would follow, the "
        "voice presets and interval names.",
        json::object(), json::array()));
    tools.push_back(tool("tune_create_harmony",
        "Baccan Tune \"create harmony track\": one new audio track per voice, each an editable pitch-edited copy of the "
        "clip (one undo step; the source is not changed). Give preset (third_above, third_below, third_and_fifth, wide, "
        "choir, octaves, doubles) or voices: [{interval: \"third_up\"|\"fifth_down\"|\"octave_up\"|\"unison\"|\"+4st\" "
        "(or steps / semitones), gain_db (relative to the source fader, default -6), pan -1..1, formant_cents, name}]. "
        "Steps of the key land on its notes; key and scale default to tune_suggest_harmony's. follow_chords (default "
        "true) fits chord notes of the project's MIDI; timing_ms (default 12) and pitch_cents (default 8) add random "
        "variation (seed repeats it); group routes the voices into a new group track. Needs an analysed clip.",
        {{"preset", text},
         {"voices", {{"type", "array"}, {"items", {{"type", json::array({"object", "string"})}}}}},
         {"key", text}, {"scale", text}, {"follow_chords", boolean}, {"timing_ms", number}, {"pitch_cents", number},
         {"seed", integer}, {"group", boolean}},
        json::array()));
    tools.push_back(tool("tune_send_to_vocoder",
        "Baccan Tune \"send notes to vocoder\": the clip's notes as corrected (heard pitch, rounded to semitones) "
        "become a MIDI clip on an instrument track right after the voice, with a Baccan Vocoder (baccan.vocoder) whose "
        "synth plays them and whose sidechain is this voice track: the vocoder sings the corrected melody with this "
        "voice, no live MIDI needed. Sending again from the same clip updates that track's notes (created=false). "
        "mute_voice (default true) mutes the voice track (the vocoder still hears it); octave -2..2 moves the notes. "
        "One undo step. Needs an analysed clip.",
        {{"mute_voice", boolean}, {"octave", integer}}, json::array()));
    tools.push_back(tool("tune_open_editor",
        "Baccan Tune: shows the pitch editor window on this clip, optionally with note_ids selected "
        "(needs the app window).",
        {{"note_ids", ids}}, json::array()));
}

json tune_resource_entry() {
    return json{
        {"uri", "baccan://tune/{track_id}/{clip_id}"},
        {"name", "Baccan Tune: notes and analysis state of one audio clip"},
        {"mimeType", "application/json"},
    };
}

bool is_tune_tool(std::string_view name) noexcept {
    static constexpr std::array<std::string_view, 16> kTools{
        "tune_analyze", "tune_get_notes", "tune_set_note",        "tune_split_note",     "tune_merge_notes",
        "tune_correct", "tune_reset",     "tune_cancel",          "tune_open_editor",    "tune_suggest_harmony",
        "tune_create_harmony", "tune_send_to_vocoder", "tune_add_note", "tune_set_boundary", "tune_unpitched",
        "tune_edit_unpitched"};
    return std::find(kTools.begin(), kTools.end(), name) != kTools.end();
}

TuneReply call_tune_tool(const std::string& name, const json& arguments, TuneContext& ctx) {
    const json args = arguments.is_object() ? arguments : json::object();
    const auto track_id = uint_arg(args, "track_id");
    const auto clip_id = uint_arg(args, "clip_id");
    if (!track_id || !clip_id) {
        return fail("bad_request", "track_id and clip_id are required");
    }
    auto target = find_target(*track_id, *clip_id, ctx);
    if (!target.has_value()) {
        return fail("not_an_audio_clip", "No audio clip with that track_id and clip_id (or its file is missing).");
    }
    const Target& t = *target;

    if (name == "tune_analyze") {
        return analyze_reply(args, t, ctx);
    }
    if (name == "tune_get_notes") {
        return {clip_json(t, ctx, bool_arg(args, "all")), false};
    }
    if (name == "tune_cancel") {
        // The clip's analysis, or one started with other detection settings (tune_analyze).
        bool any = ctx.service.cancel(t.clip->audio_buffer, t.map.buffer_scale, t.detection);
        for (int p = 0; p < tune::kDetectionPresetCount - 1; ++p) {
            any = ctx.service.cancel(t.clip->audio_buffer, t.map.buffer_scale,
                                     tune::detection_preset(static_cast<tune::DetectionPreset>(p))) || any;
        }
        if (std::string error; const auto wanted = detection_arg(args, t, error)) {
            any = ctx.service.cancel(t.clip->audio_buffer, t.map.buffer_scale, *wanted) || any;
        }
        if (!any) {
            return fail("not_cancellable", "No analysis of this clip is queued or running.");
        }
        return {json{{"ok", true}, {"track_id", t.track_id}, {"clip_id", t.clip_id}}, false};
    }
    if (name == "tune_open_editor") {
        if (!ctx.open_editor) {
            return fail("no_window", "There is no application window in this session.");
        }
        ctx.open_editor(t.track_id, t.clip_id, ids_arg(args));
        return {json{{"ok", true}, {"track_id", t.track_id}, {"clip_id", t.clip_id}}, false};
    }
    if (name == "tune_reset") {
        const std::vector<std::uint32_t> ids = ids_arg(args);
        // note_ids given but none usable must not fall through to "remove everything".
        if (ids.empty() && (args.contains("note_ids") || args.contains("note_id"))) {
            return fail("bad_request", "note_ids must be a list of note ids");
        }
        const bool changed = ids.empty() ? ctx.bus.clear_pitch_edit(t.track_id, t.clip_id)
                                         : ctx.bus.reset_pitch_notes(t.track_id, t.clip_id, ids);
        return changed ? edited_reply(t, ctx, ids) : unchanged(ctx, t);
    }

    if (name == "tune_suggest_harmony") {
        return suggest_harmony_reply(t, ctx);
    }
    if (name == "tune_create_harmony") {
        return create_harmony_reply(args, t, ctx);
    }
    if (name == "tune_send_to_vocoder") {
        return send_to_vocoder_reply(args, t, ctx);
    }

    // The remaining tools need notes.
    if (t.edit == nullptr) {
        return not_analysed(t);
    }
    if (name == "tune_set_note") {
        return set_note(args, t, ctx);
    }
    if (name == "tune_add_note") {
        return add_note_reply(args, t, ctx);
    }
    if (name == "tune_set_boundary") {
        return boundary_reply(args, t, ctx);
    }
    if (name == "tune_unpitched") {
        json out{{"ok", true}, {"track_id", t.track_id}, {"clip_id", t.clip_id},
                 {"analysis", analysis_json(t.analysis)},
                 {"unpitched", blocks_json(t, ctx.bus.model().transport.tempo_map(), bool_arg(args, "all"))}};
        if (t.contour() == nullptr) {
            out["hint"] = "The pitch curve is not loaded: call tune_analyze and wait until analysis.state is ready.";
        }
        return {std::move(out), false};
    }
    if (name == "tune_edit_unpitched") {
        return edit_unpitched_reply(args, t, ctx);
    }
    if (name == "tune_split_note") {
        const auto note = uint_arg(args, "note_id");
        auto at = number_arg(args, "at_s");
        if (!at) {
            if (const auto beat = number_arg(args, "at_beat")) {
                at = t.map.source_at_beat(ctx.bus.model().transport.tempo_map(), *beat);
            }
        }
        if (!note || !at) {
            return fail("bad_request", "note_id and at_s (or at_beat) are required");
        }
        const std::uint32_t created = ctx.bus.split_pitch_note(t.track_id, t.clip_id, t.seed, *note, *at, t.contour());
        if (created == 0) {
            return unchanged(ctx, t);
        }
        return edited_reply(t, ctx, {*note, created},
                            {{"new_note_id", created}, {"pitches_remeasured", t.contour() != nullptr}});
    }
    if (name == "tune_merge_notes") {
        const std::vector<std::uint32_t> ids = ids_arg(args);
        const std::uint32_t kept = ctx.bus.merge_pitch_notes(t.track_id, t.clip_id, t.seed, ids, t.contour());
        if (kept == 0) {
            return fail("not_mergeable", "Give two or more neighbouring note ids (no other note between them).");
        }
        return edited_reply(t, ctx, {kept}, {{"note_id", kept}});
    }
    if (name == "tune_correct") {
        const std::vector<std::uint32_t> ids = ids_arg(args);
        if (ids.empty() && args.contains("note_ids")) {
            return fail("bad_request", "note_ids must be a list of note ids (omit it to correct every note)");
        }
        for (const std::uint32_t id : ids) {
            if (t.edit->find(id) == nullptr) {
                return fail("unknown_note", "There is no note " + std::to_string(id) + " in this clip.");
            }
        }
        std::optional<float> amount;
        std::optional<float> drift;
        if (const auto v = number_arg(args, "amount")) {
            amount = static_cast<float>(std::clamp(*v, 0.0, 1.0));
        }
        if (const auto v = number_arg(args, "drift")) {
            drift = static_cast<float>(std::clamp(*v, 0.0, 1.0));
        }
        std::string error;
        const auto scale = scale_arg(args, t.edit->scale, error);
        if (!error.empty()) {
            return fail("bad_request", error);
        }
        if (const auto it = args.find("style"); it != args.end()) {
            const auto style = it->is_string() ? tune::parse_style(it->get<std::string>()) : std::nullopt;
            if (!style || amount || drift) {
                return fail("bad_request", "style must be one of as_sung, gentle, tight, robot, monotone, deeper, "
                                           "brighter, without amount or drift.");
            }
            const double transpose = t.map.transpose_semitones;
            const bool changed = ctx.bus.edit_pitch(
                t.track_id, t.clip_id, t.seed, std::string("Pitch Style: ") + tune::style_name(*style),
                [&](tune::PitchEdit& edit) {
                    if (scale) {
                        edit.scale = *scale;
                    }
                    (void)tune::apply_style(edit, ids, *style, transpose);
                    return true;
                });
            return changed ? edited_reply(t, ctx, ids) : unchanged(ctx, t);
        }
        if (!amount && !drift && !scale) {
            return fail("bad_request", "Give amount, drift, key, scale or style.");
        }
        const bool changed = ctx.bus.correct_pitch(t.track_id, t.clip_id, t.seed, ids, amount, drift, scale);
        return changed ? edited_reply(t, ctx, ids) : unchanged(ctx, t);
    }
    return fail("unknown_tool", "Unknown tune tool.");
}

std::optional<json> read_tune_resource(std::string_view uri, TuneContext& ctx) {
    constexpr std::string_view kPrefix = "baccan://tune/";
    if (!uri.starts_with(kPrefix)) {
        return std::nullopt;
    }
    uri.remove_prefix(kPrefix.size());
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    const char* end = uri.data() + uri.size();
    const auto a = std::from_chars(uri.data(), end, track);
    if (a.ec != std::errc{} || a.ptr == end || *a.ptr != '/') {
        return std::nullopt;
    }
    const auto b = std::from_chars(a.ptr + 1, end, clip);
    if (b.ec != std::errc{} || b.ptr != end) {
        return std::nullopt;
    }
    const auto t = find_target(track, clip, ctx);
    if (!t.has_value()) {
        return std::nullopt;
    }
    return clip_json(*t, ctx, false);
}

} // namespace baccan::ai

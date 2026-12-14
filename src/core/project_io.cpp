#include "core/atomic_file.hpp"
#include "core/project_io.hpp"

#include "core/audio_stretch.hpp"
#include "core/lyrics.hpp"
#include "core/pitch_edit.hpp"
#include "core/sample_processing.hpp"
#include "core/sampler_zones.hpp"
#include "core/zone_json.hpp"
#include "core/zip_archive.hpp"

#include "baccan/version.hpp"
#include "core/wav_io.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>

namespace baccan::core {

namespace {

/// Set by project_to_json_string() while it serializes (single UI thread; see AudioPathMapper).
thread_local const AudioPathMapper* g_audio_mapper = nullptr;

using json = nlohmann::json;

json markers_to_json(const std::vector<MarkerModel>& markers) {
    json arr = json::array();
    for (const MarkerModel& m : markers) {
        arr.push_back({{"id", m.marker_id}, {"beat", m.beat}, {"name", m.name},
                       {"color", m.color_rgba}});
    }
    return arr;
}

std::string color_to_hex(std::uint32_t rgba) {
    char buf[16]{};
    const unsigned r = (rgba >> 24U) & 0xFFU;
    const unsigned g = (rgba >> 16U) & 0xFFU;
    const unsigned b = (rgba >> 8U) & 0xFFU;
    const unsigned a = rgba & 0xFFU;
    if (a == 0xFFU) {
        std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    } else {
        std::snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X", r, g, b, a);
    }
    return buf;
}

std::uint32_t hex_to_color(std::string_view hex, std::uint32_t fallback = 0xE0A030FF) noexcept {
    if (hex.size() != 7 && hex.size() != 9) {
        return fallback;
    }
    if (hex[0] != '#') {
        return fallback;
    }
    std::uint32_t val = 0;
    const auto [ptr, ec] = std::from_chars(hex.data() + 1, hex.data() + hex.size(), val, 16);
    if (ec != std::errc{} || ptr != hex.data() + hex.size()) {
        return fallback;
    }
    if (hex.size() == 7) {
        return (static_cast<std::uint32_t>(val) << 8U) | 0xFFU;
    }
    return static_cast<std::uint32_t>(val);
}

const char* category_to_str(TrackCategory kind) noexcept {
    switch (kind) {
    case TrackCategory::Instrument:
        return "instrument";
    case TrackCategory::Audio:
        return "audio";
    case TrackCategory::Aux:
        return "aux";
    case TrackCategory::Group:
        return "group";
    }
    return "instrument";
}

TrackCategory str_to_category(std::string_view s) noexcept {
    if (s == "audio") {
        return TrackCategory::Audio;
    }
    if (s == "aux") {
        return TrackCategory::Aux;
    }
    if (s == "group") {
        return TrackCategory::Group;
    }
    return TrackCategory::Instrument;
}

json strip_to_json(const StripModel& strip) {
    return json{
        {"gain_db", strip.gain_db},
        {"pan", strip.pan},
        {"mute", strip.mute},
        {"solo", strip.solo},
    };
}

StripModel strip_from_json(const json& j) {
    StripModel s;
    if (!j.is_object()) {
        return s;
    }
    s.gain_db = j.value("gain_db", 0.0F);
    s.pan = j.value("pan", 0.0F);
    s.mute = j.value("mute", false);
    s.solo = j.value("solo", false);
    return s;
}

json sound_to_json(const SoundReference& s) {
    json presets = json::array();
    for (const InstrumentPreset& p : s.presets) {
        json params = json::array();
        for (const auto& [id, value] : p.params) {
            params.push_back(json{{"id", id}, {"value", value}});
        }
        presets.push_back(json{{"name", p.name}, {"params", std::move(params)}});
    }
    return json{{"origin", s.origin},
                {"pack_id", s.pack_id},
                {"pack_name", s.pack_name},
                {"pack_version", s.pack_version},
                {"instrument_id", s.instrument_id},
                {"instrument_name", s.instrument_name},
                {"category", s.category},
                {"path", s.path},
                {"authors", s.authors},
                {"source", s.source},
                {"source_version", s.source_version},
                {"licence", s.licence},
                {"requests", s.requests},
                {"notes", s.notes},
                {"presets", std::move(presets)}};
}

SoundReference sound_from_json(const json& j) {
    SoundReference s;
    const auto text = [](const json& holder, const char* key) {
        const auto it = holder.find(key);
        return it != holder.end() && it->is_string() ? it->get<std::string>() : std::string{};
    };
    const auto list = [&j](const char* key) {
        std::vector<std::string> out;
        if (const auto it = j.find(key); it != j.end() && it->is_array()) {
            for (const json& v : *it) {
                if (v.is_string()) {
                    out.push_back(v.get<std::string>());
                }
            }
        }
        return out;
    };
    s.origin = text(j, "origin");
    s.pack_id = text(j, "pack_id");
    s.pack_name = text(j, "pack_name");
    s.pack_version = text(j, "pack_version");
    s.instrument_id = text(j, "instrument_id");
    s.instrument_name = text(j, "instrument_name");
    s.category = text(j, "category");
    s.path = text(j, "path");
    s.authors = list("authors");
    s.source = text(j, "source");
    s.source_version = text(j, "source_version");
    s.licence = text(j, "licence");
    s.requests = list("requests");
    s.notes = list("notes");
    if (const auto presets = j.find("presets"); presets != j.end() && presets->is_array()) {
        for (const json& p : *presets) {
            if (!p.is_object()) {
                continue;
            }
            InstrumentPreset preset;
            preset.name = text(p, "name");
            if (const auto params = p.find("params"); params != p.end() && params->is_array()) {
                for (const json& v : *params) {
                    if (v.is_object() && v.contains("id") && v["id"].is_number_unsigned() && v.contains("value") &&
                        v["value"].is_number()) {
                        preset.params.emplace_back(v["id"].get<std::uint32_t>(),
                                                   static_cast<float>(std::clamp(v["value"].get<double>(), 0.0, 1.0)));
                    }
                }
            }
            s.presets.push_back(std::move(preset));
        }
    }
    sanitize_sound(s);
    return s;
}

json device_to_json(const DeviceInstanceModel& dev) {
    json params_arr = json::array();
    for (const auto& [pid, val] : dev.params) {
        params_arr.push_back(json{{"id", pid}, {"value", val}});
    }
    json out{
        {"instance_id", dev.instance_id},
        {"plugin_id", dev.plugin_id},
        {"params", std::move(params_arr)},
    };
    if (!dev.state_b64.empty()) {
        out["state_b64"] = dev.state_b64;
    }
    if (dev.sidechain_track_id != 0) {
        out["sidechain"] = dev.sidechain_track_id;
    }
    if (dev.bypassed) {
        out["bypassed"] = true;
    }
    if (!dev.compare_params.empty() || dev.compare_slot != 'A') {
        json other = json::array();
        for (const auto& [pid, val] : dev.compare_params) {
            other.push_back(json{{"id", pid}, {"value", val}});
        }
        out["compare"] = json{{"slot", std::string(1, dev.compare_slot)}, {"other", std::move(other)}};
    }
    if (!dev.slots().empty()) {
        json samples = json::array();
        for (const SampleSlotModel& s : dev.slots()) {
            // The container embeds the original audio; the mapper is the clips' one.
            ClipModel source;
            source.name = std::filesystem::path(s.name).stem().string();
            source.audio_path = s.audio_path;
            source.audio_buffer = s.source;
            json entry{{"slot", s.slot},
                       {"name", s.name},
                       {"audio_path", g_audio_mapper != nullptr && *g_audio_mapper
                                          ? (*g_audio_mapper)(source)
                                          : s.audio_path}};
            if (s.processing.remove_dc) {
                entry["remove_dc"] = true;
            }
            if (s.processing.trim_silence) {
                entry["trim_silence"] = true;
            }
            if (s.processing.normalize) {
                entry["normalize"] = true;
            }
            if (s.processing.fade) {
                entry["fade"] = true;
            }
            if (plays_sample_zones(dev)) {
                entry["zone"] = zone_to_json(s.zone);
            }
            if (!s.credit.empty()) {
                entry["credit"] = json{{"author", s.credit.author},
                                       {"source", s.credit.source},
                                       {"licence", s.credit.licence}};
            }
            samples.push_back(std::move(entry));
        }
        out["samples"] = std::move(samples);
    }
    if (dev.sound.has_value()) {
        out["sound"] = sound_to_json(*dev.sound);
    }
    return out;
}

std::optional<DeviceInstanceModel> device_from_json(const json& j,
                                                    const std::filesystem::path& base_dir,
                                                    const ProjectAudioResolver& resolve_audio) {
    if (!j.is_object() || !j.contains("plugin_id") || !j["plugin_id"].is_string()) {
        return std::nullopt;
    }
    DeviceInstanceModel dev;
    dev.instance_id = j.value("instance_id", 1U);
    dev.plugin_id = j["plugin_id"].get<std::string>();
    dev.state_b64 = j.value("state_b64", std::string{});
    dev.sidechain_track_id = j.value("sidechain", 0U);
    if (const auto by = j.find("bypassed"); by != j.end() && by->is_boolean()) {
        dev.bypassed = by->get<bool>();
    }
    if (const auto cmp = j.find("compare"); cmp != j.end() && cmp->is_object()) {
        if (const auto slot = cmp->find("slot"); slot != cmp->end() && slot->is_string() &&
                                                  (*slot == "A" || *slot == "B")) {
            dev.compare_slot = slot->get<std::string>()[0];
        }
        if (const auto other = cmp->find("other"); other != cmp->end() && other->is_array()) {
            for (const auto& p : *other) {
                if (p.is_object() && p.contains("id") && p["id"].is_number_unsigned() && p.contains("value") &&
                    p["value"].is_number()) {
                    dev.compare_params.emplace_back(p["id"].get<std::uint32_t>(),
                                                    std::clamp(p["value"].get<float>(), 0.0F, 1.0F));
                }
            }
        }
    }
    const std::uint32_t capacity = sample_slot_capacity(dev);
    std::size_t left_out = 0; ///< zones loaded without audio (AUDIT_2 M7)
    if (capacity > 0 && j.contains("samples") && j["samples"].is_array()) {
        SampleCache cache; // sampler zones that share a file share its audio
        std::vector<bool> seen(capacity, false);
        // A player or sampler holds no more audio from a project than from a pack (AUDIT_2 M7):
        // zones past kMaxInstrumentAudioBytes keep their reference but no audio.
        std::set<const AudioClipBuffer*> counted;
        std::size_t audio_bytes = 0;
        for (const auto& sj : j["samples"]) {
            if (!sj.is_object() || !sj.contains("slot") || !sj["slot"].is_number_unsigned() ||
                !sj.contains("audio_path") || !sj["audio_path"].is_string()) {
                continue;
            }
            SampleSlotModel s;
            s.slot = sj["slot"].get<std::uint32_t>();
            if (s.slot >= capacity || seen[s.slot]) {
                continue;
            }
            seen[s.slot] = true;
            s.audio_path = sj["audio_path"].get<std::string>();
            s.name = sj.value("name", std::filesystem::path(s.audio_path).filename().string());
            if (resolve_audio && !s.audio_path.empty()) {
                s.audio_path = resolve_audio(s.audio_path).string();
            }
            s.processing.remove_dc = sj.value("remove_dc", false);
            s.processing.trim_silence = sj.value("trim_silence", false);
            s.processing.normalize = sj.value("normalize", false);
            s.processing.fade = sj.value("fade", false);
            if (const auto credit = sj.find("credit"); credit != sj.end() && credit->is_object()) {
                const auto text = [&credit](const char* key) {
                    const auto it = credit->find(key);
                    return it != credit->end() && it->is_string() ? it->get<std::string>() : std::string{};
                };
                s.credit = {text("author"), text("source"), text("licence")};
                sanitize_credit(s.credit);
            }
            // A missing file keeps the entry (and so the reference); the pad plays its synth voice,
            // a sampler zone stays silent.
            if (plays_sample_zones(dev)) {
                s.processing = {};
                if (const auto zone = sj.find("zone"); zone != sj.end()) {
                    s.zone = zone_from_json(*zone);
                }
                if (audio_bytes <= instrument_audio_budget()) {
                    (void)cache.load(s, base_dir);
                    for (const AudioClipBuffer* b : {s.source.get(), s.buffer.get()}) {
                        if (b != nullptr && counted.insert(b).second) {
                            audio_bytes += b->frame_count() * 2U * sizeof(float);
                        }
                    }
                } else {
                    ++left_out;
                }
                sanitize_zone(s.zone, s.buffer != nullptr ? s.buffer->frame_count() : 0);
            } else {
                (void)load_sample_slot_audio(s, base_dir);
            }
            dev.samples.push_back(std::move(s));
        }
        std::ranges::sort(dev.samples, {}, &SampleSlotModel::slot);
        if (is_player(dev)) {
            dev.bank = std::make_shared<const std::vector<SampleSlotModel>>(std::move(dev.samples));
            dev.samples.clear();
        }
    }
    if (const auto sound = j.find("sound"); is_player(dev) && sound != j.end() && sound->is_object()) {
        dev.sound = sound_from_json(*sound);
    }
    if (left_out > 0) {
        if (!dev.sound.has_value() && is_player(dev)) {
            dev.sound = SoundReference{};
        }
        if (dev.sound.has_value()) {
            dev.sound->notes.push_back("Left out when the project opened: " + std::to_string(left_out) +
                                       " zones beyond the 4 GiB of audio an instrument may hold");
            sanitize_sound(*dev.sound);
        }
    }
    if (j.contains("params") && j["params"].is_array()) {
        for (const auto& p : j["params"]) {
            if (p.is_object() && p.contains("id") && p.contains("value")) {
                dev.params.emplace_back(p["id"].get<std::uint32_t>(), p["value"].get<float>());
            }
        }
    }
    return dev;
}

json track_to_json(const TrackModel& trk) {
    json inserts_arr = json::array();
    for (std::size_t i = 0; i < TrackModel::kMaxInserts; ++i) {
        if (const auto& slot_opt = trk.inserts[i]; slot_opt.has_value()) {
            json ins = device_to_json(*slot_opt);
            ins["slot_index"] = i;
            inserts_arr.push_back(std::move(ins));
        }
    }

    json sends_arr = json::array();
    for (const SendModel& snd : trk.sends) {
        sends_arr.push_back(json{
            {"aux_track_id", snd.aux_track_id},
            {"enabled", snd.enabled},
            {"gain_db", snd.gain_db},
            {"pre_fader", snd.pre_fader},
        });
    }

    const auto clips_to_json = [](const std::vector<ClipModel>& list) {
    json clips_arr = json::array();
    for (const ClipModel& clp : list) {
        json cj{
            {"id", clp.clip_id},
            {"type", clp.kind == ClipKind::Audio ? "audio" : "midi"},
            {"name", clp.name},
            {"start_beat", clp.start_beat},
            {"length_beats", clp.length_beats},
        };
        if (clp.kind == ClipKind::Midi) {
            json notes_arr = json::array();
            for (const MidiNote& n : clp.notes) {
                notes_arr.push_back(json{
                    {"id", n.note_id},
                    {"pitch", n.pitch},
                    {"velocity", n.velocity},
                    {"start_beat", n.start_beat},
                    {"length_beats", n.length_beats},
                });
                if (n.has_glide()) {
                    notes_arr.back()["bend_start"] = n.bend_start;
                    notes_arr.back()["bend_end"] = n.bend_end;
                }
            }
            cj["notes"] = std::move(notes_arr);
            if (!clp.controllers.empty()) { // M25: only written when there are lanes
                json lanes = json::array();
                for (const ControllerLane& lane : clp.controllers) {
                    json pts = json::array();
                    for (const ControllerPoint& pt : lane.points) {
                        pts.push_back({{"id", pt.point_id}, {"beat", pt.beat}, {"value", pt.value}});
                    }
                    const char* kind_name = lane.kind == ControllerKind::PitchBend        ? "pitch_bend"
                                            : lane.kind == ControllerKind::ChannelPressure ? "channel_pressure"
                                                                                            : "cc";
                    json lj{{"kind", kind_name}, {"points", std::move(pts)}};
                    if (lane.kind == ControllerKind::CC) {
                        lj["number"] = lane.number;
                    }
                    lanes.push_back(std::move(lj));
                }
                cj["controllers"] = std::move(lanes);
            }
        } else {
            cj["audio_path"] = g_audio_mapper != nullptr && *g_audio_mapper ? (*g_audio_mapper)(clp)
                                                                              : clp.audio_path;
            if (clp.source_offset_beats != 0.0) {
                cj["source_offset_beats"] = clp.source_offset_beats;
            }
            if (clp.playback_rate != 1.0) {
                cj["playback_rate"] = clp.playback_rate;
            }
            if (clp.playback_rate != 1.0 || !clp.preserve_pitch || clp.follow_tempo) {
                cj["preserve_pitch"] = clp.preserve_pitch;
            }
            if (clp.follow_tempo) { // D-022
                cj["follow_tempo"] = true;
            }
            if (clp.source_tempo.known()) {
                cj["source_bpm"] = clp.source_tempo.bpm;
                if (!clp.source_tempo.points.empty()) {
                    json pts = json::array();
                    for (const TempoPoint& pt : clp.source_tempo.points) {
                        pts.push_back({{"beat", pt.beat}, {"bpm", pt.bpm}, {"ramp", pt.ramp}});
                    }
                    cj["source_tempo"] = std::move(pts);
                }
            }
            if (clp.gain_db != 0.0F) {
                cj["gain_db"] = clp.gain_db;
            }
            if (clp.fade_in_beats > 0.0) {
                cj["fade_in_beats"] = clp.fade_in_beats;
            }
            if (clp.fade_out_beats > 0.0) {
                cj["fade_out_beats"] = clp.fade_out_beats;
            }
        }
        if (clp.muted) {
            cj["muted"] = true;
        }
        if (clp.kind == ClipKind::Audio && clp.pitch_edit != nullptr) { // Baccan Tune: only when edited
            cj["pitch_edit"] = pitch_edit_to_json(*clp.pitch_edit);
        }
        clips_arr.push_back(std::move(cj));
    }
    return clips_arr;
    };
    json clips_arr = clips_to_json(trk.clips);

    json out{
        {"id", trk.track_id},
        {"kind", category_to_str(trk.kind)},
        {"name", trk.name},
        {"color", color_to_hex(trk.color_rgba)},
        {"strip", strip_to_json(trk.strip)},
        {"inserts", std::move(inserts_arr)},
    };
    if (trk.instrument.has_value()) {
        out["instrument"] = device_to_json(*trk.instrument);
    }
    if (trk.kind != TrackCategory::Aux) {
        out["sends"] = std::move(sends_arr);
        out["clips"] = std::move(clips_arr);
    }
    if (!trk.automation_lanes.empty()) {
        json lanes_arr = json::array();
        for (const AutomationLane& lane : trk.automation_lanes) {
            json pts_arr = json::array();
            for (const AutomationPoint& pt : lane.points) {
                pts_arr.push_back({
                    {"id", pt.point_id},
                    {"beat", pt.beat},
                    {"value", pt.value},
                });
            }
            const char* target_str = "gain_db";
            if (lane.target_kind == AutomationTargetKind::StripPan) {
                target_str = "pan";
            } else if (lane.target_kind == AutomationTargetKind::DeviceParam) {
                target_str = "device_param";
            } else if (lane.target_kind == AutomationTargetKind::SendGain) {
                target_str = "send_gain";
            }
            lanes_arr.push_back({
                {"id", lane.lane_id},
                {"target", target_str},
                {"slot_index", lane.slot_index},
                {"param_id", lane.param_id},
                {"enabled", lane.enabled},
                {"expanded", lane.expanded},
                {"points", std::move(pts_arr)},
            });
        }
        out["automation_lanes"] = std::move(lanes_arr);
    }
    if (trk.armed) {
        out["armed"] = true;
    }
    if (trk.output_track_id != 0) {
        out["output"] = trk.output_track_id;
    }
    if (trk.frozen) {
        out["frozen"] = true;
        out["frozen_clips"] = clips_to_json(trk.frozen_clips);
    }
    if (trk.kind == TrackCategory::Audio && !(trk.input == TrackInputModel{})) {
        out["input"] = {{"first_channel", trk.input.first_channel},
                        {"stereo", trk.input.stereo},
                        {"monitor", trk.input.monitor}};
    }
    return out;
}

/// D-022: the source tempo of an audio clip and whether it follows the project. Wrong types are read
/// as absent: a hand-edited file must never stop the project loading.
void read_source_tempo(const json& cj, ClipModel& clip) {
    const auto number = [](const json& j, const char* key) {
        const auto it = j.find(key);
        return it != j.end() && it->is_number() ? it->get<double>() : 0.0;
    };
    const double bpm = number(cj, "source_bpm");
    if (bpm > 0.0) {
        clip.source_tempo.bpm = std::clamp(bpm, kMinTempoBpm, kMaxTempoBpm);
        if (const auto it = cj.find("source_tempo"); it != cj.end() && it->is_array()) {
            for (const json& pj : *it) {
                if (!pj.is_object() || !(number(pj, "beat") > 0.0) || !(number(pj, "bpm") > 0.0)) {
                    continue;
                }
                const auto ramp = pj.find("ramp");
                clip.source_tempo.points.push_back(
                    {number(pj, "beat"), std::clamp(number(pj, "bpm"), kMinTempoBpm, kMaxTempoBpm),
                     ramp != pj.end() && ramp->is_boolean() && ramp->get<bool>()});
            }
            std::ranges::stable_sort(clip.source_tempo.points, {}, &TempoPoint::beat);
        }
    }
    const auto follow = cj.find("follow_tempo");
    clip.follow_tempo = follow != cj.end() && follow->is_boolean() && follow->get<bool>() && clip.source_tempo.known();
}

TrackModel track_from_json(const json& j, const std::filesystem::path& base_dir,
                           const ProjectAudioResolver& resolve_audio) {
    TrackModel trk;
    trk.track_id = j.value("id", 1U);
    trk.kind = str_to_category(j.value("kind", std::string{"instrument"}));
    trk.name = j.value("name", std::string{"Track"});
    trk.color_rgba = hex_to_color(j.value("color", std::string{"#E0A030"}));
    trk.armed = j.value("armed", false);
    trk.output_track_id = j.value("output", 0U);
    if (j.contains("input") && j["input"].is_object()) {
        const json& in = j["input"];
        trk.input.first_channel = std::clamp(in.value("first_channel", 0), 0, 7);
        trk.input.stereo = in.value("stereo", true);
        trk.input.monitor = in.value("monitor", false);
    }
    if (j.contains("strip")) {
        trk.strip = strip_from_json(j["strip"]);
    }
    if (j.contains("instrument")) {
        trk.instrument = device_from_json(j["instrument"], base_dir, resolve_audio);
    }
    if (j.contains("inserts") && j["inserts"].is_array()) {
        std::size_t fallback_slot = 0;
        for (const auto& ins_j : j["inserts"]) {
            const std::size_t slot = ins_j.value("slot_index", fallback_slot);
            if (slot < TrackModel::kMaxInserts) {
                trk.inserts[slot] = device_from_json(ins_j, base_dir, resolve_audio);
            }
            ++fallback_slot;
        }
    }
    if (j.contains("sends") && j["sends"].is_array()) {
        for (const auto& sj : j["sends"]) {
            if (sj.is_object()) {
                SendModel s;
                s.aux_track_id = sj.value("aux_track_id", 0U);
                s.enabled = sj.value("enabled", true);
                s.gain_db = sj.value("gain_db", -6.0F);
                s.pre_fader = sj.value("pre_fader", false);
                trk.sends.push_back(s);
            }
        }
    }
    const auto clips_from_json = [&base_dir, &resolve_audio](const json& arr, std::vector<ClipModel>& dest) {
        for (const auto& cj : arr) {
            if (!cj.is_object()) {
                continue;
            }
            ClipModel clp;
            clp.clip_id = cj.value("id", 1U);
            const std::string ctype = cj.value("type", std::string{"midi"});
            clp.kind = (ctype == "audio") ? ClipKind::Audio : ClipKind::Midi;
            clp.name = cj.value("name", std::string{"Clip"});
            clp.start_beat = cj.value("start_beat", 0.0);
            clp.length_beats = cj.value("length_beats", 4.0);
            if (clp.kind == ClipKind::Midi && cj.contains("notes") && cj["notes"].is_array()) {
                for (const auto& nj : cj["notes"]) {
                    if (nj.is_object()) {
                        MidiNote n;
                        n.note_id = nj.value("id", 1U);
                        n.pitch = nj.value("pitch", static_cast<std::uint8_t>(60));
                        n.velocity = nj.value("velocity", static_cast<std::uint8_t>(100));
                        n.start_beat = nj.value("start_beat", 0.0);
                        n.length_beats = nj.value("length_beats", 1.0);
                        n.bend_start = std::clamp(nj.value("bend_start", 0.0F), -kMaxGlideSemitones,
                                                  kMaxGlideSemitones);
                        n.bend_end = std::clamp(nj.value("bend_end", 0.0F), -kMaxGlideSemitones,
                                                kMaxGlideSemitones);
                        clp.notes.push_back(n);
                    }
                }
                if (cj.contains("controllers") && cj["controllers"].is_array()) {
                    for (const auto& lj : cj["controllers"]) {
                        if (!lj.is_object()) {
                            continue;
                        }
                        ControllerLane lane;
                        const std::string kind_name = lj.value("kind", std::string{"cc"});
                        lane.kind = kind_name == "pitch_bend"         ? ControllerKind::PitchBend
                                    : kind_name == "channel_pressure" ? ControllerKind::ChannelPressure
                                                                      : ControllerKind::CC;
                        lane.number = lane.kind != ControllerKind::CC
                                          ? std::uint8_t{0}
                                          : static_cast<std::uint8_t>(std::clamp(lj.value("number", 1), 0, 127));
                        if (lj.contains("points") && lj["points"].is_array()) {
                            for (const auto& pj : lj["points"]) {
                                if (pj.is_object()) {
                                    lane.points.push_back({pj.value("id", 0U), std::max(0.0, pj.value("beat", 0.0)),
                                                           std::clamp(pj.value("value", 0.0F), 0.0F, 1.0F)});
                                }
                            }
                        }
                        std::ranges::stable_sort(lane.points, {}, &ControllerPoint::beat);
                        clp.controllers.push_back(std::move(lane));
                    }
                }
            } else if (clp.kind == ClipKind::Audio) {
                clp.audio_path = cj.value("audio_path", std::string{});
                clp.source_offset_beats = std::max(0.0, cj.value("source_offset_beats", 0.0));
                clp.playback_rate = cj.value("playback_rate", 1.0);
                clp.preserve_pitch = cj.value("preserve_pitch", true);
                read_source_tempo(cj, clp);
                clp.gain_db = std::clamp(cj.value("gain_db", 0.0F), -60.0F, 24.0F);
                clp.fade_in_beats = std::max(0.0, cj.value("fade_in_beats", 0.0));
                clp.fade_out_beats = std::max(0.0, cj.value("fade_out_beats", 0.0));
                if (!clp.audio_path.empty()) {
                    if (resolve_audio) {
                        clp.audio_path = resolve_audio(clp.audio_path).string();
                    }
                    std::filesystem::path wav_p(clp.audio_path);
                    if (wav_p.is_relative() && !base_dir.empty()) {
                        wav_p = base_dir / wav_p;
                    }
                    prepare_clip_audio(clp, load_audio_file(wav_p));
                }
                if (const auto it = cj.find("pitch_edit"); it != cj.end()) {
                    clp.pitch_edit = pitch_edit_from_json(*it);
                }
            }
            if (const auto it = cj.find("muted"); it != cj.end() && it->is_boolean()) {
                clp.muted = it->get<bool>();
            }
            dest.push_back(std::move(clp));
        }
    };
    if (j.contains("clips") && j["clips"].is_array()) {
        clips_from_json(j["clips"], trk.clips);
    }
    trk.frozen = j.value("frozen", false);
    if (trk.frozen && j.contains("frozen_clips") && j["frozen_clips"].is_array()) {
        clips_from_json(j["frozen_clips"], trk.frozen_clips);
    }
    if (j.contains("automation_lanes") && j["automation_lanes"].is_array()) {
        for (const auto& lj : j["automation_lanes"]) {
            if (!lj.is_object()) {
                continue;
            }
            AutomationLane lane;
            lane.lane_id = lj.value("id", 1U);
            const std::string tstr = lj.value("target", std::string{"gain_db"});
            if (tstr == "pan") {
                lane.target_kind = AutomationTargetKind::StripPan;
            } else if (tstr == "device_param") {
                lane.target_kind = AutomationTargetKind::DeviceParam;
            } else if (tstr == "send_gain") {
                lane.target_kind = AutomationTargetKind::SendGain;
            } else {
                lane.target_kind = AutomationTargetKind::StripGain;
            }
            lane.slot_index = lj.value("slot_index", -1);
            lane.param_id = lj.value("param_id", 0U);
            lane.enabled = lj.value("enabled", true);
            lane.expanded = lj.value("expanded", false);
            if (lj.contains("points") && lj["points"].is_array()) {
                for (const auto& pj : lj["points"]) {
                    if (pj.is_object()) {
                        AutomationPoint pt;
                        pt.point_id = pj.value("id", 1U);
                        pt.beat = std::max(0.0, pj.value("beat", 0.0));
                        pt.value = std::clamp(pj.value("value", 0.5F), 0.0F, 1.0F);
                        lane.points.push_back(pt);
                    }
                }
                std::ranges::sort(lane.points, [](const AutomationPoint& a, const AutomationPoint& b) {
                    return a.beat < b.beat;
                });
            }
            trk.automation_lanes.push_back(std::move(lane));
        }
    }
    return trk;
}

} // namespace

std::string project_to_json_string(const ProjectModel& project, const AudioPathMapper& mapper) {
    struct MapperScope {
        explicit MapperScope(const AudioPathMapper* m) { g_audio_mapper = m; }
        ~MapperScope() { g_audio_mapper = nullptr; }
    } scope(&mapper);
    json tracks_arr = json::array();
    json aux_arr = json::array();
    for (const TrackModel& trk : project.tracks) {
        if (trk.kind == TrackCategory::Aux) {
            aux_arr.push_back(track_to_json(trk));
        } else {
            tracks_arr.push_back(track_to_json(trk));
        }
    }

    json master_inserts = json::array();
    for (std::size_t i = 0; i < MasterModel::kMaxInserts; ++i) {
        if (const auto& slot_opt = project.master.inserts[i]; slot_opt.has_value()) {
            json ins = device_to_json(*slot_opt);
            ins["slot_index"] = i;
            master_inserts.push_back(std::move(ins));
        }
    }

    json tempo_points = json::array();
    for (const TempoPoint& tp : project.transport.tempo_points) {
        tempo_points.push_back({{"beat", tp.beat}, {"bpm", tp.bpm}, {"ramp", tp.ramp}});
    }
    json signature_points = json::array();
    for (const SignaturePoint& sp : project.transport.signature_points) {
        signature_points.push_back({{"beat", sp.beat}, {"num", sp.num}, {"den", sp.den}});
    }
    json root{
        {"format", kProjectFormatId},
        {"format_version", project.format_version},
        {"title", project.title},
        {"app", {{"name", kAppName}, {"version", kVersionString}}},
        {"transport",
         {
             {"bpm", project.transport.bpm},
             {"time_signature", {project.transport.time_sig_num, project.transport.time_sig_den}},
             {"loop",
              {
                  {"enabled", project.transport.loop_enabled},
                  {"start_beat", project.transport.loop_start_beats},
                  {"end_beat", project.transport.loop_end_beats},
              }},
         }},
        {"markers", markers_to_json(project.markers)},
        {"tracks", std::move(tracks_arr)},
        {"aux_tracks", std::move(aux_arr)},
        {"master",
         {
             {"strip", strip_to_json(project.master.strip)},
             {"inserts", std::move(master_inserts)},
         }},
    };
    // 0.2: like the M25 keys below, written only when there is a video.
    if (project.video.has_value()) {
        root["video"] = {{"path", project.video->path},
                         {"start_beat", project.video->start_beat},
                         {"offset_seconds", project.video->offset_seconds},
                         {"opacity", project.video->opacity}};
    }
    // 0.2 Teleprompter: written only when the song has lyrics.
    if (!project.lyrics.empty()) {
        json lines = json::array();
        for (const LyricLineModel& l : project.lyrics) {
            lines.push_back({{"id", l.line_id}, {"start_beat", l.start_beat}, {"length_beats", l.length_beats},
                             {"text", l.text}});
        }
        root["lyrics"] = std::move(lines);
    }
    // M25: the keys exist only when there is something to say, so ordinary projects stay readable
    // (and byte-compatible) for older builds.
    if (!project.midi_mappings.empty()) {
        json maps = json::array();
        for (const MidiMappingModel& m : project.midi_mappings) {
            const char* kind = m.kind == AutomationTargetKind::StripGain   ? "gain_db"
                               : m.kind == AutomationTargetKind::StripPan  ? "pan"
                               : m.kind == AutomationTargetKind::SendGain  ? "send_gain"
                                                                           : "device_param";
            maps.push_back({{"id", m.mapping_id}, {"cc", m.cc}, {"channel", m.channel}, {"target", kind},
                            {"track_id", m.track_id}, {"slot_index", m.slot_index}, {"param_id", m.param_id}});
        }
        root["midi_mappings"] = std::move(maps);
    }
    if (!tempo_points.empty()) {
        root["transport"]["tempo_points"] = std::move(tempo_points);
    }
    if (!signature_points.empty()) {
        root["transport"]["signature_points"] = std::move(signature_points);
    }
    // `replace`: a name that is not valid UTF-8 must never make saving (or autosave) fail.
    return root.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
}

namespace {

std::optional<ProjectModel> parse_project(std::string_view json_text,
                                          const std::filesystem::path& base_dir,
                                          std::string* error_out,
                                          const ProjectAudioResolver& resolve_audio) {
    const json root = json::parse(json_text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        if (error_out != nullptr) {
            *error_out = "Invalid JSON syntax";
        }
        return std::nullopt;
    }

    if (const auto fmt = root.find("format"); fmt != root.end() &&
        !(fmt->is_string() && fmt->get<std::string>() == kProjectFormatId)) {
        if (error_out != nullptr) {
            *error_out = "Not a Baccan project file";
        }
        return std::nullopt;
    }
    if (!root.contains("format_version") || !root["format_version"].is_number_integer()) {
        if (error_out != nullptr) {
            *error_out = "Missing integer format_version";
        }
        return std::nullopt;
    }
    const int ver = root["format_version"].get<int>();
    if (ver < 1 || ver > ProjectModel::kCurrentFormatVersion) {
        if (error_out != nullptr) {
            *error_out = "Unsupported format_version";
        }
        return std::nullopt;
    }

    ProjectModel proj;
    proj.format_version = ver;
    proj.source_dir = base_dir;
    proj.title = root.value("title", std::string{"Untitled"});

    if (root.contains("transport") && root["transport"].is_object()) {
        const json& tp = root["transport"];
        proj.transport.bpm = std::clamp(tp.value("bpm", 120.0), 20.0, 999.0);
        if (tp.contains("time_signature") && tp["time_signature"].is_array() &&
            tp["time_signature"].size() == 2) {
            proj.transport.time_sig_num = tp["time_signature"][0].get<std::uint8_t>();
            proj.transport.time_sig_den = tp["time_signature"][1].get<std::uint8_t>();
        }
        if (tp.contains("tempo_points") && tp["tempo_points"].is_array()) {
            for (const auto& tj : tp["tempo_points"]) {
                if (tj.is_object()) {
                    proj.transport.tempo_points.push_back(
                        {tj.value("beat", 0.0), tj.value("bpm", 120.0), tj.value("ramp", false)});
                }
            }
        }
        if (tp.contains("signature_points") && tp["signature_points"].is_array()) {
            for (const auto& sj : tp["signature_points"]) {
                if (sj.is_object()) {
                    proj.transport.signature_points.push_back(
                        {sj.value("beat", 0.0), sj.value("num", static_cast<std::uint8_t>(4)),
                         sj.value("den", static_cast<std::uint8_t>(4))});
                }
            }
        }
        if (tp.contains("loop") && tp["loop"].is_object()) {
            const json& lp = tp["loop"];
            proj.transport.loop_enabled = lp.value("enabled", false);
            proj.transport.loop_start_beats = lp.value("start_beat", 0.0);
            proj.transport.loop_end_beats = lp.value("end_beat", 16.0);
        }
    }

    if (root.contains("markers") && root["markers"].is_array()) {
        for (const auto& mj : root["markers"]) {
            if (!mj.is_object()) {
                continue;
            }
            MarkerModel m;
            m.marker_id = mj.value("id", 0U);
            m.beat = std::max(0.0, mj.value("beat", 0.0));
            m.name = mj.value("name", std::string{"Marker"});
            m.color_rgba = mj.value("color", 0xE0A030FFU);
            proj.markers.push_back(std::move(m));
        }
        std::ranges::stable_sort(proj.markers, {}, &MarkerModel::beat);
    }

    if (root.contains("video") && root["video"].is_object()) {
        const json& vj = root["video"];
        const auto path_it = vj.find("path");
        if (path_it != vj.end() && path_it->is_string() && !path_it->get<std::string>().empty()) {
            VideoModel v;
            v.path = path_it->get<std::string>();
            const auto number = [&vj](const char* key, double fallback) {
                const auto it = vj.find(key);
                return it != vj.end() && it->is_number() && std::isfinite(it->get<double>()) ? it->get<double>()
                                                                                           : fallback;
            };
            v.start_beat = std::max(0.0, number("start_beat", 0.0));
            v.offset_seconds = std::max(0.0, number("offset_seconds", 0.0));
            v.opacity = static_cast<float>(std::clamp(number("opacity", 1.0), 0.0, 1.0));
            proj.video = std::move(v);
        }
    }

    if (root.contains("lyrics") && root["lyrics"].is_array()) {
        for (const auto& lj : root["lyrics"]) {
            if (!lj.is_object()) {
                continue;
            }
            const auto text_it = lj.find("text");
            if (text_it == lj.end() || !text_it->is_string() || text_it->get<std::string>().empty()) {
                continue;
            }
            const auto number = [&lj](const char* key, double fallback) {
                const auto it = lj.find(key);
                return it != lj.end() && it->is_number() && std::isfinite(it->get<double>()) ? it->get<double>()
                                                                                           : fallback;
            };
            LyricLineModel l;
            const auto id_it = lj.find("id");
            l.line_id = id_it != lj.end() && id_it->is_number_unsigned() ? id_it->get<std::uint32_t>() : 0U;
            l.start_beat = number("start_beat", 0.0);
            l.length_beats = number("length_beats", 4.0);
            l.text = text_it->get<std::string>();
            proj.lyrics.push_back(std::move(l));
        }
        sanitize_lyrics(proj.lyrics);
    }

    if (root.contains("midi_mappings") && root["midi_mappings"].is_array()) {
        for (const auto& mj : root["midi_mappings"]) {
            if (!mj.is_object()) {
                continue;
            }
            MidiMappingModel m;
            m.mapping_id = mj.value("id", 0U);
            m.cc = static_cast<std::uint8_t>(std::clamp(mj.value("cc", 0), 0, 127));
            m.channel = static_cast<std::int8_t>(std::clamp(mj.value("channel", -1), -1, 15));
            const std::string t = mj.value("target", std::string{"device_param"});
            m.kind = t == "gain_db"     ? AutomationTargetKind::StripGain
                     : t == "pan"       ? AutomationTargetKind::StripPan
                     : t == "send_gain" ? AutomationTargetKind::SendGain
                                        : AutomationTargetKind::DeviceParam;
            m.track_id = mj.value("track_id", 0U);
            m.slot_index = mj.value("slot_index", -1);
            m.param_id = mj.value("param_id", 0U);
            proj.midi_mappings.push_back(m);
            proj.next_mapping_id = std::max(proj.next_mapping_id, m.mapping_id + 1U);
        }
    }

    if (root.contains("tracks") && root["tracks"].is_array()) {
        for (const auto& tj : root["tracks"]) {
            if (tj.is_object()) {
                proj.tracks.push_back(track_from_json(tj, base_dir, resolve_audio));
            }
        }
    }
    if (root.contains("aux_tracks") && root["aux_tracks"].is_array()) {
        for (const auto& aj : root["aux_tracks"]) {
            if (aj.is_object()) {
                TrackModel aux = track_from_json(aj, base_dir, resolve_audio);
                aux.kind = TrackCategory::Aux;
                proj.tracks.push_back(std::move(aux));
            }
        }
    }

    if (root.contains("master") && root["master"].is_object()) {
        const json& mj = root["master"];
        if (mj.contains("strip")) {
            proj.master.strip = strip_from_json(mj["strip"]);
        }
        if (mj.contains("inserts") && mj["inserts"].is_array()) {
            std::size_t fallback_slot = 0;
            for (const auto& ins_j : mj["inserts"]) {
                const std::size_t slot = ins_j.value("slot_index", fallback_slot);
                if (slot < MasterModel::kMaxInserts) {
                    proj.master.inserts[slot] = device_from_json(ins_j, base_dir, resolve_audio);
                }
                ++fallback_slot;
            }
        }
    }

    // Recompute monotonic next IDs from loaded entities.
    std::uint32_t max_trk = 0;
    std::uint32_t max_clp = 0;
    std::uint32_t max_note = 0;
    std::uint32_t max_inst = 0;
    std::uint32_t max_lane = 0;
    std::uint32_t max_pt = 0;
    for (const TrackModel& trk : proj.tracks) {
        max_trk = std::max(max_trk, trk.track_id);
        if (trk.instrument.has_value()) {
            max_inst = std::max(max_inst, trk.instrument->instance_id);
        }
        for (const auto& ins : trk.inserts) {
            if (ins.has_value()) {
                max_inst = std::max(max_inst, ins->instance_id);
            }
        }
        for (const ClipModel& clp : trk.frozen_clips) {
            max_clp = std::max(max_clp, clp.clip_id);
        }
        for (const ClipModel& clp : trk.clips) {
            max_clp = std::max(max_clp, clp.clip_id);
            for (const MidiNote& n : clp.notes) {
                max_note = std::max(max_note, n.note_id);
            }
            for (const ControllerLane& lane : clp.controllers) {
                for (const ControllerPoint& pt : lane.points) {
                    max_pt = std::max(max_pt, pt.point_id);
                }
            }
        }
        for (const AutomationLane& lane : trk.automation_lanes) {
            max_lane = std::max(max_lane, lane.lane_id);
            for (const AutomationPoint& pt : lane.points) {
                max_pt = std::max(max_pt, pt.point_id);
            }
        }
    }
    for (const auto& ins : proj.master.inserts) {
        if (ins.has_value()) {
            max_inst = std::max(max_inst, ins->instance_id);
        }
    }
    proj.next_track_id = max_trk + 1;
    proj.next_clip_id = max_clp + 1;
    proj.next_note_id = max_note + 1;
    proj.next_instance_id = max_inst + 1;
    proj.next_lane_id = max_lane + 1;
    proj.next_point_id = max_pt + 1;
    std::uint32_t max_marker = 0;
    for (MarkerModel& m : proj.markers) {
        if (m.marker_id == 0U) {
            m.marker_id = ++max_marker + 100000U; // legacy files without ids
        }
        max_marker = std::max(max_marker, m.marker_id);
    }
    proj.next_marker_id = max_marker + 1;
    std::uint32_t max_lyric = 0;
    for (const LyricLineModel& l : proj.lyrics) {
        max_lyric = std::max(max_lyric, l.line_id);
    }
    for (LyricLineModel& l : proj.lyrics) {
        // Missing or repeated ids (hand-edited files) get fresh ones.
        if (l.line_id == 0U || std::ranges::count(proj.lyrics, l.line_id, &LyricLineModel::line_id) > 1) {
            l.line_id = ++max_lyric;
        }
    }
    proj.next_lyric_id = max_lyric + 1;
    {
        // normalise the tempo / signature points through the map (sorted, clamped, bar-snapped)
        const TempoMap map = proj.transport.tempo_map();
        proj.transport.tempo_points = map.tempo_points();
        proj.transport.signature_points = map.signature_points();
    }
    proj.sanitize_routing();

    return proj;
}

} // namespace

std::optional<ProjectModel> project_from_json_string(std::string_view json_text,
                                                     const std::filesystem::path& base_dir,
                                                     std::string* error_out,
                                                     const ProjectAudioResolver& resolve_audio) {
    // A damaged or hostile file (a number where text is expected, a size that cannot be allocated)
    // is an error to report, not a reason to end the program.
    try {
        return parse_project(json_text, base_dir, error_out, resolve_audio);
    } catch (const ProjectAudioError& e) {
        if (error_out != nullptr) {
            *error_out = e.what();
        }
        return std::nullopt;
    } catch (const std::exception& e) {
        if (error_out != nullptr) {
            *error_out = std::string("Invalid project file: ") + e.what();
        }
        return std::nullopt;
    }
}

bool save_project_text_file(const ProjectModel& project, const std::filesystem::path& file_path,
                            std::string* error_out) {
    if (file_path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(file_path.parent_path(), ec);
    }
    return write_file_atomically(file_path, project_to_json_string(project), error_out);
}

bool save_project_file(const ProjectModel& project, const std::filesystem::path& file_path,
                       std::string* error_out) {
    std::string ext = file_path.extension().string();
    std::ranges::transform(ext, ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".baccan") {
        return save_project_container(project, file_path, error_out);
    }
    return save_project_text_file(project, file_path, error_out);
}

namespace {

std::optional<ProjectModel> load_project(const std::filesystem::path& file_path, std::string* error_out,
                                        bool is_recovery) {
    if (is_zip_file(file_path)) {
        return load_project_container(file_path, error_out);
    }
    const std::ifstream in(file_path);
    if (!in) {
        if (error_out != nullptr) {
            *error_out = "Cannot open project file: " + file_path.string();
        }
        return std::nullopt;
    }
    std::stringstream buf;
    buf << in.rdbuf();
    const auto parent = file_path.parent_path();
    if (is_recovery) {
        return project_from_json_string(buf.str(), parent, error_out);
    }
    std::error_code ec;
    const auto root = std::filesystem::canonical(parent.empty() ? std::filesystem::path{"."} : parent, ec);
    if (ec) {
        if (error_out != nullptr) {
            *error_out = "Cannot resolve the project folder: " + ec.message();
        }
        return std::nullopt;
    }
    const ProjectAudioResolver resolve = [&root](std::string_view ref) {
        if (ref.find('\0') != std::string_view::npos || ref.find("://") != std::string_view::npos) {
            throw ProjectAudioError("Non-local audio reference refused");
        }
        const std::filesystem::path original(ref);
        const auto joined = root / original;
        std::error_code why;
        const auto path = std::filesystem::weakly_canonical(joined, why);
        if (why || std::mismatch(root.begin(), root.end(), path.begin(), path.end()).first != root.end()) {
            throw ProjectAudioError("External audio reference refused; keep legacy project audio inside the project folder");
        }
        // Preserve normal relative references for text-project round trips. If a symlink was
        // resolved, keep its checked target rather than the original spelling.
        return path == joined.lexically_normal() ? original : path;
    };
    return project_from_json_string(buf.str(), root, error_out, resolve);
}

} // namespace

std::optional<ProjectModel> load_project_file(const std::filesystem::path& file_path, std::string* error_out) {
    return load_project(file_path, error_out, false);
}

std::optional<ProjectModel> load_trusted_recovery_snapshot(const std::filesystem::path& file_path,
                                                           std::string* error_out) {
    return load_project(file_path, error_out, true);
}

} // namespace baccan::core

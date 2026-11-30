#include "core/project_harmony.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <string_view>

namespace baccan::core {

namespace {

using nlohmann::json;

/// Positions beyond this (weeks of music) are broken data; the tempo map counts bars in an int.
constexpr double kMaxBeat = 1e7;

double round3(double value) {
    return std::round(value * 1000.0) / 1000.0;
}

/// Words of a name, lower case ("Hi-Hat 2" -> hi, hat, 2).
std::vector<std::string> words_of(std::string_view name) {
    std::vector<std::string> words;
    std::string word;
    for (const char raw : name) {
        const auto ch = static_cast<unsigned char>(raw);
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
            word += raw;
        } else if (ch >= 'A' && ch <= 'Z') {
            word += static_cast<char>(ch - 'A' + 'a');
        } else if (!word.empty()) {
            words.push_back(std::move(word));
            word.clear();
        }
    }
    if (!word.empty()) {
        words.push_back(std::move(word));
    }
    return words;
}

bool drum_name(std::string_view name) {
    const std::vector<std::string> words = words_of(name);
    for (std::size_t i = 0; i < words.size(); ++i) {
        const std::string& w = words[i];
        const std::string next = i + 1 < words.size() ? words[i + 1] : std::string{};
        const std::string previous = i > 0 ? words[i - 1] : std::string{};
        if (w == "drum") {
            // "steel drum" is a pitched instrument, "drum and bass" a style.
            if (previous != "steel" && next != "and" && next != "n" && next != "bass") {
                return true;
            }
            continue;
        }
        if (w == "drums" || w == "drumkit" || w == "percussion" || w == "perc" || w == "kick" || w == "snare" ||
            w == "hihat" || w == "hihats" || w == "hats" || w == "toms") {
            return true;
        }
        if ((w == "hi" && (next == "hat" || next == "hats")) || (w == "channel" && next == "10")) {
            return true;
        }
    }
    return false;
}

json chords_json(const ProjectHarmony& c) {
    json chords = json::array();
    for (const ChordSpan& s : c.chords) {
        json item = {
            {"bar", c.first_bar + s.bar},
            {"start_beat", s.start_beat},
            {"length_beats", s.length_beats},
            {"symbol", s.symbol},
            {"confidence", round3(s.confidence)},
        };
        if (!s.no_chord) {
            item["root"] = s.root;
            item["quality"] = chord_quality_id(s.quality);
            item["roman"] = s.roman;
            item["implied"] = s.implied;
        }
        chords.push_back(std::move(item));
    }
    return chords;
}

json sources_json(const ProjectHarmony& c) {
    json sources = json::array();
    for (const HarmonySource& s : c.sources) {
        json item = {
            {"track_id", s.track_id}, {"track", s.track}, {"clip_id", s.clip_id},
            {"clip", s.clip},         {"notes", s.notes}, {"used", s.used},
        };
        if (!s.excluded.empty()) {
            item["excluded"] = s.excluded;
        }
        sources.push_back(std::move(item));
    }
    return sources;
}

struct PickedClip {
    const TrackModel* track = nullptr;
    const ClipModel* clip = nullptr;
    double start = 0.0;
    double length = 0.0;
};

bool contains(const std::vector<std::uint32_t>& ids, std::uint32_t id) {
    return std::ranges::find(ids, id) != ids.end();
}

std::string quoted(const std::string& name) {
    return "'" + name + "'";
}

} // namespace

bool is_drum_track(const TrackModel& track) {
    if (track.instrument.has_value()) {
        std::string id = track.instrument->plugin_id;
        std::ranges::transform(id, id.begin(), [](char ch) {
            return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
        });
        if (id.find("drum") != std::string::npos) {
            return true;
        }
    }
    return drum_name(track.name);
}

ProjectHarmony analyze_project_harmony(const ProjectModel& project, const HarmonySelection& selection) {
    ProjectHarmony ctx;
    ctx.explicit_selection = !selection.empty();
    const TempoMap map = project.transport.tempo_map();

    for (const std::uint32_t id : selection.track_ids) {
        const TrackModel* t = project.find_track(id);
        if (t == nullptr) {
            ctx.warnings.push_back("track " + std::to_string(id) + " does not exist");
        } else if (t->clips.empty()) {
            ctx.warnings.push_back("track " + quoted(t->name) + " has no clips");
        }
    }
    for (const std::uint32_t id : selection.clip_ids) {
        const bool found = std::ranges::any_of(project.tracks, [&](const TrackModel& t) {
            return project.find_clip(t.track_id, id) != nullptr;
        });
        if (!found) {
            ctx.warnings.push_back("clip " + std::to_string(id) + " does not exist");
        }
    }

    // ---- the clips and the range they cover --------------------------------------------------
    std::vector<PickedClip> picked;
    double first = 0.0;
    double last = 0.0;
    bool have_range = false;
    std::set<std::string> drum_tracks;
    std::set<std::string> muted_tracks;
    int audio_clips = 0;
    for (const TrackModel& track : project.tracks) {
        const bool whole_track = contains(selection.track_ids, track.track_id);
        std::vector<std::pair<double, double>> spans;
        for (const ClipModel& clip : track.clips) {
            if (ctx.explicit_selection && !whole_track && !contains(selection.clip_ids, clip.clip_id)) {
                continue;
            }
            if (!std::isfinite(clip.start_beat) || !std::isfinite(clip.length_beats) || !(clip.length_beats > 0.0) ||
                clip.start_beat >= kMaxBeat) {
                continue;
            }
            const double start = std::max(0.0, clip.start_beat);
            HarmonySource source{track.track_id, track.name, clip.clip_id, clip.name, 0, false, {}};
            // Muted material is not part of the song, unless the user points at it.
            const bool muted = !ctx.explicit_selection && track.strip.mute;
            if (muted) {
                source.excluded = "muted";
                muted_tracks.insert(track.name);
            } else if (clip.kind == ClipKind::Audio) {
                source.excluded = "audio";
                ++audio_clips;
            } else if (is_drum_track(track)) {
                source.excluded = "drums";
                drum_tracks.insert(track.name);
            }
            if (!muted) {
                first = have_range ? std::min(first, start) : start;
                const double end = std::min(kMaxBeat, start + clip.length_beats);
                last = have_range ? std::max(last, end) : end;
                have_range = true;
                spans.emplace_back(start, start + clip.length_beats);
            }
            ctx.sources.push_back(std::move(source));
            picked.push_back({&track, &clip, start, clip.length_beats});
        }
        std::ranges::sort(spans);
        double sounding_end = 0.0;
        for (std::size_t i = 0; i < spans.size(); ++i) {
            if (i > 0 && spans[i].first < sounding_end - 1e-6) {
                ctx.warnings.push_back("overlapping clips on " + quoted(track.name) + ": all their notes are analysed");
                break;
            }
            sounding_end = std::max(sounding_end, spans[i].second);
        }
    }
    for (const std::string& name : drum_tracks) {
        ctx.warnings.push_back("drum track " + quoted(name) + " is left out of the key and chord analysis");
    }
    for (const std::string& name : muted_tracks) {
        ctx.warnings.push_back("muted track " + quoted(name) + " is left out");
    }
    if (audio_clips > 0) {
        ctx.warnings.push_back(std::to_string(audio_clips) +
                               (audio_clips == 1 ? " audio clip is" : " audio clips are") +
                               " not analysed yet: key and chords come from MIDI clips only");
    }

    // ---- bars and notes ------------------------------------------------------------------------
    const HarmonyOptions options;
    std::vector<HarmonyBar> bars;
    if (have_range) {
        ctx.first_bar = map.bar_at(first).bar;
        const int last_bar = std::max(ctx.first_bar, map.bar_at(last - 1e-6).bar);
        for (int number = ctx.first_bar; number <= last_bar && bars.size() < options.max_bars; ++number) {
            const double start = map.beat_of_bar(number);
            const TempoMap::BarPosition pos = map.bar_at(start + 1e-6);
            bars.push_back({start, pos.beats_per_bar, harmony_split_beats(pos.num, pos.den)});
        }
        if (static_cast<std::size_t>(last_bar - ctx.first_bar) >= bars.size()) {
            ctx.warnings.push_back("only the first " + std::to_string(bars.size()) + " bars are analysed");
        }
        ctx.start_beat = bars.front().start_beat;
        ctx.end_beat = bars.back().start_beat + bars.back().length_beats;
    }
    ctx.selection_bars = static_cast<int>(bars.size());

    std::vector<MidiNote> notes;
    std::set<std::uint32_t> used_tracks;
    for (std::size_t i = 0; i < picked.size(); ++i) {
        const PickedClip& p = picked[i];
        HarmonySource& source = ctx.sources[i];
        if (p.clip->kind != ClipKind::Midi) {
            continue;
        }
        for (const MidiNote& n : p.clip->notes) {
            if (!std::isfinite(n.start_beat) || !std::isfinite(n.length_beats)) {
                continue;
            }
            // Only what the clip plays: note times are relative to it and cut at its edges.
            const double from = std::max(0.0, n.start_beat);
            const double to = std::min(p.length, n.start_beat + n.length_beats);
            if (!(to > from) || p.start + from >= ctx.end_beat) {
                continue;
            }
            ++source.notes;
            if (source.excluded.empty()) {
                MidiNote absolute = n;
                absolute.start_beat = p.start + from;
                absolute.length_beats = to - from;
                notes.push_back(absolute);
            }
        }
        if (source.excluded.empty()) {
            if (source.notes == 0) {
                source.excluded = "empty";
            } else {
                source.used = true;
                if (used_tracks.insert(p.track->track_id).second) {
                    ctx.instruments.push_back(p.track->name);
                }
            }
        }
    }

    // ---- harmony --------------------------------------------------------------------------------
    HarmonyAnalysis harmony = analyze_harmony(notes, bars, options);
    ctx.note_count = harmony.note_count;
    ctx.monophonic = harmony.monophonic;
    if (harmony.key.key.has_value()) {
        ctx.key = harmony.key.key->name();
        ctx.tonality = harmony.key.key;
        ctx.key_confidence = harmony.key.confidence;
        if (harmony.key.alternative.has_value()) {
            ctx.alternative_key = harmony.key.alternative->name();
        }
        ctx.relative_ambiguity = harmony.key.relative_ambiguity;
    }
    for (const KeySection& section : harmony.key_sections) {
        ctx.key_sections.push_back(
            {ctx.first_bar + section.first_bar, section.bar_count, section.key.name(), section.key});
    }
    ctx.chords = std::move(harmony.chords);
    ctx.progression = std::move(harmony.progression);
    ctx.roman_progression = std::move(harmony.roman_progression);
    ctx.chord_confidence = harmony.chord_confidence;

    if (!have_range) {
        ctx.warnings.push_back(ctx.explicit_selection ? "nothing in the selection to analyse"
                               : muted_tracks.empty()  ? "the project has no clips to analyse"
                                                       : "every clip is muted: nothing to analyse");
    } else if (ctx.note_count == 0) {
        ctx.warnings.push_back("no pitched MIDI notes to analyse: no key or chords");
    } else if (ctx.key_sections.size() == 2) {
        ctx.warnings.push_back("the key changes at bar " + std::to_string(ctx.key_sections[1].first_bar) + " (" +
                               ctx.key_sections[0].key + " -> " + ctx.key_sections[1].key +
                               "); the key given is the first one");
    } else if (!harmony.key.reason.empty()) {
        ctx.warnings.push_back(harmony.key.reason);
    }
    if (ctx.note_count > 0 && ctx.monophonic) {
        ctx.warnings.push_back("a single melody: the chords are only implied by it");
    }

    return ctx;
}

json ProjectHarmony::to_json() const {
    json sections = json::array();
    for (const HarmonyKeyRegion& s : key_sections) {
        sections.push_back({{"first_bar", s.first_bar}, {"bars", s.bars}, {"key", s.key}});
    }
    return {
        {"key", key},
        {"key_confidence", round3(key_confidence)},
        {"alternative_key", alternative_key},
        {"relative_ambiguity", relative_ambiguity},
        {"key_sections", std::move(sections)},
        {"chords", chords_json(*this)},
        {"progression", progression},
        {"roman_progression", roman_progression},
        {"chord_confidence", round3(chord_confidence)},
        {"monophonic", monophonic},
        {"note_count", note_count},
        {"range", {{"start_beat", start_beat}, {"end_beat", end_beat}, {"first_bar", first_bar},
                   {"bars", selection_bars}}},
        {"instruments", instruments},
        {"sources", sources_json(*this)},
        {"warnings", warnings},
    };
}

} // namespace baccan::core

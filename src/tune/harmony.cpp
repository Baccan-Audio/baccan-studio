#include "tune/harmony.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>

namespace baccan::tune {

namespace {

constexpr std::array<std::string_view, kMaxDiatonicInterval + 1> kIntervalSlugs{
    "unison",  "second",    "third",    "fourth",      "fifth",      "sixth",       "seventh",      "octave",
    "ninth",   "tenth",     "eleventh", "twelfth",     "thirteenth", "fourteenth",  "two_octaves"};

constexpr double kTouching = 1e-6;      ///< note edges closer than this are one boundary
constexpr double kEdgeShare = 0.2;      ///< an edge moves by at most this share of its note
constexpr double kMinJitterNote = 0.05; ///< shorter notes keep their timing

/// SplitMix64: small, fast and the same on every platform (unlike the standard distributions).
std::uint64_t mix(std::uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27U)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31U);
}

/// A repeatable random number in [-1, 1] for (seed, voice, item, channel).
double jitter(std::uint64_t seed, std::size_t voice, std::uint64_t item, std::uint64_t channel) noexcept {
    const std::uint64_t h = mix(mix(mix(seed) ^ (static_cast<std::uint64_t>(voice) + 1U)) ^ (item * 4U + channel));
    return static_cast<double>(h >> 11U) / static_cast<double>(1ULL << 53U) * 2.0 - 1.0;
}

bool in_mask(std::uint16_t mask, int midi) noexcept {
    return (mask & (1U << static_cast<unsigned>(((midi % 12) + 12) % 12))) != 0U;
}

/// The chord that covers most of the note, if it covers at least half of it (0 = none).
std::uint16_t chord_under(const std::vector<ChordRegion>& chords, const EditNote& note) noexcept {
    std::uint16_t mask = 0;
    double best = 0.0;
    for (const ChordRegion& c : chords) {
        const double overlap = std::min(c.to_s, note.end_s) - std::max(c.from_s, note.start_s);
        if (overlap > best) {
            best = overlap;
            mask = c.mask;
        }
    }
    return best >= 0.5 * note.duration_s() ? mask : std::uint16_t{0};
}

/// Moves every note edge a little, keeping touching notes touching and their order.
void jitter_timing(PitchEdit& edit, double amount_s, std::uint64_t seed, std::size_t voice) {
    if (!(amount_s > 0.0) || edit.notes.empty()) {
        return;
    }
    const std::vector<EditNote> original = edit.notes;
    double previous_end_shift = 0.0;
    for (std::size_t i = 0; i < original.size(); ++i) {
        const EditNote& n = original[i];
        const bool movable = n.duration_s() >= kMinJitterNote;
        const bool joined_before = i > 0 && std::fabs(n.start_s - original[i - 1].end_s) < kTouching;
        const bool joined_after =
            i + 1 < original.size() && std::fabs(original[i + 1].start_s - n.end_s) < kTouching;

        double start_shift = previous_end_shift;
        if (!joined_before) {
            // Across a real gap each side may use half of it, so the notes cannot cross.
            const double gap = i == 0 ? n.start_s : (n.start_s - original[i - 1].end_s) * 0.5;
            const double room = movable ? std::max(0.0, std::min({amount_s, kEdgeShare * n.duration_s(), gap})) : 0.0;
            start_shift = jitter(seed, voice, n.id, 0) * room;
        }
        double room = movable ? std::min(amount_s, kEdgeShare * n.duration_s()) : 0.0;
        if (joined_after) {
            const double next = original[i + 1].duration_s();
            room = std::min(room, next >= kMinJitterNote ? kEdgeShare * next : 0.0);
        } else if (i + 1 < original.size()) {
            room = std::min(room, (original[i + 1].start_s - n.end_s) * 0.5);
        } else {
            room = std::min(room, edit.source_duration_s - n.end_s);
        }
        const double end_shift = jitter(seed, voice, n.id, 1) * std::max(0.0, room);
        previous_end_shift = end_shift;

        edit.notes[i].start_s = n.start_s + start_shift;
        edit.notes[i].end_s = n.end_s + end_shift;
    }
}

} // namespace

bool is_valid(const HarmonyInterval& interval) noexcept {
    const int limit = interval.kind == IntervalKind::Diatonic ? kMaxDiatonicInterval : kMaxSemitoneInterval;
    return (interval.kind == IntervalKind::Diatonic || interval.kind == IntervalKind::Semitones) &&
           interval.amount >= -limit && interval.amount <= limit;
}

bool is_seven_note(ScaleType type) noexcept {
    return std::popcount(static_cast<unsigned>(Scale{0, type}.mask())) == 7;
}

std::string interval_slug(const HarmonyInterval& interval) {
    if (interval.kind == IntervalKind::Semitones) {
        return (interval.amount >= 0 ? "+" : "") + std::to_string(interval.amount) + "st";
    }
    const int size = std::min(std::abs(interval.amount), kMaxDiatonicInterval);
    std::string out{kIntervalSlugs[static_cast<std::size_t>(size)]};
    if (interval.amount != 0) {
        out += interval.amount > 0 ? "_up" : "_down";
    }
    return out;
}

std::string interval_name(const HarmonyInterval& interval) {
    if (interval.kind == IntervalKind::Semitones) {
        return (interval.amount >= 0 ? "+" : "") + std::to_string(interval.amount) +
               (std::abs(interval.amount) == 1 ? " semitone" : " semitones");
    }
    const int size = std::min(std::abs(interval.amount), kMaxDiatonicInterval);
    std::string out{kIntervalSlugs[static_cast<std::size_t>(size)]};
    std::replace(out.begin(), out.end(), '_', ' ');
    out.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(out.front())));
    if (interval.amount != 0) {
        out += interval.amount > 0 ? " above" : " below";
    }
    return out;
}

std::optional<HarmonyInterval> parse_interval(std::string_view text) {
    std::string norm;
    for (const char c : text) {
        if (c == ' ' || (c == '-' && !norm.empty() && std::isalpha(static_cast<unsigned char>(norm.back())) != 0)) {
            norm += '_';
        } else {
            norm += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    if (norm.size() > 2 && norm.ends_with("st")) { // "+3st", "-4st", "7st"
        std::string_view number{norm.data(), norm.size() - 2};
        if (number.starts_with('+')) {
            number.remove_prefix(1);
        }
        int amount = 0;
        const char* end = number.data() + number.size();
        const auto r = std::from_chars(number.data(), end, amount);
        if (r.ec == std::errc{} && r.ptr == end) {
            const HarmonyInterval out{IntervalKind::Semitones, amount};
            return is_valid(out) ? std::optional<HarmonyInterval>(out) : std::nullopt;
        }
    }
    if (norm == "unison") {
        return HarmonyInterval{IntervalKind::Diatonic, 0};
    }
    int direction = 0;
    std::string_view size = norm;
    for (const auto& [suffix, sign] : {std::pair<std::string_view, int>{"_up", 1}, {"_above", 1}, {"_down", -1},
                                       {"_below", -1}}) {
        if (size.ends_with(suffix)) {
            size.remove_suffix(suffix.size());
            direction = sign;
            break;
        }
    }
    if (direction == 0) {
        return std::nullopt;
    }
    for (std::size_t i = 1; i < kIntervalSlugs.size(); ++i) {
        if (size == kIntervalSlugs[i]) {
            return HarmonyInterval{IntervalKind::Diatonic, direction * static_cast<int>(i)};
        }
    }
    return std::nullopt;
}

double harmony_pitch(double lead, const Scale& key, const HarmonyInterval& interval) noexcept {
    if (interval.kind == IntervalKind::Semitones) {
        return lead + interval.amount;
    }
    if (interval.is_parallel()) {
        return lead + 12.0 * (interval.amount / 7);
    }
    return key.step(lead, interval.amount);
}

int follow_chord(double lead, int target, std::uint16_t chord_mask, std::span<const int> taken) noexcept {
    const int sung = static_cast<int>(std::lround(lead));
    const int side = (target > sung ? 1 : 0) - (target < sung ? 1 : 0);
    if (chord_mask == 0 || side == 0 || !in_mask(chord_mask, sung) || in_mask(chord_mask, target)) {
        return target;
    }
    for (int distance = 1; distance <= 2; ++distance) {
        // The candidate further from the melody first.
        for (const int candidate : {target + side * distance, target - side * distance}) {
            if (candidate >= 0 && candidate <= 127 && in_mask(chord_mask, candidate) && (candidate - sung) * side >= 3 &&
                std::find(taken.begin(), taken.end(), candidate) == taken.end()) {
                return candidate;
            }
        }
    }
    return target;
}

std::vector<HarmonyVoiceEdit> make_harmony_voices(const PitchEdit& lead, const HarmonyContext& context,
                                                  const std::vector<HarmonyVoiceSettings>& voices) {
    std::vector<HarmonyVoiceEdit> out(voices.size());
    for (HarmonyVoiceEdit& v : out) {
        v.edit = lead;
        v.edit.scale = context.key;
    }
    std::vector<double> pitch(voices.size());
    std::vector<int> taken;
    for (std::size_t i = 0; i < lead.notes.size(); ++i) {
        const EditNote& note = lead.notes[i];
        if (note.unpitched) {
            continue; // never re-pitched: it plays as it is in every voice
        }
        const double sung = target_midi(note, lead.scale, context.transpose) + context.transpose;
        const std::uint16_t chord = chord_under(context.chords, note);

        // First the voices that stay where the interval puts them, then those that give way to the
        // chord, so that two voices do not move onto the same note.
        taken.clear();
        std::vector<std::size_t> moving;
        for (std::size_t v = 0; v < voices.size(); ++v) {
            const HarmonyInterval& interval = voices[v].interval;
            pitch[v] = harmony_pitch(sung, context.key, interval);
            const int whole = static_cast<int>(std::lround(pitch[v]));
            if (!interval.is_parallel() && follow_chord(sung, whole, chord) != whole) {
                moving.push_back(v);
            } else {
                taken.push_back(whole);
            }
        }
        for (const std::size_t v : moving) {
            const int diatonic = static_cast<int>(std::lround(pitch[v]));
            const int fitted = follow_chord(sung, diatonic, chord, taken);
            if (fitted != diatonic) {
                pitch[v] = fitted;
                ++out[v].chord_adjusted;
            }
            taken.push_back(fitted);
        }

        for (std::size_t v = 0; v < voices.size(); ++v) {
            EditNote& n = out[v].edit.notes[i];
            set_target_midi(n, std::clamp(pitch[v], 0.0, 127.0) - context.transpose);
            const float detune = std::max(0.0F, voices[v].pitch_cents) *
                                 static_cast<float>(jitter(context.seed, v, note.id, 2));
            n.offset_cents = std::clamp(n.offset_cents + detune, -kMaxOffsetCents, kMaxOffsetCents);
            n.formant_cents = std::clamp(n.formant_cents + voices[v].formant_cents, -kMaxFormantCents,
                                         kMaxFormantCents);
        }
    }
    for (std::size_t v = 0; v < voices.size(); ++v) {
        const double amount = static_cast<double>(voices[v].timing_ms) / 1000.0 * std::max(0.0, context.rate);
        jitter_timing(out[v].edit, amount, context.seed, v);
        sanitize(out[v].edit);
    }
    return out;
}

} // namespace baccan::tune

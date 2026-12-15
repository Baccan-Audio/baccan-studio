#include "tune/edit.hpp"

#include <algorithm>
#include <tuple>
#include <string_view>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace baccan::tune {

namespace {

constexpr double kTimeEps = 1e-6;
constexpr double kPitchEps = 1e-6;

struct ScaleInfo {
    const char* name;
    const char* slug;
    std::uint16_t mask; // relative to the root
};

constexpr std::uint16_t steps(std::initializer_list<int> semis) {
    std::uint16_t m = 0;
    for (int s : semis) {
        m = static_cast<std::uint16_t>(m | (1U << static_cast<unsigned>(s)));
    }
    return m;
}

constexpr std::array<ScaleInfo, kScaleTypeCount> kScales{{
    {"Chromatic", "chromatic", 0x0FFF},
    {"Major", "major", steps({0, 2, 4, 5, 7, 9, 11})},
    {"Natural minor", "natural_minor", steps({0, 2, 3, 5, 7, 8, 10})},
    {"Harmonic minor", "harmonic_minor", steps({0, 2, 3, 5, 7, 8, 11})},
    {"Melodic minor", "melodic_minor", steps({0, 2, 3, 5, 7, 9, 11})},
    {"Dorian", "dorian", steps({0, 2, 3, 5, 7, 9, 10})},
    {"Phrygian", "phrygian", steps({0, 1, 3, 5, 7, 8, 10})},
    {"Lydian", "lydian", steps({0, 2, 4, 6, 7, 9, 11})},
    {"Mixolydian", "mixolydian", steps({0, 2, 4, 5, 7, 9, 10})},
    {"Locrian", "locrian", steps({0, 1, 3, 5, 6, 8, 10})},
    {"Major pentatonic", "major_pentatonic", steps({0, 2, 4, 7, 9})},
    {"Minor pentatonic", "minor_pentatonic", steps({0, 3, 5, 7, 10})},
    {"Blues", "blues", steps({0, 3, 5, 6, 7, 10})},
}};

constexpr std::array<const char*, 12> kPitchNames{"C", "C#", "D", "D#", "E", "F",
                                                  "F#", "G", "G#", "A", "A#", "B"};

const ScaleInfo& info(ScaleType t) noexcept {
    const auto i = static_cast<std::size_t>(t);
    return kScales[i < kScales.size() ? i : 0];
}

int wrap12(int v) noexcept {
    return ((v % 12) + 12) % 12;
}

bool close(double a, double b, double eps = kTimeEps) noexcept {
    return std::fabs(a - b) <= eps;
}

float clamp_finite(float v, float lo, float hi, float fallback) noexcept {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

bool contains_id(const std::vector<std::uint32_t>& ids, std::uint32_t id) noexcept {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

/// Everything about a note except its id.
bool same_content(const EditNote& a, const EditNote& b) noexcept {
    EditNote c = b;
    c.id = a.id;
    return a == c;
}

/// Cuts `note` at output time `at_s` (inside it): `note` becomes the left part, the result the right.
EditNote cut_note(EditNote& note, double at_s) noexcept {
    const double dur = note.duration_s();
    const double frac = dur > 0.0 ? std::clamp((at_s - note.start_s) / dur, 0.0, 1.0) : 0.5;
    const double source_cut = note.source_start_s + frac * note.source_duration_s();
    EditNote right = note;
    note.end_s = at_s;
    note.source_end_s = source_cut;
    right.start_s = at_s;
    right.source_start_s = source_cut;
    return right;
}

} // namespace

// ---- Scales --------------------------------------------------------------------------------------

std::uint16_t Scale::mask() const noexcept {
    const unsigned rel = info(type).mask;
    const unsigned k = key % 12U;
    return static_cast<std::uint16_t>(((rel << k) | (rel >> (12U - k))) & 0x0FFFU);
}

bool Scale::contains(int midi) const noexcept {
    return (mask() & (1U << static_cast<unsigned>(wrap12(midi)))) != 0U;
}

int Scale::nearest(double midi) const noexcept {
    const auto base = static_cast<int>(std::floor(midi));
    // Every scale has a note within 3 semitones; search outwards and keep the closest (lower on ties).
    int best = base;
    double best_dist = 1e9;
    for (int c = base - 6; c <= base + 7; ++c) {
        if (!contains(c)) {
            continue;
        }
        const double d = std::fabs(static_cast<double>(c) - midi);
        if (d < best_dist - 1e-9) {
            best = c;
            best_dist = d;
        }
    }
    return best;
}

int Scale::step(double midi, int degrees) const noexcept {
    int pitch = nearest(midi);
    const int dir = degrees > 0 ? 1 : -1;
    for (int left = std::min(std::abs(degrees), 200); left > 0; --left) {
        do {
            pitch += dir;
        } while (!contains(pitch));
    }
    return pitch;
}

int Scale::degrees_between(double from, double to) const noexcept {
    const int a = nearest(from);
    const int b = nearest(to);
    int n = 0;
    for (int p = std::min(a, b); p < std::max(a, b); ++p) {
        n += contains(p + 1) ? 1 : 0;
    }
    return b >= a ? n : -n;
}

const char* scale_type_name(ScaleType type) noexcept {
    return info(type).name;
}

const char* scale_type_slug(ScaleType type) noexcept {
    return info(type).slug;
}

std::optional<ScaleType> parse_scale_type(std::string_view text) noexcept {
    std::string norm;
    for (const char c : text) {
        if (c == ' ' || c == '-') {
            norm += '_';
        } else {
            norm += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    if (norm == "minor") {
        return ScaleType::NaturalMinor;
    }
    for (std::size_t i = 0; i < kScales.size(); ++i) {
        if (norm == kScales[i].slug) {
            return static_cast<ScaleType>(i);
        }
    }
    return std::nullopt;
}

const char* pitch_class_name(int pitch_class) noexcept {
    return kPitchNames[static_cast<std::size_t>(wrap12(pitch_class))];
}

namespace {

/// Reads a note letter with an optional accidental from the start of `text`; sets `used`.
std::optional<int> read_pitch_class(std::string_view text, std::size_t& used) noexcept {
    if (text.empty()) {
        return std::nullopt;
    }
    static constexpr std::array<int, 7> kLetters{9, 11, 0, 2, 4, 5, 7}; // A..G
    const char letter = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
    if (letter < 'A' || letter > 'G') {
        return std::nullopt;
    }
    int pc = kLetters[static_cast<std::size_t>(letter - 'A')];
    used = 1;
    if (text.size() > 1 && (text[1] == '#' || text[1] == 'b')) {
        pc += text[1] == '#' ? 1 : -1;
        used = 2;
    }
    return pc; // may be -1 (Cb) or 12 (B#): the octave arithmetic stays right
}

std::string_view trimmed(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    return s;
}

/// A whole finite decimal number, or nullopt (never throws).
std::optional<double> read_number(std::string_view s) noexcept {
    std::array<char, 32> buf{};
    if (s.empty() || s.size() >= buf.size()) {
        return std::nullopt;
    }
    std::copy(s.begin(), s.end(), buf.begin());
    char* end = nullptr;
    const double v = std::strtod(buf.data(), &end);
    if (end != buf.data() + s.size() || !std::isfinite(v)) {
        return std::nullopt;
    }
    return v;
}

} // namespace

std::optional<int> parse_pitch_class(std::string_view text) noexcept {
    text = trimmed(text);
    std::size_t used = 0;
    const auto pc = read_pitch_class(text, used);
    if (!pc.has_value() || used != text.size()) {
        return std::nullopt;
    }
    return wrap12(*pc);
}

std::string note_name(double midi, bool with_cents) {
    const auto whole = static_cast<int>(std::lround(midi));
    const int octave = (whole - wrap12(whole)) / 12 - 1;
    std::string out = std::string(pitch_class_name(whole)) + std::to_string(octave);
    if (with_cents) {
        const long cents = std::lround((midi - whole) * 100.0);
        if (cents != 0) {
            out += (cents > 0 ? " +" : " ") + std::to_string(cents);
        }
    }
    return out;
}

std::optional<double> parse_note_name(std::string_view text) noexcept {
    text = trimmed(text);
    if (const auto number = read_number(text)) {
        return *number >= 0.0 && *number <= 127.0 ? std::optional<double>(*number) : std::nullopt;
    }
    std::size_t used = 0;
    const auto pc = read_pitch_class(text, used);
    if (!pc.has_value()) {
        return std::nullopt;
    }
    std::string_view rest = text.substr(used);
    std::size_t i = 0;
    const bool negative = i < rest.size() && rest[i] == '-';
    i += negative ? 1U : 0U;
    if (i >= rest.size() || std::isdigit(static_cast<unsigned char>(rest[i])) == 0) {
        return std::nullopt;
    }
    int octave = 0;
    while (i < rest.size() && std::isdigit(static_cast<unsigned char>(rest[i])) != 0 && octave < 100) {
        octave = octave * 10 + (rest[i] - '0');
        ++i;
    }
    double midi = (static_cast<double>(negative ? -octave : octave) + 1.0) * 12.0 + *pc;
    rest = trimmed(rest.substr(i));
    if (!rest.empty()) {
        if (rest.back() == 'c') {
            rest.remove_suffix(1);
        }
        if (rest.empty() || (rest.front() != '+' && rest.front() != '-')) {
            return std::nullopt;
        }
        const bool minus = rest.front() == '-';
        const auto cents = read_number(trimmed(rest.substr(1)));
        if (!cents.has_value()) {
            return std::nullopt;
        }
        midi += (minus ? -*cents : *cents) / 100.0;
    }
    return midi >= 0.0 && midi <= 127.0 ? std::optional<double>(midi) : std::nullopt;
}

// ---- Notes ---------------------------------------------------------------------------------------

bool EditNote::is_moved() const noexcept {
    return !close(start_s, source_start_s) || !close(end_s, source_end_s);
}

bool EditNote::is_unedited() const noexcept {
    return !is_moved() && offset_cents == 0.0F && correction == 0.0F && drift_scale == 1.0F &&
           vibrato_scale == 1.0F && formant_cents == 0.0F && gain_db == 0.0F && !hard;
}

void EditNote::reset_sound() noexcept {
    offset_cents = 0.0F;
    correction = 0.0F;
    drift_scale = 1.0F;
    vibrato_scale = 1.0F;
    formant_cents = 0.0F;
    gain_db = 0.0F;
    hard = false;
}

const EditNote* PitchEdit::find(std::uint32_t id) const noexcept {
    for (const EditNote& n : notes) {
        if (n.id == id) {
            return &n;
        }
    }
    return nullptr;
}

EditNote* PitchEdit::find(std::uint32_t id) noexcept {
    for (EditNote& n : notes) {
        if (n.id == id) {
            return &n;
        }
    }
    return nullptr;
}

std::optional<std::size_t> PitchEdit::index_of(std::uint32_t id) const noexcept {
    for (std::size_t i = 0; i < notes.size(); ++i) {
        if (notes[i].id == id) {
            return i;
        }
    }
    return std::nullopt;
}

bool PitchEdit::is_identity() const noexcept {
    return std::all_of(notes.begin(), notes.end(), [](const EditNote& n) { return n.is_unedited(); });
}

PitchEdit make_pitch_edit(const std::vector<Note>& notes, double source_duration_s, double time_scale) {
    PitchEdit edit;
    edit.source_duration_s = std::max(0.0, source_duration_s);
    for (const Note& n : notes) {
        EditNote e;
        e.id = edit.next_note_id++;
        e.source_start_s = std::max(0.0, n.start_s * time_scale);
        e.source_end_s = std::min(edit.source_duration_s, n.end_s * time_scale);
        e.start_s = e.source_start_s;
        e.end_s = e.source_end_s;
        e.detected_midi = n.pitch_midi;
        e.vibrato_rate_hz = n.has_vibrato && time_scale > 0.0
                                ? static_cast<float>(n.vibrato_rate_hz / time_scale)
                                : 0.0F;
        e.vibrato_depth_cents = n.has_vibrato ? n.vibrato_depth_cents : 0.0F;
        e.drift_cents = n.drift_cents;
        e.level_db = n.level_db;
        e.confidence = n.confidence;
        e.is_glide = n.is_glide;
        edit.notes.push_back(e);
    }
    sanitize(edit);
    return edit;
}

void sanitize(PitchEdit& edit) {
    if (edit.scale.key > 11) {
        edit.scale.key = static_cast<std::uint8_t>(edit.scale.key % 12);
    }
    if (static_cast<int>(edit.scale.type) >= kScaleTypeCount) {
        edit.scale.type = ScaleType::Chromatic;
    }
    edit.detection = clamp(edit.detection);
    if (!std::isfinite(edit.source_duration_s) || edit.source_duration_s < 0.0) {
        edit.source_duration_s = 0.0;
    }
    std::erase_if(edit.notes, [](const EditNote& n) {
        return !std::isfinite(n.source_start_s) || !std::isfinite(n.source_end_s) ||
               !std::isfinite(n.start_s) || !std::isfinite(n.end_s) ||
               !std::isfinite(n.detected_midi) || n.source_end_s - n.source_start_s <= 0.0;
    });
    for (const EditNote& n : edit.notes) {
        edit.source_duration_s = std::max({edit.source_duration_s, n.source_end_s, 0.0});
    }
    std::stable_sort(edit.notes.begin(), edit.notes.end(), [](const EditNote& a, const EditNote& b) {
        return a.source_start_s < b.source_start_s;
    });
    double source_prev = 0.0;
    double prev = 0.0;
    std::uint32_t max_id = 0;
    std::vector<std::uint32_t> seen;
    std::vector<EditNote> kept;
    for (EditNote n : edit.notes) {
        n.source_start_s = std::max({n.source_start_s, source_prev, 0.0});
        n.source_end_s = std::min(n.source_end_s, edit.source_duration_s);
        if (n.source_end_s - n.source_start_s <= kTimeEps) {
            continue;
        }
        n.start_s = std::clamp(n.start_s, prev, edit.source_duration_s);
        n.end_s = std::clamp(n.end_s, n.start_s, edit.source_duration_s);
        if (n.end_s - n.start_s <= kTimeEps) {
            continue;
        }
        n.detected_midi = std::clamp(n.detected_midi, 0.0, 127.0);
        n.offset_cents = clamp_finite(n.offset_cents, -kMaxOffsetCents, kMaxOffsetCents, 0.0F);
        n.correction = clamp_finite(n.correction, 0.0F, 1.0F, 0.0F);
        n.drift_scale = clamp_finite(n.drift_scale, 0.0F, kMaxModulationScale, 1.0F);
        n.vibrato_scale = clamp_finite(n.vibrato_scale, 0.0F, kMaxModulationScale, 1.0F);
        n.formant_cents = clamp_finite(n.formant_cents, -kMaxFormantCents, kMaxFormantCents, 0.0F);
        n.gain_db = clamp_finite(n.gain_db, kMinNoteGainDb, kMaxNoteGainDb, 0.0F);
        n.vibrato_rate_hz = clamp_finite(n.vibrato_rate_hz, 0.0F, 100.0F, 0.0F);
        if (n.unpitched) { // never re-pitched: only time and level apply
            n.offset_cents = 0.0F;
            n.correction = 0.0F;
            n.drift_scale = 1.0F;
            n.vibrato_scale = 1.0F;
            n.formant_cents = 0.0F;
            n.hard = false;
        }
        source_prev = n.source_end_s;
        prev = n.end_s;
        if (n.id == 0 || contains_id(seen, n.id)) {
            n.id = 0; // renumbered below
        } else {
            seen.push_back(n.id);
            max_id = std::max(max_id, n.id);
        }
        kept.push_back(n);
    }
    edit.next_note_id = std::max(edit.next_note_id, max_id + 1);
    for (EditNote& n : kept) {
        if (n.id == 0) {
            n.id = edit.next_note_id++;
        }
    }
    edit.notes = std::move(kept);
}

// ---- Pitch ---------------------------------------------------------------------------------------

double target_midi(const EditNote& note, const Scale& scale, double transpose) noexcept {
    const double shifted = note.detected_midi + static_cast<double>(note.offset_cents) / 100.0;
    if (note.correction <= 0.0F) {
        return shifted;
    }
    const double heard = shifted + transpose;
    const double snapped = static_cast<double>(scale.nearest(heard));
    return shifted + static_cast<double>(std::min(note.correction, 1.0F)) * (snapped - heard);
}

void set_target_midi(EditNote& note, double midi) noexcept {
    if (note.unpitched) {
        return;
    }
    const double cents = (midi - note.detected_midi) * 100.0;
    note.offset_cents = std::clamp(static_cast<float>(cents), -kMaxOffsetCents, kMaxOffsetCents);
    if (std::fabs(note.offset_cents) < 1e-3F) {
        note.offset_cents = 0.0F;
    }
    note.correction = 0.0F;
}

std::vector<EditNote> drag_pitch(const std::vector<EditNote>& originals, std::uint32_t anchor_id,
                                 double delta_semitones, SnapMode snap, const Scale& scale,
                                 double transpose) {
    std::vector<EditNote> out = originals;
    const auto anchor = std::find_if(originals.begin(), originals.end(),
                                     [&](const EditNote& n) { return n.id == anchor_id; });
    if (anchor == originals.end() || std::fabs(delta_semitones) < kPitchEps) {
        return out;
    }
    const double anchor_heard = target_midi(*anchor, scale, transpose) + transpose;
    const double wanted = anchor_heard + delta_semitones;
    const auto semitones = static_cast<int>(std::lround(wanted) - std::lround(anchor_heard));
    const int degrees = scale.degrees_between(anchor_heard, static_cast<double>(scale.nearest(wanted)));
    for (EditNote& n : out) {
        if (n.unpitched) {
            continue;
        }
        const double heard = target_midi(n, scale, transpose) + transpose;
        double next = heard + delta_semitones;
        if (snap == SnapMode::Semitone) {
            next = static_cast<double>(std::lround(heard) + semitones);
        } else if (snap == SnapMode::Scale) {
            next = static_cast<double>(scale.step(heard, degrees));
        }
        set_target_midi(n, std::clamp(next, 0.0, 127.0) - transpose);
    }
    return out;
}

namespace {

struct StyleText {
    const char* name;
    const char* slug;
    const char* help;
};
constexpr std::array<StyleText, kStyleCount> kStyles{{
    {"As sung", "as_sung", "Back to the recording: pitch, vibrato, drift, voice colour and level"},
    {"Gentle", "gentle", "Pulls the notes most of the way to the scale and calms the drift"},
    {"Tight", "tight", "On the scale, with little drift and a restrained vibrato"},
    {"Robot (hard tune)", "robot", "Held exactly on the scale, jumping from note to note: the autotune effect"},
    {"Robot, one pitch", "monotone", "A talking-machine voice: every note on the same pitch of the scale"},
    {"Deeper voice", "deeper", "Darker voice colour (formants 3 semitones down); the melody stays"},
    {"Brighter voice", "brighter", "Smaller voice colour (formants 3 semitones up); the melody stays"},
}};

const StyleText& text_of(Style style) noexcept {
    return kStyles[std::min(static_cast<std::size_t>(style), kStyles.size() - 1)];
}

} // namespace

const char* style_name(Style style) noexcept { return text_of(style).name; }
const char* style_slug(Style style) noexcept { return text_of(style).slug; }
const char* style_help(Style style) noexcept { return text_of(style).help; }

std::optional<Style> parse_style(std::string_view slug) noexcept {
    for (std::size_t i = 0; i < kStyles.size(); ++i) {
        if (slug == kStyles[i].slug) {
            return static_cast<Style>(i);
        }
    }
    return std::nullopt;
}

bool apply_style(PitchEdit& edit, const std::vector<std::uint32_t>& ids, Style style, double transpose) {
    const auto chosen = [&ids](const EditNote& n) {
        return !n.unpitched && (ids.empty() || std::find(ids.begin(), ids.end(), n.id) != ids.end());
    };
    // Monotone: the scale pitch nearest the middle (by singing time) of the notes' pitches.
    double monotone = 60.0;
    if (style == Style::Monotone) {
        std::vector<std::pair<double, double>> pitches; // heard pitch, seconds
        double total = 0.0;
        for (const EditNote& n : edit.notes) {
            if (chosen(n)) {
                pitches.emplace_back(n.detected_midi + transpose, std::max(n.duration_s(), 1e-3));
                total += pitches.back().second;
            }
        }
        if (pitches.empty()) {
            return false;
        }
        std::sort(pitches.begin(), pitches.end());
        double before = 0.0;
        for (const auto& [pitch, seconds] : pitches) {
            monotone = pitch;
            before += seconds;
            if (before >= 0.5 * total) {
                break;
            }
        }
        monotone = edit.scale.nearest(monotone);
    }
    bool changed = false;
    for (EditNote& n : edit.notes) {
        if (!chosen(n)) {
            continue;
        }
        const EditNote original = n;
        const auto strength = [&n](float correction, float drift, float vibrato, bool hard) {
            n.correction = correction;
            n.drift_scale = drift;
            n.vibrato_scale = vibrato;
            n.hard = hard;
        };
        switch (style) {
        case Style::AsSung:
            n.reset_sound();
            break;
        case Style::Gentle:
            strength(0.6F, 0.7F, 1.0F, false);
            break;
        case Style::Tight:
            strength(1.0F, 0.25F, 0.6F, false);
            break;
        case Style::Robot:
            strength(1.0F, 0.0F, 0.0F, true);
            break;
        case Style::Monotone:
            set_target_midi(n, monotone - transpose);
            strength(0.0F, 0.0F, 0.0F, true);
            break;
        case Style::Deeper:
            n.formant_cents = -300.0F;
            break;
        case Style::Brighter:
            n.formant_cents = 300.0F;
            break;
        }
        changed = changed || !(n == original);
    }
    return changed;
}

bool correct_notes(PitchEdit& edit, const std::vector<std::uint32_t>& ids,
                   std::optional<float> amount, std::optional<float> drift_removal) {
    bool changed = false;
    for (EditNote& n : edit.notes) {
        if ((!ids.empty() && !contains_id(ids, n.id)) || n.unpitched) {
            continue;
        }
        if (amount.has_value()) {
            const float a = clamp_finite(*amount, 0.0F, 1.0F, 0.0F);
            changed = changed || a != n.correction;
            n.correction = a;
        }
        if (drift_removal.has_value()) {
            const float s = 1.0F - clamp_finite(*drift_removal, 0.0F, 1.0F, 0.0F);
            changed = changed || s != n.drift_scale;
            n.drift_scale = s;
        }
    }
    return changed;
}

// ---- Time ----------------------------------------------------------------------------------------

bool move_notes(PitchEdit& edit, const std::vector<std::uint32_t>& ids, double delta_s) {
    double lo = -1e18;
    double hi = 1e18;
    bool any = false;
    for (std::size_t i = 0; i < edit.notes.size(); ++i) {
        const EditNote& n = edit.notes[i];
        if (!contains_id(ids, n.id)) {
            continue;
        }
        any = true;
        if (i == 0) {
            lo = std::max(lo, -n.start_s);
        } else if (!contains_id(ids, edit.notes[i - 1].id)) {
            lo = std::max(lo, edit.notes[i - 1].end_s - n.start_s);
        }
        if (i + 1 == edit.notes.size()) {
            hi = std::min(hi, edit.source_duration_s - n.end_s);
        } else if (!contains_id(ids, edit.notes[i + 1].id)) {
            hi = std::min(hi, edit.notes[i + 1].start_s - n.end_s);
        }
    }
    if (!any || !std::isfinite(delta_s)) {
        return false;
    }
    const double d = std::clamp(delta_s, std::min(lo, 0.0), std::max(hi, 0.0));
    if (std::fabs(d) < kTimeEps) {
        return false;
    }
    for (EditNote& n : edit.notes) {
        if (contains_id(ids, n.id)) {
            n.start_s += d;
            n.end_s += d;
        }
    }
    return true;
}

bool set_note_start(PitchEdit& edit, std::uint32_t id, double start_s) {
    const auto idx = edit.index_of(id);
    if (!idx.has_value() || !std::isfinite(start_s)) {
        return false;
    }
    EditNote& n = edit.notes[*idx];
    EditNote* prev = *idx > 0 ? &edit.notes[*idx - 1] : nullptr;
    const bool touching = prev != nullptr && close(prev->end_s, n.start_s);
    const double lo = prev == nullptr ? 0.0 : (touching ? prev->start_s + kMinNoteSeconds : prev->end_s);
    const double hi = n.end_s - kMinNoteSeconds;
    if (hi < lo) {
        return false;
    }
    const double t = std::clamp(start_s, lo, hi);
    if (close(t, n.start_s)) {
        return false;
    }
    n.start_s = t;
    if (touching) {
        prev->end_s = t;
    }
    return true;
}

bool set_note_end(PitchEdit& edit, std::uint32_t id, double end_s) {
    const auto idx = edit.index_of(id);
    if (!idx.has_value() || !std::isfinite(end_s)) {
        return false;
    }
    EditNote& n = edit.notes[*idx];
    EditNote* next = *idx + 1 < edit.notes.size() ? &edit.notes[*idx + 1] : nullptr;
    const bool touching = next != nullptr && close(next->start_s, n.end_s);
    const double lo = n.start_s + kMinNoteSeconds;
    const double hi = next == nullptr ? edit.source_duration_s
                                      : (touching ? next->end_s - kMinNoteSeconds : next->start_s);
    if (hi < lo) {
        return false;
    }
    const double t = std::clamp(end_s, lo, hi);
    if (close(t, n.end_s)) {
        return false;
    }
    n.end_s = t;
    if (touching) {
        next->start_s = t;
    }
    return true;
}

// ---- Structure -----------------------------------------------------------------------------------

std::optional<double> median_pitch(const PitchContour& contour, double from_s, double to_s) {
    if (contour.hop_s <= 0.0) {
        return std::nullopt;
    }
    std::vector<float> values;
    const auto first = static_cast<std::size_t>(std::max(0.0, std::ceil(from_s / contour.hop_s - 1e-6)));
    for (std::size_t i = first; i < contour.frames.size(); ++i) {
        if (static_cast<double>(i) * contour.hop_s >= to_s) {
            break;
        }
        if (contour.frames[i].voiced) {
            values.push_back(contour.frames[i].midi);
        }
    }
    if (values.empty()) {
        return std::nullopt;
    }
    const std::size_t mid = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid), values.end());
    double m = values[mid];
    if (values.size() % 2 == 0) {
        m = 0.5 * (m + *std::max_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid)));
    }
    return m;
}

std::uint32_t split_note(PitchEdit& edit, std::uint32_t id, double at_s, const PitchContour* contour) {
    const auto idx = edit.index_of(id);
    if (!idx.has_value()) {
        return 0;
    }
    EditNote& left = edit.notes[*idx];
    if (!(at_s > left.start_s + kMinNoteSeconds && at_s < left.end_s - kMinNoteSeconds)) {
        return 0;
    }
    EditNote right = cut_note(left, at_s);
    right.id = edit.next_note_id++;
    if (contour != nullptr) {
        if (const auto m = median_pitch(*contour, left.source_start_s, left.source_end_s)) {
            left.detected_midi = *m;
        }
        if (const auto m = median_pitch(*contour, right.source_start_s, right.source_end_s)) {
            right.detected_midi = *m;
        }
    }
    const std::uint32_t new_id = right.id;
    edit.notes.insert(edit.notes.begin() + static_cast<std::ptrdiff_t>(*idx) + 1, right);
    return new_id;
}

std::uint32_t merge_notes(PitchEdit& edit, const std::vector<std::uint32_t>& ids,
                          const PitchContour* contour) {
    std::vector<std::size_t> idx;
    for (const std::uint32_t id : ids) {
        const auto i = edit.index_of(id);
        if (!i.has_value()) {
            return 0;
        }
        if (std::find(idx.begin(), idx.end(), *i) == idx.end()) {
            idx.push_back(*i);
        }
    }
    std::sort(idx.begin(), idx.end());
    if (idx.size() < 2 || idx.back() - idx.front() + 1 != idx.size()) {
        return 0;
    }
    const bool unpitched = edit.notes[idx.front()].unpitched;
    if (std::any_of(idx.begin(), idx.end(), [&](std::size_t i) { return edit.notes[i].unpitched != unpitched; })) {
        return 0; // a note and an unpitched block: convert the block first
    }
    EditNote merged = edit.notes[idx.front()];
    merged.source_end_s = edit.notes[idx.back()].source_end_s;
    merged.end_s = edit.notes[idx.back()].end_s;
    double weight = 0.0;
    double pitch = 0.0;
    std::array<double, 7> sums{};
    double longest = -1.0;
    for (const std::size_t i : idx) {
        const EditNote& n = edit.notes[i];
        const double w = std::max(n.source_duration_s(), kTimeEps);
        weight += w;
        pitch += w * n.detected_midi;
        const std::array<float, 7> v{n.offset_cents, n.correction, n.drift_scale, n.vibrato_scale,
                                     n.formant_cents, n.gain_db, n.confidence};
        for (std::size_t k = 0; k < v.size(); ++k) {
            sums[k] += w * static_cast<double>(v[k]);
        }
        merged.level_db = std::max(merged.level_db, n.level_db);
        merged.is_glide = merged.is_glide && n.is_glide;
        if (w > longest) { // vibrato description of the longest part
            longest = w;
            merged.vibrato_rate_hz = n.vibrato_rate_hz;
            merged.vibrato_depth_cents = n.vibrato_depth_cents;
            merged.hard = n.hard;
        }
    }
    // Weighted means; equal values come out exactly (no rounding drift on a split followed by a merge).
    const auto mean = [&](std::size_t k, float first) {
        const bool same = std::all_of(idx.begin(), idx.end(), [&](std::size_t i) {
            const EditNote& n = edit.notes[i];
            const std::array<float, 7> v{n.offset_cents, n.correction, n.drift_scale, n.vibrato_scale,
                                         n.formant_cents, n.gain_db, n.confidence};
            return v[k] == first;
        });
        return same ? first : static_cast<float>(sums[k] / weight);
    };
    merged.offset_cents = mean(0, merged.offset_cents);
    merged.correction = mean(1, merged.correction);
    merged.drift_scale = mean(2, merged.drift_scale);
    merged.vibrato_scale = mean(3, merged.vibrato_scale);
    merged.formant_cents = mean(4, merged.formant_cents);
    merged.gain_db = mean(5, merged.gain_db);
    merged.confidence = mean(6, merged.confidence);
    merged.detected_midi = pitch / weight;
    merged.drift_cents = 0.0F;
    if (contour != nullptr) {
        if (const auto m = median_pitch(*contour, merged.source_start_s, merged.source_end_s)) {
            merged.detected_midi = *m;
        }
    }
    edit.notes[idx.front()] = merged;
    edit.notes.erase(edit.notes.begin() + static_cast<std::ptrdiff_t>(idx.front()) + 1,
                     edit.notes.begin() + static_cast<std::ptrdiff_t>(idx.back()) + 1);
    return merged.id;
}

bool reset_notes(PitchEdit& edit, const std::vector<std::uint32_t>& ids) {
    const bool all = ids.empty() || std::all_of(edit.notes.begin(), edit.notes.end(), [&](const EditNote& n) {
        return contains_id(ids, n.id);
    });
    bool changed = false;
    for (std::size_t i = 0; i < edit.notes.size(); ++i) {
        EditNote& n = edit.notes[i];
        if (!all && !contains_id(ids, n.id)) {
            continue;
        }
        const EditNote before = n;
        n.reset_sound();
        if (all) {
            n.start_s = n.source_start_s;
            n.end_s = n.source_end_s;
        } else {
            const double lo = i > 0 ? edit.notes[i - 1].end_s : 0.0;
            const double hi = i + 1 < edit.notes.size() ? edit.notes[i + 1].start_s : edit.source_duration_s;
            const double start = std::clamp(n.source_start_s, lo, std::max(lo, hi));
            const double end = std::clamp(n.source_end_s, start, std::max(start, hi));
            if (end - start >= kMinNoteSeconds) {
                n.start_s = start;
                n.end_s = end;
            }
        }
        changed = changed || !(n == before);
    }
    return changed;
}

std::optional<PitchEdit> compose_edits(const std::vector<EditWindow>& windows) {
    const PitchEdit* reference = nullptr;
    for (const EditWindow& w : windows) {
        if (w.edit != nullptr) {
            reference = w.edit;
            break;
        }
    }
    if (reference == nullptr) {
        return std::nullopt;
    }
    PitchEdit pristine = *reference;
    for (EditNote& n : pristine.notes) {
        n.reset_sound();
        n.start_s = n.source_start_s;
        n.end_s = n.source_end_s;
    }
    const auto edit_of = [&](std::size_t i) -> const PitchEdit& {
        return windows[i].edit != nullptr ? *windows[i].edit : pristine;
    };
    // Window i covers [lo(i), hi(i)): the first and last also keep what lies outside every clip.
    const auto lo = [&](std::size_t i) { return i == 0 ? -1e18 : windows[i].from_s; };
    const auto hi = [&](std::size_t i) { return i + 1 == windows.size() ? 1e18 : windows[i + 1].from_s; };
    const auto overlaps = [&](const EditNote& n, std::size_t i) {
        return n.end_s > lo(i) + kTimeEps && n.start_s < hi(i) - kTimeEps;
    };
    const auto has_same = [&](std::size_t i, const EditNote& n) {
        const auto& list = edit_of(i).notes;
        return std::any_of(list.begin(), list.end(),
                           [&](const EditNote& o) { return same_content(n, o); });
    };

    PitchEdit out;
    out.scale = reference->scale;
    out.detection = reference->detection;
    for (const EditWindow& w : windows) {
        if (w.edit != nullptr) {
            out.source_duration_s = std::max(out.source_duration_s, w.edit->source_duration_s);
            out.next_note_id = std::max(out.next_note_id, w.edit->next_note_id);
        }
    }
    std::vector<std::uint32_t> used;
    for (std::size_t i = 0; i < windows.size(); ++i) {
        for (const EditNote& n : edit_of(i).notes) {
            if (!overlaps(n, i)) {
                continue;
            }
            // A note every window it touches agrees about is kept whole, once.
            bool agreed = true;
            std::size_t first = i;
            for (std::size_t j = 0; j < windows.size(); ++j) {
                if (j != i && overlaps(n, j)) {
                    agreed = agreed && has_same(j, n);
                    first = std::min(first, j);
                }
            }
            EditNote piece = n;
            if (agreed) {
                if (first != i) {
                    continue;
                }
            } else {
                if (piece.start_s < lo(i) - kTimeEps) {
                    piece = cut_note(piece, lo(i));
                }
                if (piece.end_s > hi(i) + kTimeEps) {
                    (void)cut_note(piece, hi(i));
                }
                if (piece.duration_s() <= kTimeEps) {
                    continue;
                }
            }
            if (contains_id(used, piece.id)) {
                piece.id = out.next_note_id++;
            }
            used.push_back(piece.id);
            out.notes.push_back(piece);
        }
    }
    sanitize(out);
    return out;
}

// ---- Audio without a note, added notes and boundaries ---------------------------------------------

namespace {

/// Source spans of every note, ordered.
std::vector<std::pair<double, double>> covered_spans(const PitchEdit& edit) {
    std::vector<std::pair<double, double>> out;
    out.reserve(edit.notes.size());
    for (const EditNote& n : edit.notes) {
        out.emplace_back(n.source_start_s, n.source_end_s);
    }
    std::sort(out.begin(), out.end());
    return out;
}

/// Mean level and voiced probability of the frames in [from_s, to_s) (source seconds).
std::pair<float, float> level_and_confidence(const PitchContour& contour, double from_s, double to_s) {
    double level = 0.0;
    double conf = 0.0;
    std::size_t count = 0;
    if (contour.hop_s > 0.0) {
        const auto first = static_cast<std::size_t>(std::max(0.0, std::ceil(from_s / contour.hop_s - 1e-6)));
        for (std::size_t i = first; i < contour.frames.size() && static_cast<double>(i) * contour.hop_s < to_s;
             ++i) {
            level += static_cast<double>(contour.frames[i].rms_db);
            conf += static_cast<double>(contour.frames[i].voiced_prob);
            ++count;
        }
    }
    if (count == 0) {
        return {-120.0F, 0.0F};
    }
    return {static_cast<float>(level / static_cast<double>(count)), static_cast<float>(conf / static_cast<double>(count))};
}

/// Removes the output span [from_s, to_s) from the stored unpitched notes (other than `keep_id`):
/// each is shortened, split in two or removed.
void clear_unpitched(PitchEdit& edit, double from_s, double to_s, std::uint32_t keep_id) {
    std::vector<EditNote> out;
    out.reserve(edit.notes.size() + 1);
    for (EditNote n : edit.notes) {
        if (!n.unpitched || n.id == keep_id || n.end_s <= from_s + kTimeEps || n.start_s >= to_s - kTimeEps) {
            out.push_back(n);
            continue;
        }
        if (n.start_s < from_s - kTimeEps) { // a part before the span survives
            EditNote left = n;
            (void)cut_note(left, from_s);
            if (left.duration_s() >= kMinNoteSeconds) {
                out.push_back(left);
            }
        }
        if (n.end_s > to_s + kTimeEps) { // a part after it
            EditNote right = n.start_s < to_s ? cut_note(n, to_s) : n;
            if (right.duration_s() >= kMinNoteSeconds) {
                if (std::any_of(out.begin(), out.end(), [&](const EditNote& o) { return o.id == right.id; })) {
                    right.id = edit.next_note_id++;
                }
                out.push_back(right);
            }
        }
    }
    edit.notes = std::move(out);
}

/// The note's source time at output time `t`, on its own (linear) map.
double note_source_at(const EditNote& n, double t) noexcept {
    const double dur = n.duration_s();
    const double ratio = dur > 0.0 ? n.source_duration_s() / dur : 1.0;
    return n.source_start_s + (t - n.start_s) * ratio;
}

/// Measures the detected pitch again after the note's source span changed; an edited note keeps the
/// pitch it was moved to, an unedited one stays as sung.
void remeasure(EditNote& n, const PitchContour* contour) {
    if (contour == nullptr || n.unpitched) {
        return;
    }
    const auto m = median_pitch(*contour, n.source_start_s, n.source_end_s);
    if (!m.has_value()) {
        return;
    }
    if (n.offset_cents != 0.0F) {
        const double shifted = n.detected_midi + static_cast<double>(n.offset_cents) / 100.0;
        n.detected_midi = *m;
        n.offset_cents = std::clamp(static_cast<float>((shifted - *m) * 100.0), -kMaxOffsetCents, kMaxOffsetCents);
    } else {
        n.detected_midi = *m;
    }
}

} // namespace

std::vector<UnpitchedBlock> unpitched_blocks(const PitchContour& contour, const PitchEdit& edit) {
    std::vector<UnpitchedBlock> out;
    for (const EditNote& n : edit.notes) {
        if (n.unpitched) {
            out.push_back({n.id, n.source_start_s, n.source_end_s, n.start_s, n.end_s, n.gain_db, true});
        }
    }
    const std::vector<TimeAnchor> map = time_map(edit);
    for (const auto& [a, b] : find_unpitched_regions(contour.frames, contour.hop_s, covered_spans(edit), edit.detection)) {
        const double to = std::min(b, edit.source_duration_s > 0.0 ? edit.source_duration_s : b);
        if (to - a < kMinNoteSeconds) {
            continue;
        }
        out.push_back({0, a, to, source_to_output(map, a), source_to_output(map, to), 0.0F, false});
    }
    std::sort(out.begin(), out.end(), [](const UnpitchedBlock& x, const UnpitchedBlock& y) { return x.start_s < y.start_s; });
    return out;
}

std::uint32_t store_unpitched(PitchEdit& edit, const PitchContour& contour, double source_s) {
    for (const EditNote& n : edit.notes) {
        if (n.unpitched && source_s >= n.source_start_s - kTimeEps && source_s < n.source_end_s + kTimeEps) {
            return n.id;
        }
    }
    for (const UnpitchedBlock& b : unpitched_blocks(contour, edit)) {
        if (b.stored || source_s < b.source_start_s - kTimeEps || source_s >= b.source_end_s + kTimeEps) {
            continue;
        }
        EditNote e;
        e.id = edit.next_note_id++;
        e.unpitched = true;
        e.source_start_s = b.source_start_s;
        e.source_end_s = b.source_end_s;
        e.start_s = b.start_s;
        e.end_s = b.end_s;
        e.detected_midi = median_pitch(contour, b.source_start_s, b.source_end_s).value_or(0.0);
        std::tie(e.level_db, e.confidence) = level_and_confidence(contour, b.source_start_s, b.source_end_s);
        edit.notes.push_back(e);
        sanitize(edit);
        return edit.find(e.id) != nullptr ? e.id : 0;
    }
    return 0;
}

std::optional<double> reliable_pitch(const PitchContour& contour, double from_s, double to_s) {
    if (!(contour.hop_s > 0.0) || !(to_s > from_s)) {
        return std::nullopt;
    }
    std::size_t total = 0;
    std::size_t voiced = 0;
    float lo = 1000.0F;
    float hi = -1000.0F;
    const auto first = static_cast<std::size_t>(std::max(0.0, std::ceil(from_s / contour.hop_s - 1e-6)));
    for (std::size_t i = first; i < contour.frames.size() && static_cast<double>(i) * contour.hop_s < to_s; ++i) {
        ++total;
        const PitchFrame& f = contour.frames[i];
        if (f.voiced) {
            ++voiced;
            lo = std::min(lo, f.midi);
            hi = std::max(hi, f.midi);
        }
    }
    // A few voiced frames in a longer span count only when they agree (a short sung syllable inside
    // a block of consonants), not when they scatter (noise that looked periodic for a moment).
    if (voiced < 3 || (voiced * 5 < total && hi - lo > 1.0F)) {
        return std::nullopt;
    }
    return median_pitch(contour, from_s, to_s);
}

AddNoteResult add_note(PitchEdit& edit, const PitchContour& contour, double from_s, double to_s,
                       std::optional<double> midi) {
    AddNoteResult res;
    if (!std::isfinite(from_s) || !std::isfinite(to_s)) {
        res.message = "The span is not a number.";
        return res;
    }
    if (to_s < from_s) {
        std::swap(from_s, to_s);
    }
    from_s = std::clamp(from_s, 0.0, edit.source_duration_s);
    to_s = std::clamp(to_s, 0.0, edit.source_duration_s);
    double lo = 0.0;
    double hi = edit.source_duration_s;
    for (const EditNote& n : edit.notes) {
        if (n.unpitched) {
            continue;
        }
        if (from_s >= n.start_s - kTimeEps && from_s < n.end_s - kTimeEps) {
            res.message = "There is already a note there.";
            return res;
        }
        if (n.end_s <= from_s + kTimeEps) {
            lo = std::max(lo, n.end_s);
        }
        if (n.start_s >= from_s - kTimeEps) {
            hi = std::min(hi, n.start_s);
        }
    }
    from_s = std::max(from_s, lo);
    to_s = std::min(to_s, hi);
    if (to_s - from_s < kMinNoteSeconds) {
        res.message = "The span is too short for a note (at least 20 ms between the notes around it).";
        return res;
    }
    const std::vector<TimeAnchor> map = time_map(edit);
    const double src_from = output_to_source(map, from_s);
    const double src_to = output_to_source(map, to_s);
    if (src_to - src_from < kTimeEps) {
        res.message = "No audio plays there.";
        return res;
    }
    clear_unpitched(edit, from_s, to_s, 0);

    EditNote e;
    e.id = edit.next_note_id++;
    e.source_start_s = src_from;
    e.source_end_s = src_to;
    e.start_s = from_s;
    e.end_s = to_s;
    std::tie(e.level_db, e.confidence) = level_and_confidence(contour, src_from, src_to);
    if (const auto pitch = reliable_pitch(contour, src_from, src_to)) {
        e.detected_midi = *pitch;
        if (midi.has_value() && std::isfinite(*midi)) {
            set_target_midi(e, std::clamp(*midi, 0.0, 127.0));
        }
        res.pitched = true;
    } else {
        e.unpitched = true;
        e.detected_midi = median_pitch(contour, src_from, src_to).value_or(0.0);
        res.message = "No reliable pitch there: added an unpitched block (it can be moved, split and changed in "
                      "level, not re-pitched).";
    }
    edit.notes.push_back(e);
    sanitize(edit);
    res.id = edit.find(e.id) != nullptr ? e.id : 0;
    if (res.id == 0) {
        res.pitched = false;
        res.message = "The note did not fit.";
    }
    return res;
}

bool convert_to_note(PitchEdit& edit, const PitchContour& contour, std::uint32_t id, std::optional<double> midi,
                     std::string* why) {
    EditNote* n = edit.find(id);
    const auto fail = [why](const char* text) {
        if (why != nullptr) {
            *why = text;
        }
        return false;
    };
    if (n == nullptr) {
        return fail("There is no such block.");
    }
    if (!n->unpitched) {
        return fail("It is already a note.");
    }
    const auto pitch = reliable_pitch(contour, n->source_start_s, n->source_end_s);
    if (!pitch.has_value()) {
        return fail("No reliable pitch in this block: it can only be moved, split and changed in level.");
    }
    n->unpitched = false;
    n->detected_midi = *pitch;
    if (midi.has_value() && std::isfinite(*midi)) {
        set_target_midi(*n, std::clamp(*midi, 0.0, 127.0));
    }
    return true;
}

bool set_note_boundary(PitchEdit& edit, std::uint32_t id, NoteEdge edge, double t, const PitchContour* contour) {
    const auto idx = edit.index_of(id);
    if (!idx.has_value() || !std::isfinite(t)) {
        return false;
    }
    const EditNote n = edit.notes[*idx];
    // The neighbour on that side; a pitched note pushes unpitched blocks aside instead.
    const auto neighbour = [&](int dir) -> std::optional<std::size_t> {
        for (auto i = static_cast<std::ptrdiff_t>(*idx) + dir; i >= 0 && i < static_cast<std::ptrdiff_t>(edit.notes.size());
             i += dir) {
            if (!n.unpitched && edit.notes[static_cast<std::size_t>(i)].unpitched) {
                continue;
            }
            return static_cast<std::size_t>(i);
        }
        return std::nullopt;
    };
    const double dur = n.duration_s();
    const double ratio = dur > 0.0 ? n.source_duration_s() / dur : 1.0; // source per output second
    if (!(ratio > 0.0)) {
        return false;
    }
    double lo = 0.0;
    double hi = 0.0;
    std::optional<std::size_t> shared;
    if (edge == NoteEdge::Start) {
        const auto p = neighbour(-1);
        hi = n.end_s - kMinNoteSeconds;
        if (p.has_value() && close(edit.notes[*p].end_s, n.start_s)) {
            shared = p;
            lo = edit.notes[*p].start_s + kMinNoteSeconds;
        } else {
            const double out_lo = p.has_value() ? edit.notes[*p].end_s : 0.0;
            const double src_lo = p.has_value() ? edit.notes[*p].source_end_s : 0.0;
            lo = std::max(out_lo, n.start_s + (src_lo - n.source_start_s) / ratio);
        }
    } else {
        const auto q = neighbour(1);
        lo = n.start_s + kMinNoteSeconds;
        if (q.has_value() && close(edit.notes[*q].start_s, n.end_s)) {
            shared = q;
            hi = edit.notes[*q].end_s - kMinNoteSeconds;
        } else {
            const double out_hi = q.has_value() ? edit.notes[*q].start_s : edit.source_duration_s;
            const double src_hi = q.has_value() ? edit.notes[*q].source_start_s : edit.source_duration_s;
            hi = std::min(out_hi, n.end_s + (src_hi - n.source_end_s) / ratio);
        }
    }
    if (hi < lo) {
        return false;
    }
    t = std::clamp(t, lo, hi);
    EditNote& m = edit.notes[*idx];
    if (close(t, edge == NoteEdge::Start ? m.start_s : m.end_s)) {
        return false;
    }
    if (edge == NoteEdge::Start) {
        m.source_start_s = note_source_at(n, t);
        m.start_s = t;
    } else {
        m.source_end_s = note_source_at(n, t);
        m.end_s = t;
    }
    const std::uint32_t other_id = shared.has_value() ? edit.notes[*shared].id : 0;
    if (shared.has_value()) {
        EditNote& o = edit.notes[*shared];
        const EditNote before = o;
        if (edge == NoteEdge::Start) {
            o.source_end_s = note_source_at(before, t);
            o.end_s = t;
        } else {
            o.source_start_s = note_source_at(before, t);
            o.start_s = t;
        }
    }
    const double from = edit.find(id)->start_s;
    const double to = edit.find(id)->end_s;
    clear_unpitched(edit, from, to, id);
    if (EditNote* changed = edit.find(id)) {
        remeasure(*changed, contour);
    }
    if (EditNote* o = other_id != 0 ? edit.find(other_id) : nullptr) {
        remeasure(*o, contour);
    }
    sanitize(edit);
    return true;
}

RebaseResult rebase_edit(const PitchEdit& old, const PitchEdit& seed) {
    RebaseResult res;
    res.edit = seed;
    res.edit.scale = old.scale;
    std::uint32_t next = std::max(old.next_note_id, 1U);
    for (EditNote& n : res.edit.notes) {
        n.id = next++;
    }
    res.edit.next_note_id = next;
    const auto overlap = [](const EditNote& a, const EditNote& b) {
        return std::max(0.0, std::min(a.source_end_s, b.source_end_s) - std::max(a.source_start_s, b.source_start_s));
    };
    std::vector<char> claimed(res.edit.notes.size(), 0);
    std::vector<EditNote> blocks;
    for (const EditNote& o : old.notes) {
        if (o.is_unedited()) {
            continue; // nothing of the user's to keep
        }
        if (o.unpitched) {
            // Kept where the new analysis found no note (most of it), cut to the free audio; where
            // a new note took it over, that note gets its timing and level below.
            double covered = 0.0;
            for (const EditNote& n : res.edit.notes) {
                covered += overlap(o, n);
            }
            if (covered <= 0.5 * o.source_duration_s()) {
                blocks.push_back(o);
                continue;
            }
        }
        std::optional<std::size_t> match;
        std::size_t candidates = 0;
        for (std::size_t i = 0; i < res.edit.notes.size(); ++i) {
            const EditNote& n = res.edit.notes[i];
            const double ov = overlap(o, n);
            // A sliver (a neighbour's edge reaching in) is no rival; a real piece of the note is.
            if (ov <= std::max(kTimeEps, 0.2 * o.source_duration_s()) || n.unpitched) {
                continue;
            }
            ++candidates;
            if (ov >= 0.5 * o.source_duration_s() && ov >= 0.5 * n.source_duration_s() && claimed[i] == 0) {
                match = i;
            }
        }
        if (!match.has_value() || candidates != 1) {
            res.lost.push_back(o.id);
            continue;
        }
        claimed[*match] = 1;
        EditNote& n = res.edit.notes[*match];
        if (o.unpitched) { // a block that is a note now: it keeps where it plays and its level
            n.gain_db = o.gain_db;
            if (o.is_moved()) {
                n.start_s = n.source_start_s + (o.start_s - o.source_start_s);
                n.end_s = n.source_end_s + (o.end_s - o.source_end_s);
            }
            ++res.kept;
            continue;
        }
        const double shifted = o.detected_midi + static_cast<double>(o.offset_cents) / 100.0;
        n.offset_cents = o.offset_cents == 0.0F
                             ? 0.0F
                             : std::clamp(static_cast<float>((shifted - n.detected_midi) * 100.0), -kMaxOffsetCents,
                                          kMaxOffsetCents);
        n.correction = o.correction;
        n.drift_scale = o.drift_scale;
        n.vibrato_scale = o.vibrato_scale;
        n.formant_cents = o.formant_cents;
        n.gain_db = o.gain_db;
        n.hard = o.hard;
        if (o.is_moved()) {
            n.start_s = n.source_start_s + (o.start_s - o.source_start_s);
            n.end_s = n.source_end_s + (o.end_s - o.source_end_s);
        }
        ++res.kept;
    }
    for (EditNote b : blocks) {
        // Cut away what the new notes cover (in source time; the block's own map is linear).
        for (const EditNote& n : res.edit.notes) {
            if (overlap(b, n) <= kTimeEps) {
                continue;
            }
            if (n.source_start_s <= b.source_start_s) {
                const double t = b.start_s + (n.source_end_s - b.source_start_s) *
                                                 (b.duration_s() / std::max(b.source_duration_s(), kTimeEps));
                if (t < b.end_s) {
                    b = cut_note(b, t);
                }
            } else {
                const double t = b.start_s + (n.source_start_s - b.source_start_s) *
                                                 (b.duration_s() / std::max(b.source_duration_s(), kTimeEps));
                (void)cut_note(b, std::max(t, b.start_s));
            }
        }
        if (b.duration_s() < kMinNoteSeconds) {
            res.lost.push_back(b.id);
            continue;
        }
        b.id = res.edit.next_note_id++;
        res.edit.notes.push_back(b);
        ++res.kept;
    }
    sanitize(res.edit);
    return res;
}

// ---- Curves and the time map ---------------------------------------------------------------------

NoteContour decompose_note(const PitchContour& contour, const EditNote& note) {
    NoteContour out;
    const double hop = contour.hop_s;
    if (hop <= 0.0 || contour.frames.empty()) {
        return out;
    }
    const auto first = static_cast<std::size_t>(std::max(0.0, std::ceil(note.source_start_s / hop - 1e-6)));
    std::size_t end = first;
    while (end < contour.frames.size() && static_cast<double>(end) * hop < note.source_end_s - 1e-9) {
        ++end;
    }
    const std::size_t n = end > first ? end - first : 0;
    out.first_frame = first;
    out.drift.assign(n, 0.0F);
    out.modulation.assign(n, 0.0F);
    out.voiced.assign(n, 0);
    if (n == 0) {
        return out;
    }
    // Deviation from the detected pitch, unvoiced stretches bridged so the smoothing stays continuous.
    std::vector<double> x(n, 0.0);
    std::size_t last_voiced = n;
    for (std::size_t i = 0; i < n; ++i) {
        const PitchFrame& f = contour.frames[first + i];
        if (!f.voiced) {
            continue;
        }
        out.voiced[i] = 1;
        x[i] = static_cast<double>(f.midi) - note.detected_midi;
        if (last_voiced == n) {
            std::fill(x.begin(), x.begin() + static_cast<std::ptrdiff_t>(i), x[i]);
        } else {
            for (std::size_t k = last_voiced + 1; k < i; ++k) {
                const double t = static_cast<double>(k - last_voiced) / static_cast<double>(i - last_voiced);
                x[k] = x[last_voiced] + t * (x[i] - x[last_voiced]);
            }
        }
        last_voiced = i;
    }
    if (last_voiced == n) {
        return out; // nothing voiced
    }
    std::fill(x.begin() + static_cast<std::ptrdiff_t>(last_voiced) + 1, x.end(), x[last_voiced]);

    // The slow part: a moving average over one vibrato period (which removes the vibrato). Where the
    // window does not fit, near the edges, the trend is continued in a straight line.
    const double period = note.vibrato_rate_hz > 0.5F ? 1.0 / static_cast<double>(note.vibrato_rate_hz) : 0.18;
    const auto width = static_cast<std::size_t>(std::max(1.0, std::round(period / hop))) | 1U;
    const std::size_t half = width / 2;
    std::vector<double> d(n, 0.0);
    if (n > width + 1) {
        double sum = 0.0;
        for (std::size_t i = 0; i < width; ++i) {
            sum += x[i];
        }
        for (std::size_t c = half; c + half < n; ++c) {
            d[c] = sum / static_cast<double>(width);
            if (c + half + 1 < n) {
                sum += x[c + half + 1] - x[c - half];
            }
        }
        const std::size_t lo = half;
        const std::size_t hi = n - 1 - half;
        const std::size_t span = std::min(std::max<std::size_t>(half, 1), hi - lo);
        const double slope_lo = (d[lo + span] - d[lo]) / static_cast<double>(span);
        const double slope_hi = (d[hi] - d[hi - span]) / static_cast<double>(span);
        for (std::size_t i = 0; i < lo; ++i) {
            d[i] = d[lo] - slope_lo * static_cast<double>(lo - i);
        }
        for (std::size_t i = hi + 1; i < n; ++i) {
            d[i] = d[hi] + slope_hi * static_cast<double>(i - hi);
        }
    } else { // shorter than a period: a straight line through the whole note
        double mean_t = 0.5 * static_cast<double>(n - 1);
        double mean_x = 0.0;
        for (const double v : x) {
            mean_x += v;
        }
        mean_x /= static_cast<double>(n);
        double num = 0.0;
        double den = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) - mean_t;
            num += t * (x[i] - mean_x);
            den += t * t;
        }
        const double slope = den > 0.0 ? num / den : 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            d[i] = mean_x + slope * (static_cast<double>(i) - mean_t);
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        out.drift[i] = static_cast<float>(d[i]);
        out.modulation[i] = out.voiced[i] != 0 ? static_cast<float>(x[i] - d[i]) : 0.0F;
    }
    return out;
}

std::vector<TimeAnchor> time_map(const PitchEdit& edit) {
    std::vector<TimeAnchor> map;
    map.reserve(edit.notes.size() * 2 + 2);
    const auto add = [&](double s, double o) {
        if (!map.empty() && close(map.back().source_s, s) && close(map.back().output_s, o)) {
            return;
        }
        map.push_back({s, o});
    };
    add(0.0, 0.0);
    for (const EditNote& n : edit.notes) {
        add(n.source_start_s, n.start_s);
        add(n.source_end_s, n.end_s);
    }
    add(edit.source_duration_s, edit.source_duration_s);
    return map;
}

namespace {

double warp(const std::vector<TimeAnchor>& map, double t, bool forward) noexcept {
    if (map.empty()) {
        return t;
    }
    const auto in = [forward](const TimeAnchor& a) { return forward ? a.source_s : a.output_s; };
    const auto out = [forward](const TimeAnchor& a) { return forward ? a.output_s : a.source_s; };
    if (t <= in(map.front())) {
        return out(map.front()) + (t - in(map.front()));
    }
    const auto it = std::upper_bound(map.begin(), map.end(), t,
                                     [&](double v, const TimeAnchor& a) { return v < in(a); });
    if (it == map.end()) {
        return out(map.back()) + (t - in(map.back()));
    }
    const TimeAnchor& b = *it;
    const TimeAnchor& a = *(it - 1);
    const double span = in(b) - in(a);
    return span <= 0.0 ? out(a) : out(a) + (t - in(a)) / span * (out(b) - out(a));
}

} // namespace

double source_to_output(const std::vector<TimeAnchor>& map, double source_s) noexcept {
    return warp(map, source_s, true);
}

double output_to_source(const std::vector<TimeAnchor>& map, double output_s) noexcept {
    return warp(map, output_s, false);
}

std::vector<EditFrame> edit_frames(const PitchContour& contour, const PitchEdit& edit, double transpose) {
    std::vector<EditFrame> out(contour.frames.size());
    const std::vector<TimeAnchor> map = time_map(edit);
    for (std::size_t i = 0; i < out.size(); ++i) {
        EditFrame& f = out[i];
        f.source_s = static_cast<double>(i) * contour.hop_s;
        f.output_s = source_to_output(map, f.source_s);
        f.voiced = contour.frames[i].voiced;
        f.source_midi = f.voiced ? contour.frames[i].midi : 0.0F;
    }
    for (const EditNote& n : edit.notes) {
        if (n.unpitched) {
            continue; // never re-pitched; for the pitch it is audio between notes (level: build_gain)
        }
        const NoteContour c = decompose_note(contour, n);
        const double target = target_midi(n, edit.scale, transpose);
        const bool pitch_changed =
            n.hard || target != n.detected_midi || n.drift_scale != 1.0F || n.vibrato_scale != 1.0F;
        for (std::size_t i = 0; i < c.size(); ++i) {
            EditFrame& f = out[c.first_frame + i];
            f.note_id = n.id;
            f.formant_cents = n.formant_cents;
            f.gain_db = n.gain_db;
            if (f.voiced && pitch_changed) {
                f.shift_semitones = static_cast<float>(
                    c.pitch(i, target, n.drift_amount(), n.vibrato_amount()) - static_cast<double>(f.source_midi));
            }
        }
    }
    return out;
}

std::optional<std::pair<double, double>> dirty_range(const PitchEdit& before, const PitchEdit& after,
                                                     double transpose) {
    const auto sounds_same = [&](const EditNote& a, const EditNote& b) {
        return close(a.source_start_s, b.source_start_s) && close(a.source_end_s, b.source_end_s) &&
               close(a.start_s, b.start_s) && close(a.end_s, b.end_s) &&
               close(a.detected_midi, b.detected_midi, kPitchEps) &&
               close(target_midi(a, before.scale, transpose), target_midi(b, after.scale, transpose),
                     kPitchEps) &&
               a.drift_scale == b.drift_scale && a.vibrato_scale == b.vibrato_scale &&
               a.formant_cents == b.formant_cents && a.gain_db == b.gain_db &&
               a.vibrato_rate_hz == b.vibrato_rate_hz && a.hard == b.hard;
    };
    // An untouched note renders as the source audio whether or not it is listed.
    const auto neutral = [&](const EditNote& n, const Scale& scale) {
        return !n.is_moved() && close(target_midi(n, scale, transpose), n.detected_midi, kPitchEps) &&
               n.drift_scale == 1.0F && n.vibrato_scale == 1.0F && n.formant_cents == 0.0F &&
               n.gain_db == 0.0F && !n.hard;
    };
    double from = 1e18;
    double to = -1e18;
    bool timing = false;
    const auto scan = [&](const PitchEdit& a, const PitchEdit& b) {
        for (const EditNote& n : a.notes) {
            const bool matched = std::any_of(b.notes.begin(), b.notes.end(),
                                             [&](const EditNote& o) { return sounds_same(n, o); });
            if (matched) {
                continue;
            }
            const bool retimed_only_in_list =
                neutral(n, a.scale) && std::all_of(b.notes.begin(), b.notes.end(), [&](const EditNote& o) {
                    const bool outside = o.source_end_s <= n.source_start_s + kTimeEps ||
                                         o.source_start_s >= n.source_end_s - kTimeEps;
                    return outside || neutral(o, b.scale);
                });
            if (retimed_only_in_list) {
                continue; // e.g. an unedited note split or merged
            }
            from = std::min(from, n.start_s);
            to = std::max(to, n.end_s);
            const bool same_place = std::any_of(b.notes.begin(), b.notes.end(), [&](const EditNote& o) {
                return close(o.source_start_s, n.source_start_s) && close(o.start_s, n.start_s) &&
                       close(o.source_end_s, n.source_end_s) && close(o.end_s, n.end_s);
            });
            timing = timing || !same_place;
        }
    };
    scan(before, after);
    scan(after, before);
    if (to < from) {
        return std::nullopt;
    }
    if (timing) {
        // Moving a note stretches the material up to the neighbouring notes that stayed put.
        double lo = 0.0;
        double hi = std::max(after.source_duration_s, to);
        for (const EditNote& n : after.notes) {
            const bool kept = std::any_of(before.notes.begin(), before.notes.end(),
                                          [&](const EditNote& o) { return sounds_same(n, o); });
            if (!kept) {
                continue;
            }
            if (n.end_s <= from + kTimeEps) {
                lo = std::max(lo, n.end_s);
            }
            if (n.start_s >= to - kTimeEps) {
                hi = std::min(hi, n.start_s);
            }
        }
        from = std::min(from, lo);
        to = std::max(to, hi);
    }
    return std::pair<double, double>{from, to};
}

} // namespace baccan::tune

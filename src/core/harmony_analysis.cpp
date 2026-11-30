#include "core/harmony_analysis.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace baccan::core {

namespace {

// ---- tuning constants --------------------------------------------------------------------------

/// Krumhansl-Kessler probe-tone profiles (tonic first).
constexpr std::array<double, 12> kMajorProfile{6.35, 2.23, 3.48, 2.33, 4.38, 4.09,
                                               2.52, 5.19, 2.39, 3.66, 2.29, 2.88};
constexpr std::array<double, 12> kMinorProfile{6.33, 2.68, 3.52, 5.38, 2.60, 3.53,
                                               2.54, 4.75, 3.98, 2.69, 3.34, 3.17};

/// Best correlation below this: the material is not tonal enough to name a key.
constexpr double kMinCorrelation = 0.45;
/// The relative major / minor within this score distance is reported as ambiguous.
constexpr double kRelativeMargin = 0.12;
/// Score distance to the runner-up that counts as a clear win.
constexpr double kClearMargin = 0.15;
/// A key read from notes alone is never certain.
constexpr double kMaxConfidence = 0.95;

// Tonic evidence added to the correlation (see header).
constexpr double kFirstChordBonus = 0.08;
constexpr double kLastChordBonus = 0.05;
constexpr double kFirstNoteBonus = 0.03;
constexpr double kLastNoteBonus = 0.04;
constexpr double kBassBonus = 0.08;
/// Times the share of the chords (by length) whose notes all belong to the key: it separates keys
/// that share most notes but not the chords, e.g. D minor from A minor over Dm-Bb-C-A.
constexpr double kDiatonicBonus = 0.15;
/// That share also caps the confidence (never below the floor); under the warning level it is said.
constexpr double kDiatonicFloor = 0.2;
constexpr double kDiatonicWarning = 0.75;

// Key change. The proof is an "exchange" of notes: each side uses a note of its own scale (share at
// least kSectionOwn) that the other side practically never plays - a loop that borrows a chromatic
// chord has it on both sides. Each side must also fit its key, and the two keys together must not
// explain the material much worse than one (neighbouring keys barely differ in correlation, so no
// improvement is demanded). The split with the best fit wins; chords shared by both keys leave the
// boundary vague, so a four-bar phrase boundary is preferred when it fits about as well.
constexpr double kPhraseBonus = 0.03;
constexpr double kSectionLoss = 0.08;
constexpr double kSectionCorrelation = 0.7;
constexpr double kSectionOwn = 0.04;
constexpr double kSectionOther = 0.015;

/// Share of a span's weight a pitch class needs to count as sounding.
constexpr double kPresence = 0.07;
/// A seventh needs this much to turn a triad into a seventh chord (passing notes stay passing).
constexpr double kSeventhPresence = 0.12;
/// Score handicap of a chord that does not contain the lowest note.
constexpr double kForeignBassPenalty = 0.05;
constexpr double kEps = 1e-6;

// ---- internal types ----------------------------------------------------------------------------

struct Note {
    int pitch = 60;
    double start = 0.0;
    double end = 0.0;
    [[nodiscard]] int pc() const noexcept { return pitch % 12; }
};

struct Tone {
    int interval = 0;
    double missing_penalty = 0.0;
};

struct Template {
    ChordQuality quality;
    int size;
    std::array<Tone, 4> tones;
    double complexity; ///< score handicap: the plainer chord wins a tie
};

// Order matters only for exact ties (earlier wins).
constexpr std::array<Template, 10> kTemplates{{
    {ChordQuality::Major, 3, {{{0, 0.22}, {4, 0.20}, {7, 0.08}, {}}}, 0.0},
    {ChordQuality::Minor, 3, {{{0, 0.22}, {3, 0.20}, {7, 0.08}, {}}}, 0.0},
    {ChordQuality::Diminished, 3, {{{0, 0.22}, {3, 0.20}, {6, 0.20}, {}}}, 0.03},
    {ChordQuality::Sus4, 3, {{{0, 0.22}, {5, 0.30}, {7, 0.12}, {}}}, 0.08},
    {ChordQuality::Sus2, 3, {{{0, 0.22}, {2, 0.30}, {7, 0.12}, {}}}, 0.09},
    {ChordQuality::Major7, 4, {{{0, 0.22}, {4, 0.20}, {7, 0.08}, {11, 0.30}}}, 0.04},
    {ChordQuality::Minor7, 4, {{{0, 0.22}, {3, 0.20}, {7, 0.08}, {10, 0.30}}}, 0.04},
    {ChordQuality::Dominant7, 4, {{{0, 0.22}, {4, 0.20}, {7, 0.08}, {10, 0.30}}}, 0.04},
    {ChordQuality::HalfDiminished7, 4, {{{0, 0.22}, {3, 0.20}, {6, 0.20}, {10, 0.30}}}, 0.06},
    {ChordQuality::Diminished7, 4, {{{0, 0.22}, {3, 0.20}, {6, 0.20}, {9, 0.30}}}, 0.06},
}};

/// Pitch content of one time span.
struct SpanContent {
    std::array<double, 12> share{}; ///< normalised to sum 1
    double weight = 0.0;            ///< summed note overlap in beats
    int distinct = 0;               ///< pitch classes above the presence threshold
    int bass_pc = -1;               ///< lowest pitch that sounds for a meaningful part of the span
    int downbeat_pc = -1;           ///< lowest note sounding at the start of the span
};

struct Match {
    bool valid = false;
    int root = 0;
    const Template* tpl = nullptr;
    double score = 0.0;
    double fit = 0.0;      ///< share of the span explained by the chord tones
    double coverage = 0.0; ///< share of the chord tones that sound
    double confidence = 0.0;
    bool triad_complete = false;
    bool implied = false;
};

bool same_chord(const Match& a, const Match& b) noexcept {
    return a.valid == b.valid && (!a.valid || (a.root == b.root && a.tpl->quality == b.tpl->quality));
}

bool minor_family(ChordQuality q) noexcept {
    return q == ChordQuality::Minor || q == ChordQuality::Minor7;
}

bool major_family(ChordQuality q) noexcept {
    return q == ChordQuality::Major || q == ChordQuality::Major7 || q == ChordQuality::Dominant7;
}

/// Pitch classes that belong to the key. Minor keys include the raised seventh (harmonic minor).
bool in_scale(const MusicalKey& key, int pc) noexcept {
    const int i = ((pc - key.tonic_pc) % 12 + 12) % 12;
    if (key.mode == KeyMode::Major) {
        return i == 0 || i == 2 || i == 4 || i == 5 || i == 7 || i == 9 || i == 11;
    }
    return i == 0 || i == 2 || i == 3 || i == 5 || i == 7 || i == 8 || i == 10 || i == 11;
}

double key_prior(const std::optional<MusicalKey>& key, int root, const Template& tpl) noexcept {
    if (!key.has_value()) {
        return 0.0;
    }
    for (int i = 0; i < tpl.size; ++i) {
        if (!in_scale(*key, (root + tpl.tones[static_cast<std::size_t>(i)].interval) % 12)) {
            return 0.0;
        }
    }
    const int degree = ((root - key->tonic_pc) % 12 + 12) % 12;
    // The raised seventh belongs to a minor key only in the dominant and the leading-tone chords,
    // not as a licence for III+ or i(maj7).
    double bonus = 0.06;
    if (degree == 0 || degree == 5 || degree == 7) {
        bonus += 0.02; // primary triads
    }
    return bonus;
}

SpanContent span_content(const std::vector<Note>& notes, const std::vector<std::size_t>& members, double s0,
                         double s1) {
    SpanContent c;
    const double span = s1 - s0;
    // A bass is a pitch that is held or comes back; one short approach note below it is not.
    const double meaningful = std::min(0.35, span / 8.0);
    std::array<double, 128> per_pitch{};
    const double down = s0 + std::min(0.1, span / 16.0);
    int bass = std::numeric_limits<int>::max();
    int any_bass = std::numeric_limits<int>::max();
    int downbeat = std::numeric_limits<int>::max();
    for (const std::size_t idx : members) {
        const Note& n = notes[idx];
        const double overlap = std::min(n.end, s1) - std::max(n.start, s0);
        if (overlap <= kEps) {
            continue;
        }
        c.share[static_cast<std::size_t>(n.pc())] += overlap;
        c.weight += overlap;
        any_bass = std::min(any_bass, n.pitch);
        double& held = per_pitch[static_cast<std::size_t>(n.pitch)];
        held += overlap;
        if (held + kEps >= meaningful) {
            bass = std::min(bass, n.pitch);
        }
        if (n.start <= down && n.end > down) {
            downbeat = std::min(downbeat, n.pitch);
        }
    }
    if (c.weight <= kEps) {
        return c;
    }
    for (double& v : c.share) {
        v /= c.weight;
        if (v >= kPresence) {
            ++c.distinct;
        }
    }
    if (bass == std::numeric_limits<int>::max()) {
        bass = any_bass;
    }
    c.bass_pc = bass % 12;
    c.downbeat_pc = downbeat == std::numeric_limits<int>::max() ? -1 : downbeat % 12;
    return c;
}

/// Best chord for a span; invalid when there is not enough to name one.
Match match_chord(const SpanContent& c, const std::optional<MusicalKey>& key) {
    Match best;
    // Below a quarter of a beat of sound, or a single pitch class without a key: nothing to say.
    if (c.weight < 0.25 || c.distinct == 0 || (c.distinct < 2 && !key.has_value())) {
        return best;
    }
    double second = -std::numeric_limits<double>::infinity();
    for (const Template& tpl : kTemplates) {
        for (int root = 0; root < 12; ++root) {
            double fit = 0.0;
            double penalty = 0.0;
            int present = 0;
            bool triad_complete = true;
            bool eligible = true;
            for (int i = 0; i < tpl.size; ++i) {
                const Tone& tone = tpl.tones[static_cast<std::size_t>(i)];
                const double share = c.share[static_cast<std::size_t>((root + tone.interval) % 12)];
                fit += share;
                const bool sounds = share >= kPresence;
                if (sounds) {
                    ++present;
                } else {
                    penalty += tone.missing_penalty;
                    if (i < 3) {
                        triad_complete = false;
                    }
                }
                if (i == 3 && share < kSeventhPresence) {
                    eligible = false;
                }
                // A suspension without its suspended note is not a suspension.
                if (i == 1 && !sounds &&
                    (tpl.quality == ChordQuality::Sus2 || tpl.quality == ChordQuality::Sus4)) {
                    eligible = false;
                }
            }
            // A seventh chord needs its whole triad, or at least root (in the bass), third and
            // seventh (a shell voicing): four notes of a melody are not a chord of their own.
            if (tpl.size == 4 && !triad_complete) {
                const bool third = c.share[static_cast<std::size_t>((root + tpl.tones[1].interval) % 12)] >= kPresence;
                const bool root_sounds = c.share[static_cast<std::size_t>(root)] >= kPresence;
                eligible = eligible && third && root_sounds && c.bass_pc == root;
            }
            if (!eligible || present < std::min(2, c.distinct)) {
                continue;
            }
            double score = 1.5 * fit - 0.5 - penalty - tpl.complexity + key_prior(key, root, tpl);
            if (c.bass_pc == root) {
                score += 0.10;
            } else if (c.bass_pc >= 0) {
                bool in_chord = false;
                for (int i = 1; i < tpl.size; ++i) {
                    if ((root + tpl.tones[static_cast<std::size_t>(i)].interval) % 12 == c.bass_pc) {
                        in_chord = true;
                        break;
                    }
                }
                score += in_chord ? 0.02 : -kForeignBassPenalty;
            }
            if (c.downbeat_pc == root) {
                score += 0.05;
            }
            if (!best.valid || score > best.score + 1e-12) {
                if (best.valid) {
                    second = best.score;
                }
                best.valid = true;
                best.root = root;
                best.tpl = &tpl;
                best.score = score;
                best.fit = fit;
                best.coverage = static_cast<double>(present) / static_cast<double>(tpl.size);
                best.triad_complete = triad_complete;
            } else {
                second = std::max(second, score);
            }
        }
    }
    if (!best.valid) {
        return best;
    }
    const double margin = std::isfinite(second) ? std::max(0.0, best.score - second) : 0.25;
    best.confidence = best.fit * (0.35 + 0.65 * best.coverage) * (0.6 + 0.4 * std::min(1.0, margin / 0.2));
    if (c.distinct < 3) {
        best.implied = true;
        best.confidence *= 0.6;
    }
    best.confidence = std::clamp(best.confidence, 0.0, 1.0);
    return best;
}

/// One analysed bar before merging: one or two chords.
struct BarMatch {
    std::array<Match, 2> parts;
    std::array<double, 2> start{};
    std::array<double, 2> length{};
    int count = 1;
    int bass_pc = -1;
};

std::vector<BarMatch> match_bars(const std::vector<Note>& notes, std::span<const HarmonyBar> bars,
                                 const std::vector<std::vector<std::size_t>>& members,
                                 const std::optional<MusicalKey>& key, const HarmonyOptions& options) {
    std::vector<BarMatch> out(bars.size());
    Match previous;
    for (std::size_t b = 0; b < bars.size(); ++b) {
        const HarmonyBar& bar = bars[b];
        const double s0 = bar.start_beat;
        const double s1 = s0 + bar.length_beats;
        const SpanContent whole = span_content(notes, members[b], s0, s1);
        BarMatch& m = out[b];
        m.bass_pc = whole.downbeat_pc >= 0 ? whole.downbeat_pc : whole.bass_pc;
        m.parts[0] = match_chord(whole, key);
        m.start[0] = s0;
        m.length[0] = bar.length_beats;

        // A single note (or silence of every other pitch class) that belongs to the chord before it
        // continues that chord.
        if (whole.distinct == 1 && previous.valid) {
            for (int i = 0; i < previous.tpl->size; ++i) {
                const int pc = (previous.root + previous.tpl->tones[static_cast<std::size_t>(i)].interval) % 12;
                if (whole.share[static_cast<std::size_t>(pc)] >= 0.5) {
                    m.parts[0] = previous;
                    m.parts[0].implied = true;
                    m.parts[0].confidence = std::min(previous.confidence, 0.25);
                    break;
                }
            }
        }

        if (options.allow_half_bars && bar.split_beats > kEps && bar.split_beats < bar.length_beats - kEps) {
            const double mid = s0 + bar.split_beats;
            const SpanContent a = span_content(notes, members[b], s0, mid);
            const SpanContent z = span_content(notes, members[b], mid, s1);
            const Match first = match_chord(a, key);
            const Match last = match_chord(z, key);
            // Split only when both halves are complete chords of their own AND either one chord
            // cannot explain the bar, or the bass moves to the root of each of them.
            const bool complete = first.valid && last.valid && first.triad_complete && last.triad_complete &&
                                  first.fit >= 0.85 && last.fit >= 0.85;
            if (complete && !same_chord(first, last)) {
                const bool unexplained = !m.parts[0].valid || m.parts[0].fit < 0.85;
                const bool bass_moves = a.bass_pc == first.root && z.bass_pc == last.root &&
                                        a.bass_pc != z.bass_pc;
                if (unexplained || bass_moves) {
                    m.count = 2;
                    m.parts = {first, last};
                    m.start = {s0, mid};
                    m.length = {bar.split_beats, s1 - mid};
                }
            }
        }
        if (m.parts[static_cast<std::size_t>(m.count - 1)].valid) {
            previous = m.parts[static_cast<std::size_t>(m.count - 1)];
        }
    }
    return out;
}

double pearson(const std::array<double, 12>& hist, const std::array<double, 12>& profile, int tonic) noexcept {
    double mh = 0.0;
    double mp = 0.0;
    for (std::size_t i = 0; i < 12; ++i) {
        mh += hist[i];
        mp += profile[i];
    }
    mh /= 12.0;
    mp /= 12.0;
    double num = 0.0;
    double dh = 0.0;
    double dp = 0.0;
    for (int i = 0; i < 12; ++i) {
        const double h = hist[static_cast<std::size_t>((tonic + i) % 12)] - mh;
        const double p = profile[static_cast<std::size_t>(i)] - mp;
        num += h * p;
        dh += h * h;
        dp += p * p;
    }
    if (dh <= 1e-12 || dp <= 1e-12) {
        return 0.0;
    }
    return num / std::sqrt(dh * dp);
}

/// How the material starts, ends and what sits in the bass.
struct TonicEvidence {
    const Match* first_chord = nullptr;
    const Match* last_chord = nullptr;
    int first_pc = -1;
    int last_pc = -1;
    std::array<double, 12> bass_share{};
    /// Every chord heard, with the length it lasts.
    std::vector<std::pair<const Match*, double>> chords;

    [[nodiscard]] double diatonic_share(const MusicalKey& key) const noexcept {
        double inside = 0.0;
        double total = 0.0;
        for (const auto& [m, length] : chords) {
            bool all = true;
            for (int i = 0; i < m->tpl->size; ++i) {
                all = all && in_scale(key, (m->root + m->tpl->tones[static_cast<std::size_t>(i)].interval) % 12);
            }
            inside += all ? length : 0.0;
            total += length;
        }
        return total > 0.0 ? inside / total : 0.0;
    }

    [[nodiscard]] double score(const MusicalKey& key) const noexcept {
        const auto chord_bonus = [&](const Match* m, double bonus) {
            if (m == nullptr || m->root != key.tonic_pc) {
                return 0.0;
            }
            const bool same_mode = key.mode == KeyMode::Minor ? minor_family(m->tpl->quality)
                                                              : major_family(m->tpl->quality);
            if (!same_mode) {
                return 0.0;
            }
            return m->implied ? 0.5 * bonus : bonus;
        };
        double s = chord_bonus(first_chord, kFirstChordBonus) + chord_bonus(last_chord, kLastChordBonus);
        if (first_pc == key.tonic_pc) {
            s += kFirstNoteBonus;
        }
        if (last_pc == key.tonic_pc) {
            s += kLastNoteBonus;
        }
        return s + kBassBonus * bass_share[static_cast<std::size_t>(key.tonic_pc)] +
               kDiatonicBonus * diatonic_share(key);
    }
};

KeyEstimate estimate_key(const std::array<double, 12>& hist, int note_count, int distinct,
                         const TonicEvidence& evidence, const HarmonyOptions& options) {
    KeyEstimate est;
    if (note_count == 0) {
        est.reason = "no notes to analyse";
        return est;
    }
    if (note_count < options.min_notes || distinct < options.min_pitch_classes) {
        est.reason = "only " + std::to_string(note_count) + (note_count == 1 ? " note (" : " notes (") +
                     std::to_string(distinct) + (distinct == 1 ? " pitch class)" : " pitch classes)") +
                     ": not enough to name a key";
        return est;
    }
    struct Candidate {
        MusicalKey key;
        double correlation = 0.0;
        double score = 0.0;
    };
    std::array<Candidate, 24> all{};
    for (int i = 0; i < 24; ++i) {
        Candidate& c = all[static_cast<std::size_t>(i)];
        c.key = {i % 12, i < 12 ? KeyMode::Major : KeyMode::Minor};
        c.correlation = pearson(hist, i < 12 ? kMajorProfile : kMinorProfile, c.key.tonic_pc);
        c.score = c.correlation + evidence.score(c.key);
    }
    std::ranges::stable_sort(all, [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
    const Candidate& best = all[0];
    if (best.correlation < kMinCorrelation) {
        est.correlation = best.correlation;
        est.reason = "the notes do not fit any major or minor key (chromatic or atonal material)";
        return est;
    }
    est.key = best.key;
    est.correlation = best.correlation;
    const MusicalKey relative = best.key.relative();
    const auto rel_it = std::ranges::find_if(all, [&](const Candidate& c) { return c.key == relative; });
    const double rel_margin = best.score - rel_it->score;
    est.relative_ambiguity = rel_margin < kRelativeMargin;
    const Candidate& runner = est.relative_ambiguity ? *rel_it : all[1];
    est.alternative = runner.key;
    est.margin = best.score - runner.score;

    const double to_second = best.score - all[1].score;
    const double win = 0.3 + 0.7 * std::clamp(to_second / kClearMargin, 0.0, 1.0);
    const double data = std::clamp(static_cast<double>(note_count) /
                                       static_cast<double>(std::max(1, options.comfortable_notes)),
                                   0.35, 1.0);
    const double fit = std::clamp((best.correlation - kMinCorrelation) / 0.35, 0.25, 1.0);
    est.confidence = std::clamp(win * data * fit, 0.0, kMaxConfidence);
    if (est.relative_ambiguity) {
        est.confidence = std::min(est.confidence, 0.6);
    }
    // A key that half of the chords do not belong to is never a confident answer, however well the
    // note counts correlate.
    const double diatonic = evidence.chords.empty() ? 1.0 : evidence.diatonic_share(best.key);
    est.confidence = std::min(est.confidence, std::max(kDiatonicFloor, diatonic));

    const auto add_reason = [&](const std::string& r) {
        est.reason += est.reason.empty() ? r : "; " + r;
    };
    if (note_count < options.comfortable_notes) {
        add_reason("only " + std::to_string(note_count) + " notes: the key is a guess");
    }
    if (diatonic < kDiatonicWarning) {
        add_reason("several chords lie outside " + best.key.name() + ": " + runner.key.name() + " also fits");
    }
    if (est.relative_ambiguity) {
        add_reason(best.key.name() + " and " + relative.name() + " share the same notes and both fit");
    } else if (est.confidence < 0.4 && diatonic >= kDiatonicWarning) {
        add_reason("weak tonal evidence: " + runner.key.name() + " also fits");
    }
    return est;
}

/// How the material in bars [first, last) starts, ends and what sits in its bass.
TonicEvidence gather_evidence(const std::vector<Note>& notes, const std::vector<BarMatch>& matched,
                              const std::vector<std::vector<std::size_t>>& members, std::size_t first,
                              std::size_t last) {
    TonicEvidence evidence;
    double bass_bars = 0.0;
    for (std::size_t b = first; b < last; ++b) {
        const BarMatch& m = matched[b];
        for (int i = 0; i < m.count; ++i) {
            const Match& part = m.parts[static_cast<std::size_t>(i)];
            if (part.valid) {
                if (evidence.first_chord == nullptr) {
                    evidence.first_chord = &part;
                }
                evidence.last_chord = &part;
                evidence.chords.emplace_back(&part, m.length[static_cast<std::size_t>(i)]);
            }
        }
        if (m.bass_pc >= 0) {
            evidence.bass_share[static_cast<std::size_t>(m.bass_pc)] += 1.0;
            bass_bars += 1.0;
        }
    }
    if (bass_bars > 0.0) {
        for (double& v : evidence.bass_share) {
            v /= bass_bars;
        }
    }
    // Opening note: earliest onset, lowest pitch.
    for (std::size_t b = first; b < last && evidence.first_pc < 0; ++b) {
        const Note* opening = nullptr;
        for (const std::size_t idx : members[b]) {
            const Note& n = notes[idx];
            if (opening == nullptr || n.start < opening->start ||
                (n.start == opening->start && n.pitch < opening->pitch)) {
                opening = &n;
            }
        }
        if (opening != nullptr) {
            evidence.first_pc = opening->pc();
        }
    }
    // Closing note: latest end, lowest pitch.
    for (std::size_t b = last; b > first && evidence.last_pc < 0; --b) {
        double latest = -std::numeric_limits<double>::infinity();
        int lowest = -1;
        for (const std::size_t idx : members[b - 1]) {
            const Note& n = notes[idx];
            if (n.end > latest + 0.05) {
                latest = n.end;
                lowest = n.pitch;
            } else if (n.end > latest - 0.05) {
                latest = std::max(latest, n.end);
                lowest = std::min(lowest, n.pitch);
            }
        }
        if (lowest >= 0) {
            evidence.last_pc = lowest % 12;
        }
    }
    return evidence;
}

using Histogram = std::array<double, 12>;

/// Best correlation of a histogram over the 24 keys.
std::pair<MusicalKey, double> best_correlation(const Histogram& hist) noexcept {
    std::pair<MusicalKey, double> best{{}, -2.0};
    for (int i = 0; i < 24; ++i) {
        const MusicalKey key{i % 12, i < 12 ? KeyMode::Major : KeyMode::Minor};
        const double r = pearson(hist, i < 12 ? kMajorProfile : kMinorProfile, key.tonic_pc);
        if (r > best.second) {
            best = {key, r};
        }
    }
    return best;
}

/// True when `side` plays a note of its scale (`key`) that is foreign to `other_key` and that the
/// `other` side practically never plays.
bool has_own_note(const Histogram& side, const MusicalKey& key, const Histogram& other,
                  const MusicalKey& other_key) noexcept {
    double side_total = 0.0;
    double other_total = 0.0;
    for (std::size_t i = 0; i < 12; ++i) {
        side_total += side[i];
        other_total += other[i];
    }
    if (side_total <= 0.0 || other_total <= 0.0) {
        return false;
    }
    for (int pc = 0; pc < 12; ++pc) {
        const auto i = static_cast<std::size_t>(pc);
        if (in_scale(key, pc) && !in_scale(other_key, pc) && side[i] / side_total >= kSectionOwn &&
            other[i] / other_total <= kSectionOther) {
            return true;
        }
    }
    return false;
}

bool same_scale(const MusicalKey& a, const MusicalKey& b) noexcept {
    return a == b || a == b.relative();
}

/// Looks for the clearest single key change; fills `sections` (two entries) when there is one.
void find_key_change(const std::vector<Note>& notes, std::span<const HarmonyBar> bars,
                     const std::vector<std::vector<std::size_t>>& members, const std::vector<BarMatch>& matched,
                     const Histogram& total, const HarmonyOptions& options, HarmonyAnalysis& result) {
    const std::size_t n = bars.size();
    if (options.min_section_bars <= 0) {
        return;
    }
    const auto min_bars = static_cast<std::size_t>(options.min_section_bars);
    if (n < 2 * min_bars) {
        return;
    }
    std::vector<Histogram> prefix(n + 1, Histogram{});
    std::vector<int> onsets(n + 1, 0);
    for (std::size_t b = 0; b < n; ++b) {
        prefix[b + 1] = prefix[b];
        onsets[b + 1] = onsets[b];
        const double s0 = bars[b].start_beat;
        const double s1 = s0 + bars[b].length_beats;
        for (const std::size_t idx : members[b]) {
            const Note& note = notes[idx];
            prefix[b + 1][static_cast<std::size_t>(note.pc())] +=
                std::max(0.0, std::min(note.end, s1) - std::max(note.start, s0));
            if (note.start >= s0 - kEps) {
                ++onsets[b + 1];
            }
        }
    }
    const double whole = best_correlation(total).second;
    double best_gain = -kSectionLoss;
    std::size_t best_split = 0;
    for (std::size_t split = min_bars; split + min_bars <= n; ++split) {
        if (onsets[split] < options.min_notes || onsets[n] - onsets[split] < options.min_notes) {
            continue;
        }
        const Histogram left = prefix[split];
        Histogram right{};
        double wl = 0.0;
        double wr = 0.0;
        for (std::size_t i = 0; i < 12; ++i) {
            right[i] = std::max(0.0, prefix[n][i] - left[i]);
            wl += left[i];
            wr += right[i];
        }
        const auto [kl, rl] = best_correlation(left);
        const auto [kr, rr] = best_correlation(right);
        if (same_scale(kl, kr) || rl < kSectionCorrelation || rr < kSectionCorrelation ||
            !has_own_note(left, kl, right, kr) || !has_own_note(right, kr, left, kl)) {
            continue;
        }
        double gain = (wl * rl + wr * rr) / (wl + wr) - whole;
        if (split % 4 == 0) {
            gain += kPhraseBonus;
        }
        if (gain > best_gain + 1e-12) {
            best_gain = gain;
            best_split = split;
        }
    }
    if (best_split == 0) {
        return;
    }
    const auto section_key = [&](std::size_t first, std::size_t last) {
        Histogram hist{};
        for (std::size_t i = 0; i < 12; ++i) {
            hist[i] = std::max(0.0, prefix[last][i] - prefix[first][i]);
        }
        const int distinct = static_cast<int>(std::ranges::count_if(hist, [](double v) { return v > kEps; }));
        return estimate_key(hist, onsets[last] - onsets[first], distinct,
                            gather_evidence(notes, matched, members, first, last), options);
    };
    const KeyEstimate a = section_key(0, best_split);
    const KeyEstimate b = section_key(best_split, n);
    if (!a.key || !b.key || same_scale(*a.key, *b.key)) {
        return;
    }
    result.key_sections = {{0, static_cast<int>(best_split), *a.key},
                           {static_cast<int>(best_split), static_cast<int>(n - best_split), *b.key}};
    KeyEstimate first = a;
    first.alternative = b.key;
    first.relative_ambiguity = false;
    first.confidence = std::min(first.confidence, 0.5);
    first.reason = "the key changes at analysed bar " + std::to_string(best_split + 1) + ": " + a.key->name() +
                   " -> " + b.key->name();
    result.key = std::move(first);
}

std::string roman_numeral(const MusicalKey& key, int root, ChordQuality quality) {
    static constexpr std::array<const char*, 12> kMajorDegrees{"I",  "bII", "II",  "bIII", "III",  "IV",
                                                               "#IV", "V",  "bVI", "VI",   "bVII", "VII"};
    static constexpr std::array<const char*, 12> kMinorDegrees{"I",  "bII", "II", "III", "#III", "IV",
                                                               "#IV", "V",  "VI", "#VI", "VII",  "#VII"};
    const int interval = ((root - key.tonic_pc) % 12 + 12) % 12;
    std::string numeral = key.mode == KeyMode::Major ? kMajorDegrees[static_cast<std::size_t>(interval)]
                                                     : kMinorDegrees[static_cast<std::size_t>(interval)];
    const bool diminished = quality == ChordQuality::Diminished || quality == ChordQuality::Diminished7 ||
                            quality == ChordQuality::HalfDiminished7;
    // The leading-tone chord of a minor key is written "vii°", without the accidental.
    if (key.mode == KeyMode::Minor && interval == 11 && diminished) {
        numeral = "VII";
    }
    if (diminished || minor_family(quality)) {
        for (char& ch : numeral) {
            if (ch == 'I') {
                ch = 'i';
            } else if (ch == 'V') {
                ch = 'v';
            }
        }
    }
    switch (quality) {
    case ChordQuality::Major:
    case ChordQuality::Minor: break;
    case ChordQuality::Diminished: numeral += "°"; break;
    case ChordQuality::Sus2: numeral += "sus2"; break;
    case ChordQuality::Sus4: numeral += "sus4"; break;
    case ChordQuality::Major7: numeral += "maj7"; break;
    case ChordQuality::Minor7:
    case ChordQuality::Dominant7: numeral += "7"; break;
    case ChordQuality::HalfDiminished7: numeral += "ø7"; break;
    case ChordQuality::Diminished7: numeral += "°7"; break;
    }
    return numeral;
}

const char* chord_suffix(ChordQuality q) noexcept {
    switch (q) {
    case ChordQuality::Major: return "";
    case ChordQuality::Minor: return "m";
    case ChordQuality::Diminished: return "dim";
    case ChordQuality::Sus2: return "sus2";
    case ChordQuality::Sus4: return "sus4";
    case ChordQuality::Major7: return "maj7";
    case ChordQuality::Minor7: return "m7";
    case ChordQuality::Dominant7: return "7";
    case ChordQuality::HalfDiminished7: return "m7b5";
    case ChordQuality::Diminished7: return "dim7";
    }
    return "";
}

ChordSpan make_span(const Match& m, double start, double length, int bar,
                    const std::optional<MusicalKey>& key) {
    ChordSpan s;
    s.start_beat = start;
    s.length_beats = length;
    s.bar = bar;
    if (!m.valid) {
        s.no_chord = true;
        s.symbol = "N.C.";
        return s;
    }
    s.root_pc = m.root;
    s.quality = m.tpl->quality;
    s.root = spell_pitch_class(m.root, key);
    s.symbol = s.root + chord_suffix(s.quality);
    if (key.has_value()) {
        s.roman = roman_numeral(*key, m.root, s.quality);
    }
    s.confidence = m.confidence;
    s.implied = m.implied;
    return s;
}

/// True when notes (sorted by start) essentially never sound together.
bool is_monophonic(const std::vector<Note>& notes) {
    if (notes.empty()) {
        return false;
    }
    std::size_t overlapping = 0;
    double sounding_end = -std::numeric_limits<double>::infinity();
    for (const Note& n : notes) {
        // legato overlaps up to a tenth of a beat (or half of a very short note) are not chords
        if (sounding_end - n.start > std::min(0.1, 0.5 * (n.end - n.start))) {
            ++overlapping;
        }
        sounding_end = std::max(sounding_end, n.end);
    }
    return static_cast<double>(overlapping) <= 0.05 * static_cast<double>(notes.size());
}

} // namespace

std::string spell_pitch_class(int pitch_class, const std::optional<MusicalKey>& key) {
    static constexpr std::array<const char*, 12> kSharp{"C",  "C#", "D",  "D#", "E",  "F",
                                                        "F#", "G",  "G#", "A",  "A#", "B"};
    static constexpr std::array<const char*, 12> kFlat{"C",  "Db", "D",  "Eb", "E",  "F",
                                                       "Gb", "G",  "Ab", "A",  "Bb", "B"};
    static constexpr std::array<const char*, 12> kMixed{"C",  "C#", "D",  "Eb", "E",  "F",
                                                        "F#", "G",  "Ab", "A",  "Bb", "B"};
    const auto pc = static_cast<std::size_t>(((pitch_class % 12) + 12) % 12);
    if (!key.has_value()) {
        return kMixed[pc];
    }
    // The raised seventh of a minor key is always a sharpened (or natural) note: C# in D minor.
    if (key->mode == KeyMode::Minor && (static_cast<int>(pc) - key->tonic_pc + 12) % 12 == 11) {
        return kSharp[pc];
    }
    const std::string tonic = key->tonic_name();
    if (tonic.size() > 1) {
        return tonic[1] == 'b' ? kFlat[pc] : kSharp[pc];
    }
    // Natural tonic: follow the key signature of the (relative) major.
    const int major = key->mode == KeyMode::Major ? key->tonic_pc : (key->tonic_pc + 3) % 12;
    if (major == 0) {
        return kMixed[pc];
    }
    const bool flats = major == 5 || major == 10 || major == 3 || major == 8 || major == 1;
    return flats ? kFlat[pc] : kSharp[pc];
}

std::string MusicalKey::tonic_name() const {
    static constexpr std::array<const char*, 12> kMajorNames{"C",  "Db", "D",  "Eb", "E",  "F",
                                                             "F#", "G",  "Ab", "A",  "Bb", "B"};
    static constexpr std::array<const char*, 12> kMinorNames{"C",  "C#", "D",  "Eb", "E",  "F",
                                                             "F#", "G",  "G#", "A",  "Bb", "B"};
    const auto pc = static_cast<std::size_t>(((tonic_pc % 12) + 12) % 12);
    return mode == KeyMode::Major ? kMajorNames[pc] : kMinorNames[pc];
}

std::string MusicalKey::name() const {
    return tonic_name() + (mode == KeyMode::Major ? " major" : " minor");
}

MusicalKey MusicalKey::relative() const noexcept {
    return mode == KeyMode::Major ? MusicalKey{(tonic_pc + 9) % 12, KeyMode::Minor}
                                  : MusicalKey{(tonic_pc + 3) % 12, KeyMode::Major};
}

const char* chord_quality_id(ChordQuality quality) noexcept {
    switch (quality) {
    case ChordQuality::Major: return "maj";
    case ChordQuality::Minor: return "min";
    case ChordQuality::Diminished: return "dim";
    case ChordQuality::Sus2: return "sus2";
    case ChordQuality::Sus4: return "sus4";
    case ChordQuality::Major7: return "maj7";
    case ChordQuality::Minor7: return "min7";
    case ChordQuality::Dominant7: return "7";
    case ChordQuality::HalfDiminished7: return "m7b5";
    case ChordQuality::Diminished7: return "dim7";
    }
    return "maj";
}

double harmony_split_beats(int num, int den) noexcept {
    if (num < 2 || num % 2 != 0 || den < 1) {
        return 0.0;
    }
    return static_cast<double>(num / 2) * 4.0 / static_cast<double>(den);
}

HarmonyAnalysis analyze_harmony(std::span<const MidiNote> input, std::span<const HarmonyBar> all_bars,
                                const HarmonyOptions& options) {
    HarmonyAnalysis result;
    const std::span<const HarmonyBar> bars = all_bars.first(std::min(all_bars.size(), options.max_bars));

    std::vector<Note> notes;
    notes.reserve(input.size());
    const double range_start = bars.empty() ? 0.0 : bars.front().start_beat;
    const double range_end = bars.empty() ? 0.0 : bars.back().start_beat + bars.back().length_beats;
    for (const MidiNote& n : input) {
        if (!std::isfinite(n.start_beat) || !std::isfinite(n.length_beats) || !(n.length_beats > kEps) ||
            n.pitch > 127) {
            continue;
        }
        Note note{n.pitch, std::max(n.start_beat, range_start), std::min(n.start_beat + n.length_beats, range_end)};
        if (note.end - note.start > kEps) {
            notes.push_back(note);
        }
    }
    // Stable, input-order independent: the result must not depend on how the notes are stored.
    std::ranges::sort(notes, [](const Note& a, const Note& b) {
        if (a.start != b.start) {
            return a.start < b.start;
        }
        if (a.pitch != b.pitch) {
            return a.pitch < b.pitch;
        }
        return a.end < b.end;
    });

    std::vector<std::vector<std::size_t>> members(bars.size());
    std::vector<Note> sounding;
    sounding.reserve(notes.size());
    std::array<double, 12> hist{};
    for (const Note& n : notes) {
        auto it = std::ranges::upper_bound(bars, n.start, {}, &HarmonyBar::start_beat);
        std::size_t b = it == bars.begin() ? 0 : static_cast<std::size_t>(it - bars.begin()) - 1;
        double heard = 0.0;
        for (; b < bars.size() && bars[b].start_beat < n.end - kEps; ++b) {
            const double overlap = std::min(n.end, bars[b].start_beat + bars[b].length_beats) -
                                   std::max(n.start, bars[b].start_beat);
            if (overlap > kEps) {
                members[b].push_back(sounding.size());
                heard += overlap;
            }
        }
        if (heard > kEps) {
            hist[static_cast<std::size_t>(n.pc())] += heard;
            sounding.push_back(n);
        }
    }
    result.note_count = static_cast<int>(sounding.size());
    result.distinct_pitch_classes = static_cast<int>(std::ranges::count_if(hist, [](double v) { return v > kEps; }));
    result.monophonic = is_monophonic(sounding);

    // First pass without a key: its chords are part of the evidence for the key.
    const std::vector<BarMatch> blind = match_bars(sounding, bars, members, std::nullopt, options);
    result.key = estimate_key(hist, result.note_count, result.distinct_pitch_classes,
                              gather_evidence(sounding, blind, members, 0, bars.size()), options);
    find_key_change(sounding, bars, members, blind, hist, options, result);

    // Second pass: the key as a weak prior (it decides what a bare melody implies).
    const std::vector<BarMatch> matched = match_bars(sounding, bars, members, result.key.key, options);

    double confidence_sum = 0.0;
    double confidence_weight = 0.0;
    for (std::size_t b = 0; b < matched.size(); ++b) {
        const BarMatch& m = matched[b];
        std::string symbols;
        std::string romans;
        for (int i = 0; i < m.count; ++i) {
            const auto p = static_cast<std::size_t>(i);
            ChordSpan span = make_span(m.parts[p], m.start[p], m.length[p], static_cast<int>(b), result.key.key);
            symbols += (i == 0 ? "" : " ") + span.symbol;
            if (!span.roman.empty()) {
                romans += (romans.empty() ? "" : " ") + span.roman;
            } else if (result.key.key.has_value()) {
                romans += (romans.empty() ? "" : " ") + span.symbol; // "N.C."
            }
            if (!span.no_chord) {
                confidence_sum += span.confidence * span.length_beats;
                confidence_weight += span.length_beats;
            }
            if (!result.chords.empty()) {
                ChordSpan& last = result.chords.back();
                const bool equal = last.no_chord == span.no_chord &&
                                   (span.no_chord || (last.root_pc == span.root_pc && last.quality == span.quality));
                if (equal && std::abs(last.start_beat + last.length_beats - span.start_beat) < 1e-4) {
                    const double total = last.length_beats + span.length_beats;
                    last.confidence = (last.confidence * last.length_beats + span.confidence * span.length_beats) / total;
                    last.implied = last.implied && span.implied;
                    last.length_beats = total;
                    continue;
                }
            }
            result.chords.push_back(std::move(span));
        }
        result.bar_chords.push_back(std::move(symbols));
        result.bar_romans.push_back(std::move(romans));
    }
    if (confidence_weight > 0.0) {
        result.chord_confidence = confidence_sum / confidence_weight;
    }
    for (std::size_t b = 0; b < result.bar_chords.size(); ++b) {
        result.progression += (b == 0 ? "" : " | ") + result.bar_chords[b];
        if (result.key.key.has_value()) {
            result.roman_progression += (b == 0 ? "" : " | ") + result.bar_romans[b];
        }
    }
    return result;
}

HarmonyAnalysis analyze_harmony(std::span<const MidiNote> notes, double beats_per_bar,
                                const HarmonyOptions& options) {
    const double bpb = std::isfinite(beats_per_bar) && beats_per_bar > 0.0 ? beats_per_bar : 4.0;
    double end = 0.0;
    for (const MidiNote& n : notes) {
        if (std::isfinite(n.start_beat) && std::isfinite(n.length_beats) && n.length_beats > 0.0) {
            end = std::max(end, n.start_beat + n.length_beats);
        }
    }
    const double wanted = std::ceil(end / bpb - 1e-6);
    const auto count = static_cast<std::size_t>(
        std::clamp(wanted, 0.0, static_cast<double>(options.max_bars)));
    // Whole even bar lengths split in half; odd ones (3/4, and 6/8 given as 3) do not.
    const bool even = std::abs(std::remainder(bpb, 2.0)) < 1e-9;
    std::vector<HarmonyBar> bars(count);
    for (std::size_t i = 0; i < count; ++i) {
        bars[i] = {static_cast<double>(i) * bpb, bpb, even ? bpb / 2.0 : 0.0};
    }
    return analyze_harmony(notes, bars, options);
}

} // namespace baccan::core

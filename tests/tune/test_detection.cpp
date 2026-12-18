// Baccan Tune note detection settings and the audio that has no note: presets, found and stored
// unpitched blocks, "add note", note boundaries that do not move audio, and carrying edits over to a
// new analysis. The phrase (tests/tune/phrase_gen.hpp) has short, quiet, breathy and half-spoken
// syllables before sustained notes, a breath and silence.
#include "phrase_gen.hpp"
#include "render_metrics.hpp"
#include "tune/detection.hpp"
#include "tune/edit.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <cstring>

using namespace baccan::tune;
using namespace baccan::tune::testing;
using Catch::Approx;

namespace {

struct Analysed {
    AnalysisResult result;
    PitchContour contour;
    PitchEdit edit;
};

Analysed analyse(const Phrase& p, const DetectionSettings& d) {
    Analysed a;
    a.result = analyze(p.x.data(), p.x.size(), p.sr, to_analysis_settings(d));
    a.contour.hop_s = a.result.hop_seconds;
    a.contour.frames = a.result.frames;
    a.edit = make_pitch_edit(a.result.notes, a.result.duration_s);
    a.edit.detection = d;
    return a;
}

const Phrase& phrase() {
    static const Phrase p = make_phrase();
    return p;
}

double overlap(double a0, double a1, double b0, double b1) { return std::max(0.0, std::min(a1, b1) - std::max(a0, b0)); }

/// The pitched note that covers at least a third of [a, b).
const EditNote* note_over(const PitchEdit& edit, double a, double b) {
    for (const EditNote& n : edit.notes) {
        if (!n.unpitched && overlap(a, b, n.source_start_s, n.source_end_s) >= (b - a) / 3.0) {
            return &n;
        }
    }
    return nullptr;
}

/// A block (found or stored) that overlaps [a, b) by at least a third.
const UnpitchedBlock* block_over(const std::vector<UnpitchedBlock>& blocks, double a, double b) {
    for (const UnpitchedBlock& k : blocks) {
        if (overlap(a, b, k.source_start_s, k.source_end_s) >= (b - a) / 3.0) {
            return &k;
        }
    }
    return nullptr;
}

std::size_t pitched_count(const PitchEdit& edit) {
    return static_cast<std::size_t>(std::count_if(edit.notes.begin(), edit.notes.end(), [](const EditNote& n) { return !n.unpitched; }));
}

} // namespace

TEST_CASE("detection presets: Normal is exactly today's analysis", "[tune][detection]") {
    CHECK(detection_preset(DetectionPreset::Normal) == DetectionSettings{});
    CHECK(DetectionSettings{}.is_default());
    CHECK(preset_of(DetectionSettings{}) == DetectionPreset::Normal);
    CHECK(preset_of(detection_preset(DetectionPreset::Sensitive)) == DetectionPreset::Sensitive);
    CHECK(preset_of(detection_preset(DetectionPreset::Strict)) == DetectionPreset::Strict);
    DetectionSettings custom;
    custom.min_note_seconds = 0.045F;
    CHECK(preset_of(custom) == DetectionPreset::Custom);

    // The settings the analysis gets from Normal are the library defaults, field by field.
    const AnalysisSettings a = to_analysis_settings(DetectionSettings{});
    const AnalysisSettings b{};
    CHECK(a.pitch.unvoiced_bias == b.pitch.unvoiced_bias);
    CHECK(a.pitch.min_level_db == b.pitch.min_level_db);
    CHECK(a.notes.min_note_seconds == b.notes.min_note_seconds);
    CHECK(a.notes.split_cents == b.notes.split_cents);
    CHECK(a.notes.merge_cents == b.notes.merge_cents);
    CHECK(a.notes.edge_extend_seconds == b.notes.edge_extend_seconds);
    CHECK(a.notes.edge_level_db == b.notes.edge_level_db);
    CHECK(detection_from(b) == DetectionSettings{});

    // Same notes as before on the phrase.
    const AnalysisResult today = analyze(phrase().x.data(), phrase().x.size(), phrase().sr);
    const AnalysisResult normal = analyse(phrase(), DetectionSettings{}).result;
    REQUIRE(today.notes.size() == normal.notes.size());
    for (std::size_t i = 0; i < today.notes.size(); ++i) {
        CHECK(today.notes[i].start_s == normal.notes[i].start_s);
        CHECK(today.notes[i].end_s == normal.notes[i].end_s);
        CHECK(today.notes[i].pitch_midi == normal.notes[i].pitch_midi);
    }
}

TEST_CASE("detection settings are kept in range and presets parse", "[tune][detection]") {
    DetectionSettings wild;
    wild.min_note_seconds = 9.0F;
    wild.unvoiced_bias = 0.0F;
    wild.min_level_db = 10.0F;
    wild.split_cents = 50.0F;
    wild.merge_cents = 200.0F;
    wild.edge_extend_seconds = -1.0F;
    wild.edge_level_db = 100.0F;
    const DetectionSettings c = clamp(wild);
    CHECK(c.min_note_seconds == Approx(detection_range(0).max));
    CHECK(c.unvoiced_bias >= detection_range(1).min);
    CHECK(c.min_level_db <= detection_range(2).max);
    CHECK(c.merge_cents < c.split_cents);
    CHECK(c.edge_extend_seconds == Approx(0.0));
    CHECK(c.edge_level_db <= detection_range(6).max);
    CHECK(parse_detection_preset("sensitive") == DetectionPreset::Sensitive);
    CHECK(parse_detection_preset("strict") == DetectionPreset::Strict);
    CHECK_FALSE(parse_detection_preset("loud").has_value());
    for (int f = 0; f < kDetectionFieldCount; ++f) {
        CHECK(std::strlen(detection_field_slug(f)) > 0);
    }
}

TEST_CASE("every audible syllable is a note or an unpitched block; breaths and silence are not notes", "[tune][detection]") {
    const Phrase& p = phrase();
    for (const DetectionPreset preset : {DetectionPreset::Normal, DetectionPreset::Sensitive}) {
        INFO(detection_preset_name(preset));
        const Analysed a = analyse(p, detection_preset(preset));
        const std::vector<UnpitchedBlock> blocks = unpitched_blocks(a.contour, a.edit);
        int as_notes = 0;
        for (const Syllable& s : p.syllables) {
            INFO(s.name);
            const double from = s.start - s.consonant_s;
            const double to = s.start + s.length;
            const EditNote* n = note_over(a.edit, from, to);
            as_notes += n != nullptr ? 1 : 0;
            CHECK((n != nullptr || block_over(blocks, from, to) != nullptr));
        }
        for (const auto& [b0, b1] : p.breaths) {
            CHECK(note_over(a.edit, b0, b1) == nullptr);
        }
        // Nothing in the silence after the breath.
        for (const EditNote& n : a.edit.notes) {
            CHECK(n.source_start_s < 10.65);
        }
        for (const UnpitchedBlock& k : blocks) {
            CHECK(k.source_start_s < 10.7);
        }
        if (preset == DetectionPreset::Normal) {
            CHECK(as_notes >= 6);
        } else {
            CHECK(as_notes >= 9); // only the breathiest syllable may stay without a note
        }
    }
}

TEST_CASE("Sensitive finds the 50 ms syllable and starts the \"s\" syllable at its consonant", "[tune][detection]") {
    const Phrase& p = phrase();
    const Analysed normal = analyse(p, DetectionSettings{});
    const Analysed sensitive = analyse(p, detection_preset(DetectionPreset::Sensitive));
    const Syllable& shortest = p.syllables[0];
    CHECK(note_over(normal.edit, shortest.start, shortest.start + shortest.length) == nullptr);
    CHECK(note_over(sensitive.edit, shortest.start, shortest.start + shortest.length) != nullptr);
    const Syllable& s = p.syllables[8];
    const EditNote* n = note_over(sensitive.edit, s.start, s.start + s.length);
    REQUIRE(n != nullptr);
    CHECK(n->source_start_s < s.start - 0.04);
}

TEST_CASE("a found unpitched word can be stored and moved earlier without touching the notes", "[tune][detection]") {
    const Phrase& p = phrase();
    Analysed a = analyse(p, DetectionSettings{});
    const Syllable& s = p.syllables[0]; // 50 ms: no note with Normal
    const std::vector<UnpitchedBlock> found = unpitched_blocks(a.contour, a.edit);
    const UnpitchedBlock* k = block_over(found, s.start, s.start + s.length);
    REQUIRE(k != nullptr);
    CHECK_FALSE(k->stored);
    CHECK(k->id == 0);

    const PitchEdit before = a.edit;
    const std::uint32_t id = store_unpitched(a.edit, a.contour, 0.5 * (k->source_start_s + k->source_end_s));
    REQUIRE(id != 0);
    CHECK(a.edit.find(id)->unpitched);
    CHECK(pitched_count(a.edit) == pitched_count(before));
    CHECK(store_unpitched(a.edit, a.contour, a.edit.find(id)->source_start_s + 0.001) == id); // already stored

    const double start = a.edit.find(id)->start_s;
    REQUIRE(move_notes(a.edit, {id}, -0.03));
    CHECK(a.edit.find(id)->start_s == Approx(start - 0.03));
    CHECK(a.edit.find(id)->source_start_s == Approx(k->source_start_s)); // the same audio, played earlier
    for (const EditNote& n : before.notes) {
        CHECK(*a.edit.find(n.id) == n);
    }
    // It is never re-pitched.
    EditNote& block = *a.edit.find(id);
    const EditNote copy = block;
    set_target_midi(block, block.detected_midi + 3.0);
    CHECK(block == copy);
    CHECK(correct_notes(a.edit, {}, 1.0F) == true);
    CHECK(a.edit.find(id)->correction == 0.0F);
    CHECK(apply_style(a.edit, {id}, Style::Robot) == false);
}

TEST_CASE("a stored block that is not edited renders bit-identical", "[tune][detection][render]") {
    const Phrase& p = phrase();
    Take take = make_take(std::vector<float>(p.x), p.sr);
    const PitchContour& contour = take.recording->contour();
    PitchEdit edit = take.edit;
    const std::vector<UnpitchedBlock> found = unpitched_blocks(contour, edit);
    REQUIRE_FALSE(found.empty());
    for (const UnpitchedBlock& k : found) {
        (void)store_unpitched(edit, contour, 0.5 * (k.source_start_s + k.source_end_s));
    }
    CHECK(edit.is_identity());
    const std::vector<float> out = render(take, edit);
    REQUIRE(out.size() == take.audio->size());
    CHECK(std::memcmp(out.data(), take.audio->data(), out.size() * sizeof(float)) == 0);

    // Moved, it plays elsewhere: the audio changes, its pitch does not.
    PitchEdit moved = edit;
    std::uint32_t first = 0;
    for (const EditNote& n : moved.notes) {
        if (n.unpitched) {
            first = n.id;
            break;
        }
    }
    REQUIRE(move_notes(moved, {first}, -0.02));
    CHECK_FALSE(moved.is_identity());
    const std::vector<float> shifted = render(take, moved);
    CHECK(std::memcmp(shifted.data(), take.audio->data(), shifted.size() * sizeof(float)) != 0);
}

TEST_CASE("add note: a pitched note where there is pitch, an unpitched block where there is none", "[tune][detection]") {
    const Phrase& p = phrase();
    Analysed a = analyse(p, DetectionSettings{});
    const Syllable& s = p.syllables[0]; // 50 ms at 110 Hz (A2)
    const std::size_t notes = a.edit.notes.size();
    const AddNoteResult r = add_note(a.edit, a.contour, s.start - 0.01, s.start + s.length + 0.01);
    REQUIRE(r.id != 0);
    CHECK(r.pitched);
    CHECK(a.edit.notes.size() == notes + 1);
    CHECK(a.edit.find(r.id)->detected_midi == Approx(45.0).margin(0.5));
    // Never over a neighbour: it is cut to the gap.
    const EditNote* added = a.edit.find(r.id);
    for (const EditNote& n : a.edit.notes) {
        if (n.id != r.id) {
            CHECK(overlap(n.start_s, n.end_s, added->start_s, added->end_s) == 0.0);
        }
    }
    // A chosen pitch.
    Analysed b = analyse(p, DetectionSettings{});
    const AddNoteResult at = add_note(b.edit, b.contour, s.start, s.start + s.length, 47.0);
    REQUIRE(at.pitched);
    CHECK(target_midi(*b.edit.find(at.id), b.edit.scale) == Approx(47.0));
    // The breath has no reliable pitch: time and level only, and it says so.
    const auto [b0, b1] = p.breaths.front();
    const AddNoteResult breath = add_note(a.edit, a.contour, b0 + 0.02, b1 - 0.02, 50.0);
    REQUIRE(breath.id != 0);
    CHECK_FALSE(breath.pitched);
    CHECK_FALSE(breath.message.empty());
    CHECK(a.edit.find(breath.id)->unpitched);
    std::string why;
    CHECK_FALSE(convert_to_note(a.edit, a.contour, breath.id, 50.0, &why));
    CHECK_FALSE(why.empty());
}

TEST_CASE("an unpitched block with pitch converts to a note", "[tune][detection]") {
    const Phrase& p = phrase();
    Analysed a = analyse(p, DetectionSettings{});
    const Syllable& s = p.syllables[0];
    const std::uint32_t id = store_unpitched(a.edit, a.contour, s.start + 0.5 * s.length);
    REQUIRE(id != 0);
    INFO(a.edit.find(id)->source_start_s << " .. " << a.edit.find(id)->source_end_s);
    REQUIRE(reliable_pitch(a.contour, a.edit.find(id)->source_start_s, a.edit.find(id)->source_end_s).has_value());
    REQUIRE(convert_to_note(a.edit, a.contour, id, std::nullopt));
    CHECK_FALSE(a.edit.find(id)->unpitched);
    CHECK(a.edit.find(id)->detected_midi == Approx(45.0).margin(0.5));
    // And merging a note with an unpitched block is refused.
    Analysed b = analyse(p, DetectionSettings{});
    const std::uint32_t block = store_unpitched(b.edit, b.contour, s.start + 0.5 * s.length);
    const auto i = b.edit.index_of(block);
    REQUIRE(i.has_value());
    REQUIRE(*i + 1 < b.edit.notes.size());
    CHECK(merge_notes(b.edit, {block, b.edit.notes[*i + 1].id}, &b.contour) == 0);
}

TEST_CASE("a note boundary moves without moving audio", "[tune][detection]") {
    const Phrase& p = phrase();
    Analysed a = analyse(p, DetectionSettings{});
    const Syllable& s = p.syllables[8]; // the "s" + vowel: the note starts after the consonant
    const EditNote* found = note_over(a.edit, s.start, s.start + s.length);
    REQUIRE(found != nullptr);
    const std::uint32_t id = found->id;
    const EditNote old = *found;
    const double earlier = s.start - s.consonant_s;
    REQUIRE(set_note_boundary(a.edit, id, NoteEdge::Start, earlier, &a.contour));
    const EditNote& n = *a.edit.find(id);
    CHECK(n.start_s == Approx(earlier).margin(1e-6));
    // The same map from source to output: the audio did not move, the note took in the consonant.
    CHECK(n.source_start_s - n.start_s == Approx(old.source_start_s - old.start_s).margin(1e-9));
    CHECK(n.end_s == old.end_s);
    CHECK(n.source_end_s == old.source_end_s);

    // A shared edge: the next note gives up audio, nothing moves.
    Analysed b = analyse(p, detection_preset(DetectionPreset::Sensitive));
    for (std::size_t i = 0; i + 1 < b.edit.notes.size(); ++i) {
        EditNote& left = b.edit.notes[i];
        EditNote& right = b.edit.notes[i + 1];
        if (left.end_s != right.start_s || right.duration_s() < 0.2) {
            continue;
        }
        const double t = left.end_s + 0.05;
        const std::uint32_t lid = left.id;
        const std::uint32_t rid = right.id;
        const double right_end = right.end_s;
        REQUIRE(set_note_boundary(b.edit, lid, NoteEdge::End, t, &b.contour));
        CHECK(b.edit.find(lid)->end_s == Approx(t));
        CHECK(b.edit.find(rid)->start_s == Approx(t));
        CHECK(b.edit.find(rid)->source_start_s == Approx(t));
        CHECK(b.edit.find(rid)->end_s == right_end);
        break;
    }
}

TEST_CASE("analysing again keeps the edits that still match and reports the rest", "[tune][detection]") {
    const Phrase& p = phrase();
    Analysed normal = analyse(p, DetectionSettings{});
    // Edit one sustained note (pitch and level) and move it; edit the shortest syllable's block too.
    const Syllable& s3 = p.syllables[3];
    const double sustained = s3.start + s3.length + 0.04 + 0.3;
    const EditNote* target = note_over(normal.edit, sustained - 0.1, sustained + 0.1);
    REQUIRE(target != nullptr);
    const std::uint32_t edited = target->id;
    set_target_midi(*normal.edit.find(edited), normal.edit.find(edited)->detected_midi + 2.0);
    normal.edit.find(edited)->gain_db = -3.0F;

    const Analysed sensitive = analyse(p, detection_preset(DetectionPreset::Sensitive));
    const RebaseResult r = rebase_edit(normal.edit, sensitive.edit);
    CHECK(r.kept == 1);
    CHECK(r.lost.empty());
    CHECK(r.edit.detection == detection_preset(DetectionPreset::Sensitive));
    const EditNote* carried = note_over(r.edit, sustained - 0.1, sustained + 0.1);
    REQUIRE(carried != nullptr);
    CHECK(carried->gain_db == -3.0F);
    CHECK(target_midi(*carried, r.edit.scale) == Approx(target_midi(*normal.edit.find(edited), normal.edit.scale)).margin(0.6));
    for (const EditNote& n : r.edit.notes) {
        CHECK(n.id >= normal.edit.next_note_id);
    }

    // An edited note where the new analysis has nothing is reported, not silently dropped.
    PitchEdit empty_seed = sensitive.edit;
    empty_seed.notes.erase(std::remove_if(empty_seed.notes.begin(), empty_seed.notes.end(),
                                          [&](const EditNote& n) { return overlap(n.source_start_s, n.source_end_s, sustained - 0.1, sustained + 0.1) > 0.0; }),
                           empty_seed.notes.end());
    const RebaseResult lost = rebase_edit(normal.edit, empty_seed);
    CHECK(lost.kept == 0);
    REQUIRE(lost.lost.size() == 1);
    CHECK(lost.lost.front() == edited);
}

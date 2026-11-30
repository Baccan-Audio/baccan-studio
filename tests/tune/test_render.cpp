// Baccan Tune renderer: bit-identical bypass, pitch, formants, timing, transients, seams and the
// chunk independence the live preview relies on. All on synthetic voices with a known truth; the
// limits leave a margin over the measured values (see docs/PITCH_EDITOR.md).
#include "render_metrics.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <numbers>
#include <cstdio>

using namespace baccan::tune;
using namespace baccan::tune::testing;

namespace {

constexpr double kSr = 48000.0;

double vib(double hz, double t) { return vibrato_hz(hz, t, 5.5, 35.0); }

/// One note, 0.1 .. 1.9 s, with vibrato.
Take sung_note(double f0) {
    return make_take(voice(kSr, 2.0, [f0](double t) { return vib(f0, t); }, note_env({{0.1, 1.9}})), kSr);
}
Take steady_note(double f0) {
    return make_take(voice(kSr, 2.0, [f0](double) { return f0; }, note_env({{0.1, 1.9}})), kSr);
}
/// Three touching notes (A3, C4, B3) in one voiced phrase.
double legato_f0(double t) {
    const double midi = t < 0.8 ? 57.0 : (t < 1.5 ? 60.0 : 59.0);
    return vib(hz_of_midi(midi), t);
}
Take legato() {
    return make_take(voice(kSr, 2.4, [](double t) { return legato_f0(t); }, note_env({{0.1, 2.3}})), kSr);
}
/// Two notes with a short burst of noise (a "t") in the silence between them.
Take with_click() {
    std::vector<float> x = voice(kSr, 2.4, [](double t) { return t < 0.9 ? 220.0 : 246.94; },
                                 note_env({{0.1, 0.6}, {1.1, 1.7}}));
    Noise noise(5);
    for (auto i = static_cast<std::size_t>(0.85 * kSr); i < static_cast<std::size_t>(0.853 * kSr); ++i) {
        x[i] += 0.5F * noise.next();
    }
    return make_take(std::move(x), kSr);
}

PitchEdit shifted(const Take& take, double semitones) {
    PitchEdit edit = take.edit;
    for (EditNote& n : edit.notes) {
        n.offset_cents = static_cast<float>(semitones * 100.0);
    }
    return edit;
}

/// Samples [from, to) equal, bit for bit.
bool same(const std::vector<float>& a, const std::vector<float>& b, std::size_t from, std::size_t to) {
    for (std::size_t i = from; i < to; ++i) {
        if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i])) {
            return false;
        }
    }
    return true;
}

std::vector<float> render_chunked(const Take& take, const RenderPlan& plan, std::size_t chunk) {
    std::vector<float> l = *take.audio;
    std::vector<float> r = *take.audio;
    // Back to front, so no chunk can depend on the one before it.
    for (std::size_t s = 0; s < plan.segments().size(); ++s) {
        const RenderSegment& seg = plan.segments()[s];
        for (std::size_t done = ((seg.count - 1) / chunk) * chunk;; done -= chunk) {
            const std::size_t n = std::min(chunk, seg.count - done);
            plan.render(s, done, n, l.data() + seg.first + done, r.data() + seg.first + done);
            if (done == 0) {
                break;
            }
        }
    }
    return l;
}

double max_second_difference(const std::vector<float>& x, double from_s, double to_s) {
    double worst = 0.0;
    for (auto i = static_cast<std::size_t>(from_s * kSr) + 1; i + 1 < static_cast<std::size_t>(to_s * kSr); ++i) {
        worst = std::max(worst, std::fabs(static_cast<double>(x[i + 1]) - 2.0 * x[i] + x[i - 1]));
    }
    return worst;
}

} // namespace

TEST_CASE("an unedited recording renders bit-identical, without any processing", "[tune][render]") {
    const Take take = legato();
    REQUIRE(take.edit.notes.size() == 3);
    const auto plan = RenderPlan::make(take.recording, take.edit);
    CHECK(plan->segments().empty());
    const std::vector<float> out = render(take, take.edit);
    REQUIRE(out.size() == take.audio->size());
    CHECK(same(out, *take.audio, 0, out.size()));

    // Pitch correction that moves nothing (already on the scale) is no processing either.
    PitchEdit on_pitch = take.edit;
    for (EditNote& n : on_pitch.notes) {
        n.detected_midi = std::round(n.detected_midi);
        n.correction = 1.0F;
    }
    CHECK(RenderPlan::make(take.recording, on_pitch)->segments().empty());
}

TEST_CASE("editing one note leaves every other note bit-identical", "[tune][render]") {
    const Take take = legato();
    REQUIRE(take.edit.notes.size() == 3);
    PitchEdit edit = take.edit;
    edit.notes[1].offset_cents = 300.0F;
    const auto plan = RenderPlan::make(take.recording, edit);
    REQUIRE(plan->segments().size() == 1);
    const RenderSegment seg = plan->segments().front();
    // The processed span is the edited note, to within a few milliseconds.
    CHECK(static_cast<double>(seg.first) / kSr >= edit.notes[1].start_s - 0.015);
    CHECK(static_cast<double>(seg.end()) / kSr <= edit.notes[1].end_s + 0.015);
    const std::vector<float> out = render(take, edit);
    REQUIRE(out.size() == take.audio->size());
    CHECK(same(out, *take.audio, 0, seg.first));
    CHECK(same(out, *take.audio, seg.end(), out.size()));
    CHECK_FALSE(same(out, *take.audio, seg.first, seg.end()));
}

TEST_CASE("pitch shifts land within a fraction of a cent on a steady voice", "[tune][render]") {
    for (const double f0 : {110.0, 220.0, 330.0}) {
        const Take take = steady_note(f0);
        for (const double shift : {-12.0, -7.0, -3.0, -1.0, 0.37, 1.0, 3.0, 7.0, 12.0}) {
            const std::vector<float> out = render(take, shifted(take, shift));
            const double r = std::exp2(shift / 12.0);
            const PitchStat p = pitch_stat(out, kSr, [&](double) { return f0 * r; }, 0.25, 1.75);
            INFO(f0 << " Hz, " << shift << " st: mean " << p.mean_abs_cents << " c, max " << p.max_abs_cents);
            CHECK(p.voiced_fraction > 0.98);
            CHECK(p.mean_abs_cents < 0.5); // measured <= 0.1
            CHECK(p.max_abs_cents < 2.0);
        }
    }
}

TEST_CASE("a shifted note keeps its vibrato, and vibrato can be removed", "[tune][render]") {
    const Take take = sung_note(220.0);
    const PitchStat floor = pitch_stat(*take.audio, kSr, [](double t) { return vib(220.0, t); }, 0.25, 1.75);
    for (const double shift : {-5.0, 4.0}) {
        const std::vector<float> out = render(take, shifted(take, shift));
        const PitchStat p = pitch_stat(
            out, kSr, [&](double t) { return vib(220.0, t) * std::exp2(shift / 12.0); }, 0.25, 1.75);
        INFO(shift << " st: mean " << p.mean_abs_cents << " (source " << floor.mean_abs_cents << ")");
        CHECK(std::fabs(p.median_cents) < 2.0);
        CHECK(p.mean_abs_cents < floor.mean_abs_cents + 1.5);
        CHECK(p.max_abs_cents < 25.0);
    }
    PitchEdit flat = take.edit;
    for (EditNote& n : flat.notes) {
        n.vibrato_scale = 0.0F;
        n.drift_scale = 0.0F;
    }
    REQUIRE(flat.notes.size() == 1);
    const double centre = hz_of_midi(flat.notes.front().detected_midi);
    const PitchStat before = pitch_stat(*take.audio, kSr, [&](double) { return centre; }, 0.3, 1.7);
    const PitchStat after = pitch_stat(render(take, flat), kSr, [&](double) { return centre; }, 0.3, 1.7);
    INFO("vibrato " << before.mean_abs_cents << " -> " << after.mean_abs_cents << " c");
    CHECK(before.mean_abs_cents > 15.0);
    CHECK(after.mean_abs_cents < 4.0); // measured 1.9
}

TEST_CASE("shifting keeps the level", "[tune][render]") {
    for (const double f0 : {110.0, 220.0}) {
        const Take take = sung_note(f0);
        for (const double shift : {-12.0, -7.0, -3.0, 3.0, 7.0}) {
            const std::vector<float> out = render(take, shifted(take, shift));
            const double db = 20.0 * std::log10(rms(out, kSr, 0.3, 1.7) / rms(*take.audio, kSr, 0.3, 1.7));
            INFO(f0 << " Hz, " << shift << " st: " << db << " dB");
            CHECK(std::fabs(db) < 1.6);
        }
    }
}

TEST_CASE("pitch shifting keeps the formants where they were", "[tune][render]") {
    const auto env = note_env({{0.1, 1.9}});
    const Take take = sung_note(110.0);
    for (const double shift : {-7.0, 3.0, 7.0}) {
        const double r = std::exp2(shift / 12.0);
        // An ideal voice at the new pitch, measured the same way.
        const auto ideal = formants(voice(kSr, 2.0, [&](double t) { return vib(110.0, t) * r; }, env), kSr, 0.3, 1.7);
        REQUIRE(ideal.size() >= 3);
        const std::vector<double> want(ideal.begin(), ideal.begin() + 3);
        const double rendered = formant_error_percent(formants(render(take, shifted(take, shift)), kSr, 0.3, 1.7), want);
        INFO(shift << " st: formants " << rendered << " % off the ideal voice");
        CHECK(rendered < 9.0); // measured 1.3 .. 5.9 %; plain resampling is 26 .. 57 % off
    }
}

TEST_CASE("the formant shift moves the formants and not the pitch", "[tune][render]") {
    const Take take = steady_note(130.0);
    for (const double cents : {300.0, 500.0}) {
        PitchEdit edit = take.edit;
        for (EditNote& n : edit.notes) {
            n.formant_cents = static_cast<float>(cents);
        }
        const std::vector<float> out = render(take, edit);
        const double g = std::exp2(cents / 1200.0);
        const auto measured = formants(out, kSr, 0.3, 1.7);
        const double moved = formant_error_percent(measured, {700.0 * g, 1220.0 * g, 2600.0 * g});
        const double stayed = formant_error_percent(measured, {700.0, 1220.0, 2600.0});
        INFO(cents << " cents: " << moved << " % off the shifted formants, " << stayed << " % off the old ones");
        CHECK(moved < 12.0);
        CHECK(stayed > moved + 4.0);
        const PitchStat p = pitch_stat(out, kSr, [](double) { return 130.0; }, 0.3, 1.7);
        CHECK(p.mean_abs_cents < 1.0);
    }
}

TEST_CASE("moved and stretched notes land on time, keep their pitch and do not smear a click", "[tune][render]") {
    const Take take = with_click();
    REQUIRE(take.edit.notes.size() == 2);
    const double in_onset = onset_s(*take.audio, kSr, 1.0, 1.3, 0.02);
    REQUIRE(in_onset > 1.0);
    for (const double delta : {0.5, 0.25, -0.25}) {
        PitchEdit edit = take.edit;
        REQUIRE(move_notes(edit, {edit.notes.back().id}, delta));
        const std::vector<float> out = render(take, edit);
        REQUIRE(out.size() == take.audio->size()); // same length, same alignment
        const EditNote& n = edit.notes.back();
        const double out_onset = onset_s(out, kSr, in_onset + delta - 0.04, in_onset + delta + 0.2, 0.02);
        INFO("moved " << delta << " s: onset " << out_onset << " for " << in_onset + delta);
        CHECK(std::fabs(out_onset - in_onset - delta) < 0.004);
        const PitchStat p = pitch_stat(out, kSr, [](double) { return 246.94; }, n.start_s + 0.1, n.end_s - 0.1);
        CHECK(p.mean_abs_cents < 1.0);
        // The click between the notes is stretched around, not stretched or repeated.
        const double at = source_to_output(time_map(edit), 0.8515);
        const double width = energy_width_ms(out, kSr, at - 0.05, at + 0.05);
        const double energy = 20.0 * std::log10(rms(out, kSr, at - 0.05, at + 0.05) / rms(*take.audio, kSr, 0.8, 0.9));
        INFO("click width " << width << " ms, energy " << energy << " dB");
        CHECK(width < energy_width_ms(*take.audio, kSr, 0.8, 0.9) + 0.4);
        CHECK(std::fabs(energy) < 0.5);
        // The note that stayed is untouched.
        CHECK(same(out, *take.audio, 0, static_cast<std::size_t>(0.55 * kSr)));
    }
    PitchEdit stretched = take.edit;
    REQUIRE(set_note_end(stretched, stretched.notes.front().id, stretched.notes.front().end_s + 0.3));
    const std::vector<float> out = render(take, stretched);
    const double end = stretched.notes.front().end_s;
    const PitchStat p = pitch_stat(out, kSr, [](double) { return 220.0; }, 0.2, end - 0.1);
    CHECK(p.voiced_fraction > 0.97);
    CHECK(p.mean_abs_cents < 0.5);
    CHECK(std::fabs(20.0 * std::log10(rms(out, kSr, 0.2, end - 0.05) / rms(*take.audio, kSr, 0.2, 0.55))) < 0.5);
}

TEST_CASE("notes pulled apart leave silence between them", "[tune][render]") {
    const Take take = legato();
    REQUIRE(take.edit.notes.size() == 3);
    PitchEdit edit = take.edit;
    // Make notes 1 and 2 touch, then move note 2 later (and shorten it against note 3).
    edit.notes[1].source_start_s = edit.notes[0].source_end_s;
    edit.notes[1].start_s = edit.notes[1].source_start_s;
    edit.notes[0].end_s = edit.notes[0].source_end_s;
    const double cut = edit.notes[0].end_s;
    edit.notes[1].start_s = cut + 0.2;
    const std::vector<float> out = render(take, edit);
    REQUIRE(out.size() == take.audio->size());
    for (auto i = static_cast<std::size_t>((cut + 0.012) * kSr); i < static_cast<std::size_t>((cut + 0.188) * kSr); ++i) {
        REQUIRE(out[i] == 0.0F);
    }
    CHECK(rms(out, kSr, cut - 0.05, cut) > 0.5 * rms(*take.audio, kSr, cut - 0.05, cut));
    CHECK(rms(out, kSr, cut + 0.21, cut + 0.26) > 0.02);
    CHECK(same(out, *take.audio, 0, static_cast<std::size_t>((cut - 0.001) * kSr)));
    // The fades into and out of the silence are smooth.
    CHECK(max_second_difference(out, cut - 0.02, cut + 0.23) < 2.0 * max_second_difference(*take.audio, 0.2, 2.0));
}

TEST_CASE("a level change is a gain curve on the original samples", "[tune][render]") {
    const Take take = legato();
    PitchEdit edit = take.edit;
    edit.notes[0].gain_db = -6.0206F; // half
    edit.notes[2].gain_db = kMinNoteGainDb;
    const auto plan = RenderPlan::make(take.recording, edit);
    for (const RenderSegment& s : plan->segments()) {
        CHECK_FALSE(s.synthesis);
    }
    const std::vector<float> out = render(take, edit);
    const auto at = [](double s) { return static_cast<std::size_t>(s * kSr); };
    for (std::size_t i = at(edit.notes[0].start_s + 0.01); i < at(edit.notes[0].end_s - 0.01); ++i) {
        REQUIRE(std::fabs(out[i] - 0.5F * (*take.audio)[i]) < 1e-4F);
    }
    for (std::size_t i = at(edit.notes[2].start_s + 0.01); i < at(edit.notes[2].end_s - 0.01); ++i) {
        REQUIRE(out[i] == 0.0F);
    }
    CHECK(same(out, *take.audio, at(edit.notes[1].start_s + 0.01), at(edit.notes[1].end_s - 0.01)));
}

TEST_CASE("seams between processed and original audio do not click", "[tune][render]") {
    const Take take = legato();
    REQUIRE(take.edit.notes.size() == 3);
    const double source_hf = high_band_peak(*take.audio, kSr, 0.2, 2.2);
    const double source_bend = max_second_difference(*take.audio, 0.2, 2.2);
    std::vector<PitchEdit> edits(4, take.edit);
    edits[0].notes[1].offset_cents = 300.0F;
    edits[1].notes[1].offset_cents = -500.0F;
    edits[2].notes[0].offset_cents = 200.0F;
    edits[2].notes[1].formant_cents = 300.0F;
    REQUIRE(set_note_end(edits[3], edits[3].notes[2].id, edits[3].notes[2].end_s + 0.05));
    REQUIRE(set_note_start(edits[3], edits[3].notes[1].id, edits[3].notes[1].start_s + 0.1));
    for (std::size_t e = 0; e < edits.size(); ++e) {
        const std::vector<float> out = render(take, edits[e]);
        const double hf = high_band_peak(out, kSr, 0.2, 2.2);
        const double bend = max_second_difference(out, 0.2, 2.2);
        INFO("edit " << e << ": HF " << hf << " (source " << source_hf << "), bend " << bend << " (" << source_bend
                     << ")");
        CHECK(hf < 4.0 * source_hf + 5e-4); // a click of 1/1000 full scale would show
        CHECK(bend < 1.8 * source_bend);
        // No hole at a seam: the quietest 10 ms stays close to the source's quietest.
        double lowest = 1e9;
        for (double t = 0.2; t < 2.2; t += 0.005) {
            lowest = std::min(lowest, rms(out, kSr, t, t + 0.01) / rms(*take.audio, kSr, t, t + 0.01));
        }
        INFO("lowest level against the source " << lowest);
        CHECK(lowest > 0.45);
    }
}

TEST_CASE("an edited note hands over to the next one in phase", "[tune][render]") {
    // One held note cut in two: the cut is in the middle of voiced audio.
    Take take = steady_note(150.0);
    REQUIRE(take.edit.notes.size() == 1);
    const std::uint32_t second = split_note(take.edit, take.edit.notes.front().id, 1.0);
    REQUIRE(second != 0);
    for (const double shift : {-4.0, -2.3, -0.5, 0.35, 0.8, 1.5, 2.7, 5.0}) {
        PitchEdit edit = take.edit;
        edit.notes.front().offset_cents = static_cast<float>(shift * 100.0);
        const std::vector<float> out = render(take, edit);
        // Just before the crossfade back into the original, the processed audio already runs along
        // with it: the pitch is back and so is the phase.
        const double end = edit.notes.front().end_s;
        double ab = 0.0;
        double aa = 0.0;
        double bb = 0.0;
        for (auto i = static_cast<std::size_t>((end - 0.016) * kSr); i < static_cast<std::size_t>((end - 0.008) * kSr);
             ++i) {
            ab += static_cast<double>(out[i]) * (*take.audio)[i];
            aa += static_cast<double>(out[i]) * out[i];
            bb += static_cast<double>((*take.audio)[i]) * (*take.audio)[i];
        }
        const double correlation = ab / std::sqrt(aa * bb);
        INFO(shift << " st: correlation with the original before the seam " << correlation);
        CHECK(correlation > 0.95);
        CHECK(same(out, *take.audio, static_cast<std::size_t>(end * kSr) + 1, out.size()));
    }
}

TEST_CASE("any chunking renders the same samples", "[tune][render]") {
    const Take take = with_click();
    REQUIRE(take.edit.notes.size() == 2);
    PitchEdit edit = take.edit;
    edit.notes[0].offset_cents = 250.0F;
    edit.notes[0].formant_cents = -200.0F;
    edit.notes[0].gain_db = 3.0F;
    REQUIRE(move_notes(edit, {edit.notes[1].id}, 0.2));
    const auto plan = RenderPlan::make(take.recording, edit);
    REQUIRE_FALSE(plan->segments().empty());
    std::vector<float> l;
    std::vector<float> r;
    plan->render_all(l, r);
    for (const std::size_t chunk : {1U, 97U, 1024U, 4096U}) {
        if (chunk == 1U) {
            // Single samples, across a stretch with seams between voiced and unvoiced audio.
            const RenderSegment& s = plan->segments().front();
            for (std::size_t i = s.count / 3; i < s.count / 3 + 600; ++i) {
                float a = 0.0F;
                float b = 0.0F;
                plan->render(0, i, 1, &a, &b);
                REQUIRE(std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(l[s.first + i]));
            }
            continue;
        }
        const std::vector<float> chunked = render_chunked(take, *plan, chunk);
        INFO("chunk " << chunk);
        CHECK(same(chunked, l, 0, l.size()));
    }
    // A second plan of the same edit, and a fresh analysis of the same audio, give the same result.
    const auto again = RenderPlan::make(take.recording, edit);
    REQUIRE(again->segments().size() == plan->segments().size());
    for (std::size_t s = 0; s < plan->segments().size(); ++s) {
        CHECK(again->segments()[s].signature == plan->segments()[s].signature);
    }
    const Take fresh = make_take(*take.audio, kSr);
    CHECK(same(render(fresh, edit), l, 0, l.size()));
}

TEST_CASE("an edit changes only the segments it touches", "[tune][render]") {
    const Take take = with_click();
    REQUIRE(take.edit.notes.size() == 2);
    PitchEdit edit = take.edit;
    edit.notes[0].offset_cents = 100.0F;
    edit.notes[1].offset_cents = 100.0F;
    const auto a = RenderPlan::make(take.recording, edit);
    REQUIRE(a->segments().size() == 2);
    edit.notes[1].offset_cents = 140.0F;
    const auto b = RenderPlan::make(take.recording, edit);
    REQUIRE(b->segments().size() == 2);
    CHECK(a->segments()[0].signature == b->segments()[0].signature);
    CHECK(a->segments()[1].signature != b->segments()[1].signature);
    edit.notes[1].gain_db = -3.0F;
    const auto c = RenderPlan::make(take.recording, edit);
    CHECK(c->segments()[1].signature != b->segments()[1].signature);
    // Changes that keep the same number of grains count as well.
    edit.notes[1].formant_cents = 100.0F;
    const auto d = RenderPlan::make(take.recording, edit);
    CHECK(d->segments()[1].signature != c->segments()[1].signature);
    edit.notes[1].offset_cents = 140.05F;
    const auto e = RenderPlan::make(take.recording, edit);
    CHECK(e->segments()[1].signature != d->segments()[1].signature);
    CHECK(e->segments()[0].signature == d->segments()[0].signature);
}

TEST_CASE("channels are processed alike, and a time-stretched buffer uses source time", "[tune][render]") {
    const Take take = steady_note(220.0);
    // Right channel at half level.
    auto right = std::make_shared<std::vector<float>>(*take.audio);
    for (float& v : *right) {
        v *= 0.5F;
    }
    struct Both {
        std::shared_ptr<std::vector<float>> l;
        std::shared_ptr<std::vector<float>> r;
    };
    auto keep = std::make_shared<Both>(Both{take.audio, right});
    RenderAudio audio;
    audio.left = take.audio->data();
    audio.right = right->data();
    audio.frames = right->size();
    audio.sample_rate = kSr;
    auto contour = std::make_shared<PitchContour>(take.recording->contour());
    const auto stereo = std::make_shared<const Recording>(audio, keep, contour);
    std::vector<float> l;
    std::vector<float> r;
    RenderPlan::make(stereo, shifted(take, 4.0))->render_all(l, r);
    for (std::size_t i = 0; i < l.size(); ++i) {
        REQUIRE(std::fabs(r[i] - 0.5F * l[i]) < 1e-6F);
    }

    // A buffer stretched to half speed: its analysis is in source seconds, half the buffer's.
    PitchContour scaled = take.recording->contour();
    scaled.hop_s *= 0.5;
    PitchEdit edit = take.edit;
    edit.source_duration_s *= 0.5;
    for (EditNote& n : edit.notes) {
        n.source_start_s *= 0.5;
        n.source_end_s *= 0.5;
        n.start_s *= 0.5;
        n.end_s *= 0.5;
        n.offset_cents = 400.0F;
    }
    audio.right = take.audio->data();
    audio.buffer_scale = 0.5;
    const auto half = std::make_shared<const Recording>(audio, keep, std::make_shared<PitchContour>(scaled));
    std::vector<float> hl;
    std::vector<float> hr;
    RenderPlan::make(half, edit)->render_all(hl, hr);
    const std::vector<float> plain = render(take, shifted(take, 4.0));
    double worst = 0.0;
    for (std::size_t i = 0; i < hl.size(); ++i) {
        worst = std::max(worst, std::fabs(static_cast<double>(hl[i]) - plain[i]));
    }
    CHECK(worst < 1e-3); // the same buffer positions are edited the same way
}

TEST_CASE("scale correction follows what a varispeed clip plays", "[tune][render]") {
    const Take take = steady_note(220.0); // A3
    PitchEdit edit = take.edit;
    edit.scale = {0, ScaleType::Major}; // C major
    for (EditNote& n : edit.notes) {
        n.correction = 1.0F;
    }
    // Played 0.8 semitones higher the note is heard 80 cents above A3; the nearest note of the scale
    // as heard is A3, so the source has to come down 80 cents.
    std::vector<float> l;
    std::vector<float> r;
    RenderPlan::make(take.recording, edit, 0.8)->render_all(l, r);
    const PitchStat p = pitch_stat(l, kSr, [](double) { return 220.0 * std::exp2(-0.8 / 12.0); }, 0.3, 1.7);
    CHECK(p.mean_abs_cents < 1.0);
}

TEST_CASE("notes at the clip edges are processed to the edge", "[tune][render]") {
    const Take take =
        make_take(voice(kSr, 1.0, [](double) { return 220.0; }, note_env({{-0.02, 1.02}})), kSr);
    REQUIRE_FALSE(take.edit.notes.empty());
    PitchEdit edit = shifted(take, 3.0);
    edit.notes.front().start_s = edit.notes.front().source_start_s = 0.0;
    edit.notes.back().end_s = edit.notes.back().source_end_s = edit.source_duration_s;
    const auto plan = RenderPlan::make(take.recording, edit);
    REQUIRE_FALSE(plan->segments().empty());
    CHECK(plan->segments().front().first == 0);
    CHECK(plan->segments().back().end() == take.audio->size());
    const std::vector<float> out = render(take, edit);
    CHECK_FALSE(same(out, *take.audio, 0, 480));
    CHECK_FALSE(same(out, *take.audio, out.size() - 480, out.size()));
}

TEST_CASE("planning stops when it is cancelled", "[tune][render]") {
    const Take take = sung_note(220.0);
    std::atomic<bool> cancel{true};
    CHECK(RenderPlan::make(take.recording, shifted(take, 2.0), 0.0, &cancel) == nullptr);
    cancel.store(false);
    CHECK(RenderPlan::make(take.recording, shifted(take, 2.0), 0.0, &cancel) != nullptr);
}

TEST_CASE("odd input is rendered without harm", "[tune][render]") {
    // No audio.
    const auto empty = std::make_shared<const Recording>(RenderAudio{}, nullptr, nullptr);
    PitchEdit edit;
    edit.source_duration_s = 1.0;
    EditNote n;
    n.id = 1;
    n.source_end_s = n.end_s = 0.5;
    n.offset_cents = 100.0F;
    edit.notes.push_back(n);
    CHECK(RenderPlan::make(empty, edit)->segments().empty());
    // Noise with a note drawn over it, a mismatching duration and extreme settings.
    auto noise = std::make_shared<std::vector<float>>(24000, 0.0F);
    Noise gen(3);
    for (float& v : *noise) {
        v = 0.3F * gen.next();
    }
    RenderAudio audio;
    audio.left = noise->data();
    audio.frames = noise->size();
    audio.sample_rate = kSr;
    auto contour = std::make_shared<PitchContour>();
    contour->hop_s = 0.005;
    contour->frames.resize(100);
    for (std::size_t k = 10; k < 60; ++k) {
        contour->frames[k].voiced = true;
        contour->frames[k].hz = 1600.0F;
        contour->frames[k].midi = 91.0F;
    }
    edit.source_duration_s = 5.0;
    edit.notes[0].end_s = 4.0;
    edit.notes[0].offset_cents = -4800.0F;
    edit.notes[0].formant_cents = 2400.0F;
    const auto rec = std::make_shared<const Recording>(audio, noise, contour);
    std::vector<float> l;
    std::vector<float> r;
    RenderPlan::make(rec, edit)->render_all(l, r);
    REQUIRE(l.size() == noise->size());
    for (const float v : l) {
        REQUIRE(std::isfinite(v));
        REQUIRE(std::fabs(v) < 8.0F);
    }
}

// ---- Hard tune ("robotic") and styles ------------------------------------------------------------

namespace {

/// A sloppy phrase: three notes off pitch (+30, +35, -25 cents) joined by 150 ms slides, with
/// vibrato and a slow drift.
double sloppy_midi(double t) {
    constexpr double a = 57.30;
    constexpr double b = 60.35;
    constexpr double c = 58.75;
    const auto slide = [](double from, double to, double x) { return from + (to - from) * std::clamp(x, 0.0, 1.0); };
    double midi = a;
    if (t >= 0.75) {
        midi = slide(a, b, (t - 0.75) / 0.15);
    }
    if (t >= 1.45) {
        midi = slide(b, c, (t - 1.45) / 0.15);
    }
    return midi + 0.15 * std::sin(2.0 * std::numbers::pi * 0.9 * t);
}
Take sloppy() {
    return make_take(voice(kSr, 2.4, [](double t) { return vib(hz_of_midi(sloppy_midi(t)), t); },
                           note_env({{0.1, 2.3}})),
                     kSr);
}

/// Share of the voiced frames in [from_s, to_s] within `cents` of one of the scale pitches `notes`.
double on_notes(const std::vector<float>& x, const std::vector<double>& notes, double cents, double from_s,
                double to_s) {
    const AnalysisResult r = analyze(x.data(), x.size(), kSr);
    std::size_t voiced = 0;
    std::size_t close = 0;
    for (const PitchFrame& f : r.frames) {
        if (!f.voiced || f.time_s < from_s || f.time_s > to_s) {
            continue;
        }
        ++voiced;
        close += std::ranges::any_of(notes, [&](double n) {
            return std::fabs(cents_between(f.hz, hz_of_midi(n))) < cents;
        }) ? 1U : 0U;
    }
    return voiced == 0 ? 0.0 : static_cast<double>(close) / static_cast<double>(voiced);
}

} // namespace

TEST_CASE("hard tune holds the voice on the notes and jumps between them", "[tune][render][style]") {
    const Take take = sloppy();
    REQUIRE(take.edit.notes.size() >= 3);
    PitchEdit robot = take.edit;
    REQUIRE(apply_style(robot, {}, Style::Robot));
    // The pitches the notes are snapped to (chromatic scale).
    std::vector<double> targets;
    for (const EditNote& n : robot.notes) {
        CHECK(n.hard);
        targets.push_back(target_midi(n, robot.scale));
    }
    const std::vector<float> hard = render(take, robot);
    PitchEdit tight = take.edit;
    REQUIRE(apply_style(tight, {}, Style::Tight));
    const std::vector<float> soft = render(take, tight);

    const double as_sung = on_notes(*take.audio, targets, 15.0, 0.2, 2.2);
    const double corrected = on_notes(soft, targets, 15.0, 0.2, 2.2);
    const double robotic = on_notes(hard, targets, 15.0, 0.2, 2.2);
    std::printf("hard tune: frames within 15 cents of a note: as sung %.0f %%, tight %.0f %%, robot %.0f %%\n",
                100.0 * as_sung, 100.0 * corrected, 100.0 * robotic);
    CHECK(robotic > 0.93);
    CHECK(robotic > corrected + 0.1);

    // Steady parts are dead flat.
    for (const EditNote& n : robot.notes) {
        if (n.duration_s() < 0.35) {
            continue;
        }
        const double hz = hz_of_midi(target_midi(n, robot.scale));
        const PitchStat p = pitch_stat(hard, kSr, [hz](double) { return hz; }, n.start_s + 0.08, n.end_s - 0.08);
        INFO("note at " << n.start_s << " s: mean " << p.mean_abs_cents << " c, max " << p.max_abs_cents);
        std::printf("hard tune: note at %.2f s: mean %.1f c, max %.1f c off\n", n.start_s, p.mean_abs_cents,
                    p.max_abs_cents);
        CHECK(p.mean_abs_cents < 5.0);
        CHECK(p.max_abs_cents < 20.0);
    }
}

TEST_CASE("styles set the notes and can be undone to the recording", "[tune][render][style]") {
    const Take take = sloppy();
    PitchEdit edit = take.edit;
    const std::vector<std::uint32_t> first{edit.notes.front().id};
    REQUIRE(apply_style(edit, first, Style::Robot));
    CHECK(edit.notes.front().hard);
    CHECK_FALSE(edit.notes.back().hard);
    CHECK_FALSE(apply_style(edit, first, Style::Robot)); // nothing left to change

    REQUIRE(apply_style(edit, {}, Style::Monotone));
    const double pitch = target_midi(edit.notes.front(), edit.scale);
    CHECK(pitch == std::round(pitch));
    for (const EditNote& n : edit.notes) {
        CHECK(target_midi(n, edit.scale) == Catch::Approx(pitch));
        CHECK(n.hard);
    }
    REQUIRE(apply_style(edit, {}, Style::Deeper));
    CHECK(edit.notes.front().formant_cents == -300.0F);
    CHECK(edit.notes.front().hard); // voice colour leaves the pitch settings alone

    REQUIRE(apply_style(edit, {}, Style::AsSung));
    CHECK(edit == take.edit);
    CHECK(RenderPlan::make(take.recording, edit)->segments().empty());

    for (int i = 0; i < kStyleCount; ++i) {
        const auto style = static_cast<Style>(i);
        CHECK(parse_style(style_slug(style)) == style);
    }
    CHECK_FALSE(parse_style("loud").has_value());
}

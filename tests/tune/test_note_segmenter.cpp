#include "accuracy.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace baccan::tune;
using namespace baccan::tune::testing;

namespace {

/// A continuous tone whose pitch (MIDI) is a step function: `steps` = {start_s, midi}, sorted.
std::vector<float> stepped(double sr, double seconds, const std::vector<std::pair<double, double>>& steps,
                           const Harmonics& h = {1.0, 0.5, 0.25}) {
    return synth(
        sr, seconds,
        [&](double t) {
            double midi = steps.front().second;
            for (const auto& [t0, m] : steps)
                if (t >= t0) midi = m;
            return hz_of_midi(midi);
        },
        h);
}

void check_well_formed(const AnalysisResult& r) {
    double prev_end = -1.0;
    for (const Note& n : r.notes) {
        CHECK(n.start_s >= 0.0);
        CHECK(n.end_s > n.start_s);
        CHECK(n.start_s >= prev_end - 1e-9);
        CHECK(n.first_frame <= n.last_frame);
        CHECK(n.last_frame < r.frames.size());
        CHECK(n.confidence > 0.0f);
        prev_end = n.end_s;
    }
}

} // namespace

TEST_CASE("segmenter: notes separated by silence are found with the right pitch and time", "[tune]") {
    for (double sr : {44100.0, 48000.0, 96000.0}) {
        CAPTURE(sr);
        const std::vector<NoteSpec> spec = {{0.20, 0.40, 60}, {0.80, 0.35, 64}, {1.35, 0.50, 67}, {2.00, 0.30, 72}};
        const auto x = note_sequence(sr, 2.5, spec);
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        REQUIRE(r.notes.size() == spec.size());
        check_well_formed(r);
        for (std::size_t i = 0; i < spec.size(); ++i) {
            CAPTURE(i);
            CHECK(std::abs(r.notes[i].pitch_midi - spec[i].midi) < 0.03); // 3 cents
            CHECK(std::abs(r.notes[i].start_s - spec[i].start_s) < 0.02);
            CHECK(std::abs(r.notes[i].end_s - (spec[i].start_s + spec[i].duration_s)) < 0.02);
            CHECK_FALSE(r.notes[i].has_vibrato);
            CHECK(r.notes[i].deviation_cents < 3.0f);
            CHECK_FALSE(r.notes[i].is_glide);
        }
    }
}

TEST_CASE("segmenter: legato steps split into notes at the right place", "[tune]") {
    const double sr = 48000.0;
    const auto x = stepped(sr, 1.6, {{0.0, 57}, {0.5, 59}, {1.0, 60}});
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    REQUIRE(r.notes.size() == 3);
    check_well_formed(r);
    CHECK(std::abs(r.notes[0].pitch_midi - 57) < 0.03);
    CHECK(std::abs(r.notes[1].pitch_midi - 59) < 0.03);
    CHECK(std::abs(r.notes[2].pitch_midi - 60) < 0.03);
    CHECK(std::abs(r.notes[0].end_s - 0.5) < 0.04);
    CHECK(std::abs(r.notes[1].start_s - 0.5) < 0.04);
    CHECK(std::abs(r.notes[1].end_s - 1.0) < 0.04);
    CHECK(std::abs(r.notes[2].start_s - 1.0) < 0.04);
}

TEST_CASE("segmenter: hysteresis - a 30 cent change stays one note, a semitone splits", "[tune]") {
    const double sr = 48000.0;
    {
        const auto x = stepped(sr, 1.5, {{0.0, 60.0}, {0.75, 60.3}});
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        CHECK(r.notes.size() == 1);
    }
    {
        const auto x = stepped(sr, 1.5, {{0.0, 60.0}, {0.75, 61.0}});
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        CHECK(r.notes.size() == 2);
    }
}

TEST_CASE("segmenter: vibrato stays inside one note and is measured", "[tune]") {
    const double sr = 48000.0;
    for (double rate : {5.0, 5.5, 6.0})
        for (double hz : {146.83, 440.0}) {
            CAPTURE(rate, hz);
            const auto x = synth(sr, 1.6, [=](double t) { return vibrato_hz(hz, t, rate, 50.0); }, {1.0, 0.5, 0.25});
            const AnalysisResult r = analyze(x.data(), x.size(), sr);
            REQUIRE(r.notes.size() == 1);
            const Note& n = r.notes[0];
            CHECK(std::abs(n.pitch_midi - midi_of(hz)) < 0.05); // median = centre within 5 cents
            REQUIRE(n.has_vibrato);
            CHECK(std::abs(n.vibrato_rate_hz - rate) < 0.4);
            CHECK(n.vibrato_depth_cents > 40.0f);
            CHECK(n.vibrato_depth_cents < 55.0f);
            CHECK(n.deviation_cents > 28.0f);
            CHECK(n.deviation_cents < 42.0f);
        }
}

TEST_CASE("segmenter: a smaller vibrato is measured, a steady tone has none", "[tune]") {
    const double sr = 44100.0;
    {
        const auto x = synth(sr, 1.4, [](double t) { return vibrato_hz(330.0, t, 6.0, 25.0); }, {1.0, 0.5});
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        REQUIRE(r.notes.size() == 1);
        REQUIRE(r.notes[0].has_vibrato);
        CHECK(std::abs(r.notes[0].vibrato_depth_cents - 25.0f) < 6.0f);
    }
    {
        const auto x = tone(sr, 1.4, 330.0, {1.0, 0.5});
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        REQUIRE(r.notes.size() == 1);
        CHECK_FALSE(r.notes[0].has_vibrato);
        CHECK(r.notes[0].vibrato_rate_hz == 0.0f);
        CHECK(r.notes[0].vibrato_depth_cents == 0.0f);
    }
}

TEST_CASE("segmenter: two vibrato notes a tone apart are two notes", "[tune]") {
    const double sr = 48000.0;
    const auto x = synth(
        sr, 2.2,
        [](double t) { return vibrato_hz(hz_of_midi(t < 1.1 ? 62.0 : 64.0), t, 5.5, 50.0); }, {1.0, 0.5, 0.25});
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    REQUIRE(r.notes.size() == 2);
    CHECK(std::abs(r.notes[0].pitch_midi - 62.0) < 0.06);
    CHECK(std::abs(r.notes[1].pitch_midi - 64.0) < 0.06);
    CHECK(std::abs(r.notes[0].end_s - 1.1) < 0.12);
    CHECK(r.notes[0].has_vibrato);
    CHECK(r.notes[1].has_vibrato);
}

TEST_CASE("segmenter: slow drift is measured, not split", "[tune]") {
    const double sr = 48000.0;
    // +30 cents over one second, linear in cents
    const auto x = synth(sr, 1.0, [](double t) { return 220.0 * std::exp2(30.0 * t / 1200.0); }, {1.0, 0.5});
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    REQUIRE(r.notes.size() == 1);
    CHECK(std::abs(r.notes[0].drift_cents - 30.0f) < 5.0f);
    CHECK_FALSE(r.notes[0].is_glide);
}

TEST_CASE("segmenter: a slow slide is one glide note", "[tune]") {
    const double sr = 48000.0;
    const auto x = synth(sr, 1.0, [](double t) { return 220.0 * std::exp2(400.0 * t / 1200.0); }, {1.0, 0.5});
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    REQUIRE(r.notes.size() == 1);
    CHECK(r.notes[0].is_glide);
    CHECK(std::abs(r.notes[0].drift_cents - 400.0f) < 40.0f);
}

TEST_CASE("segmenter: a quick portamento between two notes does not create a third note", "[tune]") {
    const double sr = 48000.0;
    // C4 for 0.5 s, 100 ms slide up an octave... a fourth (500 cents), then G4... F4 for 0.5 s
    const auto x = synth(
        sr, 1.2,
        [](double t) {
            const double cents = t < 0.5 ? 0.0 : (t < 0.6 ? 500.0 * (t - 0.5) / 0.1 : 500.0);
            return hz_of_midi(60.0) * std::exp2(cents / 1200.0);
        },
        {1.0, 0.5, 0.25});
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    REQUIRE(r.notes.size() == 2);
    check_well_formed(r);
    CHECK(std::abs(r.notes[0].pitch_midi - 60.0) < 0.1);
    CHECK(std::abs(r.notes[1].pitch_midi - 65.0) < 0.1);
    CHECK(r.notes[0].end_s > 0.45);
    CHECK(r.notes[0].end_s < 0.65);
}

TEST_CASE("segmenter: a level dip re-articulates a repeated pitch", "[tune]") {
    const double sr = 48000.0;
    // 220 Hz throughout; the level falls to 4 % for 40 ms at 0.5 s and at 1.0 s
    const auto x = synth(
        sr, 1.5, [](double) { return 220.0; }, {1.0, 0.5, 0.25}, 0.5,
        [](double t) {
            auto dip = [](double t0, double t) { return std::abs(t - t0) < 0.02 ? 0.04 : 1.0; };
            return dip(0.5, t) * dip(1.0, t);
        });
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    REQUIRE(r.notes.size() == 3);
    CHECK(std::abs(r.notes[0].end_s - 0.5) < 0.04);
    CHECK(std::abs(r.notes[1].start_s - 0.5) < 0.04);
    CHECK(std::abs(r.notes[2].start_s - 1.0) < 0.04);
}

TEST_CASE("segmenter: tremolo (a mild level wobble) does not split a note", "[tune]") {
    const double sr = 48000.0;
    const auto x = synth(
        sr, 1.5, [](double) { return 330.0; }, {1.0, 0.5}, 0.5,
        [](double t) { return 1.0 - 0.3 * (0.5 + 0.5 * std::sin(2.0 * 3.14159265 * 5.0 * t)); });
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    CHECK(r.notes.size() == 1);
}

TEST_CASE("segmenter: very short sounds are not notes", "[tune]") {
    const double sr = 48000.0;
    {
        const auto x = note_sequence(sr, 1.0, {{0.3, 0.03, 60}}); // a 30 ms blip
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        CHECK(r.notes.empty());
    }
    {
        const auto x = note_sequence(sr, 1.0, {{0.3, 0.12, 60}}); // 120 ms is a note
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        REQUIRE(r.notes.size() == 1);
        CHECK(std::abs(r.notes[0].pitch_midi - 60.0) < 0.05);
    }
}

TEST_CASE("segmenter: a noise burst between two notes adds no note", "[tune]") {
    const double sr = 44100.0;
    auto x = note_sequence(sr, 1.8, {{0.1, 0.5, 55}, {1.0, 0.5, 55}}, {1.0, 0.5});
    add_noise(x, sr, 0.62, 0.95, 0.3);
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    REQUIRE(r.notes.size() == 2);
    CHECK(r.notes[0].end_s < 0.7);
    CHECK(r.notes[1].start_s > 0.9);
}

TEST_CASE("segmenter: a short dropout inside a note is bridged", "[tune]") {
    const double sr = 48000.0;
    auto x = tone(sr, 1.2, 247.0, {1.0, 0.5});
    // 20 ms of noise at the level of the tone in the middle (no level dip, only the pitch is lost)
    for (std::size_t i = static_cast<std::size_t>(0.6 * sr); i < static_cast<std::size_t>(0.62 * sr); ++i) x[i] = 0.0f;
    add_noise(x, sr, 0.6, 0.62, 0.68);
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    CHECK(r.notes.size() == 1);
}

TEST_CASE("segmenter: settings change the result", "[tune]") {
    const double sr = 48000.0;
    const std::vector<NoteSpec> spec = {{0.2, 0.12, 60}, {0.5, 0.4, 64}};
    const auto x = note_sequence(sr, 1.2, spec);
    AnalysisSettings s;
    CHECK(analyze(x.data(), x.size(), sr, s).notes.size() == 2);
    s.notes.min_note_seconds = 0.2f;
    CHECK(analyze(x.data(), x.size(), sr, s).notes.size() == 1);
}

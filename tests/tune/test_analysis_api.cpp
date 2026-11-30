#include "accuracy.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cmath>
#include <vector>

using namespace baccan::tune;
using namespace baccan::tune::testing;

TEST_CASE("analysis api: mono, stereo and interleaved agree", "[tune]") {
    const double sr = 44100.0;
    const auto mono = note_sequence(sr, 1.5, {{0.2, 0.5, 62}, {0.9, 0.4, 66}});
    const AnalysisResult ref = analyze(mono.data(), mono.size(), sr);
    REQUIRE(ref.notes.size() == 2);

    SECTION("identical channels") {
        const AnalysisResult st = analyze_stereo(mono.data(), mono.data(), mono.size(), sr);
        REQUIRE(st.notes.size() == 2);
        CHECK(st.notes[0].pitch_midi == ref.notes[0].pitch_midi);
        CHECK(st.frames.size() == ref.frames.size());
    }
    SECTION("interleaved stereo") {
        std::vector<float> inter(mono.size() * 2);
        for (std::size_t i = 0; i < mono.size(); ++i) inter[2 * i] = inter[2 * i + 1] = mono[i];
        const AnalysisResult st = analyze_interleaved(inter.data(), mono.size(), 2, sr);
        REQUIRE(st.notes.size() == 2);
        CHECK(std::abs(st.notes[1].pitch_midi - 66.0) < 0.03);
    }
    SECTION("one note per side is both heard") {
        std::vector<float> l(mono.size(), 0.0f), r(mono.size(), 0.0f);
        const auto a = note_sequence(sr, 1.5, {{0.2, 0.5, 62}});
        const auto b = note_sequence(sr, 1.5, {{0.9, 0.4, 66}});
        for (std::size_t i = 0; i < mono.size(); ++i) {
            l[i] = a[i];
            r[i] = b[i];
        }
        const AnalysisResult st = analyze_stereo(l.data(), r.data(), l.size(), sr);
        REQUIRE(st.notes.size() == 2);
        CHECK(std::abs(st.notes[0].pitch_midi - 62.0) < 0.03);
        CHECK(std::abs(st.notes[1].pitch_midi - 66.0) < 0.03);
    }
    SECTION("out-of-phase channels cancel") {
        std::vector<float> neg(mono.size());
        for (std::size_t i = 0; i < mono.size(); ++i) neg[i] = -mono[i];
        const AnalysisResult st = analyze_stereo(mono.data(), neg.data(), mono.size(), sr);
        CHECK(st.notes.empty());
    }
    SECTION("downmix helper") {
        const float inter[] = {1.0f, 0.0f, 0.5f, 0.5f, -1.0f, 1.0f};
        const auto m = downmix_to_mono(inter, 3, 2);
        REQUIRE(m.size() == 3);
        CHECK(m[0] == 0.5f);
        CHECK(m[1] == 0.5f);
        CHECK(m[2] == 0.0f);
        CHECK(downmix_to_mono(nullptr, 3, 2).empty());
        CHECK(downmix_to_mono(inter, 3, 0).empty());
    }
    SECTION("degenerate stereo input") {
        CHECK(analyze_stereo(nullptr, nullptr, 100, sr).frames.empty());
        CHECK(analyze_interleaved(nullptr, 100, 2, sr).frames.empty());
    }
}

TEST_CASE("analysis api: progress is monotonic and finishes at 1", "[tune]") {
    const double sr = 48000.0;
    const auto x = tone(sr, 3.0, 261.63, {1.0, 0.5});
    std::vector<float> seen;
    AnalysisHooks hooks;
    hooks.on_progress = [&](float p) { seen.push_back(p); };
    const AnalysisResult r = analyze(x.data(), x.size(), sr, {}, hooks);
    CHECK_FALSE(r.cancelled);
    REQUIRE(seen.size() > 3);
    for (std::size_t i = 1; i < seen.size(); ++i) CHECK(seen[i] >= seen[i - 1]);
    CHECK(seen.front() == 0.0f);
    CHECK(seen.back() == 1.0f);
    CHECK_FALSE(r.notes.empty());
}

TEST_CASE("analysis api: cancellation stops the analysis", "[tune]") {
    const double sr = 48000.0;
    const auto x = tone(sr, 3.0, 261.63, {1.0, 0.5});

    SECTION("before it starts") {
        std::atomic<bool> cancel{true};
        AnalysisHooks hooks;
        hooks.cancel = &cancel;
        const AnalysisResult r = analyze(x.data(), x.size(), sr, {}, hooks);
        CHECK(r.cancelled);
        CHECK(r.frames.empty());
        CHECK(r.notes.empty());
    }
    SECTION("from the progress callback") {
        std::atomic<bool> cancel{false};
        AnalysisHooks hooks;
        hooks.cancel = &cancel;
        float last = 0.0f;
        hooks.on_progress = [&](float p) {
            last = p;
            if (p > 0.3f) cancel = true;
        };
        const AnalysisResult r = analyze(x.data(), x.size(), sr, {}, hooks);
        CHECK(r.cancelled);
        CHECK(r.frames.empty());
        CHECK(r.notes.empty());
        CHECK(last < 1.0f);
    }
    SECTION("a flag that is never set changes nothing") {
        std::atomic<bool> cancel{false};
        AnalysisHooks hooks;
        hooks.cancel = &cancel;
        const AnalysisResult with_hook = analyze(x.data(), x.size(), sr, {}, hooks);
        const AnalysisResult without = analyze(x.data(), x.size(), sr);
        CHECK_FALSE(with_hook.cancelled);
        REQUIRE(with_hook.frames.size() == without.frames.size());
        REQUIRE(with_hook.notes.size() == without.notes.size());
        for (std::size_t i = 0; i < with_hook.frames.size(); ++i) CHECK(with_hook.frames[i].hz == without.frames[i].hz);
    }
}

TEST_CASE("analysis api: the whole result is deterministic and the settings are honoured", "[tune]") {
    const double sr = 44100.0;
    const auto x = synth(sr, 2.0, [](double t) { return vibrato_hz(196.0, t, 5.5, 40.0); }, {1.0, 0.5});
    const AnalysisResult a = analyze(x.data(), x.size(), sr);
    const AnalysisResult b = analyze(x.data(), x.size(), sr);
    REQUIRE(a.notes.size() == b.notes.size());
    for (std::size_t i = 0; i < a.notes.size(); ++i) {
        CHECK(a.notes[i].pitch_midi == b.notes[i].pitch_midi);
        CHECK(a.notes[i].start_s == b.notes[i].start_s);
        CHECK(a.notes[i].vibrato_rate_hz == b.notes[i].vibrato_rate_hz);
    }
    CHECK(a.duration_s == 2.0);

    AnalysisSettings s;
    s.pitch.hop_seconds = 0.010f;
    const AnalysisResult c = analyze(x.data(), x.size(), sr, s);
    CHECK(c.frames.size() < a.frames.size());
    CHECK(c.hop_seconds > 0.0095);
    s.pitch.reference_hz = 432.0f;
    const AnalysisResult d = analyze(x.data(), x.size(), sr, s);
    REQUIRE(!d.notes.empty());
    CHECK(std::abs(d.notes[0].pitch_hz(432.0) - 196.0) < 1.0);
}

TEST_CASE("analysis api: the table of a known note", "[tune][!mayfail][.report]") {
    // Hidden (run with "[report]"): prints a few figures the docs quote.
    const double sr = 48000.0;
    const auto x = tone(sr, 1.0, 440.0);
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    const FrameStat s = frame_error(r, [](double) { return 440.0; }, 0.1, 0.9);
    UNSCOPED_INFO("440 Hz sine: rms " << s.rms << " c, max " << s.max_abs << " c");
    CHECK(s.max_abs < 3.0);
}

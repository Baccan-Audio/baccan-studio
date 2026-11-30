// Prints the pitch-accuracy table of the Baccan Tune analysis library on synthetic signals with a
// known pitch (cents error of the tracked pitch against the truth). Developer tool, not shipped.
//
//   build/release/baccan_tune_report
#include "tune/analysis.hpp"
#include "accuracy.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace baccan::tune;
using namespace baccan::tune::testing;

namespace {

void row(const std::string& name, double sr, const FrameStat& s, std::size_t notes, double ms) {
    std::printf("%-34s %6.0f  mean %+6.2f  rms %5.2f  max %6.2f  voiced %5.1f%%  notes %zu  (%.0f ms)\n",
                name.c_str(), sr, s.mean, s.rms, s.max_abs, 100.0 * s.voiced_fraction, notes, ms);
}

template <class F>
AnalysisResult timed(F&& f, double& ms) {
    const auto t0 = std::chrono::steady_clock::now();
    AnalysisResult r = f();
    ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return r;
}

} // namespace

int main() {
    std::printf("Baccan Tune - pitch tracking accuracy on synthetic signals (cents against the true pitch)\n\n");
    const double rates[] = {44100.0, 48000.0, 96000.0};

    std::printf("== Pure sines, 1 s, interior frames ==\n");
    for (double sr : rates)
        for (double hz : {55.0, 110.0, 220.0, 261.63, 440.0, 880.0, 1318.51, 1568.0}) {
            const auto x = tone(sr, 1.0, hz);
            double ms = 0;
            const auto r = timed([&] { return analyze(x.data(), x.size(), sr); }, ms);
            char name[64];
            std::snprintf(name, sizeof name, "sine %.2f Hz", hz);
            row(name, sr, frame_error(r, [hz](double) { return hz; }, 0.1, 0.9), r.notes.size(), ms);
        }

    std::printf("\n== Harmonic tones (1, 1/2, 1/3, 1/4 ...), 1 s ==\n");
    for (double sr : rates)
        for (double hz : {82.41, 196.0, 440.0, 987.77}) {
            const auto x = tone(sr, 1.0, hz, {1.0, 0.5, 0.33, 0.25, 0.2, 0.16});
            double ms = 0;
            const auto r = timed([&] { return analyze(x.data(), x.size(), sr); }, ms);
            char name[64];
            std::snprintf(name, sizeof name, "harmonic %.2f Hz", hz);
            row(name, sr, frame_error(r, [hz](double) { return hz; }, 0.1, 0.9), r.notes.size(), ms);
        }

    std::printf("\n== Strong 2nd harmonic (octave-error bait), 48 kHz ==\n");
    for (double hz : {110.0, 220.0, 330.0, 523.25})
        for (double h2 : {2.0, 4.0}) {
            const auto x = tone(48000.0, 1.0, hz, {1.0, h2, 0.5}, 0.2);
            double ms = 0;
            const auto r = timed([&] { return analyze(x.data(), x.size(), 48000.0); }, ms);
            char name[64];
            std::snprintf(name, sizeof name, "%.2f Hz, h2 = %.0fx", hz, h2);
            row(name, 48000.0, frame_error(r, [hz](double) { return hz; }, 0.1, 0.9), r.notes.size(), ms);
        }

    std::printf("\n== Glides (linear in cents), 48 kHz, error against the instantaneous pitch ==\n");
    for (double span : {400.0, 1200.0})
        for (double dur : {1.0, 0.25}) {
            auto f = [=](double t) { return 220.0 * std::exp2(span * std::min(t / dur, 1.0) / 1200.0); };
            const auto x = synth(48000.0, dur + 0.4, f, {1.0, 0.5, 0.25});
            double ms = 0;
            const auto r = timed([&] { return analyze(x.data(), x.size(), 48000.0); }, ms);
            char name[64];
            std::snprintf(name, sizeof name, "glide %+.0f c in %.2f s", span, dur);
            row(name, 48000.0, frame_error(r, f, 0.05, dur + 0.3), r.notes.size(), ms);
        }

    std::printf("\n== Vibrato 5.5 Hz +-50 cents, 48 kHz ==\n");
    for (double hz : {110.0, 220.0, 440.0, 880.0}) {
        auto f = [=](double t) { return vibrato_hz(hz, t, 5.5, 50.0); };
        const auto x = synth(48000.0, 1.5, f, {1.0, 0.5, 0.25});
        double ms = 0;
        const auto r = timed([&] { return analyze(x.data(), x.size(), 48000.0); }, ms);
        char name[64];
        std::snprintf(name, sizeof name, "vibrato at %.0f Hz", hz);
        row(name, 48000.0, frame_error(r, f, 0.15, 1.35), r.notes.size(), ms);
        for (const Note& n : r.notes)
            std::printf("    note %.3f-%.3f s  median %+.2f c vs centre  vibrato %.2f Hz  depth %.1f c  dev %.1f c\n",
                        n.start_s, n.end_s, 100.0 * (n.pitch_midi - midi_of(hz)), n.vibrato_rate_hz,
                        n.vibrato_depth_cents, n.deviation_cents);
    }

    std::printf("\n== Notes with silence between (C4 E4 G4 C5), error of the note against the truth ==\n");
    for (double sr : rates) {
        const std::vector<NoteSpec> spec = {{0.20, 0.40, 60}, {0.80, 0.35, 64}, {1.35, 0.50, 67}, {2.00, 0.30, 72}};
        const auto x = note_sequence(sr, 2.5, spec);
        double ms = 0;
        const auto r = timed([&] { return analyze(x.data(), x.size(), sr); }, ms);
        std::printf("sr %.0f: %zu notes (%.0f ms)\n", sr, r.notes.size(), ms);
        for (std::size_t i = 0; i < std::min(r.notes.size(), spec.size()); ++i)
            std::printf("    note %zu: pitch %+6.2f c, start %+6.1f ms, end %+6.1f ms\n", i,
                        100.0 * (r.notes[i].pitch_midi - spec[i].midi),
                        1000.0 * (r.notes[i].start_s - spec[i].start_s),
                        1000.0 * (r.notes[i].end_s - spec[i].start_s - spec[i].duration_s));
    }
    return 0;
}

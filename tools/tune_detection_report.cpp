// Where does Baccan Tune lose short, quiet or half-spoken syllables? Builds a synthetic phrase in a
// low male range (short syllables of 50-120 ms, quiet and noisy ones, a breath, a consonant before a
// vowel) and reports, per syllable and per analysis stage, what is found. Developer tool, not shipped.
//
//   ninja -C build/release baccan_tune_detection_report && build/release/baccan_tune_detection_report [file.f32 rate]
//
// With a raw mono float32 file and its rate it prints the same stage summary for a real recording
// (no ground truth: it counts audible stretches that get no note).
#include "phrase_gen.hpp"
#include "render_metrics.hpp"
#include "tune/analysis.hpp"
#include "tune/detection.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using namespace baccan::tune;
using namespace baccan::tune::testing;

namespace {

struct Variant {
    const char* name;
    AnalysisSettings settings;
};

std::vector<Variant> variants() {
    std::vector<Variant> v;
    v.push_back({"default (today)", AnalysisSettings{}});
    {
        AnalysisSettings s;
        s.pitch.unvoiced_bias = 0.5F;
        v.push_back({"unvoiced_bias 0.5", s});
    }
    {
        AnalysisSettings s;
        s.pitch.switch_probability = 0.05F;
        v.push_back({"switch_probability 0.05", s});
    }
    {
        AnalysisSettings s;
        s.pitch.min_level_db = -75.0F;
        v.push_back({"min_level_db -75", s});
    }
    {
        AnalysisSettings s;
        s.notes.min_note_seconds = 0.03F;
        v.push_back({"min_note_seconds 0.03", s});
    }
    {
        AnalysisSettings s;
        s.notes.edge_extend_seconds = 0.12F;
        s.notes.edge_level_db = 30.0F;
        v.push_back({"edge extend 0.12 s / 30 dB", s});
    }
    {
        AnalysisSettings s;
        s.pitch.unvoiced_bias = 0.1F;
        v.push_back({"unvoiced_bias 0.1", s});
    }
    for (float b : {0.04F, 0.02F, 0.01F}) {
        AnalysisSettings s;
        s.pitch.unvoiced_bias = b;
        static char names[3][32];
        static int k = 0;
        std::snprintf(names[k], sizeof names[k], "unvoiced_bias %.2f", static_cast<double>(b));
        v.push_back({names[k++], s});
    }
    {
        AnalysisSettings s;
        s.pitch.threshold_prior_b = 8.0F;
        v.push_back({"YIN threshold prior b 8", s});
    }
    {
        AnalysisSettings s;
        s.pitch.threshold_prior_b = 4.0F;
        v.push_back({"YIN threshold prior b 4", s});
    }
    for (int p = 0; p < 3; ++p) {
        const auto preset = static_cast<DetectionPreset>(p);
        DetectionSettings d = detection_preset(preset);
        v.push_back({detection_preset_name(preset), to_analysis_settings(d)});
    }
    return v;
}

/// Fraction of the frames in [a, b) that the tracker calls voiced, and how many frames that is.
std::pair<double, int> voiced_in(const AnalysisResult& r, double a, double b) {
    int total = 0;
    int voiced = 0;
    for (const PitchFrame& f : r.frames) {
        if (f.time_s < a || f.time_s >= b) continue;
        ++total;
        voiced += f.voiced ? 1 : 0;
    }
    return {total > 0 ? static_cast<double>(voiced) / total : 0.0, voiced};
}

/// The note that covers most of [a, b), if it covers at least a third of it.
const Note* covering(const std::vector<Note>& notes, double a, double b) {
    const Note* best = nullptr;
    double best_cover = 0.0;
    for (const Note& n : notes) {
        const double c = std::min(b, n.end_s) - std::max(a, n.start_s);
        if (c > best_cover) {
            best_cover = c;
            best = &n;
        }
    }
    return best_cover >= (b - a) / 3.0 ? best : nullptr;
}

const char* verdict(const AnalysisResult& r, const AnalysisResult& no_min, double a, double b, double& onset_late_ms) {
    onset_late_ms = 0.0;
    const auto [frac, voiced] = voiced_in(r, a, b);
    if (voiced < 3) return "LOST: tracker (unvoiced)";
    if (const Note* n = covering(r.notes, a, b)) {
        onset_late_ms = 1000.0 * (n->start_s - a);
        return n->end_s > b + 0.03 ? "note (merged with next)" : "note";
    }
    if (covering(no_min.notes, a, b) != nullptr) return "LOST: segmenter min length";
    return "LOST: segmenter (run/merge)";
}

void report_synthetic() {
    const Phrase p = make_phrase();
    std::printf("Synthetic phrase, 48 kHz, voice at 82-147 Hz; each syllable is followed 40 ms later by a 0.6 s note.\n\n");
    for (const Variant& var : variants()) {
        const AnalysisResult r = analyze(p.x.data(), p.x.size(), p.sr, var.settings);
        AnalysisSettings loose = var.settings;
        loose.notes.min_note_seconds = 0.0F;
        const AnalysisResult no_min = analyze(p.x.data(), p.x.size(), p.sr, loose);
        std::printf("== %s: %zu notes ==\n", var.name, r.notes.size());
        int lost = 0;
        for (const Syllable& s : p.syllables) {
            const double a = s.start - s.consonant_s;
            const double b = s.start + s.length;
            const auto [frac, voiced] = voiced_in(r, s.start, b);
            double late = 0.0;
            const char* v = verdict(r, no_min, s.start, b, late);
            if (v[0] == 'L') ++lost;
            std::printf("  %-34s voiced %3.0f%% (%2d frames)  %-28s", s.name, 100.0 * frac, voiced, v);
            if (v[0] == 'n') std::printf(" starts %+5.0f ms after the audible onset", 1000.0 * (late / 1000.0 + s.start - a));
            std::printf("\n");
        }
        for (const auto& [a, b] : p.breaths) {
            const Note* n = covering(r.notes, a, b);
            std::printf("  %-34s %s\n", "breath 300 ms", n != nullptr ? "BECOMES A NOTE" : "no note (good)");
        }
        // Audible stretches without a note (what would be drawn as unpitched blocks).
        const auto blocks = find_unpitched_regions(r.frames, r.hop_seconds, r.notes, detection_from(var.settings));
        std::printf("  -> %d syllables lost; %zu audible regions without a note:", lost, blocks.size());
        for (const auto& [a, b] : blocks) std::printf(" [%.3f-%.3f]", a, b);
        std::printf("\n\n");
    }
}

void report_file(const char* path, double sr) {
    std::ifstream in(path, std::ios::binary);
    std::vector<float> x;
    float v = 0.0F;
    while (in.read(reinterpret_cast<char*>(&v), sizeof v)) x.push_back(v);
    std::printf("%s: %.1f s at %.0f Hz\n\n", path, static_cast<double>(x.size()) / sr, sr);
    for (const Variant& var : variants()) {
        const AnalysisResult r = analyze(x.data(), x.size(), sr, var.settings);
        AnalysisSettings loose = var.settings;
        loose.notes.min_note_seconds = 0.0F;
        loose.notes.edge_extend_seconds = 0.0F;
        const AnalysisResult no_min = analyze(x.data(), x.size(), sr, loose);
        const auto blocks = find_unpitched_regions(r.frames, r.hop_seconds, r.notes, detection_from(var.settings));
        double block_s = 0.0;
        for (const auto& [a, b] : blocks) block_s += b - a;
        // Voiced runs (>= 3 frames) that end up with no note, and how many survive without the length limit.
        int runs = 0;
        int runs_lost = 0;
        int runs_lost_len = 0;
        for (std::size_t i = 0; i < r.frames.size();) {
            if (!r.frames[i].voiced) {
                ++i;
                continue;
            }
            std::size_t j = i;
            while (j < r.frames.size() && r.frames[j].voiced) ++j;
            if (j - i >= 3) {
                ++runs;
                const double a = r.frames[i].time_s;
                const double b = r.frames[j - 1].time_s;
                if (covering(r.notes, a, b) == nullptr) {
                    ++runs_lost;
                    if (covering(no_min.notes, a, b) != nullptr) ++runs_lost_len;
                }
            }
            i = j;
        }
        std::size_t voiced = 0;
        for (const PitchFrame& f : r.frames) voiced += f.voiced ? 1 : 0;
        std::printf("== %-26s notes %4zu  voiced %5.1f%%  voiced runs %4d, %3d without a note (%3d of them only by length)"
                    "  unpitched regions %4zu (%.1f s)\n",
                    var.name, r.notes.size(), 100.0 * static_cast<double>(voiced) / std::max<std::size_t>(1, r.frames.size()),
                    runs, runs_lost, runs_lost_len, blocks.size(), block_s);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 3) {
        report_file(argv[1], std::atof(argv[2]));
        return 0;
    }
    report_synthetic();
    return 0;
}

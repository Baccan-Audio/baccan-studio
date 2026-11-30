// Prints the quality and speed table of the Baccan Tune renderer on synthetic voices with a known
// pitch and known formants, and optionally writes before / after WAV files to listen to.
//
//   build/release/tests/baccan_tune_render_report [output-directory]
#include "render_metrics.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace baccan::tune;
using namespace baccan::tune::testing;

namespace {

constexpr double kSr = 48000.0;

void write_wav(const std::filesystem::path& file, const std::vector<float>& x) {
    std::ofstream out(file, std::ios::binary);
    const auto u32 = [&](std::uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    const auto u16 = [&](std::uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    const auto bytes = static_cast<std::uint32_t>(x.size() * 2);
    out.write("RIFF", 4);
    u32(36 + bytes);
    out.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(1);
    u32(static_cast<std::uint32_t>(kSr));
    u32(static_cast<std::uint32_t>(kSr) * 2);
    u16(2);
    u16(16);
    out.write("data", 4);
    u32(bytes);
    for (const float v : x) {
        const auto s = static_cast<std::int16_t>(std::lround(std::clamp(v, -1.0F, 1.0F) * 32767.0F));
        out.write(reinterpret_cast<const char*>(&s), 2);
    }
}

double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

double vib(double hz, double t) { return vibrato_hz(hz, t, 5.5, 35.0); }

} // namespace

int main(int argc, char** argv) {
    const std::filesystem::path dir = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path();
    if (!dir.empty()) {
        std::filesystem::create_directories(dir);
    }
    const auto save = [&](const char* name, const std::vector<float>& x) {
        if (!dir.empty()) {
            write_wav(dir / name, x);
        }
    };

    std::printf("== Pitch shift (voice with formants 700 / 1220 / 2600 Hz, vibrato 5.5 Hz +-35 c) ==\n");
    std::printf("%6s %6s | %8s %8s %8s | %7s | formants: %% off an ideal voice at the target pitch\n", "f0", "shift",
                "median c", "mean|c|", "max|c|", "level");
    for (const double f0 : {110.0, 220.0, 330.0}) {
        const auto env = note_env({{0.1, 1.9}});
        const Take take = make_take(voice(kSr, 2.0, [f0](double t) { return vib(f0, t); }, env), kSr);
        const PitchStat base = pitch_stat(*take.audio, kSr, [f0](double t) { return vib(f0, t); }, 0.25, 1.75);
        std::printf("%6.0f source | %+8.2f %8.2f %8.2f | (tracker floor on the unprocessed voice)\n", f0,
                    base.median_cents, base.mean_abs_cents, base.max_abs_cents);
        const Take steady = make_take(voice(kSr, 2.0, [f0](double) { return f0; }, env), kSr);
        for (const double shift : {-12.0, -7.0, -3.0, -1.0, 0.37, 1.0, 3.0, 7.0, 12.0}) {
            PitchEdit edit = steady.edit;
            for (EditNote& n : edit.notes) {
                n.offset_cents = static_cast<float>(shift * 100.0);
            }
            const double r = std::exp2(shift / 12.0);
            const PitchStat p = pitch_stat(render(steady, edit), kSr, [&](double) { return f0 * r; }, 0.25, 1.75);
            std::printf("%6.0f %+6.2f | %+8.2f %8.2f %8.2f | (steady voice)\n", f0, shift, p.median_cents,
                        p.mean_abs_cents, p.max_abs_cents);
        }
        for (const double shift : {-12.0, -7.0, -3.0, -1.0, 0.3, 1.0, 3.0, 7.0, 12.0}) {
            PitchEdit edit = take.edit;
            for (EditNote& n : edit.notes) {
                n.offset_cents = static_cast<float>(shift * 100.0);
            }
            const std::vector<float> out = render(take, edit);
            const double r = std::exp2(shift / 12.0);
            const PitchStat p =
                pitch_stat(out, kSr, [&](double t) { return vib(f0, t) * r; }, 0.25, 1.75);
            const double level = 20.0 * std::log10(rms(out, kSr, 0.3, 1.7) / rms(*take.audio, kSr, 0.3, 1.7));
            const auto oracle = voice(kSr, 2.0, [&](double t) { return vib(f0, t) * r; }, env);
            // An ideal voice at the target pitch, measured the same way, cancels the estimator's own bias.
            const auto want = formants(oracle, kSr, 0.3, 1.7);
            const std::vector<double> first_three(want.begin(),
                                                  want.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(3, want.size())));
            const double fe = formant_error_percent(formants(out, kSr, 0.3, 1.7), first_three);
            // What a plain resampler would do to the formants.
            std::vector<float> resampled;
            for (double pos = 0.0; pos + 1.0 < static_cast<double>(take.audio->size()); pos += r) {
                const auto i = static_cast<std::size_t>(pos);
                const auto frac = static_cast<float>(pos - static_cast<double>(i));
                resampled.push_back((*take.audio)[i] + frac * ((*take.audio)[i + 1] - (*take.audio)[i]));
            }
            const double re = formant_error_percent(formants(resampled, kSr, 0.3 / r, 1.7 / r), first_three);
            std::printf("%6.0f %+6.1f | %+8.2f %8.2f %8.2f | %+6.2f | rendered %5.1f   plain resampling %5.1f\n", f0,
                        shift, p.median_cents, p.mean_abs_cents, p.max_abs_cents, level, fe, re);
            if (f0 == 220.0 && (shift == 3.0 || shift == -3.0 || shift == 7.0)) {
                const std::string name = "shift_" + std::to_string(static_cast<int>(shift)) + "st_after.wav";
                save("shift_before.wav", *take.audio);
                save(name.c_str(), out);
            }
        }
    }

    std::printf("\n== Vibrato scale (f0 220 Hz, deviation from the note's centre, mean|c|) ==\n");
    {
        const Take take = make_take(voice(kSr, 2.0, [](double t) { return vib(220.0, t); }, note_env({{0.1, 1.9}})), kSr);
        const double centre = hz_of_midi(take.edit.notes.front().detected_midi);
        for (const float scale : {1.0F, 0.0F, 2.0F}) {
            PitchEdit edit = take.edit;
            for (EditNote& n : edit.notes) {
                n.vibrato_scale = scale;
                n.drift_scale = scale == 0.0F ? 0.0F : 1.0F;
            }
            const PitchStat p = pitch_stat(render(take, edit), kSr, [&](double) { return centre; }, 0.3, 1.7);
            std::printf("vibrato x%.0f: mean %.2f c, max %.2f c\n", static_cast<double>(scale), p.mean_abs_cents,
                        p.max_abs_cents);
        }
    }

    std::printf("\n== Formant shift alone (f0 130 Hz) ==\n");
    {
        const auto env = note_env({{0.1, 1.9}});
        const Take take = make_take(voice(kSr, 2.0, [](double t) { return vib(130.0, t); }, env), kSr);
        save("formant_before.wav", *take.audio);
        for (const double cents : {-500.0, -300.0, 300.0, 500.0}) {
            PitchEdit edit = take.edit;
            for (EditNote& n : edit.notes) {
                n.formant_cents = static_cast<float>(cents);
            }
            const std::vector<float> out = render(take, edit);
            const double g = std::exp2(cents / 1200.0);
            const std::vector<double> truth{700.0 * g, 1220.0 * g, 2600.0 * g};
            const double fe = formant_error_percent(formants(out, kSr, 0.3, 1.7), truth);
            const auto oracle = voice(kSr, 2.0, [](double t) { return vib(130.0, t); }, env,
                                      {{truth[0], 90.0 * g}, {truth[1], 110.0 * g}, {truth[2], 160.0 * g}});
            const auto measured = formants(out, kSr, 0.3, 1.7);
            const auto ideal = formants(oracle, kSr, 0.3, 1.7);
            std::printf("   measured");
            for (const double f : measured) std::printf(" %.0f", f);
            std::printf(" | oracle");
            for (const double f : ideal) std::printf(" %.0f", f);
            const std::vector<double> first_three(ideal.begin(),
                                                  ideal.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(3, ideal.size())));
            std::printf(" (%.1f %% apart)\n", formant_error_percent(measured, first_three));
            const PitchStat p = pitch_stat(out, kSr, [](double t) { return vib(130.0, t); }, 0.25, 1.75);
            const double level = 20.0 * std::log10(rms(out, kSr, 0.3, 1.7) / rms(*take.audio, kSr, 0.3, 1.7));
            std::printf("formant %+5.0f c: error to the nominal formants %5.1f %%   pitch mean|c| %5.2f   level %+5.2f dB\n",
                        cents, fe, p.mean_abs_cents, level);
            if (cents == 300.0) {
                save("formant_+3st_after.wav", out);
            }
        }
    }

    std::printf("\n== Legato phrase: three touching notes, the middle one +3 st ==\n");
    {
        const auto f0 = [](double t) {
            const double midi = t < 0.8 ? 57.0 : (t < 1.5 ? 60.0 : 59.0);
            return vib(hz_of_midi(midi), t);
        };
        const Take take = make_take(voice(kSr, 2.4, f0, note_env({{0.1, 2.3}})), kSr);
        std::printf("notes found: %zu\n", take.edit.notes.size());
        if (take.edit.notes.size() >= 3) {
            PitchEdit edit = take.edit;
            edit.notes[1].offset_cents = 300.0F;
            const auto plan = RenderPlan::make(take.recording, edit);
            const std::vector<float> out = render(take, edit);
            for (const RenderSegment& s : plan->segments()) {
                const double a = static_cast<double>(s.first) / kSr;
                const double b = static_cast<double>(s.end()) / kSr;
                std::printf("segment %.3f .. %.3f s; HF peak at edges %.5f / %.5f (source %.5f / %.5f)\n", a, b,
                            high_band_peak(out, kSr, a - 0.03, a + 0.03), high_band_peak(out, kSr, b - 0.03, b + 0.03),
                            high_band_peak(*take.audio, kSr, a - 0.03, a + 0.03),
                            high_band_peak(*take.audio, kSr, b - 0.03, b + 0.03));
                // Envelope dip across the seams (10 ms RMS against the source).
                for (const double edge : {a, b}) {
                    double worst = 0.0;
                    for (double t = edge - 0.04; t < edge + 0.04; t += 0.002) {
                        const double d = 20.0 * std::log10((rms(out, kSr, t, t + 0.012) + 1e-9) /
                                                           (rms(*take.audio, kSr, t, t + 0.012) + 1e-9));
                        worst = std::fabs(d) > std::fabs(worst) ? d : worst;
                    }
                    std::printf("   level change around %.3f s: worst %+.2f dB (12 ms windows)\n", edge, worst);
                }
            }
            const double mid_a = edit.notes[1].start_s + 0.08;
            const double mid_b = edit.notes[1].end_s - 0.08;
            const PitchStat p = pitch_stat(out, kSr, [&](double t) { return f0(t) * std::exp2(0.25); }, mid_a, mid_b);
            std::printf("shifted note: median %+.2f c, mean|c| %.2f, max %.2f\n", p.median_cents, p.mean_abs_cents,
                        p.max_abs_cents);
            save("legato_before.wav", *take.audio);
            save("legato_middle_+3st_after.wav", out);
        }
    }

    std::printf("\n== Timing: a note moved and stretched, a click in the gap ==\n");
    {
        const auto env = note_env({{0.1, 0.6}, {1.1, 1.7}});
        std::vector<float> x = voice(kSr, 2.4, [](double t) { return t < 0.9 ? 220.0 : 246.94; }, env);
        Noise noise(5);
        for (auto i = static_cast<std::size_t>(0.85 * kSr); i < static_cast<std::size_t>(0.853 * kSr); ++i) {
            x[i] += 0.5F * noise.next();
        }
        const Take take = make_take(std::move(x), kSr);
        std::printf("notes found: %zu\n", take.edit.notes.size());
        if (take.edit.notes.size() >= 2) {
            for (const double delta : {0.5, 0.25, -0.25}) {
                PitchEdit edit = take.edit;
                move_notes(edit, {edit.notes.back().id}, delta);
                const std::vector<float> out = render(take, edit);
                const EditNote& n = edit.notes.back();
                const double in_onset = onset_s(*take.audio, kSr, 1.0, 1.3, 0.02);
                const double out_onset = onset_s(out, kSr, in_onset + delta - 0.04, in_onset + delta + 0.2, 0.02);
                const auto map = time_map(edit);
                const double click_at = source_to_output(map, 0.8515);
                const double click_in = rms(*take.audio, kSr, 0.8, 0.9);
                const double click_out = rms(out, kSr, click_at - 0.05, click_at + 0.05);
                std::printf("move %+.2f s: onset error %+.2f ms; click width %.2f ms -> %.2f ms (energy %+.2f dB); "
                            "moved note pitch mean|c| %.2f\n",
                            delta, (out_onset - in_onset - delta) * 1000.0,
                            energy_width_ms(*take.audio, kSr, 0.8, 0.9), energy_width_ms(out, kSr, click_at - 0.05, click_at + 0.05),
                            20.0 * std::log10(click_out / click_in),
                            pitch_stat(out, kSr, [](double) { return 246.94; }, n.start_s + 0.1, n.end_s - 0.1)
                                .mean_abs_cents);
                if (delta == 0.5) {
                    save("timing_before.wav", *take.audio);
                    save("timing_note2_later_after.wav", out);
                }
            }
            PitchEdit edit = take.edit;
            set_note_end(edit, edit.notes.front().id, edit.notes.front().end_s + 0.3);
            const std::vector<float> out = render(take, edit);
            const PitchStat p = pitch_stat(out, kSr, [](double) { return 220.0; }, 0.2, edit.notes.front().end_s - 0.1);
            std::printf("first note stretched by 0.3 s: pitch mean|c| %.2f, max %.2f, level %+.2f dB\n",
                        p.mean_abs_cents, p.max_abs_cents,
                        20.0 * std::log10(rms(out, kSr, 0.2, edit.notes.front().end_s - 0.05) /
                                          rms(*take.audio, kSr, 0.2, 0.55)));
            save("stretch_note1_after.wav", out);
        }
    }

    if (!dir.empty()) { // a longer phrase with several edits at once, for listening
        struct Sung {
            double from;
            double to;
            double midi; // C major, some notes sung off pitch
        };
        static constexpr Sung kLine[] = {{0.3, 0.9, 60.35}, {0.9, 1.5, 61.62},  {1.5, 2.4, 63.80},
                                         {2.8, 3.4, 65.30}, {3.4, 4.0, 64.60},  {4.0, 5.4, 62.25},
                                         {5.9, 6.5, 60.00}, {6.5, 7.6, 67.40}};
        const auto f0 = [](double t) {
            double midi = 60.0;
            for (const Sung& n : kLine) {
                if (t >= n.from - 0.2) {
                    midi = t < n.from ? midi + (n.midi - midi) * std::clamp((t - n.from + 0.03) / 0.03, 0.0, 1.0) : n.midi;
                }
            }
            return vib(hz_of_midi(midi - 5.0), t);
        };
        const Take take = make_take(
            voice(kSr, 8.0, f0, note_env({{0.3, 2.4}, {2.8, 5.4}, {5.9, 7.6}}, 0.03)), kSr);
        save("phrase_0_original.wav", *take.audio);
        PitchEdit edit = take.edit;
        edit.scale = {7, ScaleType::Major}; // G major: the line a fourth below C major
        correct_notes(edit, {}, 1.0F, 0.5F);
        save("phrase_1_corrected.wav", render(take, edit));
        if (edit.notes.size() >= 6) {
            edit.notes[2].offset_cents += 300.0F;
            edit.notes[5].vibrato_scale = 0.0F;
            edit.notes.back().formant_cents = 300.0F;
            edit.notes[0].gain_db = -6.0F;
            (void)move_notes(edit, {edit.notes[6 < edit.notes.size() ? 6 : 5].id}, -0.2);
            (void)set_note_end(edit, edit.notes.back().id, edit.notes.back().end_s + 0.3);
        }
        save("phrase_2_edited.wav", render(take, edit));
        PitchEdit up = take.edit;
        for (EditNote& n : up.notes) {
            n.offset_cents = 700.0F;
        }
        save("phrase_3_up_7st.wav", render(take, up));
        for (EditNote& n : up.notes) {
            n.offset_cents = -700.0F;
        }
        save("phrase_4_down_7st.wav", render(take, up));
        std::printf("\nPhrase examples written (%zu notes found)\n", take.edit.notes.size());
    }

    std::printf("\n== Speed ==\n");
    for (const double seconds : {10.0, 180.0}) {
        // A melody with breaths: 0.6 s notes, a 0.15 s gap after every fourth.
        std::vector<std::pair<double, double>> spans;
        for (double t = 0.2; t + 0.6 < seconds;) {
            for (int i = 0; i < 4 && t + 0.6 < seconds; ++i, t += 0.55) {
                spans.emplace_back(t, t + 0.55);
            }
            t += 0.2;
        }
        const auto f0 = [](double t) {
            static constexpr int kSteps[] = {0, 2, 4, 5, 7, 5, 4, 2};
            const auto i = static_cast<std::size_t>(t / 0.55) % 8;
            return vib(hz_of_midi(55.0 + kSteps[i]), t);
        };
        auto t0 = std::chrono::steady_clock::now();
        const Take take = make_take(voice(kSr, seconds, f0, note_env(spans)), kSr);
        std::printf("%5.0f s clip, %zu notes (analysis %.0f ms)\n", seconds, take.edit.notes.size(), ms_since(t0));
        PitchEdit all = take.edit;
        for (EditNote& n : all.notes) {
            n.offset_cents = 200.0F;
        }
        for (int pass = 0; pass < 2; ++pass) { // the first pass also finds the pitch marks
            t0 = std::chrono::steady_clock::now();
            const auto plan = RenderPlan::make(take.recording, all);
            const double plan_ms = ms_since(t0);
            std::size_t frames = 0;
            for (const RenderSegment& s : plan->segments()) {
                frames += s.count;
            }
            std::vector<float> l;
            std::vector<float> r;
            t0 = std::chrono::steady_clock::now();
            plan->render_all(l, r);
            const double render_ms = ms_since(t0);
            std::printf("  every note +2 st (%s): plan %.1f ms, render %.1f ms for %.1f s in %zu segments "
                        "(%.0f x real time)\n",
                        pass == 0 ? "first" : "again", plan_ms, render_ms, static_cast<double>(frames) / kSr,
                        plan->segments().size(), static_cast<double>(frames) / kSr / (render_ms / 1000.0));
        }
        PitchEdit one = take.edit;
        one.notes[one.notes.size() / 2].offset_cents = 100.0F;
        double worst_plan = 0.0;
        double worst_render = 0.0;
        for (int step = 0; step < 50; ++step) {
            one.notes[one.notes.size() / 2].offset_cents = 100.0F + static_cast<float>(step * 4);
            t0 = std::chrono::steady_clock::now();
            const auto plan = RenderPlan::make(take.recording, one);
            worst_plan = std::max(worst_plan, ms_since(t0));
            t0 = std::chrono::steady_clock::now();
            for (std::size_t s = 0; s < plan->segments().size(); ++s) {
                std::vector<float> l(plan->segments()[s].count);
                std::vector<float> r(l.size());
                plan->render(s, 0, l.size(), l.data(), r.data());
            }
            worst_render = std::max(worst_render, ms_since(t0));
        }
        std::printf("  dragging one note, 50 steps: worst plan %.2f ms, worst render %.2f ms\n", worst_plan,
                    worst_render);
    }
    return 0;
}

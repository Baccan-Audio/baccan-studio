// Baccan Voice: how much sibilance and plosive energy the two cleaners remove, how little they change
// everything else, the "Listen" outputs, the other stages, and the real-time contract. The material
// is synthetic (voice_signals.hpp), so every number has a known truth.
#include "audio/devices/device.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "baccan_fx/voice.hpp"
#include "voice_signals.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace voice_test;
using baccan::fx::BaccanVoice;
using Catch::Approx;
using V = BaccanVoice;

namespace {

std::unique_ptr<V> voice() { return std::make_unique<V>(); }

/// Only the named stages on.
std::unique_ptr<V> only(bool high_pass, bool deplosive, bool deess, bool tone = false) {
    auto v = voice();
    v->set_param_normalized(V::HighPassOn, high_pass);
    v->set_param_normalized(V::DeplosiveOn, deplosive);
    v->set_param_normalized(V::DeEssOn, deess);
    v->set_param_normalized(V::ToneOn, tone);
    return v;
}

/// The part of a span away from its edges.
Span inner(Span s, double rate, double margin = 0.03) {
    const auto m = static_cast<std::size_t>(margin * rate);
    return {s.begin + m, s.end - m};
}

struct Speech {
    double rate;
    std::vector<float> in;
    std::vector<float> clean; ///< the same without the pops: what a perfect de-plosive would give
    Span vowel_a, s, vowel_u, sh, vowel_i, pop, vowel_after_pop, quiet_s, pop_on_vowel, tail;

    explicit Speech(double r) : rate(r) {
        Take take(rate);
        take.silence(0.3);
        vowel_a = take.add(vowel(rate, 0.5, 120.0, -18.0));
        take.silence(0.1);
        s = take.add(sibilant(rate, 0.15, 5000, 9000, -22.0));
        vowel_u = take.add(vowel(rate, 0.5, 130.0, -18.0, 300, 870, 2240));
        take.silence(0.15);
        sh = take.add(sibilant(rate, 0.15, 2800, 6500, -22.0, 17));
        vowel_i = take.add(vowel(rate, 0.5, 100.0, -18.0, 270, 2290, 3010));
        take.silence(0.25);
        pop = take.add(plosive(rate, -6.0));
        vowel_after_pop = take.add(vowel(rate, 0.5, 110.0, -18.0));
        take.silence(0.3);
        quiet_s = take.add(sibilant(rate, 0.15, 5000, 9000, -40.0, 3));
        take.silence(0.3);
        std::vector<float> pa = vowel(rate, 0.5, 115.0, -18.0);
        const std::vector<float> unpopped = pa;
        const std::vector<float> burst = plosive(rate, -6.0, 0.08, 11);
        for (std::size_t i = 0; i < burst.size(); ++i) {
            pa[i] += burst[i];
        }
        const Span both = take.add(pa);
        pop_on_vowel = {both.begin, both.begin + burst.size()};
        tail = {both.begin + static_cast<std::size_t>(0.35 * rate), both.begin + static_cast<std::size_t>(0.47 * rate)};
        take.silence(0.3);
        in = take.samples;
        clean = in;
        std::copy(unpopped.begin(), unpopped.end(), clean.begin() + static_cast<std::ptrdiff_t>(both.begin));
        std::fill(clean.begin() + static_cast<std::ptrdiff_t>(pop.begin),
                  clean.begin() + static_cast<std::ptrdiff_t>(pop.end), 0.0F);
    }
};

double peak_db(const std::vector<float>& x, Span s) {
    double peak = 0.0;
    for (std::size_t i = s.begin; i < s.end; ++i) {
        peak = std::max(peak, std::fabs(static_cast<double>(x[i])));
    }
    return 20.0 * std::log10(peak + 1e-12);
}

double energy(const std::vector<float>& x, Span s) {
    double sum = 0.0;
    for (std::size_t i = s.begin; i < s.end; ++i) {
        sum += static_cast<double>(x[i]) * x[i];
    }
    return sum;
}

} // namespace

TEST_CASE("Baccan Voice describes its parameters and presets", "[voice]") {
    auto dev = baccan::audio::create_builtin_device("baccan.voice");
    REQUIRE(dev != nullptr);
    CHECK(std::string(dev->name()) == "Baccan Voice");
    CHECK(dev->kind() == baccan::audio::DeviceKind::AudioEffect);
    CHECK(dev->has_imgui_editor());
    REQUIRE(dev->param_count() == V::ParamCount);
    std::set<std::string> names;
    for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
        const auto info = dev->param_info(i);
        CHECK(info.id == i);
        CHECK(names.insert(info.name).second); // names are how MCP and the CLI address parameters
        CHECK(std::string(info.group).size() > 0U);
        char text[48] = {};
        dev->format_param(i, info.default_normalized, text, sizeof(text));
        CHECK(std::string(text).size() > 0U);
    }
    const auto shown = [&](std::uint32_t id, float n) {
        char text[48] = {};
        dev->format_param(id, n, text, sizeof(text));
        return std::string(text);
    };
    const auto at_default = [&](std::uint32_t id) { return shown(id, dev->param_info(id).default_normalized); };
    CHECK(at_default(V::HighPassFreq) == "80 Hz");
    CHECK(at_default(V::DeplosiveFreq) == "140 Hz");
    CHECK(at_default(V::DeplosiveRange) == "24.0 dB");
    CHECK(at_default(V::GateThreshold) == "-50.0 dB");
    CHECK(at_default(V::CompRatio) == "3.0:1");
    CHECK(at_default(V::DeEssFreq) == "6.00 kHz");
    CHECK(at_default(V::DeEssThreshold) == "-12.0 dB");
    CHECK(at_default(V::DeEssRange) == "12.0 dB");
    CHECK(at_default(V::Mud) == "+0.0 dB");
    CHECK(shown(V::DeEssMode, 0.5F) == "Bell");
    CHECK(shown(V::Listen, 1.0F) == "Plosives");

    REQUIRE(dev->preset_count() >= 8U);
    // The first preset is the default state.
    REQUIRE(dev->load_preset(0));
    for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
        INFO(dev->param_info(i).name);
        CHECK(dev->get_param_normalized(i) == Approx(dev->param_info(i).default_normalized).margin(1e-4));
    }
    bool spoken = false;
    bool sung = false;
    for (std::uint32_t p = 0; p < dev->preset_count(); ++p) {
        const std::string name = dev->preset_name(p);
        spoken = spoken || name.starts_with("Spoken");
        sung = sung || name.starts_with("Sung");
        dev->set_param_normalized(V::Listen, 1.0F);
        REQUIRE(dev->load_preset(p));
        CHECK(dev->get_param_normalized(V::Listen) == 0.0F);
    }
    CHECK(spoken);
    CHECK(sung);
    CHECK_FALSE(dev->load_preset(dev->preset_count()));
}

TEST_CASE("De-esser removes sibilance and leaves vowels alone", "[voice][deess]") {
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        const Speech t(rate);
        const auto out = run(*only(false, false, true), t.in, rate);
        const double s_cut = band_change_db(t.in, out, t.s, rate, 4000, 10000);
        const double quiet_cut = band_change_db(t.in, out, t.quiet_s, rate, 4000, 10000);
        const double sh_cut = band_change_db(t.in, out, t.sh, rate, 4000, 10000);
        std::printf("[de-esser %.0f Hz] S %.2f dB, S at -40 dBFS %.2f dB, SH (default 6 kHz) %.2f dB, "
                    "vowel before %.1f dB, vowels after %.1f / %.1f dB residual\n",
                    rate, s_cut, quiet_cut, sh_cut, residual_db(t.in, out, inner(t.vowel_a, rate)),
                    residual_db(t.in, out, inner(t.vowel_u, rate)), residual_db(t.in, out, inner(t.vowel_i, rate)));
        CHECK(s_cut < -8.0);
        CHECK(sh_cut < -6.0);
        // Independent of the recording level.
        CHECK(quiet_cut == Approx(s_cut).margin(1.0));
        // Vowels: bit exact when nothing preceded them, otherwise only the release of the de-esser.
        for (std::size_t i = t.vowel_a.begin; i < t.vowel_a.end; ++i) {
            REQUIRE(out[i] == t.in[i]);
        }
        for (const Span v : {t.vowel_u, t.vowel_i, t.vowel_after_pop}) {
            CHECK(residual_db(t.in, out, inner(v, rate)) < -35.0);
            CHECK(std::fabs(rms_db(out, inner(v, rate)) - rms_db(t.in, inner(v, rate))) < 0.05);
        }
    }
}

TEST_CASE("De-esser: SH needs a lower frequency; bell and wideband modes work", "[voice][deess]") {
    const double rate = 48000.0;
    const Speech t(rate);
    auto sh_voice = only(false, false, true);
    sh_voice->set_param_normalized(V::DeEssFreq, V::norm_deess_hz(3800.0F));
    const auto sh_out = run(*sh_voice, t.in, rate);
    const double sh_cut = band_change_db(t.in, sh_out, t.sh, rate, 2800, 6500);
    std::printf("[de-esser] SH with 3.8 kHz: %.2f dB\n", sh_cut);
    CHECK(sh_cut < -8.0);
    CHECK(residual_db(t.in, sh_out, inner(t.vowel_i, rate)) < -30.0);

    // A voiced "z": the hiss goes down, the voice below it stays.
    std::vector<float> z = vowel(rate, 0.6, 120.0, -20.0);
    const std::vector<float> hiss = sibilant(rate, 0.2, 5000, 9000, -22.0, 21);
    const auto at = static_cast<std::size_t>(0.2 * rate);
    for (std::size_t i = 0; i < hiss.size(); ++i) {
        z[at + i] += hiss[i];
    }
    const Span during = inner({at, at + hiss.size()}, rate, 0.02);
    for (const float mode : {0.0F, 0.5F, 1.0F}) {
        auto v = only(false, false, true);
        v->set_param_normalized(V::DeEssMode, mode);
        const auto out = run(*v, z, rate);
        const double high = band_change_db(z, out, during, rate, 5000, 9000);
        const double low = band_change_db(z, out, during, rate, 50, 2000);
        std::printf("[de-esser] voiced z, mode %.1f: 5-9 kHz %.2f dB, below 2 kHz %+.3f dB\n", mode, high, low);
        CHECK(high < -6.0);
        if (mode < 1.0F) {
            CHECK(std::fabs(low) < 0.2); // shelf and bell are selective
        } else {
            CHECK(low == Approx(high).margin(0.5)); // wideband turns everything down
        }
    }
}

TEST_CASE("De-esser is dynamic: a bright vowel below the threshold passes", "[voice][deess]") {
    const double rate = 48000.0;
    // A vowel with steady breath noise 20 dB below it, in the sibilance band.
    std::vector<float> bright = vowel(rate, 1.0, 140.0, -18.0);
    const std::vector<float> breath = sibilant(rate, 1.0, 5000, 9000, -38.0, 41);
    for (std::size_t i = 0; i < bright.size(); ++i) {
        bright[i] += breath[i];
    }
    const auto out = run(*only(false, false, true), bright, rate);
    const Span all = inner({0, bright.size()}, rate, 0.05);
    const double high = band_change_db(bright, out, all, rate, 5000, 9000);
    std::printf("[de-esser] bright vowel (breath 20 dB down): 5-9 kHz %+.3f dB\n", high);
    CHECK(std::fabs(high) < 0.5); // a static EQ cut would remove several dB here
    // The range limits the reduction.
    const Speech t(rate);
    auto gentle = only(false, false, true);
    gentle->set_param_normalized(V::DeEssRange, 4.0F / 24.0F);
    const auto soft = run(*gentle, t.in, rate);
    const double cut = band_change_db(t.in, soft, t.s, rate, 4000, 10000);
    CHECK(cut > -4.1);
    CHECK(cut < -2.5);
}

TEST_CASE("De-plosive removes pops and leaves the voice alone", "[voice][deplosive]") {
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        const Speech t(rate);
        const auto out = run(*only(false, true, false), t.in, rate);
        const double alone = band_change_db(t.in, out, t.pop, rate, 20, 120);
        const double mixed = band_change_db(t.in, out, t.pop_on_vowel, rate, 20, 120);
        const double alone_peak = peak_db(out, t.pop) - peak_db(t.in, t.pop);
        const double mixed_peak = peak_db(out, t.pop_on_vowel) - peak_db(t.in, t.pop_on_vowel);
        // What the pop leaves above 400 Hz must not grow in absolute terms.
        const double splatter = db(band_energy(out, t.pop, rate, 400, rate / 2) /
                                   (band_energy(t.in, t.pop, rate, 20, rate / 2) + 1e-30));
        std::printf("[de-plosive %.0f Hz] lone pop 20-120 Hz %.2f dB (peak %.2f dB), pop on a vowel %.2f dB "
                    "(peak %.2f dB), vowel above 400 Hz %+.3f dB, energy above 400 Hz after/pop total %.1f dB\n",
                    rate, alone, alone_peak, mixed, mixed_peak,
                    band_change_db(t.in, out, t.pop_on_vowel, rate, 400, 20000), splatter);
        CHECK(alone < -18.0);
        CHECK(alone_peak < -10.0);
        CHECK(mixed < -11.0);
        CHECK(mixed_peak < -4.0);
        CHECK(std::fabs(band_change_db(t.in, out, t.pop_on_vowel, rate, 400, 20000)) < 0.3);
        CHECK(splatter < -35.0);
        // Sibilants and the vowels before any pop: bit exact.
        for (const Span v : {t.vowel_a, t.s, t.vowel_u, t.sh, t.vowel_i}) {
            for (std::size_t i = v.begin; i < v.end; ++i) {
                REQUIRE(out[i] == t.in[i]);
            }
        }
        // The vowel after a pop comes back.
        CHECK(residual_db(t.in, out, t.tail) < -35.0);
        // Compared with the take recorded without pops, the error shrinks.
        const double before = energy(t.in, t.pop_on_vowel) - energy(t.clean, t.pop_on_vowel);
        const double after = energy(out, t.pop_on_vowel) - energy(t.clean, t.pop_on_vowel);
        CHECK(std::fabs(after) < 0.35 * std::fabs(before));
    }
}

TEST_CASE("De-plosive is dynamic: held low voices and tones do not trigger it", "[voice][deplosive]") {
    const double rate = 48000.0;
    for (const double f0 : {70.0, 85.0, 100.0, 130.0}) {
        Take take(rate);
        take.silence(0.3);
        (void)take.add(vowel(rate, 1.0, f0, -14.0, 300, 870, 2240));
        const auto out = run(*only(false, true, false), take.samples, rate);
        INFO("fundamental " << f0);
        CHECK(out == take.samples);
    }
    // A pure 100 Hz tone held for a second: a static high-pass would remove it.
    std::vector<float> sine(static_cast<std::size_t>(rate * 2.0));
    for (std::size_t i = 0; i < sine.size(); ++i) {
        const double ramp = std::min(1.0, static_cast<double>(i) / (0.05 * rate));
        sine[i] = static_cast<float>(0.3 * ramp * std::sin(2.0 * kPi * 100.0 * static_cast<double>(i) / rate));
    }
    const auto out = run(*only(false, true, false), sine, rate);
    const Span held{static_cast<std::size_t>(rate), static_cast<std::size_t>(1.9 * rate)};
    CHECK(residual_db(sine, out, held) < -80.0);
    // Switching the sensitivity to zero and the range to zero both disarm it.
    const Speech t(rate);
    auto off = only(false, true, false);
    off->set_param_normalized(V::DeplosiveRange, 0.0F);
    CHECK(run(*off, t.in, rate) == t.in);
}

TEST_CASE("Listen plays exactly what a cleaner removes", "[voice][listen]") {
    const double rate = 48000.0;
    const Speech t(rate);
    for (const bool plosives : {false, true}) {
        const auto normal = run(*only(false, plosives, !plosives), t.in, rate);
        auto listening = only(false, plosives, !plosives);
        listening->set_param_normalized(V::Listen, plosives ? 1.0F : 0.5F);
        listening->set_param_normalized(V::OutputGain, 0.9F); // does not apply to Listen
        const auto removed = run(*listening, t.in, rate);
        double worst = 0.0;
        for (std::size_t i = 0; i < t.in.size(); ++i) {
            worst = std::max(worst, std::fabs(static_cast<double>(removed[i]) - (t.in[i] - normal[i])));
        }
        CHECK(worst < 1e-6);
        // Silent on a vowel, audible on what it targets.
        for (std::size_t i = t.vowel_a.begin; i < t.vowel_a.end; ++i) {
            REQUIRE(removed[i] == 0.0F);
        }
        const Span target = plosives ? t.pop : t.s;
        CHECK(rms_db(removed, target) > rms_db(t.in, target) - 6.0);
    }
}

TEST_CASE("With every stage off Baccan Voice is a bit-exact delay of its latency", "[voice]") {
    for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0}) {
        auto v = only(false, false, false);
        v->activate(rate, 256);
        CHECK(v->latency_samples() == static_cast<std::uint32_t>(std::lround(0.005 * rate)));
        const Speech t(rate);
        CHECK(run(*v, t.in, rate) == t.in); // run() removes exactly latency_samples()
        std::vector<float> l(2048, 0.0F);
        l[10] = 1.0F;
        std::vector<float> r = l;
        v->activate(rate, 2048);
        baccan::audio::ProcessContext ctx{};
        ctx.nframes = 2048;
        ctx.sample_rate = rate;
        ctx.in_l = l.data();
        ctx.in_r = r.data();
        ctx.out_l = l.data();
        ctx.out_r = r.data();
        v->process(ctx);
        CHECK(l[10 + v->latency_samples()] == 1.0F);
        CHECK(l[10] == 0.0F);
    }
}

TEST_CASE("Baccan Voice sounds the same at every block size", "[voice]") {
    const double rate = 48000.0;
    const Speech t(rate);
    const auto make = [](std::uint32_t preset) {
        auto v = voice();
        REQUIRE(v->load_preset(preset));
        return v;
    };
    for (const std::uint32_t preset : {0U, 2U, 4U, 5U}) {
        const auto reference = run(*make(preset), t.in, rate, 256);
        for (const std::size_t block : {32U, 113U, 1024U}) {
            const auto other = run(*make(preset), t.in, rate, block);
            double worst = 0.0;
            for (std::size_t i = 0; i < reference.size(); ++i) {
                worst = std::max(worst, std::fabs(static_cast<double>(other[i]) - reference[i]));
            }
            INFO("preset " << preset << ", block " << block << ": largest difference " << worst);
            // Not bit exact: decayed states are cleared at the end of a block (no flush-to-zero).
            CHECK(worst < 1e-9);
        }
    }
}

TEST_CASE("Gate, compressor and tone do what their numbers say", "[voice]") {
    const double rate = 48000.0;
    // Gate: room noise at -68 dBFS goes down by the range, the voice does not move.
    Take take(rate);
    std::vector<float> noise = sibilant(rate, 1.0, 200, 8000, -68.0, 77);
    const Span quiet = take.add(noise);
    const Span loud = take.add(vowel(rate, 0.6, 140.0, -18.0));
    (void)take.add(noise);
    auto gated = only(false, false, false);
    gated->set_param_normalized(V::GateOn, 1.0F);
    gated->set_param_normalized(V::GateThreshold, V::norm_lin(-50.0F, -80.0F, -20.0F));
    gated->set_param_normalized(V::GateRange, V::norm_lin(24.0F, 0.0F, 60.0F));
    const auto out = run(*gated, take.samples, rate);
    const double floor_cut = rms_db(out, inner(quiet, rate, 0.3)) - rms_db(take.samples, inner(quiet, rate, 0.3));
    const double voice_change = rms_db(out, inner(loud, rate)) - rms_db(take.samples, inner(loud, rate));
    std::printf("[gate] noise floor %.2f dB, voice %+.3f dB\n", floor_cut, voice_change);
    CHECK(floor_cut == Approx(-24.0).margin(1.0));
    CHECK(std::fabs(voice_change) < 0.1);

    // Compressor: -6 dBFS sine, threshold -20, 4:1 -> (14 dB over) * 3/4 = 10.5 dB of reduction.
    std::vector<float> sine(48000);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = 0.501187F * static_cast<float>(std::sin(2.0 * kPi * 1000.0 * static_cast<double>(i) / rate));
    }
    auto squeezed = only(false, false, false);
    squeezed->set_param_normalized(V::CompOn, 1.0F);
    squeezed->set_param_normalized(V::CompThreshold, V::norm_lin(-20.0F, -48.0F, 0.0F));
    squeezed->set_param_normalized(V::CompRatio, std::sqrt(3.0F / 11.0F));
    squeezed->set_param_normalized(V::CompMakeup, V::norm_lin(3.0F, 0.0F, 18.0F));
    const auto comp = run(*squeezed, sine, rate);
    const Span steady{24000, 47000};
    const double change = rms_db(comp, steady) - rms_db(sine, steady);
    std::printf("[comp] -6 dBFS sine, -20 dB / 4:1 / +3 dB: %+.2f dB\n", change);
    CHECK(change == Approx(-10.5 + 3.0).margin(0.7));
    CHECK(squeezed->meter_frame(0).comp_db == Approx(10.5).margin(0.8));
}

TEST_CASE("The voice response curve matches what the filters do", "[voice]") {
    const double rate = 48000.0;
    auto make = [] {
        auto v = only(true, false, false, true);
        v->set_param_normalized(V::HighPassFreq, V::norm_high_pass_hz(110.0F));
        v->set_param_normalized(V::Mud, V::norm_lin(-6.0F, -15.0F, 15.0F));
        v->set_param_normalized(V::Presence, V::norm_lin(5.0F, -12.0F, 12.0F));
        v->set_param_normalized(V::Air, V::norm_lin(4.0F, -12.0F, 12.0F));
        return v;
    };
    for (const double hz : {50.0, 80.0, 110.0, 200.0, 300.0, 700.0, 2000.0, 4000.0, 8000.0, 11000.0, 16000.0}) {
        std::vector<float> sine(static_cast<std::size_t>(rate));
        for (std::size_t i = 0; i < sine.size(); ++i) {
            sine[i] = 0.25F * static_cast<float>(std::sin(2.0 * kPi * hz * static_cast<double>(i) / rate));
        }
        auto v = make();
        const auto out = run(*v, sine, rate);
        const Span steady{24000, 48000 - 480};
        const double measured = rms_db(out, steady) - rms_db(sine, steady);
        INFO(hz << " Hz");
        CHECK(measured == Approx(v->response_db(hz, rate, 0.0F, 0.0F)).margin(0.1));
    }
}

TEST_CASE("Baccan Voice publishes gain reduction for its meters", "[voice]") {
    const double rate = 48000.0;
    Take take(rate);
    take.silence(0.2);
    (void)take.add(sibilant(rate, 0.2, 5000, 9000, -20.0));
    auto v = voice();
    (void)run(*v, take.samples, rate);
    REQUIRE(v->meter_chunks() >= 70U);
    float deess = 0.0F;
    float plosive_reduction = 0.0F;
    for (std::uint32_t age = 0; age < v->meter_chunks(); ++age) {
        deess = std::max(deess, v->meter_frame(age).deess_db);
        plosive_reduction = std::max(plosive_reduction, v->meter_frame(age).deplosive_db);
    }
    CHECK(deess == Approx(12.0F).margin(0.5F));
    CHECK(plosive_reduction == 0.0F);
    CHECK(v->meter_frame(100000).deess_db == 0.0F);
}

TEST_CASE("Baccan Voice is real-time safe and survives bad input", "[voice][rt]") {
    auto v = voice();
    v->activate(48000.0, 512);
    std::vector<float> l(512);
    std::vector<float> r(512);
    Noise noise(7);
    baccan::audio::ProcessContext ctx{};
    ctx.nframes = 512;
    ctx.sample_rate = 48000.0;
    ctx.in_l = l.data();
    ctx.in_r = r.data();
    ctx.out_l = l.data();
    ctx.out_r = r.data();
    baccan::audio::reset_rt_alloc_violations();
    {
        const baccan::audio::ScopedRtAudioGuard guard;
        for (std::uint32_t p = 0; p < v->preset_count(); ++p) {
            v->load_preset(p);
            for (int stage = 0; stage < 3; ++stage) {
                v->set_param_normalized(V::Listen, 0.5F * static_cast<float>(stage));
                v->set_param_normalized(V::DeEssMode, 0.5F * static_cast<float>(stage));
                for (std::size_t i = 0; i < l.size(); ++i) {
                    l[i] = r[i] = static_cast<float>(0.3 * noise.next());
                }
                v->process(ctx);
            }
        }
        v->reset();
    }
    CHECK(baccan::audio::rt_alloc_violations() == 0U);
    // Non-finite samples do not poison the filters.
    v->load_preset(0);
    l.assign(512, std::numeric_limits<float>::quiet_NaN());
    r.assign(512, std::numeric_limits<float>::infinity());
    ctx.in_l = ctx.out_l = l.data();
    ctx.in_r = ctx.out_r = r.data();
    v->process(ctx);
    for (int block = 0; block < 8; ++block) {
        for (std::size_t i = 0; i < l.size(); ++i) {
            l[i] = r[i] = static_cast<float>(0.2 * std::sin(0.05 * static_cast<double>(i)));
        }
        v->process(ctx);
    }
    for (std::size_t i = 0; i < l.size(); ++i) {
        REQUIRE(std::isfinite(l[i]));
        REQUIRE(std::fabs(l[i]) < 1.0F);
    }
}

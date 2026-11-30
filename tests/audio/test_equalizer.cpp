// Baccan Equalizer: the original parameters sound exactly as before (compared sample by sample with
// the original code), the parametric bands measure what the response curve shows, switching bands is
// click free, and the audio path is real-time safe.
#include "audio/devices/device.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "baccan_fx/equalizer.hpp"
#include "voice_signals.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <set>
#include <string>
#include <vector>

using namespace voice_test;
using baccan::fx::BaccanEq3;
using Catch::Approx;
using E = BaccanEq3;
using Shape = BaccanEq3::BandShape;

namespace {

/// The equalizer as it was before the parametric bands (the audio path of baccan-fx 0.1.5), kept
/// here verbatim as the reference for old projects.
class OriginalEq3 {
public:
    std::array<float, 7> p{0.0F, 0.5F, 0.5F, 0.5F, 0.5F, 0.0F, 0.5F};

    void process(const float* in_l, const float* in_r, float* out_l, float* out_r, std::size_t n, double rate) {
        const auto sr = static_cast<float>(rate);
        const float hp_norm   = p[0];
        const float hp_hz     = 20.0F + 380.0F * (hp_norm * hp_norm);
        const float low_db    = (p[1] * 30.0F) - 15.0F;
        const float mid_hz    = 200.0F * std::pow(25.0F, p[2]);
        const float mid_db    = (p[3] * 30.0F) - 15.0F;
        const float high_db   = (p[4] * 30.0F) - 15.0F;
        const float drive     = p[5];
        const float out_db    = (p[6] * 24.0F) - 12.0F;

        const float low_gain  = std::pow(10.0F, low_db * 0.05F);
        const float mid_gain  = std::pow(10.0F, mid_db * 0.05F);
        const float high_gain = std::pow(10.0F, high_db * 0.05F);
        const float out_gain  = std::pow(10.0F, out_db * 0.05F);

        constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;
        const float hp_c  = 1.0F - std::exp(-kTwoPi * hp_hz / sr);
        const float low_c = 1.0F - std::exp(-kTwoPi * 160.0F / sr);
        const float mid_c = 1.0F - std::exp(-kTwoPi * std::min(mid_hz * 1.8F, sr * 0.45F) / sr);

        for (std::size_t i = 0; i < n; ++i) {
            const float xi_l = in_l[i];
            const float xi_r = in_r[i];

            hp_l_ += hp_c * (xi_l - hp_l_);
            hp_r_ += hp_c * (xi_r - hp_r_);
            const float x_l = (hp_norm > 0.01F) ? (xi_l - hp_l_) : xi_l;
            const float x_r = (hp_norm > 0.01F) ? (xi_r - hp_r_) : xi_r;

            low_l_ += low_c * (x_l - low_l_);
            low_r_ += low_c * (x_r - low_r_);
            mid_l_ += mid_c * (x_l - mid_l_);
            mid_r_ += mid_c * (x_r - mid_r_);

            const float band_low_l  = low_l_;
            const float band_mid_l  = mid_l_ - low_l_;
            const float band_high_l = x_l - mid_l_;

            const float band_low_r  = low_r_;
            const float band_mid_r  = mid_r_ - low_r_;
            const float band_high_r = x_r - mid_r_;

            float y_l = (band_low_l * low_gain) + (band_mid_l * mid_gain) + (band_high_l * high_gain);
            float y_r = (band_low_r * low_gain) + (band_mid_r * mid_gain) + (band_high_r * high_gain);

            if (drive > 0.001F) {
                const float dg = 1.0F + drive * 2.0F;
                y_l = (y_l * dg) / (1.0F + drive * std::abs(y_l * dg));
                y_r = (y_r * dg) / (1.0F + drive * std::abs(y_r * dg));
            }

            out_l[i] = y_l * out_gain;
            out_r[i] = y_r * out_gain;
        }
    }

private:
    float hp_l_ = 0, hp_r_ = 0, low_l_ = 0, low_r_ = 0, mid_l_ = 0, mid_r_ = 0;
};

std::vector<float> white(std::size_t n, std::uint32_t seed, float amplitude = 0.4F) {
    Noise noise(seed);
    std::vector<float> x(n);
    for (float& v : x) {
        v = amplitude * static_cast<float>(noise.next());
    }
    return x;
}

void set_band(E& eq, std::uint32_t band, Shape shape, float hz, float gain_db, float q) {
    eq.set_param_normalized(E::band_param(band, E::BandType), E::norm_band_shape(shape));
    eq.set_param_normalized(E::band_param(band, E::BandFreq), E::norm_band_hz(hz));
    eq.set_param_normalized(E::band_param(band, E::BandGain), E::norm_band_gain_db(gain_db));
    eq.set_param_normalized(E::band_param(band, E::BandQ), E::norm_band_q(q));
    eq.set_param_normalized(E::band_param(band, E::BandOn), 1.0F);
}

/// Steady-state gain in dB of a sine through the equalizer.
double measure(E& eq, double hz, double rate) {
    std::vector<float> sine(static_cast<std::size_t>(rate * 1.5));
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = 0.1F * static_cast<float>(std::sin(2.0 * kPi * hz * static_cast<double>(i) / rate));
    }
    const auto out = run(eq, sine, rate);
    const Span steady{static_cast<std::size_t>(rate * 0.5), sine.size()};
    return rms_db(out, steady) - rms_db(sine, steady);
}

} // namespace

TEST_CASE("Baccan Equalizer keeps the original parameters and presets", "[eq]") {
    auto dev = baccan::audio::create_builtin_device("baccan.eq3");
    REQUIRE(dev != nullptr);
    CHECK(std::string(dev->id()) == "baccan.eq3");
    CHECK(std::string(dev->name()) == "Baccan Equalizer");
    CHECK(dev->has_imgui_editor());
    CHECK(dev->latency_samples() == 0U);
    REQUIRE(dev->param_count() == 37U);
    const std::array<const char*, 7> old_names{"High-Pass", "Low Gain", "Mid Freq", "Mid Gain",
                                               "High Gain", "Drive",    "Output Gain"};
    const std::array<float, 7> old_defaults{0.0F, 0.5F, 0.5F, 0.5F, 0.5F, 0.0F, 0.5F};
    std::set<std::string> names;
    for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
        const auto info = dev->param_info(i);
        CHECK(info.id == i);
        CHECK(names.insert(info.name).second);
        if (i < 7U) {
            CHECK(std::string(info.name) == old_names[i]);
            CHECK(info.default_normalized == old_defaults[i]);
        }
    }
    const auto shown = [&](std::uint32_t id) {
        char text[48] = {};
        dev->format_param(id, dev->param_info(id).default_normalized, text, sizeof(text));
        return std::string(text);
    };
    const std::array<const char*, 6> hz{"40.0 Hz", "140 Hz", "350 Hz", "2.50 kHz", "6.00 kHz", "16.00 kHz"};
    const std::array<const char*, 6> shapes{"Low Cut", "Low Shelf", "Bell", "Bell", "High Shelf", "High Cut"};
    for (std::uint32_t b = 0; b < E::kBands; ++b) {
        CHECK(dev->param_info(E::band_param(b, E::BandOn)).default_normalized == 0.0F);
        CHECK(shown(E::band_param(b, E::BandFreq)) == hz[b]);
        CHECK(shown(E::band_param(b, E::BandType)) == shapes[b]);
        CHECK(shown(E::band_param(b, E::BandGain)) == "+0.0 dB");
        CHECK(shown(E::band_param(b, E::BandQ)) == "0.71");
    }

    // The four original presets: same names, same values for the old parameters, no new band.
    const std::array<const char*, 4> preset_names{"Flat Reference", "Warm Bass & Air", "Synth Lead Presence",
                                                  "Lo-Fi Telephone Filter"};
    const std::array<std::array<float, 7>, 4> preset_values{{
        {0.0F, 0.50F, 0.50F, 0.50F, 0.50F, 0.0F, 0.50F},
        {0.10F, 0.65F, 0.45F, 0.46F, 0.64F, 0.20F, 0.50F},
        {0.35F, 0.42F, 0.65F, 0.68F, 0.60F, 0.25F, 0.50F},
        {0.85F, 0.10F, 0.52F, 0.78F, 0.15F, 0.45F, 0.55F},
    }};
    REQUIRE(dev->preset_count() >= 8U);
    for (std::uint32_t p = 0; p < dev->preset_count(); ++p) {
        dev->set_param_normalized(E::band_param(5, E::BandOn), 1.0F);
        REQUIRE(dev->load_preset(p));
        if (p < 4U) {
            CHECK(std::string(dev->preset_name(p)) == preset_names[p]);
            for (std::uint32_t i = 0; i < 7U; ++i) {
                CHECK(dev->get_param_normalized(i) == preset_values[p][i]);
            }
            for (std::uint32_t b = 0; b < E::kBands; ++b) {
                CHECK(dev->get_param_normalized(E::band_param(b, E::BandOn)) == 0.0F);
            }
        } else {
            CHECK(dev->get_param_normalized(E::band_param(5, E::BandOn)) == 0.0F);
        }
    }
}

TEST_CASE("Old settings sound exactly as with the original equalizer", "[eq]") {
    std::vector<std::array<float, 7>> settings{
        {0.0F, 0.50F, 0.50F, 0.50F, 0.50F, 0.0F, 0.50F},   // defaults
        {0.10F, 0.65F, 0.45F, 0.46F, 0.64F, 0.20F, 0.50F}, // the factory presets
        {0.35F, 0.42F, 0.65F, 0.68F, 0.60F, 0.25F, 0.50F},
        {0.85F, 0.10F, 0.52F, 0.78F, 0.15F, 0.45F, 0.55F},
        {0.04F, 0.56F, 0.50F, 0.48F, 0.58F, 0.10F, 0.50F}, // the master of the demo song
    };
    Noise noise(1234);
    for (int k = 0; k < 20; ++k) {
        std::array<float, 7> random{};
        for (float& v : random) {
            v = static_cast<float>(0.5 + 0.5 * noise.next());
        }
        settings.push_back(random);
    }
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const auto& values : settings) {
            OriginalEq3 original;
            original.p = values;
            E eq;
            for (std::uint32_t i = 0; i < 7U; ++i) {
                eq.set_param_normalized(i, values[i]); // what loading an old project does
            }
            eq.activate(rate, 256);
            const auto in_l = white(8192, 5);
            const auto in_r = white(8192, 6);
            std::vector<float> a_l(in_l.size()), a_r(in_l.size()), b_l = in_l, b_r = in_r;
            for (std::size_t pos = 0; pos < in_l.size(); pos += 256) {
                original.process(in_l.data() + pos, in_r.data() + pos, a_l.data() + pos, a_r.data() + pos, 256, rate);
                baccan::audio::ProcessContext ctx{};
                ctx.nframes = 256;
                ctx.sample_rate = rate;
                ctx.in_l = ctx.out_l = b_l.data() + pos;
                ctx.in_r = ctx.out_r = b_r.data() + pos;
                eq.process(ctx);
            }
            REQUIRE(a_l == b_l); // bit exact
            REQUIRE(a_r == b_r);
        }
    }
}

TEST_CASE("A parametric band at 0 dB changes nothing", "[eq]") {
    const auto in = white(16384, 11);
    E plain;
    const auto reference = run(plain, in, 48000.0);
    E eq;
    set_band(eq, 1, Shape::LowShelf, 200.0F, 0.0F, 0.7F);
    set_band(eq, 2, Shape::Bell, 1000.0F, 0.0F, 2.0F);
    set_band(eq, 4, Shape::HighShelf, 7000.0F, 0.0F, 0.7F);
    CHECK(run(eq, in, 48000.0) == reference);
}

TEST_CASE("Parametric bands measure what the curve shows", "[eq]") {
    struct Case {
        const char* name;
        Shape shape;
        float hz, gain, q;
    };
    const std::vector<Case> cases{
        {"bell +12 dB", Shape::Bell, 1000.0F, 12.0F, 1.4F},
        {"bell -18 dB narrow", Shape::Bell, 3200.0F, -18.0F, 6.0F},
        {"low shelf +9 dB", Shape::LowShelf, 150.0F, 9.0F, 0.7071F},
        {"high shelf -12 dB", Shape::HighShelf, 6000.0F, -12.0F, 0.7071F},
        {"low cut 12", Shape::LowCut, 200.0F, 0.0F, 0.7071F},
        {"low cut 24", Shape::LowCutSteep, 80.0F, 0.0F, 0.7071F},
        {"high cut 12", Shape::HighCut, 5000.0F, 0.0F, 1.5F},
        {"high cut 24", Shape::HighCutSteep, 8000.0F, 0.0F, 0.7071F},
        {"notch", Shape::Notch, 1000.0F, 0.0F, 2.0F},
    };
    const std::array<double, 13> probes{30, 50, 80, 150, 300, 600, 1000, 2000, 3200, 5000, 8000, 12000, 18000};
    for (const double rate : {44100.0, 96000.0}) {
        double worst = 0.0;
        for (const Case& c : cases) {
            E eq;
            set_band(eq, 2, c.shape, c.hz, c.gain, c.q);
            for (const double hz : probes) {
                const double expected = E::response_db(eq.settings(), hz, rate);
                if (expected < -50.0) {
                    CHECK(measure(eq, hz, rate) < -45.0);
                    continue;
                }
                const double measured = measure(eq, hz, rate);
                INFO(c.name << " at " << hz << " Hz, " << rate << ": curve " << expected << ", measured " << measured);
                CHECK(measured == Approx(expected).margin(0.1));
                worst = std::max(worst, std::fabs(measured - expected));
            }
        }
        std::printf("[eq %.0f Hz] largest difference between curve and measurement: %.3f dB\n", rate, worst);
    }
}

TEST_CASE("Band shapes have the expected levels", "[eq]") {
    const double rate = 48000.0;
    const auto level = [&](Shape shape, float hz, float gain, float q, double probe) {
        E eq;
        set_band(eq, 0, shape, hz, gain, q);
        return measure(eq, probe, rate);
    };
    CHECK(level(Shape::Bell, 1000.0F, 12.0F, 1.0F, 1000.0) == Approx(12.0).margin(0.1));
    CHECK(level(Shape::Bell, 1000.0F, -12.0F, 1.0F, 1000.0) == Approx(-12.0).margin(0.1));
    CHECK(level(Shape::LowShelf, 200.0F, 6.0F, 0.7071F, 30.0) == Approx(6.0).margin(0.2));
    CHECK(level(Shape::HighShelf, 4000.0F, 6.0F, 0.7071F, 18000.0) == Approx(6.0).margin(0.2));
    CHECK(level(Shape::LowCut, 100.0F, 0.0F, 0.7071F, 100.0) == Approx(-3.0).margin(0.1));
    CHECK(level(Shape::LowCut, 400.0F, 0.0F, 0.7071F, 100.0) == Approx(-24.1).margin(0.5));      // 12 dB/oct
    CHECK(level(Shape::LowCutSteep, 400.0F, 0.0F, 0.7071F, 100.0) == Approx(-48.2).margin(0.8)); // 24 dB/oct
    CHECK(level(Shape::HighCutSteep, 1000.0F, 0.0F, 0.7071F, 1000.0) == Approx(-3.0).margin(0.1));
    CHECK(level(Shape::Notch, 1000.0F, 0.0F, 4.0F, 1000.0) < -40.0);
    CHECK(level(Shape::Notch, 1000.0F, 0.0F, 4.0F, 100.0) == Approx(0.0).margin(0.1));
}

TEST_CASE("The curve covers the original section and the bands together", "[eq]") {
    const double rate = 48000.0;
    E eq;
    REQUIRE(eq.load_preset(1)); // Warm Bass & Air
    eq.set_param_normalized(E::Drive, 0.0F);
    set_band(eq, 0, Shape::LowCutSteep, 60.0F, 0.0F, 0.7071F);
    set_band(eq, 3, Shape::Bell, 2500.0F, -6.0F, 1.2F);
    for (const double hz : {40.0, 90.0, 160.0, 500.0, 1000.0, 2500.0, 6000.0, 15000.0}) {
        INFO(hz);
        CHECK(measure(eq, hz, rate) == Approx(E::response_db(eq.settings(), hz, rate) +
                                              static_cast<double>(eq.settings().output_db))
                                           .margin(0.1));
    }
}

TEST_CASE("Switching and reshaping bands does not click", "[eq]") {
    const double rate = 48000.0;
    std::vector<float> sine(static_cast<std::size_t>(rate));
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = 0.5F * static_cast<float>(std::sin(2.0 * kPi * 220.0 * static_cast<double>(i) / rate));
    }
    E eq;
    set_band(eq, 0, Shape::HighCut, 1500.0F, 0.0F, 0.7071F);
    eq.set_param_normalized(E::band_param(0, E::BandOn), 0.0F);
    eq.activate(rate, 128);
    std::vector<float> l = sine;
    std::vector<float> r = sine;
    for (std::size_t pos = 0; pos < l.size(); pos += 128) {
        const std::size_t block = pos / 128;
        if (block == 50) {
            eq.set_param_normalized(E::band_param(0, E::BandOn), 1.0F);
        }
        if (block == 120) { // to a low cut that removes the tone
            eq.set_param_normalized(E::band_param(0, E::BandType), E::norm_band_shape(Shape::LowCutSteep));
        }
        if (block == 190) { // sweep it
            eq.set_param_normalized(E::band_param(0, E::BandFreq), E::norm_band_hz(40.0F));
        }
        if (block == 260) {
            eq.set_param_normalized(E::band_param(0, E::BandOn), 0.0F);
        }
        baccan::audio::ProcessContext ctx{};
        ctx.nframes = static_cast<std::uint32_t>(std::min<std::size_t>(128, l.size() - pos));
        ctx.sample_rate = rate;
        ctx.in_l = ctx.out_l = l.data() + pos;
        ctx.in_r = ctx.out_r = r.data() + pos;
        eq.process(ctx);
    }
    // The steepest step of the 220 Hz sine is 0.0144; a click would be far larger.
    float worst = 0.0F;
    for (std::size_t i = 1; i < l.size(); ++i) {
        worst = std::max(worst, std::fabs(l[i] - l[i - 1]));
    }
    std::printf("[eq] largest sample step while switching bands: %.4f (the sine itself: 0.0144)\n", worst);
    CHECK(worst < 0.022F);
    CHECK(std::fabs(l.back() - sine.back()) < 1e-5F); // off again: the original signal
}

TEST_CASE("Baccan Equalizer sounds the same at every block size", "[eq]") {
    const auto in = white(20000, 21);
    for (std::uint32_t preset = 4; preset < 8; ++preset) {
        E a;
        REQUIRE(a.load_preset(preset));
        const auto reference = run(a, in, 48000.0, 256);
        for (const std::size_t block : {32U, 113U, 1024U}) {
            E b;
            REQUIRE(b.load_preset(preset));
            INFO("preset " << preset << ", block " << block);
            CHECK(run(b, in, 48000.0, block) == reference);
        }
    }
}

TEST_CASE("Baccan Equalizer is real-time safe with all bands and changes", "[eq][rt]") {
    E eq;
    eq.activate(48000.0, 256);
    std::vector<float> l = white(256, 31);
    std::vector<float> r = white(256, 32);
    baccan::audio::ProcessContext ctx{};
    ctx.nframes = 256;
    ctx.sample_rate = 48000.0;
    ctx.in_l = ctx.out_l = l.data();
    ctx.in_r = ctx.out_r = r.data();
    baccan::audio::reset_rt_alloc_violations();
    {
        const baccan::audio::ScopedRtAudioGuard guard;
        for (std::uint32_t round = 0; round < 40U; ++round) {
            eq.load_preset(round % eq.preset_count());
            for (std::uint32_t b = 0; b < E::kBands; ++b) {
                set_band(eq, b, static_cast<Shape>((round + b) % E::kShapes), 100.0F * static_cast<float>(b + 1),
                         6.0F, 1.0F);
            }
            eq.process(ctx);
            eq.process(ctx);
        }
        eq.reset();
        eq.process(ctx);
    }
    CHECK(baccan::audio::rt_alloc_violations() == 0U);
    for (const float v : l) {
        REQUIRE(std::isfinite(v));
    }
}

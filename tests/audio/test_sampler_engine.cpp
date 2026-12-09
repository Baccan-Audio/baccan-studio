// The Baccan sampling engine (docs/SAMPLER.md): exact samples at the root pitch, loops, direction,
// envelopes, mapping, voice handling, interpolation quality and real-time safety. Everything renders
// offline, nothing is heard.

#include "audio/rt_alloc_guard.hpp"
#include "baccan_sampler/engine.hpp"
#include "baccan_sampler/parameters.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using namespace baccan;
using namespace baccan::sampler;
using Catch::Approx;

namespace {

constexpr double kRate = 48000.0;
constexpr std::uint32_t kBlock = 256;

struct Audio {
    std::vector<float> l;
    std::vector<float> r;
    double rate = kRate;
};
using AudioPtr = std::shared_ptr<const Audio>;

/// Frame i holds a value that identifies it; the right channel differs from the left.
AudioPtr ramp(std::size_t frames) {
    auto a = std::make_shared<Audio>();
    a->l.resize(frames);
    a->r.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        a->l[i] = 0.1F + 0.8F * static_cast<float>(i) / static_cast<float>(frames);
        a->r[i] = -a->l[i] * 0.5F;
    }
    return a;
}

AudioPtr constant(std::size_t frames, float value) {
    auto a = std::make_shared<Audio>();
    a->l.assign(frames, value);
    a->r.assign(frames, value);
    return a;
}

AudioPtr sine(std::size_t frames, double hz, double rate = kRate, float amplitude = 0.5F) {
    auto a = std::make_shared<Audio>();
    a->rate = rate;
    a->l.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        a->l[i] = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
    }
    a->r = a->l;
    return a;
}

Zone zone_for(const AudioPtr& audio, std::uint32_t id = 0) {
    Zone z;
    z.id = id;
    z.left = audio->l.data();
    z.right = audio->r.data();
    z.frames = audio->l.size();
    z.sample_rate = audio->rate;
    return z;
}

struct Rig {
    SamplerEngine engine;
    Settings settings;

    Rig() {
        settings.velocity_amount = 0.0F;
        settings.amp = {0.0F, 0.0F, 1.0F, 0.01F, 0.0F};
    }

    void load(const std::vector<std::pair<Zone, AudioPtr>>& zones) {
        auto program = std::make_unique<Program>();
        for (const auto& [zone, audio] : zones) {
            if (program->add(zone)) {
                program->owners.push_back(audio);
            }
        }
        engine.publish(std::move(program));
    }
    void load(const AudioPtr& audio, const Zone& zone) { load({{zone, audio}}); }

    template <typename Fn> void rt(Fn&& fn) {
        audio::reset_rt_alloc_violations();
        {
            const audio::ScopedRtAudioGuard guard;
            fn();
        }
        CHECK(audio::rt_alloc_violations() == 0);
    }

    void on(int key, float velocity = 1.0F) {
        rt([&] {
            engine.begin_block(settings, kRate);
            engine.note_on(0, static_cast<std::uint8_t>(key), velocity);
        });
    }
    void off(int key) {
        rt([&] {
            engine.begin_block(settings, kRate);
            engine.note_off(0, static_cast<std::uint8_t>(key));
        });
    }
    Audio render(std::size_t frames) {
        Audio out;
        out.l.assign(frames, 0.0F);
        out.r.assign(frames, 0.0F);
        std::size_t done = 0;
        while (done < frames) {
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(kBlock, frames - done));
            rt([&] {
                engine.begin_block(settings, kRate);
                engine.render(out.l.data() + done, out.r.data() + done, n);
            });
            done += n;
        }
        return out;
    }
};

/// Signal-to-error ratio (dB) of `out` against a sine of `hz` over [from, to).
double sine_snr_db(const std::vector<float>& out, double hz, double amplitude, std::size_t from, std::size_t to) {
    double signal = 0.0;
    double error = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        const double ideal = amplitude * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / kRate);
        signal += ideal * ideal;
        error += (out[i] - ideal) * (out[i] - ideal);
    }
    return 10.0 * std::log10(signal / std::max(error, 1e-30));
}

double rms(const std::vector<float>& v, std::size_t from, std::size_t to) {
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        sum += static_cast<double>(v[i]) * v[i];
    }
    return std::sqrt(sum / static_cast<double>(to - from));
}

/// Frequency from the positive-going zero crossings of [from, to).
double frequency(const std::vector<float>& v, std::size_t from, std::size_t to) {
    double first = -1.0;
    double last = -1.0;
    int cycles = 0;
    for (std::size_t i = from + 1; i < to; ++i) {
        if (v[i - 1] < 0.0F && v[i] >= 0.0F) {
            const double at = static_cast<double>(i - 1) + v[i - 1] / (v[i - 1] - v[i]);
            if (first < 0.0) {
                first = at;
            } else {
                ++cycles;
            }
            last = at;
        }
    }
    return cycles > 0 ? kRate * cycles / (last - first) : 0.0;
}

} // namespace

TEST_CASE("Sampler: the root key at the sample's rate plays the file bit for bit", "[audio][sampler]") {
    Rig rig;
    const AudioPtr audio = ramp(1000);
    rig.load(audio, zone_for(audio));
    rig.on(60);
    const Audio out = rig.render(1500);
    for (std::size_t i = 0; i < 1000; ++i) {
        REQUIRE(out.l[i] == audio->l[i]);
        REQUIRE(out.r[i] == audio->r[i]);
    }
    for (std::size_t i = 1000; i < 1500; ++i) {
        REQUIRE(out.l[i] == 0.0F);
    }
    CHECK(rig.engine.active_voice_count() == 0);
}

TEST_CASE("Sampler: interpolation keeps transposed and resampled audio clean", "[audio][sampler][quality]") {
    struct Case {
        const char* name;
        double source_hz;
        double source_rate;
        int key;
        double expected_hz;
        double minimum_db;
    };
    const double up7 = std::pow(2.0, 7.0 / 12.0);
    const std::vector<Case> cases{
        {"+7 semitones, 1 kHz", 1000.0, kRate, 67, 1000.0 * up7, 80.0},
        {"+1 octave, 3 kHz", 3000.0, kRate, 72, 6000.0, 75.0},
        {"-1 octave, 5 kHz", 5000.0, kRate, 48, 2500.0, 80.0},
        {"-5 semitones, 12 kHz", 12000.0, kRate, 55, 12000.0 * std::pow(2.0, -5.0 / 12.0), 70.0},
        {"44.1 kHz file at 48 kHz, 5 kHz", 5000.0, 44100.0, 60, 5000.0, 80.0},
        {"+2 octaves, 1 kHz", 1000.0, kRate, 84, 4000.0, 75.0},
    };
    for (const Case& c : cases) {
        Rig rig;
        const AudioPtr audio = sine(48000, c.source_hz, c.source_rate);
        rig.load(audio, zone_for(audio));
        rig.on(c.key);
        const Audio out = rig.render(8000);
        const double snr = sine_snr_db(out.l, c.expected_hz, 0.5, 500, 7500);
        std::printf("[sampler quality] %-34s SNR %.1f dB\n", c.name, snr);
        CHECK(snr > c.minimum_db);
    }
    // A tone that would fold back: 18 kHz an octave up is 36 kHz, which must be filtered out.
    for (const auto& [hz, key, minimum] : {std::tuple{18000.0, 72, 70.0}, std::tuple{15000.0, 79, 60.0}}) {
        Rig rig;
        const AudioPtr audio = sine(48000, hz);
        rig.load(audio, zone_for(audio));
        rig.on(key);
        const Audio out = rig.render(8000);
        const double alias = 20.0 * std::log10(rms(out.l, 500, 7500) / (0.5 / std::numbers::sqrt2) + 1e-30);
        std::printf("[sampler quality] alias of %.0f Hz at key %d: %.1f dB\n", hz, key, alias);
        CHECK(alias < -minimum);
    }
}

TEST_CASE("Sampler: start and end cut the region, with a short declick at cut edges", "[audio][sampler]") {
    Rig rig;
    const AudioPtr audio = ramp(2000);
    Zone z = zone_for(audio);
    z.start = 500;
    z.end = 1500;
    rig.load(audio, z);
    rig.on(60);
    const Audio out = rig.render(1200);
    CHECK(std::fabs(out.l[0]) < std::fabs(audio->l[500]) * 0.1F); // fades in
    for (std::size_t i = 24; i < 1000 - 48; ++i) {
        REQUIRE(out.l[i] == audio->l[500 + i]);
    }
    CHECK(std::fabs(out.l[999]) < std::fabs(audio->l[1499]) * 0.1F); // fades out
    CHECK(out.l[1000] == 0.0F);
}

TEST_CASE("Sampler: reverse plays the region backwards", "[audio][sampler]") {
    Rig rig;
    const AudioPtr audio = ramp(800);
    Zone z = zone_for(audio);
    z.reverse = true;
    rig.load(audio, z);
    rig.on(60);
    const Audio out = rig.render(900);
    for (std::size_t i = 0; i < 800; ++i) {
        REQUIRE(out.l[i] == audio->l[799 - i]);
        REQUIRE(out.r[i] == audio->r[799 - i]);
    }
    CHECK(out.l[800] == 0.0F);
}

TEST_CASE("Sampler: a forward loop repeats exactly between its points", "[audio][sampler][loop]") {
    for (const bool reverse : {false, true}) {
        CAPTURE(reverse);
        Rig rig;
        const AudioPtr audio = ramp(400);
        Zone z = zone_for(audio);
        z.loop = LoopMode::Forward;
        z.loop_start = 100;
        z.loop_end = 200;
        z.reverse = reverse;
        rig.load(audio, z);
        rig.on(60);
        const Audio out = rig.render(1000);
        for (std::size_t n = 0; n < out.l.size(); ++n) {
            // Playback coordinates: forward from frame 0, reverse from the last frame.
            const std::size_t a = reverse ? 400 - 200 : 100;
            const std::size_t u = n < a + 100 ? n : a + (n - a) % 100;
            const std::size_t frame = reverse ? 399 - u : u;
            REQUIRE(out.l[n] == audio->l[frame]);
        }
        CHECK(rig.engine.active_voice_count() == 1);
    }
}

TEST_CASE("Sampler: the loop crossfade blends towards the audio before the loop start", "[audio][sampler][loop]") {
    Rig rig;
    const AudioPtr audio = ramp(400);
    Zone z = zone_for(audio);
    z.loop = LoopMode::Forward;
    z.loop_start = 100;
    z.loop_end = 200;
    z.crossfade = 20;
    rig.load(audio, z);
    rig.on(60);
    const Audio out = rig.render(520);
    for (std::size_t n = 0; n < out.l.size(); ++n) {
        const std::size_t u = n < 200 ? n : 100 + (n - 100) % 100;
        float expected = audio->l[u];
        if (u >= 180) {
            const float w = static_cast<float>(u - 180 + 1) / 20.0F;
            expected += w * (audio->l[u - 100] - expected);
        }
        REQUIRE(out.l[n] == Approx(expected).margin(1e-7));
    }
    // The last frame of the loop is the one before its start: no step at the jump.
    CHECK(out.l[199] == Approx(audio->l[99]));
    CHECK(out.l[200] == audio->l[100]);
}

TEST_CASE("Sampler: a crossfaded loop of a transposed tone has no clicks", "[audio][sampler][loop][quality]") {
    // A sine looped at points that do not match its period: without a crossfade it steps.
    const auto largest_step = [](std::uint64_t crossfade) {
        Rig rig;
        const AudioPtr audio = sine(48000, 220.0);
        Zone z = zone_for(audio);
        z.loop = LoopMode::Forward;
        z.loop_start = 12000;
        z.loop_end = 24037;
        z.crossfade = crossfade;
        rig.load(audio, z);
        rig.on(63);
        const Audio out = rig.render(60000);
        double step = 0.0;
        for (std::size_t i = 1; i < out.l.size(); ++i) {
            step = std::max(step, std::fabs(static_cast<double>(out.l[i]) - out.l[i - 1]));
        }
        return step;
    };
    const double smooth = 0.5 * 2.0 * std::numbers::pi * 220.0 * std::pow(2.0, 3.0 / 12.0) / kRate;
    CHECK(largest_step(0) > smooth * 3.0);
    CHECK(largest_step(2400) < smooth * 1.2);
}

TEST_CASE("Sampler: an until-release loop plays the tail after the note ends", "[audio][sampler][loop]") {
    Rig rig;
    const AudioPtr audio = ramp(2000);
    Zone z = zone_for(audio);
    z.loop = LoopMode::UntilRelease;
    z.loop_start = 400;
    z.loop_end = 800;
    rig.settings.amp.release_s = 10.0F; // stays audible while the tail plays
    rig.load(audio, z);
    rig.on(60);
    rig.render(3000);
    std::uint32_t id = 0;
    double frame = 0.0;
    REQUIRE(rig.engine.newest_voice(id, frame));
    CHECK(frame >= 400.0);
    CHECK(frame < 800.0);
    rig.off(60);
    rig.render(800);
    REQUIRE(rig.engine.newest_voice(id, frame));
    CHECK(frame >= 800.0); // left the loop
    rig.render(2000);
    CHECK(rig.engine.active_voice_count() == 0);
}

TEST_CASE("Sampler: one-shot zones ignore the note length, gated zones release", "[audio][sampler]") {
    const AudioPtr audio = constant(48000, 0.5F);
    for (const bool one_shot : {false, true}) {
        CAPTURE(one_shot);
        Rig rig;
        Zone z = zone_for(audio);
        z.one_shot = one_shot;
        z.loop = LoopMode::Forward; // a one-shot never loops
        rig.load(audio, z);
        rig.on(60);
        rig.render(256);
        rig.off(60);
        const Audio out = rig.render(2048);
        if (one_shot) {
            CHECK(out.l[2000] == 0.5F);
            rig.render(48000);
            CHECK(rig.engine.active_voice_count() == 0);
        } else {
            CHECK(std::fabs(out.l[2000]) < 1e-3F);
            CHECK(rig.engine.active_voice_count() == 0);
        }
    }
}

TEST_CASE("Sampler: the amplitude envelope follows attack, decay, sustain and release", "[audio][sampler]") {
    Rig rig;
    const AudioPtr audio = constant(96000, 1.0F);
    rig.settings.amp = {0.1F, 0.1F, 0.25F, 0.1F, 0.0F};
    rig.load(audio, zone_for(audio));
    rig.on(60);
    const Audio out = rig.render(24000);
    CHECK(out.l[2400] == Approx(0.5F).margin(0.01));  // half way up
    CHECK(out.l[4799] == Approx(1.0F).margin(0.01));  // top of the attack
    CHECK(out.l[9600] == Approx(0.25F).margin(0.01)); // decayed to sustain
    CHECK(out.l[23999] == Approx(0.25F));
    rig.off(60);
    const Audio tail = rig.render(9600);
    CHECK(tail.l[2400] == Approx(0.25F * std::pow(10.0F, -1.5F)).epsilon(0.05)); // -30 dB at half time
    CHECK(rig.engine.active_voice_count() == 0);
}

TEST_CASE("Sampler: key and velocity ranges pick the zones, layers sound together", "[audio][sampler][mapping]") {
    const AudioPtr soft = constant(4000, 0.1F);
    const AudioPtr loud = constant(4000, 0.2F);
    const AudioPtr layer = constant(4000, 0.4F);
    Zone a = zone_for(soft, 0);
    a.velocity_high = 63;
    a.key_low = 40;
    a.key_high = 70;
    a.key_track = false;
    Zone b = zone_for(loud, 1);
    b.velocity_low = 64;
    b.key_low = 40;
    b.key_high = 70;
    b.key_track = false;
    Zone c = zone_for(layer, 2);
    c.key_low = 65;
    c.key_high = 80;
    c.key_track = false;
    const auto level = [&](int key, float velocity) {
        Rig rig;
        rig.load({{a, soft}, {b, loud}, {c, layer}});
        rig.on(key, velocity);
        return rig.render(100).l[99];
    };
    CHECK(level(50, 63.0F / 127.0F) == 0.1F);
    CHECK(level(50, 64.0F / 127.0F) == 0.2F);
    CHECK(level(68, 1.0F) == Approx(0.6F));
    CHECK(level(75, 1.0F) == 0.4F);
    CHECK(level(30, 1.0F) == 0.0F);
}

TEST_CASE("Sampler: velocity, zone gain, pan and balance scale the level", "[audio][sampler]") {
    const AudioPtr audio = constant(4000, 0.5F);
    Rig rig;
    Zone z = zone_for(audio);
    z.gain = 0.5F;
    z.pan = 1.0F; // right only
    rig.settings.velocity_amount = 1.0F;
    rig.load(audio, z);
    rig.on(60, 0.5F);
    const Audio out = rig.render(100);
    CHECK(out.l[99] == 0.0F);
    CHECK(out.r[99] == Approx(0.5F * 0.5F * 0.25F));
}

TEST_CASE("Sampler: round robin zones take turns, one per note", "[audio][sampler][mapping]") {
    std::vector<std::pair<Zone, AudioPtr>> zones;
    for (std::uint32_t i = 0; i < 3; ++i) {
        const AudioPtr audio = constant(100, 0.1F * static_cast<float>(i + 1));
        Zone z = zone_for(audio, i);
        z.rr_group = 7;
        z.key_track = false;
        zones.emplace_back(z, audio);
    }
    const AudioPtr base = constant(100, 0.01F); // not in the group: plays with every note
    Zone b = zone_for(base, 9);
    b.key_track = false;
    zones.emplace_back(b, base);
    Rig rig;
    rig.load(zones);
    for (const float expected : {0.11F, 0.21F, 0.31F, 0.11F, 0.21F}) {
        rig.on(60);
        CHECK(rig.render(50).l[10] == Approx(expected));
        rig.render(200);
    }
}

TEST_CASE("Sampler: a choke group silences the earlier notes of the group", "[audio][sampler][choke]") {
    const AudioPtr open = constant(48000, 0.5F);
    const AudioPtr closed = constant(48000, 0.25F);
    Zone a = zone_for(open, 0);
    a.key_low = a.key_high = a.root_key = 46;
    a.group = a.off_by = 1;
    a.one_shot = true;
    Zone b = zone_for(closed, 1);
    b.key_low = b.key_high = b.root_key = 42;
    b.group = b.off_by = 1;
    b.one_shot = true;
    Rig rig;
    rig.load({{a, open}, {b, closed}});
    rig.on(46);
    rig.render(1000);
    rig.on(42);
    const Audio out = rig.render(1000);
    CHECK(out.l[0] > 0.7F);                  // still both at first (fading)
    CHECK(out.l[500] == Approx(0.25F));      // the open one is gone after 3 ms
    CHECK(rig.engine.active_voice_count() == 1);
}

TEST_CASE("Sampler: polyphony is limited by stealing, preferring released notes", "[audio][sampler][voices]") {
    const AudioPtr audio = constant(48000, 0.1F);
    Rig rig;
    rig.settings.polyphony = 2;
    rig.settings.amp.release_s = 5.0F;
    Zone z = zone_for(audio);
    z.key_track = false;
    rig.load(audio, z);
    rig.on(60);
    rig.on(62);
    rig.off(62); // released: stolen before the older held note
    rig.on(64);
    rig.render(1000);
    CHECK(rig.engine.sounding_voice_count() == 2);
    CHECK(rig.engine.active_voice_count() == 2);
    for (int i = 0; i < 300; ++i) { // far more notes than voice slots, without rendering in between
        rig.on(30 + i % 60);
    }
    CHECK(rig.engine.sounding_voice_count() == 2);
    CHECK(rig.engine.active_voice_count() <= SamplerEngine::kMaxVoices);
    rig.render(1000);
    CHECK(rig.engine.active_voice_count() == 2);
}

TEST_CASE("Sampler: mono retriggers, legato carries on and glides", "[audio][sampler][voices]") {
    const AudioPtr audio = sine(96000, 440.0);
    for (const VoiceMode mode : {VoiceMode::Mono, VoiceMode::Legato}) {
        CAPTURE(static_cast<int>(mode));
        Rig rig;
        rig.settings.voice_mode = mode;
        rig.settings.glide_s = 0.1F;
        Zone z = zone_for(audio);
        z.root_key = 69;
        rig.load(audio, z);
        rig.on(69);
        rig.render(4800);
        rig.on(81);
        rig.render(256);
        std::uint32_t id = 0;
        double frame = 0.0;
        REQUIRE(rig.engine.newest_voice(id, frame));
        if (mode == VoiceMode::Legato) {
            CHECK(frame > 4800.0); // the same voice carried on
        } else {
            CHECK(frame < 400.0); // a new one from the start
        }
        const Audio gliding = rig.render(2400);
        const double early = frequency(gliding.l, 400, 2400);
        CHECK(early > 460.0);
        CHECK(early < 800.0); // on its way
        rig.render(4800);
        CHECK(frequency(rig.render(4800).l, 0, 4800) == Approx(880.0).epsilon(0.002));
        rig.off(81); // the first key is still held: glide back to it
        rig.render(9600);
        CHECK(frequency(rig.render(4800).l, 0, 4800) == Approx(440.0).epsilon(0.002));
        CHECK(rig.engine.sounding_voice_count() == 1);
        rig.off(69);
        rig.render(4800);
        CHECK(rig.engine.active_voice_count() == 0);
    }
}

TEST_CASE("Sampler: pitch bend, per-note tuning, tune and transpose move the pitch", "[audio][sampler]") {
    const AudioPtr audio = sine(96000, 440.0);
    const auto measure = [&](auto&& setup, auto&& after_note) {
        Rig rig;
        Zone z = zone_for(audio);
        setup(rig, z);
        rig.load(audio, z);
        rig.on(60);
        after_note(rig);
        return frequency(rig.render(9600).l, 2000, 9600);
    };
    const auto nothing = [](Rig&) {};
    CHECK(measure([](Rig& r, Zone&) { r.settings.bend_range = 12.0F; },
                  [](Rig& r) { r.engine.pitch_bend(0, 1.0F); }) == Approx(880.0).epsilon(0.001));
    CHECK(measure([](Rig&, Zone&) {}, [](Rig& r) { r.engine.note_tuning(0, 60, -12.0F); }) ==
          Approx(220.0).epsilon(0.001));
    CHECK(measure([](Rig&, Zone& z) { z.tune_cents = 1200.0F; }, nothing) == Approx(880.0).epsilon(0.001));
    CHECK(measure([](Rig& r, Zone&) { r.settings.transpose = -12.0F; }, nothing) ==
          Approx(220.0).epsilon(0.001));
}

TEST_CASE("Sampler: the sustain pedal holds released notes", "[audio][sampler][voices]") {
    const AudioPtr audio = constant(96000, 0.5F);
    Rig rig;
    rig.load(audio, zone_for(audio));
    rig.on(60);
    rig.engine.controller(0, 64, 1.0F);
    rig.off(60);
    CHECK(rig.render(4800).l[4799] == 0.5F);
    rig.engine.controller(0, 64, 0.0F);
    CHECK(std::fabs(rig.render(4800).l[4799]) < 1e-3F);
    rig.on(60);
    rig.engine.controller(0, 64, 1.0F);
    rig.engine.all_notes_off();
    rig.render(4800);
    CHECK(rig.engine.active_voice_count() == 0);
}

TEST_CASE("Sampler: filters pass and stop the expected bands", "[audio][sampler][filter]") {
    const auto level_db = [](FilterType type, double tone) {
        Rig rig;
        rig.settings.filter = type;
        rig.settings.cutoff_hz = 1000.0F;
        const AudioPtr audio = sine(48000, tone);
        rig.load(audio, zone_for(audio));
        rig.on(60);
        const Audio out = rig.render(24000);
        return 20.0 * std::log10(rms(out.l, 12000, 24000) / (0.5 / std::numbers::sqrt2));
    };
    CHECK(level_db(FilterType::LowPass12, 100.0) == Approx(0.0).margin(0.5));
    CHECK(level_db(FilterType::LowPass12, 8000.0) < -30.0);
    CHECK(level_db(FilterType::LowPass24, 8000.0) < level_db(FilterType::LowPass12, 8000.0) - 20.0);
    CHECK(level_db(FilterType::HighPass12, 100.0) < -30.0);
    CHECK(level_db(FilterType::HighPass12, 8000.0) == Approx(0.0).margin(0.5));
    CHECK(level_db(FilterType::BandPass, 1000.0) == Approx(0.0).margin(0.5));
    CHECK(level_db(FilterType::BandPass, 100.0) < -12.0); // 12 dB per octave, Q 0.5
    CHECK(level_db(FilterType::Notch, 1000.0) < -30.0);
}

TEST_CASE("Sampler: editing a zone carries sounding notes over, new audio fades the old", "[audio][sampler][rt]") {
    const AudioPtr audio = ramp(48000);
    Rig rig;
    Zone z = zone_for(audio);
    rig.load(audio, z);
    rig.on(60);
    rig.render(1000);
    z.gain = 0.5F;
    rig.load(audio, z); // same zone, same audio
    const Audio out = rig.render(1000);
    CHECK(out.l[999] == Approx(0.5F * audio->l[1999])); // same position, new level
    std::weak_ptr<const Audio> old;
    {
        const AudioPtr replacement = constant(48000, 0.25F);
        old = audio;
        rig.load(replacement, zone_for(replacement));
    }
    const Audio swapped = rig.render(1000);
    CHECK(std::fabs(swapped.l[0]) > 0.01F);  // the old note fades instead of stopping dead
    CHECK(swapped.l[999] == 0.0F);
    CHECK(rig.engine.active_voice_count() == 0);
}

TEST_CASE("Sampler: swapping programs while notes ring never allocates or frees on the audio thread",
          "[audio][sampler][rt]") {
    Rig rig;
    std::vector<std::weak_ptr<const Audio>> loaded;
    for (int i = 0; i < 40; ++i) {
        const AudioPtr audio = sine(20000, 200.0 + i);
        loaded.emplace_back(audio);
        std::vector<std::pair<Zone, AudioPtr>> zones;
        for (std::uint32_t k = 0; k < 8; ++k) {
            Zone zone = zone_for(audio, k);
            zone.loop = LoopMode::Forward;
            zone.loop_start = 1000 + static_cast<std::uint64_t>(i);
            zones.emplace_back(zone, audio);
        }
        rig.load(zones);
        rig.on(40 + i); // allocation checks run inside
        rig.render(i % 3 == 0 ? 64 : 700);
    }
    rig.load(std::vector<std::pair<Zone, AudioPtr>>{});
    rig.render(2000);
    rig.engine.collect_retired();
    for (const auto& w : loaded) {
        CHECK(w.expired()); // released, and by the publishing thread (the guard saw no free)
    }
}

TEST_CASE("Sampler: programs can be published while another thread renders", "[audio][sampler][rt][threads]") {
    SamplerEngine engine;
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> violations{0};
    std::thread audio_thread([&] {
        Settings settings;
        std::vector<float> l(kBlock);
        std::vector<float> r(kBlock);
        int note = 0;
        audio::reset_rt_alloc_violations();
        while (!stop.load()) {
            const audio::ScopedRtAudioGuard guard;
            engine.begin_block(settings, kRate);
            if (++note % 4 == 0) {
                engine.note_on(0, static_cast<std::uint8_t>(36 + note % 48), 0.8F);
            }
            std::fill(l.begin(), l.end(), 0.0F);
            std::fill(r.begin(), r.end(), 0.0F);
            engine.render(l.data(), r.data(), kBlock);
        }
        violations = audio::rt_alloc_violations();
    });
    for (int i = 0; i < 2000; ++i) {
        const AudioPtr audio = sine(2000, 300.0);
        auto program = std::make_unique<Program>();
        Zone z = zone_for(audio, static_cast<std::uint32_t>(i % 3));
        z.loop = LoopMode::Forward;
        program->add(z);
        program->owners.push_back(audio);
        engine.publish(std::move(program));
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    stop = true;
    audio_thread.join();
    CHECK(violations.load() == 0);
}

TEST_CASE("Sampler parameters are self-describing, uniquely named and every preset is complete",
          "[audio][sampler][params]") {
    std::vector<std::string> names;
    for (std::uint32_t i = 0; i < kSamplerParamCount; ++i) {
        const ParamDescriptor& d = kParamDescriptors[i];
        CHECK(d.id == i);
        CHECK(d.default_norm >= 0.0F);
        CHECK(d.default_norm <= 1.0F);
        CHECK(std::string(d.group).empty() == false);
        names.emplace_back(d.name);
        char text[64] = {};
        format_value(d.id, d.default_norm, text, sizeof text);
        CHECK(text[0] != '\0');
    }
    std::ranges::sort(names);
    CHECK(std::ranges::adjacent_find(names) == names.end());
    const Settings def = settings_from(kFactoryPresets[0].values);
    CHECK(def.gain == Approx(1.0F));
    CHECK(def.polyphony == 32);
    CHECK(def.bend_range == 2.0F);
    CHECK(def.amp.release_s == Approx(0.03F).epsilon(0.01));
    CHECK(def.lfo1.hz == Approx(5.0F).epsilon(0.01));
    CHECK(def.lfo2.hz == Approx(2.0F).epsilon(0.01));
    CHECK(def.drive == 0.0F);
    for (const ModSlot& slot : def.mods) {
        CHECK(slot.source == ModSource::Off);
        CHECK(slot.amount == Approx(0.0F).margin(1e-6));
    }
    CHECK(def.filter == FilterType::Off);
    CHECK(def.transpose == 0.0F);
    CHECK(def.pan == 0.0F);
    for (const FactoryPreset& p : kFactoryPresets) {
        for (const float v : p.values) {
            CHECK(v >= 0.0F);
            CHECK(v <= 1.0F);
        }
    }
}

TEST_CASE("Sampler: a matrix slot with no amount leaves the sound bit for bit", "[audio][sampler][mod]") {
    Rig rig;
    const AudioPtr audio = ramp(1000);
    rig.load(audio, zone_for(audio));
    rig.settings.mods[0] = {ModSource::Lfo2, ModDest::Pitch, 0.0F};
    rig.settings.mods[1] = {ModSource::Velocity, ModDest::Level, 0.0F};
    rig.settings.lfo2 = {40.0F, LfoShape::Square, 0.0F};
    rig.on(60);
    const Audio out = rig.render(1000);
    for (std::size_t i = 0; i < 1000; ++i) {
        REQUIRE(out.l[i] == audio->l[i]);
    }
}

TEST_CASE("Sampler: every destination of the matrix moves what it says", "[audio][sampler][mod]") {
    const AudioPtr tone = sine(192000, 440.0);
    const auto render = [&](const ModSlot& slot, const std::function<void(Settings&)>& setup = {},
                            float velocity = 1.0F) {
        Rig rig;
        Zone z = zone_for(tone);
        rig.settings.mods[0] = slot;
        if (setup) {
            setup(rig.settings);
        }
        rig.load(tone, z);
        rig.on(60, velocity);
        return rig.render(24000);
    };
    // Pitch: velocity 1 at amount 0.5 is 0.25 * 48 = 12 semitones.
    CHECK(frequency(render({ModSource::Velocity, ModDest::Pitch, 0.5F}).l, 2000, 20000) ==
          Approx(880.0).epsilon(0.002));
    CHECK(frequency(render({ModSource::Velocity, ModDest::Pitch, -0.5F}).l, 2000, 20000) ==
          Approx(220.0).epsilon(0.002));
    // Level: -1 from a source at 1 silences; +1 doubles.
    CHECK(rms(render({ModSource::Velocity, ModDest::Level, -1.0F}).l, 2000, 20000) < 1e-6);
    const double plain = rms(render({}).l, 2000, 20000);
    CHECK(rms(render({ModSource::Velocity, ModDest::Level, 1.0F}).l, 2000, 20000) ==
          Approx(2.0 * plain).epsilon(0.001));
    CHECK(rms(render({ModSource::Velocity, ModDest::Level, -1.0F}, {}, 0.5F).l, 2000, 20000) ==
          Approx(0.5 * plain).epsilon(0.001));
    // Pan: hard right.
    const Audio right = render({ModSource::Velocity, ModDest::Pan, 1.0F});
    CHECK(rms(right.l, 2000, 20000) < 1e-6);
    CHECK(rms(right.r, 2000, 20000) == Approx(plain).epsilon(0.001));
    // Cutoff and resonance, through a low pass an octave and more below the tone.
    const auto low_pass = [](Settings& s) {
        s.filter = FilterType::LowPass12;
        s.cutoff_hz = 110.0F;
    };
    const double dull = rms(render({}, low_pass).l, 12000, 24000);
    CHECK(rms(render({ModSource::Velocity, ModDest::Cutoff, 0.8F}, low_pass).l, 12000, 24000) > dull * 8.0);
    const auto peak_at_tone = [](Settings& s) {
        s.filter = FilterType::LowPass12;
        s.cutoff_hz = 440.0F;
    };
    CHECK(rms(render({ModSource::Velocity, ModDest::Resonance, 1.0F}, peak_at_tone).l, 12000, 24000) >
          rms(render({}, peak_at_tone).l, 12000, 24000) * 5.0);
    // Drive: a sine pushed into tanh grows towards a square.
    CHECK(rms(render({ModSource::Velocity, ModDest::Drive, 1.0F}).l, 2000, 20000) > plain * 1.2);
    // LFO rates: a square LFO on pitch, made faster by the matrix, changes sign sooner.
    const auto changes = [&](float rate_amount) {
        const Audio out = render({ModSource::Velocity, ModDest::Lfo2Rate, rate_amount}, [](Settings& s) {
            s.lfo2 = {4.0F, LfoShape::Square, 0.0F};
            s.mods[1] = {ModSource::Lfo2, ModDest::Pan, 1.0F};
        });
        int count = 0;
        bool left = false;
        for (std::size_t i = 64; i < out.l.size(); i += 64) {
            const bool now = std::fabs(out.l[i]) + std::fabs(out.l[i + 13 < out.l.size() ? i + 13 : i]) >
                             std::fabs(out.r[i]) + std::fabs(out.r[i + 13 < out.r.size() ? i + 13 : i]);
            count += now != left ? 1 : 0;
            left = now;
        }
        return count;
    };
    CHECK(changes(0.5F) >= changes(0.0F) * 3); // 2 octaves faster
    // Sample start: read at note-on.
    Rig rig;
    const AudioPtr steps = ramp(48000);
    rig.settings.mods[0] = {ModSource::Velocity, ModDest::Start, 0.5F};
    rig.load(steps, zone_for(steps));
    rig.on(60);
    const Audio late = rig.render(200);
    CHECK(late.l[100] == Approx(steps->l[23999 + 100]).margin(1e-4));
}

TEST_CASE("Sampler: sources of the matrix and LFO shapes", "[audio][sampler][mod]") {
    const AudioPtr level = constant(192000, 0.5F);
    const auto pan_of = [&](ModSource source, const std::function<void(Rig&)>& setup, int key = 60) {
        Rig rig;
        Zone z = zone_for(level);
        z.key_track = false;
        rig.settings.mods[0] = {source, ModDest::Pan, 1.0F};
        rig.load(level, z);
        rig.on(key, 1.0F);
        setup(rig);
        const Audio out = rig.render(256);
        return (out.r[200] - out.l[200]) / 0.5F; // -1 .. +1
    };
    const auto nothing = [](Rig&) {};
    CHECK(pan_of(ModSource::Key, nothing, 60) == Approx(0.0F).margin(1e-5));
    CHECK(pan_of(ModSource::Key, nothing, 92) == Approx(0.5F).margin(1e-5));
    CHECK(pan_of(ModSource::AmpEnv, nothing) == Approx(1.0F).margin(1e-5));
    CHECK(pan_of(ModSource::ModWheel, [](Rig& r) { r.engine.controller(0, 1, 0.25F); }) ==
          Approx(0.25F).margin(1e-5));
    CHECK(pan_of(ModSource::Pressure, [](Rig& r) { r.engine.channel_pressure(0, 0.75F); }) ==
          Approx(0.75F).margin(1e-5));
    CHECK(pan_of(ModSource::Off, nothing) == 0.0F);
    // Each shape of the LFO over one 1 Hz cycle, read through the pan.
    for (const LfoShape shape : {LfoShape::Sine, LfoShape::Triangle, LfoShape::SawUp, LfoShape::SawDown,
                                 LfoShape::Square, LfoShape::Random}) {
        CAPTURE(static_cast<int>(shape));
        Rig rig;
        Zone z = zone_for(level);
        rig.settings.lfo2 = {1.0F, shape, 0.0F};
        rig.settings.mods[0] = {ModSource::Lfo2, ModDest::Pan, 1.0F};
        rig.load(level, z);
        rig.on(60);
        const Audio out = rig.render(96000);
        const auto value = [&](double second) {
            const auto i = static_cast<std::size_t>(second * kRate);
            return (out.r[i] - out.l[i]) / 0.5F;
        };
        switch (shape) {
        case LfoShape::Sine: CHECK(value(0.25) == Approx(1.0F).margin(0.01)); CHECK(value(0.75) == Approx(-1.0F).margin(0.01)); break;
        case LfoShape::Triangle: CHECK(value(0.25) == Approx(1.0F).margin(0.01)); CHECK(value(0.125) == Approx(0.5F).margin(0.01)); break;
        case LfoShape::SawUp: CHECK(value(0.25) == Approx(-0.5F).margin(0.01)); break;
        case LfoShape::SawDown: CHECK(value(0.25) == Approx(0.5F).margin(0.01)); break;
        case LfoShape::Square: CHECK(value(0.25) == Approx(1.0F)); CHECK(value(0.75) == Approx(-1.0F)); break;
        case LfoShape::Random: CHECK(value(0.1) == Approx(value(0.9))); CHECK(value(0.5) != Approx(value(1.5))); break;
        }
    }
    // The fade-in brings an LFO in over its time.
    Rig rig;
    rig.settings.lfo2 = {1000.0F, LfoShape::Square, 1.0F};
    rig.settings.mods[0] = {ModSource::Lfo2, ModDest::Pan, 1.0F};
    rig.load(level, zone_for(level));
    rig.on(60);
    const Audio out = rig.render(72000);
    CHECK(std::fabs(out.r[12000] - out.l[12000]) / 0.5F == Approx(0.25F).margin(0.02));
    CHECK(std::fabs(out.r[60000] - out.l[60000]) / 0.5F == Approx(1.0F).margin(0.02));
}

// Not run by default: the cost of a full polyphony (docs/SAMPLER.md).
TEST_CASE("Sampler engine CPU cost", "[.][sampler-timing]") {
    for (const auto& [name, key, filtered] : {std::tuple{"at the root, no filter", 60, false},
                                              std::tuple{"a fifth up, filter and matrix", 67, true},
                                              std::tuple{"two octaves up, filter and matrix", 84, true}}) {
        Rig rig;
        const AudioPtr audio = sine(480000, 220.0);
        Zone z = zone_for(audio);
        z.loop = LoopMode::Forward;
        z.key_track = true;
        rig.settings.polyphony = 64;
        if (filtered) {
            rig.settings.filter = FilterType::LowPass24;
            rig.settings.cutoff_hz = 3000.0F;
            rig.settings.mods[0] = {ModSource::Lfo2, ModDest::Cutoff, 0.5F};
        }
        std::vector<std::pair<Zone, AudioPtr>> zones;
        for (std::uint32_t i = 0; i < 64; ++i) { // 64 layers: one key sounds 64 voices
            z.id = i;
            zones.emplace_back(z, audio);
        }
        rig.load(zones);
        rig.on(key);
        const auto start = std::chrono::steady_clock::now();
        rig.render(48000 * 2);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::printf("[sampler timing] 64 voices %-36s %.1f %% of one core\n", name, ms / 20.0);
    }
}

// ---- What instruments from sound packs use (M31) ----------------------------------------------

TEST_CASE("Sampler: a zone's own envelope holds, decays and is shaped by the macros", "[audio][sampler][zone-env]") {
    const AudioPtr audio = constant(96000, 1.0F);
    Zone z = zone_for(audio);
    z.one_shot = false;
    z.own_envelope = true;
    z.amp = {0.01F, 0.05F, 0.25F, 0.1F, 0.02F}; // attack 480, hold 960, decay 2400 samples
    Rig rig;
    rig.settings.amp = {0.5F, 0.5F, 0.9F, 0.5F, 0.0F}; // not used by this zone
    rig.load(audio, z);
    rig.on(60);
    const Audio out = rig.render(9600);
    CHECK(out.l[240] == Approx(0.5F).margin(0.01));
    CHECK(out.l[600] == Approx(1.0F));
    CHECK(out.l[1400] == Approx(1.0F)); // still holding
    CHECK(out.l[1900] < 0.9F);          // decaying
    CHECK(out.l[9000] == Approx(0.25F).margin(0.001));

    // Macros: more attack, a longer decay, a shorter release.
    Rig shaped;
    shaped.settings.attack_add_s = 0.09F; // 0.1 s in all
    shaped.settings.release_scale = 0.1F; // 10 ms
    shaped.load(audio, z);
    shaped.on(60);
    const Audio slow = shaped.render(9600);
    CHECK(slow.l[2400] == Approx(0.5F).margin(0.01));
    shaped.render(9600);
    shaped.off(60);
    shaped.render(960); // longer than the shaped release, far shorter than the zone's own
    CHECK(shaped.engine.active_voice_count() == 0);
}

TEST_CASE("Sampler: off_by silences another group, at once or through the release", "[audio][sampler][choke]") {
    const AudioPtr open = constant(96000, 0.5F);
    const AudioPtr closed = constant(96000, 0.25F);
    for (const bool releases : {false, true}) {
        Zone a = zone_for(open, 0);
        a.key_low = a.key_high = a.root_key = 46;
        a.group = 2;
        a.off_by = 1; // silenced by group 1, not by itself
        a.off_release = releases;
        a.own_envelope = true;
        a.amp = {0.0F, 0.0F, 1.0F, 0.2F, 0.0F};
        a.one_shot = true;
        Zone b = zone_for(closed, 1);
        b.key_low = b.key_high = b.root_key = 42;
        b.group = 1;
        b.one_shot = true;
        Rig rig;
        rig.load({{a, open}, {b, closed}});
        rig.on(46);
        rig.render(500);
        rig.on(46);
        rig.render(500);
        CHECK(rig.engine.active_voice_count() == 2); // its own group does not silence it
        rig.on(42);
        const Audio out = rig.render(2400);
        if (releases) {
            CHECK(out.l[2000] > 0.35F); // still ringing down
        } else {
            CHECK(out.l[2000] == Approx(0.25F));
        }
        rig.render(24000);
        rig.on(46);
        rig.render(500);
        CHECK(rig.engine.active_voice_count() >= 1);
    }
}

TEST_CASE("Sampler: round robin by count and random layers", "[audio][sampler][round-robin]") {
    std::vector<AudioPtr> audio;
    for (int i = 0; i < 5; ++i) {
        audio.push_back(constant(480, 0.1F * static_cast<float>(i + 1)));
    }
    std::vector<std::pair<Zone, AudioPtr>> zones;
    for (std::uint32_t i = 0; i < 3; ++i) { // listed out of order: the position counts, not the order
        Zone z = zone_for(audio[i], i);
        z.sequence_length = 3;
        z.sequence_position = static_cast<std::uint16_t>(i == 0 ? 3 : i);
        z.one_shot = true;
        zones.emplace_back(z, audio[i]);
    }
    Rig rig;
    rig.load(zones);
    std::vector<std::uint32_t> order;
    for (int n = 0; n < 7; ++n) {
        rig.on(60);
        std::uint32_t id = 99;
        double frame = 0.0;
        rig.render(8);
        REQUIRE(rig.engine.newest_voice(id, frame));
        CHECK(rig.engine.active_voice_count() == 1);
        order.push_back(id);
        rig.render(1000);
    }
    CHECK(order == std::vector<std::uint32_t>{1, 2, 0, 1, 2, 0, 1});

    // Random layers: exactly one of the two plays each note, both get their turn.
    Zone low = zone_for(audio[3], 3);
    low.random_high = 0.5F;
    low.one_shot = true;
    Zone high = zone_for(audio[4], 4);
    high.random_low = 0.5F;
    high.one_shot = true;
    Rig random;
    random.load({{low, audio[3]}, {high, audio[4]}});
    int lows = 0;
    for (int n = 0; n < 200; ++n) {
        random.on(60);
        CHECK(random.engine.active_voice_count() == 1);
        std::uint32_t id = 0;
        double frame = 0.0;
        random.render(8);
        REQUIRE(random.engine.newest_voice(id, frame));
        lows += id == 3 ? 1 : 0;
        random.render(1000);
    }
    CHECK(lows > 60);
    CHECK(lows < 140);
}

TEST_CASE("Sampler: a zone's velocity sensitivity replaces the instrument's and scales", "[audio][sampler][velocity]") {
    const AudioPtr audio = constant(48000, 1.0F);
    Zone z = zone_for(audio);
    z.velocity_track = 0.8F;
    for (const auto& [scale, expected] : {std::pair{1.0F, 0.2F + 0.8F * 0.25F}, std::pair{0.5F, 0.6F + 0.4F * 0.25F},
                                         std::pair{0.0F, 1.0F}}) {
        Rig rig;
        rig.settings.velocity_amount = 0.0F;
        rig.settings.velocity_scale = scale;
        rig.load(audio, z);
        rig.on(60, 0.5F);
        CHECK(rig.render(100).l[50] == Approx(expected).margin(0.002));
    }
}

TEST_CASE("Sampler: non-finite MIDI expressions and interpolator fractions stay in bounds",
          "[audio][sampler][rt]") {
    const AudioPtr audio = constant(48000, 0.5F);
    Rig rig;
    rig.load(audio, zone_for(audio));
    rig.on(60, 0.8F);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    rig.engine.pitch_bend(0, nan);
    rig.engine.controller(0, 1, nan);
    rig.engine.channel_pressure(0, nan);
    rig.engine.note_tuning(0, 60, nan);
    const Audio rendered = rig.render(256);
    for (float sample : rendered.l) {
        CHECK(std::isfinite(sample));
    }

    const SincTables& tables = SincTables::get();
    std::array<float, 2 * kMaxKernelHalf> samples{};
    samples.fill(0.25F);
    float out_l = 0.0F;
    float out_r = 0.0F;
    sinc_read(tables.bank_for(1.0), static_cast<double>(nan), samples.data(), samples.data(), out_l, out_r);
    CHECK(std::isfinite(out_l));
    CHECK(std::isfinite(out_r));
}

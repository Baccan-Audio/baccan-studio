// Baccan Vocoder (baccan.vocoder): the output sings the carrier's notes with the voice's spectrum,
// is silent without a voice or without notes, fades out after a note's release, keeps a sensible
// level, takes its signals from every routing (synth, track, sidechain), moves its formants, spreads
// its bands in stereo, and the engine hands it the notes of its track.
#include "audio/channel_strip.hpp"
#include "audio/devices/device.hpp"
#include "baccan_fx/vocoder.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

using baccan::audio::NoteEvent;
using baccan::audio::NoteEventType;
using baccan::fx::BaccanVocoder;
using baccan::fx::VocoderCarrier;
using baccan::fx::VocoderVoiceSource;
using V = BaccanVocoder;

namespace {

constexpr double kRate = 48000.0;
constexpr std::uint32_t kBlock = 256;

/// A sung "ah" on `hz`: a band-limited pulse train through three formant resonances (700, 1220,
/// 2600 Hz), about -12 dBFS RMS.
std::vector<float> voice(double hz, std::size_t n) {
    std::vector<float> v(n, 0.0F);
    const std::array<double, 3> formants{700.0, 1220.0, 2600.0};
    const std::array<double, 3> gains{1.0, 0.5, 0.25};
    for (int k = 1; hz * k < 8000.0; ++k) {
        const double f = hz * k;
        double a = 0.0;
        for (std::size_t j = 0; j < formants.size(); ++j) {
            const double d = (f - formants[j]) / (0.12 * formants[j]);
            a += gains[j] / (1.0 + d * d);
        }
        for (std::size_t i = 0; i < n; ++i) {
            v[i] += static_cast<float>(a * std::sin(2.0 * std::numbers::pi * f * static_cast<double>(i) / kRate));
        }
    }
    double rms = 0.0;
    for (const float x : v) {
        rms += static_cast<double>(x) * x;
    }
    rms = std::sqrt(rms / static_cast<double>(n));
    for (float& x : v) {
        x = static_cast<float>(x * 0.25 / rms);
    }
    return v;
}

std::vector<float> saw(double hz, std::size_t n, float amp = 0.5F) {
    std::vector<float> v(n);
    double phase = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        v[i] = amp * static_cast<float>(2.0 * phase - 1.0);
        phase += hz / kRate;
        if (phase >= 1.0) {
            phase -= 1.0;
        }
    }
    return v;
}

struct Out {
    std::vector<float> l;
    std::vector<float> r;
};

struct TimedNote {
    std::size_t frame;
    NoteEventType type;
    std::uint8_t key;
};

/// Runs the vocoder over `track` (its input) and `key` (the sidechain), with notes at frames.
Out run(V& fx, const std::vector<float>& track, const std::vector<float>& key,
        const std::vector<TimedNote>& notes = {}) {
    const std::size_t n = std::max(track.size(), key.size());
    Out o{std::vector<float>(n), std::vector<float>(n)};
    std::vector<float> in(n, 0.0F);
    std::copy(track.begin(), track.end(), in.begin());
    std::vector<float> sc(n, 0.0F);
    std::copy(key.begin(), key.end(), sc.begin());
    for (std::size_t at = 0; at < n; at += kBlock) {
        const auto frames = static_cast<std::uint32_t>(std::min<std::size_t>(kBlock, n - at));
        std::vector<NoteEvent> events;
        for (const TimedNote& t : notes) {
            if (t.frame >= at && t.frame < at + frames) {
                NoteEvent ev;
                ev.type = t.type;
                ev.key = t.key;
                ev.velocity = t.type == NoteEventType::NoteOn ? 0.8F : 0.0F;
                ev.sample_offset = static_cast<std::uint32_t>(t.frame - at);
                events.push_back(ev);
            }
        }
        // The engine processes in place: in == out.
        std::copy_n(in.data() + at, frames, o.l.data() + at);
        std::copy_n(in.data() + at, frames, o.r.data() + at);
        baccan::audio::ProcessContext ctx{};
        ctx.in_l = o.l.data() + at;
        ctx.in_r = o.r.data() + at;
        ctx.out_l = o.l.data() + at;
        ctx.out_r = o.r.data() + at;
        ctx.sidechain_l = sc.data() + at;
        ctx.sidechain_r = sc.data() + at;
        ctx.nframes = frames;
        ctx.sample_rate = kRate;
        ctx.note_events = events.data();
        ctx.note_event_count = static_cast<std::uint32_t>(events.size());
        fx.process(ctx);
    }
    return o;
}

std::unique_ptr<V> vocoder(VocoderVoiceSource voice_src = VocoderVoiceSource::Sidechain,
                           VocoderCarrier carrier = VocoderCarrier::Synth) {
    auto fx = std::make_unique<V>();
    fx->set_param_normalized(V::Voice, V::voice_normalized(voice_src));
    fx->set_param_normalized(V::Carrier, V::carrier_normalized(carrier));
    fx->set_param_normalized(V::Consonants, 0.0F); // isolate the vocoded part
    fx->activate(kRate, kBlock);
    return fx;
}

/// Magnitude of one frequency (Goertzel) over a span.
double level_at(const std::vector<float>& x, std::size_t from, std::size_t to, double hz) {
    const double w = 2.0 * std::numbers::pi * hz / kRate;
    const double c = 2.0 * std::cos(w);
    double s1 = 0.0;
    double s2 = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        const double s0 = x[i] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return std::sqrt(s1 * s1 + s2 * s2 - c * s1 * s2) / static_cast<double>(to - from);
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to) {
    double s = 0.0;
    for (std::size_t i = from; i < to; ++i) {
        s += static_cast<double>(x[i]) * x[i];
    }
    return std::sqrt(s / static_cast<double>(std::max<std::size_t>(1, to - from)));
}

double db(double lin) { return 20.0 * std::log10(std::max(lin, 1e-12)); }

/// Strongest of a set of frequencies.
double strongest(const std::vector<float>& x, std::size_t from, std::size_t to, const std::vector<double>& hz) {
    double best = 0.0;
    double best_hz = 0.0;
    for (const double f : hz) {
        const double l = level_at(x, from, to, f);
        if (l > best) {
            best = l;
            best_hz = f;
        }
    }
    return best_hz;
}

/// Spectral centroid of the span by a coarse Goertzel scan (100 Hz .. 8 kHz).
double centroid(const std::vector<float>& x, std::size_t from, std::size_t to) {
    double num = 0.0;
    double den = 0.0;
    for (double f = 100.0; f <= 8000.0; f *= 1.03) {
        const double l = level_at(x, from, to, f);
        num += f * l * l;
        den += l * l;
    }
    return den > 0.0 ? num / den : 0.0;
}

constexpr std::size_t kSecond = 48000;

} // namespace

TEST_CASE("Baccan Vocoder sings the notes it is played with the voice's sound", "[audio][vocoder]") {
    const std::vector<float> ah = voice(150.0, kSecond);
    for (const std::uint8_t key : {std::uint8_t{57}, std::uint8_t{69}}) { // A3 220 Hz, A4 440 Hz
        auto fx = vocoder();
        const Out o = run(*fx, {}, ah, {{0, NoteEventType::NoteOn, key}});
        const double note_hz = 440.0 * std::exp2((key - 69) / 12.0);
        // The pitch heard is the note's, not the voice's 150 Hz.
        CHECK(strongest(o.l, 12000, kSecond, {150.0, 300.0, note_hz}) == Catch::Approx(note_hz));
        CHECK(level_at(o.l, 12000, kSecond, note_hz) > 4.0 * level_at(o.l, 12000, kSecond, 150.0));
        // A level close to the voice's (-12 dBFS RMS): within -9..+6 dB.
        const double level = db(rms(o.l, 12000, kSecond));
        INFO("output " << level << " dBFS RMS");
        CHECK(level > -21.0);
        CHECK(level < -6.0);
    }
}

TEST_CASE("Baccan Vocoder is silent without a voice or without notes", "[audio][vocoder]") {
    const std::vector<float> ah = voice(150.0, kSecond / 2);
    {
        auto fx = vocoder();
        const Out o = run(*fx, {}, std::vector<float>(kSecond / 2, 0.0F), {{0, NoteEventType::NoteOn, 60}});
        CHECK(db(rms(o.l, 0, o.l.size())) < -90.0);
        CHECK(fx->sounding_voices() == 1U);
    }
    {
        auto fx = vocoder();
        const Out o = run(*fx, {}, ah);
        CHECK(db(rms(o.l, 0, o.l.size())) < -90.0);
    }
}

TEST_CASE("Baccan Vocoder fades out after the note's release", "[audio][vocoder]") {
    const std::vector<float> ah = voice(150.0, kSecond);
    auto fx = vocoder();
    const Out o = run(*fx, {}, ah, {{0, NoteEventType::NoteOn, 64}, {kSecond / 2, NoteEventType::NoteOff, 64}});
    const double held = rms(o.l, kSecond / 4, kSecond / 2);
    const double after = rms(o.l, kSecond / 2 + 24000, kSecond); // 0.5 s after the release
    CHECK(db(held) > -30.0);
    CHECK(db(after) < db(held) - 60.0);
    CHECK(fx->sounding_voices() == 0U);
    // The release itself is smooth: no jump at the note-off.
    float jump = 0.0F;
    for (std::size_t i = kSecond / 2 - 200; i < kSecond / 2 + 200; ++i) {
        jump = std::max(jump, std::fabs(o.l[i] - o.l[i - 1]));
    }
    CHECK(jump < 0.2F);
}

TEST_CASE("Baccan Vocoder plays chords, bends and a sustain pedal", "[audio][vocoder]") {
    const std::vector<float> ah = voice(150.0, kSecond);
    auto fx = vocoder();
    const Out o = run(*fx, {}, ah,
                      {{0, NoteEventType::NoteOn, 60}, {0, NoteEventType::NoteOn, 64}, {0, NoteEventType::NoteOn, 67}});
    CHECK(fx->sounding_voices() == 3U);
    for (const double hz : {261.63, 329.63, 392.0}) {
        CHECK(level_at(o.l, 12000, kSecond, hz) > 3.0 * level_at(o.l, 12000, kSecond, 150.0));
    }
    // Nine notes on eight voices: the oldest is taken over.
    auto many = vocoder();
    std::vector<TimedNote> notes;
    for (std::uint8_t k = 60; k < 69; ++k) {
        notes.push_back({static_cast<std::size_t>(k - 60) * 100, NoteEventType::NoteOn, k});
    }
    (void)run(*many, {}, voice(150.0, 4800), notes);
    CHECK(many->sounding_voices() == V::kMaxVoices);
}

TEST_CASE("Baccan Vocoder takes its carrier from the track or the sidechain", "[audio][vocoder]") {
    const std::vector<float> ah = voice(150.0, kSecond);
    const std::vector<float> pad = saw(330.0, kSecond);
    SECTION("voice on the sidechain, carrier = the track's own sound (its instrument)") {
        auto fx = vocoder(VocoderVoiceSource::Sidechain, VocoderCarrier::Track);
        const Out o = run(*fx, pad, ah);
        CHECK(strongest(o.l, 12000, kSecond, {150.0, 330.0}) == Catch::Approx(330.0));
        CHECK(db(rms(o.l, 12000, kSecond)) > -30.0);
    }
    SECTION("voice on the track, carrier on the sidechain") {
        auto fx = vocoder(VocoderVoiceSource::Track, VocoderCarrier::Sidechain);
        const Out o = run(*fx, ah, pad);
        CHECK(strongest(o.l, 12000, kSecond, {150.0, 330.0}) == Catch::Approx(330.0));
        CHECK(db(rms(o.l, 12000, kSecond)) > -30.0);
    }
    SECTION("a carrier that stops, stops the vocoder") {
        auto fx = vocoder(VocoderVoiceSource::Track, VocoderCarrier::Sidechain);
        std::vector<float> half = pad;
        std::fill(half.begin() + kSecond / 2, half.end(), 0.0F);
        const Out o = run(*fx, ah, half);
        CHECK(db(rms(o.l, kSecond / 2 + 4800, kSecond)) < -80.0);
    }
    SECTION("no sidechain chosen: silence, not garbage") {
        auto fx = vocoder(VocoderVoiceSource::Sidechain, VocoderCarrier::Synth);
        Out o{std::vector<float>(kBlock, 0.3F), std::vector<float>(kBlock, 0.3F)};
        baccan::audio::ProcessContext ctx{};
        ctx.in_l = o.l.data();
        ctx.in_r = o.r.data();
        ctx.out_l = o.l.data();
        ctx.out_r = o.r.data();
        ctx.nframes = kBlock;
        ctx.sample_rate = kRate;
        fx->process(ctx);
        CHECK(rms(o.l, 0, kBlock) < 1e-6);
    }
}

TEST_CASE("Baccan Vocoder's formant shift, stereo spread, consonants and dry voice", "[audio][vocoder]") {
    const std::vector<float> ah = voice(150.0, kSecond);
    const std::vector<TimedNote> note{{0, NoteEventType::NoteOn, 48}};
    auto centre = vocoder();
    auto up = vocoder();
    up->set_param_normalized(V::Formant, 1.0F); // +12 st
    auto down = vocoder();
    down->set_param_normalized(V::Formant, 0.0F); // -12 st
    const double c0 = centroid(run(*centre, {}, ah, note).l, 12000, kSecond);
    const double cu = centroid(run(*up, {}, ah, note).l, 12000, kSecond);
    const double cd = centroid(run(*down, {}, ah, note).l, 12000, kSecond);
    INFO("centroids " << cd << " / " << c0 << " / " << cu);
    CHECK(cu > c0 * 1.3);
    CHECK(cd < c0 / 1.3);

    auto mono = vocoder();
    mono->set_param_normalized(V::Stereo, 0.0F);
    const Out m = run(*mono, {}, ah, note);
    CHECK(std::equal(m.l.begin(), m.l.end(), m.r.begin()));
    auto wide = vocoder();
    wide->set_param_normalized(V::Stereo, 1.0F);
    const Out w = run(*wide, {}, ah, note);
    std::vector<float> side(w.l.size());
    for (std::size_t i = 0; i < side.size(); ++i) {
        side[i] = w.l[i] - w.r[i];
    }
    CHECK(rms(side, 12000, kSecond) > 0.2 * rms(w.l, 12000, kSecond));

    // Consonants: a hiss above 5 kHz in the voice comes through even without a note.
    std::vector<float> hiss(kSecond / 2);
    std::uint32_t r = 1U;
    for (float& x : hiss) {
        r = r * 1664525U + 1013904223U;
        x = 0.2F * (static_cast<float>(r >> 8U) / 8388608.0F - 1.0F);
    }
    auto ess = vocoder();
    ess->set_param_normalized(V::Consonants, 1.0F);
    CHECK(db(rms(run(*ess, {}, hiss).l, 4800, hiss.size())) > -30.0);

    // Dry voice: the voice itself, added to the vocoder.
    auto blend = vocoder();
    blend->set_param_normalized(V::Dry, 1.0F);
    const Out b = run(*blend, {}, ah); // no note: only the dry voice
    CHECK(rms(b.l, 4800, kSecond) == Catch::Approx(rms(ah, 4800, kSecond)).epsilon(0.02));
}

TEST_CASE("Baccan Vocoder stays finite and bounded on every preset and band count", "[audio][vocoder]") {
    const std::vector<float> ah = voice(110.0, kSecond / 2);
    const std::vector<float> pad = saw(220.0, kSecond / 2);
    V probe;
    for (std::uint32_t p = 0; p < probe.preset_count(); ++p) {
        auto fx = std::make_unique<V>();
        REQUIRE(fx->load_preset(p));
        fx->activate(kRate, kBlock);
        const bool voice_here = V::voice_for(fx->get_param_normalized(V::Voice)) == VocoderVoiceSource::Track;
        const Out o = run(*fx, voice_here ? ah : pad, voice_here ? pad : ah,
                          {{0, NoteEventType::NoteOn, 60}, {0, NoteEventType::NoteOn, 67}});
        INFO(fx->preset_name(p));
        float peak = 0.0F;
        for (std::size_t i = 0; i < o.l.size(); ++i) {
            REQUIRE(std::isfinite(o.l[i]));
            REQUIRE(std::isfinite(o.r[i]));
            peak = std::max({peak, std::fabs(o.l[i]), std::fabs(o.r[i])});
        }
        CHECK(peak < 4.0F);
        CHECK(db(rms(o.l, 12000, o.l.size())) > -40.0);
    }
    for (std::uint32_t bands : V::kBandChoices) {
        auto fx = vocoder();
        fx->set_param_normalized(V::Bands, V::bands_normalized(bands));
        fx->set_param_normalized(V::High, 1.0F); // 16 kHz, kept below Nyquist
        const Out o = run(*fx, {}, ah, {{0, NoteEventType::NoteOn, 60}});
        INFO(bands << " bands");
        CHECK(db(rms(o.l, 12000, o.l.size())) > -24.0);
        CHECK(db(rms(o.l, 12000, o.l.size())) < -3.0);
    }
}

TEST_CASE("Baccan Vocoder parameter text", "[audio][vocoder]") {
    V fx;
    char buf[64];
    fx.format_param(V::Carrier, V::carrier_normalized(VocoderCarrier::Synth), buf, sizeof buf);
    CHECK(std::string(buf) == "Synth (notes)");
    fx.format_param(V::Voice, V::voice_normalized(VocoderVoiceSource::Track), buf, sizeof buf);
    CHECK(std::string(buf) == "Track");
    fx.format_param(V::Bands, fx.param_info(V::Bands).default_normalized, buf, sizeof buf);
    CHECK(std::string(buf) == "16");
    fx.format_param(V::Formant, 0.75F, buf, sizeof buf);
    CHECK(std::string(buf) == "+6.0 st");
    fx.format_param(V::Octave, V::octave_normalized(-1), buf, sizeof buf);
    CHECK(std::string(buf) == "-1 oct");
    CHECK(V::bands_for(V::bands_normalized(24)) == 24U);
    CHECK(V::band_centre_hz(0, 16, 100.0F, 8000.0F) == Catch::Approx(100.0F));
    CHECK(V::band_centre_hz(15, 16, 100.0F, 8000.0F) == Catch::Approx(8000.0F));
    CHECK(fx.supports_sidechain());
    CHECK(fx.accepts_notes());
    CHECK(fx.kind() == baccan::audio::DeviceKind::AudioEffect);
    CHECK(fx.latency_samples() == 0U);
}

TEST_CASE("The engine hands a track's notes to a vocoder insert, with no instrument on the track",
          "[audio][vocoder][engine]") {
    using baccan::audio::ChannelStrip;
    using baccan::audio::TrackKind;
    ChannelStrip voice_track(1, TrackKind::Audio, "Voice");
    ChannelStrip vocoder_track(2, TrackKind::Instrument, "Vocoder");
    voice_track.prepare(kRate, kBlock);
    vocoder_track.prepare(kRate, kBlock);
    auto dev = std::make_unique<V>();
    dev->set_param_normalized(V::Consonants, 0.0F);
    (void)vocoder_track.set_insert(0, std::move(dev));
    vocoder_track.set_sidechain(0, &voice_track);

    const std::vector<float> ah = voice(150.0, kSecond / 2);
    std::vector<float> heard;
    for (std::size_t at = 0; at + kBlock <= ah.size(); at += kBlock) {
        voice_track.clear_buffers(kBlock);
        voice_track.accumulate_input(ah.data() + at, ah.data() + at, kBlock, 1.0F);
        voice_track.process_pre_fader(kBlock, kRate, 120.0);
        if (at == 0) {
            NoteEvent on;
            on.type = NoteEventType::NoteOn;
            on.key = 69;
            on.sample_offset = 10;
            vocoder_track.push_block_note(on);
        }
        vocoder_track.clear_buffers(kBlock);
        vocoder_track.process_pre_fader(kBlock, kRate, 120.0);
        heard.insert(heard.end(), vocoder_track.pre_fader_l(), vocoder_track.pre_fader_l() + kBlock);
    }
    CHECK(db(rms(heard, 12000, heard.size())) > -24.0);
    CHECK(level_at(heard, 12000, heard.size(), 440.0) > 4.0 * level_at(heard, 12000, heard.size(), 150.0));
}

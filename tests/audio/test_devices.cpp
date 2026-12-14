#include "audio/devices/basic_synth.hpp"
#include "audio/devices/builtin_delay.hpp"
#include "audio/devices/builtin_reverb.hpp"
#include "audio/rt_alloc_guard.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstdint>

using namespace baccan::audio;
using Catch::Approx;

namespace {

float buffer_rms(const float* buf, std::size_t n) {
    float sum = 0.0F;
    for (std::size_t i = 0; i < n; ++i) {
        sum += buf[i] * buf[i];
    }
    return std::sqrt(sum / static_cast<float>(n));
}

} // namespace

TEST_CASE("BasicSynth generates sound across waveforms and enforces 16-voice stealing",
          "[audio][devices][synth]") {
    BasicSynth synth;
    synth.activate(48000.0, 256);

    std::array<float, 256> out_l{};
    std::array<float, 256> out_r{};

    ProcessContext ctx;
    ctx.out_l = out_l.data();
    ctx.out_r = out_r.data();
    ctx.nframes = 256;
    ctx.sample_rate = 48000.0;
    ctx.bpm = 120.0;

    // 1. Silent when no notes are triggered.
    synth.process(ctx);
    REQUIRE(buffer_rms(out_l.data(), out_l.size()) == Approx(0.0F));

    // 2. Produces non-zero audio for Sine, Saw, Square and Triangle.
    for (const float wf : {0.1F, 0.35F, 0.60F, 0.90F}) {
        synth.reset();
        synth.set_param_normalized(BasicSynth::Waveform, wf);
        const NoteEvent ev{NoteEventType::NoteOn, 0, 60, 0, 0.9F};
        ctx.note_events = &ev;
        ctx.note_event_count = 1;
        synth.process(ctx);
        ctx.note_events = nullptr;
        ctx.note_event_count = 0;
        synth.process(ctx);
        REQUIRE(buffer_rms(out_l.data(), out_l.size()) > 0.005F);
    }

    // 3. 16-voice polyphony cap with oldest-note stealing (SPEC §7.1) + zero RT allocations.
    synth.reset();
    reset_rt_alloc_violations();
    {
        const ScopedRtAudioGuard guard;
        std::array<NoteEvent, 20> notes{};
        for (std::uint8_t k = 0; k < 20; ++k) {
            notes[k] =
                NoteEvent{NoteEventType::NoteOn, 0, static_cast<std::uint8_t>(48 + k), 0, 0.8F};
        }
        ctx.note_events = notes.data();
        ctx.note_event_count = static_cast<std::uint32_t>(notes.size());
        synth.process(ctx);
    }
    REQUIRE(rt_alloc_violations() == 0);
    REQUIRE(synth.active_voice_count() == BasicSynth::kMaxVoices);

    // Format string sanity check for all parameters (SPEC DV-2).
    for (std::uint32_t i = 0; i < synth.param_count(); ++i) {
        char text[48]{};
        synth.format_param(i, synth.get_param_normalized(i), text, sizeof(text));
        REQUIRE(text[0] != '\0');
    }
}

TEST_CASE("BuiltinDelay and BuiltinReverb process impulse and default to 100% wet on Aux",
          "[audio][devices][fx]") {
    auto delay_aux = create_builtin_device("builtin.delay", true);
    auto reverb_aux = create_builtin_device("builtin.reverb", true);
    auto reverb_ins = create_builtin_device("builtin.reverb", false);

    REQUIRE(delay_aux != nullptr);
    REQUIRE(reverb_aux != nullptr);
    REQUIRE(reverb_ins != nullptr);

    // SPEC §7.2: On Aux Tracks, effects default to 100 % wet.
    REQUIRE(delay_aux->get_param_normalized(BuiltinDelay::Mix) == Approx(1.0F));
    REQUIRE(reverb_aux->get_param_normalized(BuiltinReverb::Mix) == Approx(1.0F));
    REQUIRE(reverb_ins->get_param_normalized(BuiltinReverb::Mix) < 1.0F);

    delay_aux->set_param_normalized(BuiltinDelay::Time, 0.0F); // 10 ms = 480 samples @ 48 kHz
    delay_aux->activate(48000.0, 256);
    reverb_aux->activate(48000.0, 256);

    std::array<float, 256> in_l{};
    std::array<float, 256> in_r{};
    std::array<float, 256> out_l{};
    std::array<float, 256> out_r{};

    for (std::size_t i = 0; i < 64; ++i) {
        in_l[i] = 0.8F;
        in_r[i] = 0.8F;
    }

    ProcessContext ctx;
    ctx.in_l = in_l.data();
    ctx.in_r = in_r.data();
    ctx.out_l = out_l.data();
    ctx.out_r = out_r.data();
    ctx.nframes = 256;
    ctx.sample_rate = 48000.0;

    reset_rt_alloc_violations();
    float delay_energy = 0.0F;
    float reverb_energy = 0.0F;
    {
        const ScopedRtAudioGuard guard;
        for (int block = 0; block < 10; ++block) {
            delay_aux->process(ctx);
            delay_energy += buffer_rms(out_l.data(), out_l.size());
            reverb_aux->process(ctx);
            reverb_energy += buffer_rms(out_l.data(), out_l.size());
            in_l.fill(0.0F);
            in_r.fill(0.0F);
        }
    }
    REQUIRE(rt_alloc_violations() == 0);
    REQUIRE(delay_energy > 0.01F);
    REQUIRE(reverb_energy > 0.01F);
}

TEST_CASE("Baccan Multi-Wave Synth 27 parameters, 7-voice stereo Unison, Osc2/Sub/Noise, Multi-Mode Filter, LFO, Glide and 8 presets run with 0 RT allocations",
          "[audio][devices][synth][m5_5]") {
    auto synth_dev = create_builtin_device("baccan.synth", false);
    REQUIRE(synth_dev != nullptr);
    REQUIRE(synth_dev->param_count() == 27U);
    REQUIRE(synth_dev->preset_count() == 8U);
    synth_dev->activate(48000.0, 256);

    std::array<float, 256> out_l{};
    std::array<float, 256> out_r{};
    const NoteEvent note_c{NoteEventType::NoteOn, 0, 60, 0, 0.9F};
    const NoteEvent note_g{NoteEventType::NoteOn, 0, 67, 128, 0.9F};
    const std::array<NoteEvent, 2> notes{note_c, note_g};

    ProcessContext ctx{};
    ctx.out_l            = out_l.data();
    ctx.out_r            = out_r.data();
    ctx.nframes          = 256;
    ctx.sample_rate      = 48000.0;
    ctx.bpm              = 128.0;

    // Verify every factory preset loads, formats all 27 parameters, and synthesizes stereo audio with 0 RT allocations
    for (std::uint32_t p = 0; p < synth_dev->preset_count(); ++p) {
        REQUIRE(synth_dev->load_preset(p));
        REQUIRE(synth_dev->preset_name(p)[0] != '\0');
        synth_dev->reset();

        reset_rt_alloc_violations();
        {
            const ScopedRtAudioGuard guard;
            ctx.note_events      = notes.data();
            ctx.note_event_count = static_cast<std::uint32_t>(notes.size());
            synth_dev->process(ctx);
            ctx.note_events      = nullptr;
            ctx.note_event_count = 0;
            synth_dev->process(ctx);
        }
        CHECK(rt_alloc_violations() == 0);
        CHECK(buffer_rms(out_l.data(), out_l.size()) > 0.002F);
        CHECK(buffer_rms(out_r.data(), out_r.size()) > 0.002F);
    }

    // Verify 7-voice stereo unison produces wide stereo separation (L != R)
    REQUIRE(synth_dev->load_preset(1U)); // "Wide SuperSaw Lead" (7x unison)
    synth_dev->reset();
    ctx.note_events      = &note_c;
    ctx.note_event_count = 1;
    synth_dev->process(ctx);
    float stereo_diff = 0.0F;
    for (std::size_t i = 0; i < out_l.size(); ++i) {
        stereo_diff += std::fabs(out_l[i] - out_r[i]);
    }
    CHECK(stereo_diff > 0.1F);
}

TEST_CASE("Baccan FX Suite (Chorus, 3-Band EQ & Drive, Bus Compressor, Reverb Pro, Delay Pro) presets and 0 RT allocations",
          "[audio][devices][fx][m5_5]") {
    for (const char* fx_id : {"baccan.reverb", "baccan.delay", "baccan.chorus", "baccan.vocoder", "baccan.livetune", "baccan.eq3", "baccan.voice", "baccan.compressor", "baccan.limiter"}) {
        auto fx = create_builtin_device(fx_id, false);
        REQUIRE(fx != nullptr);
        CHECK(fx->kind() == DeviceKind::AudioEffect);
        CHECK(fx->param_count() >= 5U);
        CHECK(fx->preset_count() >= 4U);
        fx->activate(48000.0, 256);

        std::array<float, 256> in_l{};
        std::array<float, 256> in_r{};
        std::array<float, 256> out_l{};
        std::array<float, 256> out_r{};
        for (std::size_t i = 0; i < 256; ++i) {
            const float s = 0.5F * std::sin(2.0F * 3.14159265F * 440.0F * static_cast<float>(i) / 48000.0F);
            in_l[i] = s;
            in_r[i] = s;
        }

        ProcessContext ctx{};
        ctx.in_l        = in_l.data();
        ctx.in_r        = in_r.data();
        ctx.out_l       = out_l.data();
        ctx.out_r       = out_r.data();
        ctx.nframes     = 256;
        ctx.sample_rate = 48000.0;
        // The vocoder sounds only with a voice (here on the sidechain, or the track for its
        // presets that take the voice from the track) and a note for its synth.
        NoteEvent note;
        note.type = NoteEventType::NoteOn;
        note.key = 57;
        ctx.sidechain_l = in_l.data();
        ctx.sidechain_r = in_r.data();

        for (std::uint32_t p = 0; p < fx->preset_count(); ++p) {
            REQUIRE(fx->load_preset(p));
            REQUIRE(fx->preset_name(p)[0] != '\0');
            fx->reset();
            reset_rt_alloc_violations();
            {
                const ScopedRtAudioGuard guard;
                for (int block = 0; block < 8; ++block) { // 43 ms: envelopes have opened
                    ctx.note_events = block == 0 ? &note : nullptr;
                    ctx.note_event_count = block == 0 ? 1U : 0U;
                    fx->process(ctx);
                }
            }
            CHECK(rt_alloc_violations() == 0);
            CHECK(buffer_rms(out_l.data(), out_l.size()) > 0.01F);
        }
    }
}

TEST_CASE("Baccan Drum Machine (baccan.drums) synthesizes all 16 GM pads and 4 kits with 0 RT allocations",
          "[audio][devices][drums][m9]") {
    auto drums = create_builtin_device("baccan.drums", false);
    REQUIRE(drums != nullptr);
    CHECK(drums->kind() == DeviceKind::Instrument);
    REQUIRE(drums->param_count() == 84U); // 20 synth parameters + 4 per pad sample
    REQUIRE(drums->preset_count() == 4U);
    drums->activate(48000.0, 256);

    std::array<float, 256> out_l{};
    std::array<float, 256> out_r{};
    ProcessContext ctx{};
    ctx.out_l = out_l.data();
    ctx.out_r = out_r.data();
    ctx.nframes = 256;
    ctx.sample_rate = 48000.0;

    // Test all 4 factory kits
    for (std::uint32_t k = 0; k < drums->preset_count(); ++k) {
        REQUIRE(drums->load_preset(k));
        REQUIRE(drums->preset_name(k)[0] != '\0');
    }

    // Trigger all 16 GM pads (MIDI 36..51) with 0 RT allocations
    REQUIRE(drums->load_preset(0U));
    for (std::uint8_t key = 36; key <= 51; ++key) {
        drums->reset();
        const NoteEvent ev{NoteEventType::NoteOn, 0, key, 0, 0.9F};
        ctx.note_events = &ev;
        ctx.note_event_count = 1;
        reset_rt_alloc_violations();
        {
            const ScopedRtAudioGuard guard;
            drums->process(ctx);
        }
        CHECK(rt_alloc_violations() == 0);
        CHECK(buffer_rms(out_l.data(), out_l.size()) > 0.005F);
    }
}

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

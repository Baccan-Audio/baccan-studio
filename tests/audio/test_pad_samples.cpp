// Drum pad samples on the audio side (ROADMAP M29): what a pad renders, swapping
// audio while it plays, and real-time safety. Everything here renders offline, nothing is heard.

#include "pad_sample_test_utils.hpp"

#include "audio/audio_engine.hpp"
#include "audio/devices/device.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "core/command_bus.hpp"
#include "core/param_text.hpp"
#include "core/project_session.hpp"
#include "core/sample_processing.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <numbers>
#include <set>
#include <thread>
#include <vector>

using namespace baccan;
using namespace baccan::audio;
using baccan::test::TempDir;
using Catch::Approx;

namespace {

constexpr std::uint32_t kBlock = 256;
// baccan.drums parameter ids
constexpr std::uint32_t kKickLevel = 3;
constexpr std::uint32_t kDrive = 17;
constexpr std::uint32_t kMasterTone = 18;
constexpr std::uint32_t sample_param(std::uint32_t pad, std::uint32_t which) { return 20 + pad * 4 + which; }

struct Render {
    std::vector<float> l;
    std::vector<float> r;
};

/// The drum machine with the master section as neutral as it gets: no drive, widest tone filter
/// (the default master gain is 0 dB).
std::unique_ptr<AudioDevice> make_drums() {
    auto drums = create_builtin_device("baccan.drums");
    REQUIRE(drums != nullptr);
    drums->set_param_normalized(kDrive, 0.0F);
    drums->set_param_normalized(kMasterTone, 1.0F);
    drums->activate(48000.0, kBlock);
    return drums;
}

/// Renders `blocks` blocks, triggering `key` at the start of the first one.
Render play(AudioDevice& drums, std::uint8_t key, std::uint32_t blocks, float velocity = 1.0F) {
    Render out;
    out.l.resize(static_cast<std::size_t>(blocks) * kBlock);
    out.r.resize(out.l.size());
    const NoteEvent on{NoteEventType::NoteOn, 0, key, 0, velocity};
    for (std::uint32_t b = 0; b < blocks; ++b) {
        ProcessContext ctx{};
        ctx.out_l = out.l.data() + static_cast<std::size_t>(b) * kBlock;
        ctx.out_r = out.r.data() + static_cast<std::size_t>(b) * kBlock;
        ctx.nframes = kBlock;
        ctx.sample_rate = 48000.0;
        ctx.note_events = b == 0 ? &on : nullptr;
        ctx.note_event_count = b == 0 ? 1U : 0U;
        reset_rt_alloc_violations();
        {
            const ScopedRtAudioGuard guard;
            drums.process(ctx);
        }
        CHECK(rt_alloc_violations() == 0);
    }
    return out;
}

/// What the kit's master section makes of a pad's raw signal with drive 0 and tone 1: the group
/// level, then the one-pole low-pass at 18 kHz.
std::vector<float> through_master(const std::vector<float>& raw, float group_level) {
    const float coeff = 1.0F - std::exp(-2.0F * std::numbers::pi_v<float> * 18000.0F / 48000.0F);
    std::vector<float> out(raw.size());
    float state = 0.0F;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        state += coeff * (raw[i] * group_level - state);
        out[i] = state;
    }
    return out;
}

float max_difference(const std::vector<float>& a, const std::vector<float>& b) {
    REQUIRE(a.size() == b.size());
    float worst = 0.0F;
    for (std::size_t i = 0; i < a.size(); ++i) {
        worst = std::max(worst, std::fabs(a[i] - b[i]));
    }
    return worst;
}

float kick_group_level(const AudioDevice& drums) {
    return drums.get_param_normalized(kKickLevel) * 1.15F;
}

} // namespace

TEST_CASE("A pad with a sample renders that sample, frame for frame", "[audio][pads]") {
    auto drums = make_drums();
    const auto sample = test::sine_sample(600, 0.5F);
    drums->set_sample_slot(0, sample);
    CHECK(drums->sample_slot(0) == sample);

    const Render out = play(*drums, 36, 4, 0.8F);
    std::vector<float> raw_l(out.l.size(), 0.0F);
    std::vector<float> raw_r(out.l.size(), 0.0F);
    for (std::size_t i = 0; i < sample->frame_count(); ++i) {
        raw_l[i] = 0.8F * sample->samples_l[i];
        raw_r[i] = 0.8F * sample->samples_r[i];
    }
    const float level = kick_group_level(*drums);
    CHECK(max_difference(out.l, through_master(raw_l, level)) < 1.0e-5F);
    CHECK(max_difference(out.r, through_master(raw_r, level)) < 1.0e-5F);
    CHECK(*std::max_element(out.l.begin(), out.l.end()) > 0.3F);
}

TEST_CASE("Clearing a pad gives back exactly the synth voice", "[audio][pads]") {
    auto fresh = make_drums();
    const Render synth = play(*fresh, 36, 3);

    auto drums = make_drums();
    drums->set_sample_slot(0, test::step_sample(600));
    drums->set_sample_slot(0, nullptr);
    CHECK(drums->sample_slot(0) == nullptr);
    const Render cleared = play(*drums, 36, 3);
    CHECK(max_difference(cleared.l, synth.l) == 0.0F);
    CHECK(max_difference(cleared.r, synth.r) == 0.0F);

    drums->reset();
    drums->set_sample_slot(0, test::step_sample(600));
    CHECK(max_difference(play(*drums, 36, 3).l, synth.l) > 0.1F);
    // Other pads are not affected by this pad's sample.
    auto reference = make_drums();
    auto loaded = make_drums();
    loaded->set_sample_slot(0, test::step_sample(600));
    CHECK(max_difference(play(*loaded, 42, 2).l, play(*reference, 42, 2).l) == 0.0F);
    // An empty buffer counts as none.
    drums->set_sample_slot(0, std::make_shared<core::AudioClipBuffer>());
    CHECK(drums->sample_slot(0) == nullptr);
}

TEST_CASE("Pad sample parameters: gain, tune, start and decay", "[audio][pads][params]") {
    const auto sample = test::sine_sample(960, 0.25F);
    const auto expect = [&](AudioDevice& drums, const std::vector<float>& raw, const Render& out) {
        CHECK(max_difference(out.l, through_master(raw, kick_group_level(drums))) < 1.0e-5F);
    };
    const std::size_t total = 5U * kBlock;

    SECTION("gain") {
        auto drums = make_drums();
        drums->set_sample_slot(0, sample);
        drums->set_param_normalized(sample_param(0, 0), 0.625F); // +6 dB
        std::vector<float> raw(total, 0.0F);
        const float gain = std::pow(10.0F, 6.0F / 20.0F);
        for (std::size_t i = 0; i < sample->frame_count(); ++i) {
            raw[i] = gain * sample->samples_l[i];
        }
        expect(*drums, raw, play(*drums, 36, 5));
    }
    SECTION("tune an octave up plays twice as fast") {
        auto drums = make_drums();
        drums->set_sample_slot(0, sample);
        drums->set_param_normalized(sample_param(0, 1), 0.75F); // +12 st
        std::vector<float> raw(total, 0.0F);
        for (std::size_t i = 0; i * 2 < sample->frame_count(); ++i) {
            raw[i] = sample->samples_l[i * 2];
        }
        expect(*drums, raw, play(*drums, 36, 5));
    }
    SECTION("a sample at another rate keeps its pitch") {
        auto drums = make_drums();
        const auto low = test::sine_sample(480, 0.25F, 200.0, 24000);
        drums->set_sample_slot(0, low);
        std::vector<float> raw(total, 0.0F);
        for (std::size_t i = 0; i < 2 * low->frame_count(); ++i) {
            const std::size_t a = i / 2;
            const std::size_t b = std::min(a + 1, low->frame_count() - 1);
            raw[i] = (i % 2 == 0) ? low->samples_l[a] : 0.5F * (low->samples_l[a] + low->samples_l[b]);
        }
        expect(*drums, raw, play(*drums, 36, 5));
    }
    SECTION("start skips into the sample behind a 1 ms fade") {
        auto drums = make_drums();
        const auto step = test::step_sample(960);
        drums->set_sample_slot(0, step);
        drums->set_param_normalized(sample_param(0, 2), 0.5F);
        const Render out = play(*drums, 36, 5);
        const float level = kick_group_level(*drums) * 0.25F;
        CHECK(std::fabs(out.l[0]) < 1.0e-6F);       // starts from silence
        CHECK(out.l[200] == Approx(level));         // past the fade
        CHECK(out.l[470] == Approx(level));         // 480 frames remain
        CHECK(std::fabs(out.l[520]) < 1.0e-3F);     // and then it is over
        drums->reset();
        drums->set_param_normalized(sample_param(0, 2), 1.0F); // at the very end: no crash
        (void)play(*drums, 36, 2);
    }
    SECTION("decay fades the hit out by 60 dB over the shown time") {
        auto drums = make_drums();
        drums->set_sample_slot(0, test::step_sample(48000));
        char shown[32]{};
        float norm = 0.0F;
        const auto format = [&drums](float v, char* buf, std::size_t n) {
            drums->format_param(sample_param(0, 3), v, buf, n);
        };
        REQUIRE(core::parse_param_text(format, "100 ms", norm));
        drums->format_param(sample_param(0, 3), norm, shown, sizeof shown);
        CHECK(std::string_view(shown) == "100 ms");
        drums->set_param_normalized(sample_param(0, 3), norm);
        const Render out = play(*drums, 36, 24); // 128 ms
        const float level = kick_group_level(*drums) * 0.25F;
        CHECK(out.l[2400] == Approx(level * std::pow(10.0F, -1.5F)).epsilon(0.03)); // 50 ms: -30 dB
        CHECK(std::fabs(out.l[4799]) < level * 0.0012F);
        CHECK(std::fabs(out.l.back()) < level * 0.0002F);                          // under -74 dB
        // "Full" plays the whole sample.
        drums->set_param_normalized(sample_param(0, 3), 1.0F);
        drums->reset();
        drums->format_param(sample_param(0, 3), 1.0F, shown, sizeof shown);
        CHECK(std::string_view(shown) == "Full");
        CHECK(play(*drums, 36, 24).l[4799] == Approx(level));
    }
}

TEST_CASE("Drum parameters are self-describing and uniquely named", "[audio][pads][params]") {
    auto drums = create_builtin_device("baccan.drums");
    REQUIRE(drums->sample_slot_count() == 16U);
    REQUIRE(drums->param_count() == 20U + 16U * 4U);
    std::set<std::string> names;
    std::array<int, 16> per_pad{};
    for (std::uint32_t i = 0; i < drums->param_count(); ++i) {
        const ParamInfo info = drums->param_info(i);
        CHECK(info.id == i);
        CHECK(names.insert(info.name).second);
        if (info.sample_slot >= 0) {
            REQUIRE(info.sample_slot < 16);
            ++per_pad[static_cast<std::size_t>(info.sample_slot)];
            const std::string name = info.name;
            const auto pad = static_cast<std::uint32_t>(info.sample_slot);
            CHECK(name.starts_with(std::string(drums->sample_slot_name(pad)) + " Sample "));
        } else {
            CHECK(i < 20U);
        }
    }
    for (const int n : per_pad) {
        CHECK(n == 4);
    }
    for (std::uint32_t pad = 0; pad < 16; ++pad) {
        CHECK(drums->sample_slot_key(pad) == 36 + pad);
    }
    // A factory kit is about the synth voices: pad sample settings stay.
    drums->set_param_normalized(sample_param(5, 1), 0.9F);
    REQUIRE(drums->load_preset(1));
    CHECK(drums->get_param_normalized(sample_param(5, 1)) == 0.9F);
    CHECK(drums->get_param_normalized(sample_param(0, 0)) == 0.5F);
}

TEST_CASE("Swapping pad samples while they ring never allocates or frees on the audio thread",
          "[audio][pads][rt]") {
    auto drums = make_drums();
    std::array<float, kBlock> l{};
    std::array<float, kBlock> r{};
    std::array<NoteEvent, 16> notes{};
    for (std::uint8_t i = 0; i < 16; ++i) {
        notes[i] = NoteEvent{NoteEventType::NoteOn, 0, static_cast<std::uint8_t>(36 + i), 0, 0.9F};
        drums->set_sample_slot(i, test::sine_sample(20000));
    }
    ProcessContext ctx{};
    ctx.out_l = l.data();
    ctx.out_r = r.data();
    ctx.nframes = kBlock;
    ctx.sample_rate = 48000.0;
    reset_rt_alloc_violations();
    for (int block = 0; block < 400; ++block) {
        // "UI side", between blocks: replace and clear pads whose voices are ringing. The old
        // buffers have no other owner, so reading one of them again would be a use after free.
        const auto pad = static_cast<std::uint32_t>(block % 16);
        drums->set_sample_slot(pad, block % 3 == 0 ? nullptr : test::sine_sample(3000 + block));
        ctx.note_events = notes.data();
        ctx.note_event_count = block % 4 == 0 ? 16U : 0U;
        {
            const ScopedRtAudioGuard guard;
            drums->process(ctx);
        }
        for (const float v : l) {
            REQUIRE(std::isfinite(v));
        }
    }
    CHECK(rt_alloc_violations() == 0);
}

TEST_CASE("Replaced pad audio is released outside the audio thread", "[audio][pads][rt]") {
    auto drums = make_drums();
    std::weak_ptr<const core::AudioClipBuffer> first;
    {
        auto a = test::step_sample(48000);
        first = a;
        drums->set_sample_slot(0, std::move(a));
    }
    (void)play(*drums, 36, 1); // the audio thread adopts it and plays it
    drums->set_sample_slot(0, test::step_sample(100));
    CHECK_FALSE(first.expired()); // still in use until the next block
    (void)play(*drums, 36, 1);    // ...which hands it back
    CHECK_FALSE(first.expired()); // the audio thread released nothing itself
    drums->set_sample_slot(1, nullptr); // the next non-real-time call frees it
    CHECK(first.expired());

    // Publishing twice between two blocks does not leak or free anything the audio thread holds.
    std::weak_ptr<const core::AudioClipBuffer> skipped;
    {
        auto b = test::step_sample(100);
        skipped = b;
        drums->set_sample_slot(2, std::move(b));
    }
    drums->set_sample_slot(2, test::step_sample(100));
    CHECK(skipped.expired());

    // The host assigns on every project change: the same audio again publishes nothing.
    const auto same = test::step_sample(100);
    drums->set_sample_slot(3, same);
    (void)play(*drums, 36, 1);
    const long holders = same.use_count();
    drums->set_sample_slot(3, same);
    CHECK(same.use_count() == holders);
}

TEST_CASE("Pad samples can change while another thread renders", "[audio][pads][rt]") {
    auto drums = make_drums();
    std::atomic<bool> running{true};
    std::thread audio([&] {
        std::array<float, 64> l{};
        std::array<float, 64> r{};
        std::uint32_t n = 0;
        while (running.load(std::memory_order_relaxed)) {
            const NoteEvent on{NoteEventType::NoteOn, 0, static_cast<std::uint8_t>(36 + (n % 4)), 0, 0.7F};
            ProcessContext ctx{};
            ctx.out_l = l.data();
            ctx.out_r = r.data();
            ctx.nframes = 64;
            ctx.sample_rate = 48000.0;
            ctx.note_events = &on;
            ctx.note_event_count = (n++ % 3) == 0 ? 1U : 0U;
            const ScopedRtAudioGuard guard;
            drums->process(ctx);
        }
    });
    for (int i = 0; i < 3000; ++i) {
        const auto pad = static_cast<std::uint32_t>(i % 4);
        drums->set_sample_slot(pad, i % 5 == 0 ? nullptr : test::sine_sample(64 + (i % 200)));
    }
    running.store(false);
    audio.join();
    SUCCEED();
}

// ---- Through the project and the engine -------------------------------------------------------

namespace {

struct Rig {
    AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    std::uint32_t track = 0;

    Rig() {
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        engine.graph().prepare(48000.0, kBlock);
        track = bus.create_track(core::TrackCategory::Instrument, "Drums", 0xE0A030FF, "baccan.drums");
        REQUIRE(bus.set_device_param(track, -1, kDrive, 0.0F));
        REQUIRE(bus.set_device_param(track, -1, kMasterTone, 1.0F));
        engine.sync_from_project(bus.model());
    }
    AudioDevice* drums() { return engine.graph().find_strip(track)->instrument(); }
    std::vector<float> run(std::uint32_t blocks) {
        std::vector<float> l(static_cast<std::size_t>(blocks) * kBlock);
        std::vector<float> r(l.size());
        for (std::uint32_t b = 0; b < blocks; ++b) {
            engine.process_block(l.data() + static_cast<std::size_t>(b) * kBlock,
                                 r.data() + static_cast<std::size_t>(b) * kBlock, kBlock);
        }
        return l;
    }
};

} // namespace

TEST_CASE("The engine plays a pad sample from the project, and undo restores the synth voice",
          "[audio][pads][engine]") {
    TempDir dir("render");
    const auto wav = test::write_float_wav(dir.path / "step.wav", *test::step_sample(24000));
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t track =
        bus.create_track(core::TrackCategory::Instrument, "Drums", 0xE0A030FF, "baccan.drums");
    REQUIRE(bus.set_device_param(track, -1, kDrive, 0.0F));
    const std::uint32_t clip = bus.create_midi_clip(track, "beat", 0.0, 2.0);
    REQUIRE(bus.add_midi_note(track, clip, 36, 127, 0.0, 0.5) != 0);

    const auto render = [&](const char* name) {
        const auto file = dir.path / name;
        REQUIRE(AudioEngine::render_offline_to_wav(bus.model(), file, 0.5, 48000));
        const auto buf = core::load_wav_file(file);
        REQUIRE(buf != nullptr);
        return buf->samples_l;
    };
    const auto flatness = [](const std::vector<float>& v) {
        const auto [lo, hi] = std::minmax_element(v.begin() + 2000, v.begin() + 10000);
        return std::pair(*lo, *hi);
    };

    const auto synth = render("synth.wav");
    REQUIRE(bus.set_sample_slot(track, core::make_sample_slot(0, wav)));
    const auto sampled = render("sampled.wav");
    const auto [lo, hi] = flatness(sampled);
    CHECK(lo > 0.05F); // the constant level of the sample
    CHECK(hi - lo < 2.0e-3F);

    REQUIRE(bus.undo());
    const auto undone = render("undone.wav");
    CHECK(max_difference(undone, synth) == 0.0F);
}

TEST_CASE("Live pad edits reach the engine without cutting ringing hits or allocating",
          "[audio][pads][engine][rt]") {
    TempDir dir("live");
    const auto wav = test::write_float_wav(dir.path / "step.wav", *test::step_sample(96000));
    Rig rig;
    REQUIRE(rig.bus.set_sample_slot(rig.track, core::make_sample_slot(0, wav)));
    (void)rig.run(1); // the plan (and the strip) are live
    CHECK(rig.drums()->sample_slot(0) != nullptr);
    reset_rt_alloc_violations();
    rig.engine.submit_command(EngineCommand::make_note_on(rig.track, 36, 1.0F));
    const float level = std::fabs(rig.run(8).back());
    REQUIRE(level > 0.05F);

    // Unrelated edits re-sync the whole project: the ringing sample must carry on.
    REQUIRE(rig.bus.set_strip_pan(rig.track, 0.0F));
    REQUIRE(rig.bus.set_track_color(rig.track, 0x336699FFU));
    REQUIRE(rig.bus.set_sample_slot(rig.track, core::make_sample_slot(1, wav))); // another pad
    CHECK(std::fabs(rig.run(8).back()) == Approx(level).epsilon(0.01));

    // Clearing the playing pad stops it; its synth voice is back for the next hit.
    REQUIRE(rig.bus.clear_sample_slot(rig.track, 0));
    CHECK(std::fabs(rig.run(40).back()) < level * 0.05F);
    CHECK(rig.drums()->sample_slot(0) == nullptr);
    REQUIRE(rig.bus.undo());
    CHECK(rig.drums()->sample_slot(0) != nullptr);
    rig.engine.submit_command(EngineCommand::make_note_on(rig.track, 36, 1.0F));
    CHECK(std::fabs(rig.run(8).back()) == Approx(level).epsilon(0.01));
    CHECK(rt_alloc_violations() == 0);
}

TEST_CASE("Undoing the first change of a drum parameter restores the device", "[audio][pads][params]") {
    Rig rig;
    const std::uint32_t id = sample_param(0, 1);
    CHECK(rig.drums()->get_param_normalized(id) == 0.5F);
    REQUIRE(rig.bus.set_device_param(rig.track, -1, id, 0.75F));
    CHECK(rig.drums()->get_param_normalized(id) == 0.75F);
    REQUIRE(rig.bus.undo()); // the model no longer lists the parameter: it is at its default
    CHECK(rig.drums()->get_param_normalized(id) == 0.5F);
    REQUIRE(rig.bus.redo());
    CHECK(rig.drums()->get_param_normalized(id) == 0.75F);
    // The synth voice parameters behave the same way.
    REQUIRE(rig.bus.set_device_param(rig.track, -1, 0, 0.9F));
    REQUIRE(rig.bus.undo());
    CHECK(rig.drums()->get_param_normalized(0) == 0.30F);
}

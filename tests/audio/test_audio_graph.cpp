#include "audio/audio_engine.hpp"
#include "audio/audio_graph.hpp"
#include "audio/device_presets.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "core/command_bus.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <thread>

using namespace baccan::audio;
using Catch::Approx;

TEST_CASE("AudioGraph rejects Aux-to-Aux sends and routing cycles (SPEC RO-2, RO-3)",
          "[audio][graph]") {
    REQUIRE_FALSE(AudioGraph::has_routing_cycle({{1, 2}, {2, 3}}));
    REQUIRE(AudioGraph::has_routing_cycle({{1, 1}}));
    REQUIRE(AudioGraph::has_routing_cycle({{1, 2}, {2, 1}}));
    REQUIRE(AudioGraph::has_routing_cycle({{1, 2}, {2, 3}, {3, 1}}));

    AudioGraph graph;
    const std::uint32_t src_id = graph.add_track(TrackKind::Instrument, "Synth");
    const std::uint32_t aux1_id = graph.add_track(TrackKind::Aux, "Aux 1");
    const std::uint32_t aux2_id = graph.add_track(TrackKind::Aux, "Aux 2");

    // Valid: Source -> Aux
    REQUIRE(graph.configure_send(src_id, 0, aux1_id, -6.0F, false, true));

    // Invalid: Aux -> Aux (rejected by RO-2 / RO-3)
    REQUIRE_FALSE(graph.configure_send(aux1_id, 0, aux2_id, 0.0F, false, true));

    // Invalid: Source -> Source
    REQUIRE_FALSE(graph.configure_send(src_id, 1, src_id, 0.0F, false, true));

    // Invalid: Master -> Aux
    REQUIRE_FALSE(
        graph.configure_send(ChannelStrip::kMasterTrackId, 0, aux1_id, 0.0F, false, true));
}

TEST_CASE("AudioGraph 3-stage routing, Send knob scaling and Pre/Post-Fader behaviour",
          "[audio][graph]") {
    constexpr std::uint32_t kFrames = 128;
    AudioGraph graph;
    Graveyard graveyard;
    graph.prepare(48000.0, kFrames);

    const std::uint32_t src_id = graph.add_track(TrackKind::Audio, "Audio In");
    const std::uint32_t aux_id = graph.add_track(TrackKind::Aux, "Aux Return");

    ChannelStrip* src = graph.find_strip(src_id);
    ChannelStrip* aux = graph.find_strip(aux_id);
    REQUIRE(src != nullptr);
    REQUIRE(aux != nullptr);

    std::array<float, kFrames> ones{};
    ones.fill(0.5F);
    std::array<float, kFrames> out_l{};
    std::array<float, kFrames> out_r{};

    // 1. Send disabled -> Aux receives 0, Master receives only Source (0.5).
    graph.configure_send(src_id, 0, aux_id, 0.0F, false, false);
    src->accumulate_input(ones.data(), ones.data(), kFrames, 1.0F);
    graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
    REQUIRE(aux->meter_snapshot().peak_l == Approx(0.0F));
    REQUIRE(out_l[kFrames - 1] == Approx(0.5F).margin(1e-3F));

    // 2. Send enabled at 0 dB (unity) -> Aux receives 0.5, Master sums Source (0.5) + Aux (0.5)
    // = 1.0.
    graph.configure_send(src_id, 0, aux_id, 0.0F, false, true);
    src->accumulate_input(ones.data(), ones.data(), kFrames, 1.0F);
    graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
    const float aux_peak_0db = aux->meter_snapshot().peak_l;
    REQUIRE(aux_peak_0db == Approx(0.5F).margin(1e-3F));
    REQUIRE(out_l[kFrames - 1] == Approx(1.0F).margin(1e-3F));

    // 3. Send knob scaled to -6.0 dB (~0.501187x) -> Aux peak scales down by half!
    aux->reset_meter();
    graph.apply_command_rt(EngineCommand::make_send_gain_db(src_id, 0, -6.0F));
    src->accumulate_input(ones.data(), ones.data(), kFrames, 1.0F);
    graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
    const float expected_aux = 0.5F * ChannelStrip::db_to_linear(-6.0F);
    REQUIRE(aux->meter_snapshot().peak_l == Approx(expected_aux).margin(1e-3F));

    // 4. Post-fader vs Pre-fader send when Source fader is pulled to -60 dB (-inf):
    // First pull Source fader to -60 dB and run a few blocks so the fader smoother settles to 0.
    graph.apply_command_rt(EngineCommand::make_strip_gain_db(src_id, -60.0F));
    for (int i = 0; i < 16; ++i) {
        src->accumulate_input(ones.data(), ones.data(), kFrames, 1.0F);
        graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
    }
    aux->reset_meter();
    src->accumulate_input(ones.data(), ones.data(), kFrames, 1.0F);
    graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
    // Post-fader send is silent when Source fader is at -inf.
    REQUIRE(aux->meter_snapshot().peak_l < 1e-3F);

    // Switch Send to Pre-Fader: Aux receives signal even with Source fader at -inf!
    graph.apply_command_rt(EngineCommand::make_send_pre_fader(src_id, 0, true));
    aux->reset_meter();
    src->accumulate_input(ones.data(), ones.data(), kFrames, 1.0F);
    graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
    REQUIRE(aux->meter_snapshot().peak_l == Approx(expected_aux).margin(1e-3F));
}

TEST_CASE("AudioGraph atomic plan swap retires removed tracks to Graveyard with 0 RT allocations",
          "[audio][graph][rt]") {
    constexpr std::uint32_t kFrames = 128;
    AudioGraph graph;
    Graveyard graveyard;
    graph.prepare(48000.0, kFrames);

    const std::uint32_t t1 = graph.add_track(TrackKind::Instrument, "Track 1");
    const std::uint32_t t2 = graph.add_track(TrackKind::Instrument, "Track 2");
    REQUIRE(graph.remove_track(t2));

    std::array<float, kFrames> out_l{};
    std::array<float, kFrames> out_r{};

    reset_rt_alloc_violations();
    {
        const ScopedRtAudioGuard guard;
        graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
    }
    REQUIRE(rt_alloc_violations() == 0);
    REQUIRE(graveyard.pending_count() >= 2); // Old plan + removed Track 2
    REQUIRE(graveyard.drain() >= 2);
    REQUIRE(graph.find_strip(t1) != nullptr);
    REQUIRE(graph.find_strip(t2) == nullptr);
}

TEST_CASE("Plugin editor closes on the graph owner before retirement; destruction stays on that thread",
          "[audio][graph][plugins]") {
    struct Probe final : AudioDevice {
        explicit Probe(std::thread::id& destroyed) : destroyed(destroyed) {}
        ~Probe() override { destroyed = std::this_thread::get_id(); }
        const char* id() const noexcept override { return "test.plugin"; }
        const char* name() const noexcept override { return "Test plugin"; }
        const char* format_name() const noexcept override { return "clap"; }
        DeviceKind kind() const noexcept override { return DeviceKind::AudioEffect; }
        void activate(double, std::uint32_t) noexcept override {}
        void reset() noexcept override {}
        void process(const ProcessContext&) noexcept override {}
        std::uint32_t param_count() const noexcept override { return 0; }
        ParamInfo param_info(std::uint32_t) const noexcept override { return {}; }
        float get_param_normalized(std::uint32_t) const noexcept override { return 0; }
        void set_param_normalized(std::uint32_t, float) noexcept override {}
        void format_param(std::uint32_t, float, char*, std::size_t) const noexcept override {}
        void detach_gui() noexcept override { detached = true; }
        std::thread::id& destroyed;
        bool detached = false;
    };

    std::thread::id destroyed;
    const auto owner = std::this_thread::get_id();
    AudioGraph graph;
    Graveyard graveyard;
    auto device = std::make_unique<Probe>(destroyed);
    const auto* probe = device.get();
    const auto track = graph.add_track(TrackKind::Audio, "FX");
    REQUIRE(graph.set_track_insert(track, 0, std::move(device)));
    graph.swap_pending_plan_rt(graveyard);
    int closed = 0;
    graph.set_before_device_retired([&](AudioDevice& retiring) {
        CHECK(&retiring == probe);
        CHECK(std::this_thread::get_id() == owner);
        CHECK_FALSE(probe->detached);
        ++closed;
    });
    SECTION("replacing a slot") { REQUIRE(graph.set_track_insert(track, 0, nullptr)); }
    SECTION("sync removing a track") { graph.sync_from_project(baccan::core::ProjectModel{}); }
    REQUIRE(closed == 1);
    CHECK(probe->detached);
    CHECK(destroyed == std::thread::id{});

    // Saturate the owner lane with harmless markers. The active plan must retain the retired
    // plugin until the next callback can hand it to the owner, not fall back to the worker lane.
    int marker = 0;
    const auto ignore = [](void*) noexcept {};
    while (graveyard.retire_item({&marker, ignore, true})) {}
    reset_rt_alloc_violations();
    {
        const ScopedRtAudioGuard guard;
        graph.swap_pending_plan_rt(graveyard);
    }
    CHECK(rt_alloc_violations() == 0);
    std::thread([&] { graveyard.drain(); }).join();
    CHECK(destroyed == std::thread::id{});
    CHECK(graveyard.drain_owner() > 0);
    CHECK(destroyed == std::thread::id{});
    graph.swap_pending_plan_rt(graveyard);
    CHECK(graveyard.drain_owner() == 1);
    CHECK(destroyed == owner);
}

TEST_CASE("AudioGraph multi-core Stage 1 matches single-core bit-identically with 0 RT allocations",
          "[audio][graph][multicore][m10]") {
    constexpr std::uint32_t kFrames = 256;

    auto render_with_mode = [](bool multicore) {
        AudioGraph graph;
        Graveyard graveyard;
        graph.prepare(48000.0, kFrames);
        graph.set_multicore_enabled(multicore, 3U);

        std::array<std::uint32_t, 4> tids{};
        for (std::size_t i = 0; i < tids.size(); ++i) {
            tids[i] = graph.add_track(TrackKind::Instrument, "Synth");
            graph.set_track_instrument(tids[i], create_builtin_device("builtin.basic_synth", false));
        }

        std::array<float, kFrames> out_l{};
        std::array<float, kFrames> out_r{};

        // Swap pending GraphPlan into active_plan_ before triggering note-on events.
        graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);

        for (std::size_t i = 0; i < tids.size(); ++i) {
            graph.apply_command_rt(EngineCommand::make_note_on(
                tids[i], static_cast<std::uint8_t>(60U + i * 3U), 0.85F));
        }

        reset_rt_alloc_violations();
        {
            const ScopedRtAudioGuard guard;
            graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
        }
        CHECK(rt_alloc_violations() == 0);
        graph.set_multicore_enabled(false);
        graveyard.drain();
        return out_l;
    };

    const auto single = render_with_mode(false);
    const auto multi = render_with_mode(true);

    float energy = 0.0F;
    for (std::size_t i = 0; i < kFrames; ++i) {
        CHECK(multi[i] == Catch::Approx(single[i]).margin(1e-6F));
        energy += single[i] * single[i];
    }
    CHECK(energy > 0.01F);
}

TEST_CASE("two syncs between audio blocks keep alive what the audio thread still uses", "[audio][graph]") {
    using namespace baccan;
    core::CommandBus bus;
    audio::AudioEngine engine; // never started: this thread plays both parts
    engine.graph().prepare(48000.0, 256);
    const std::uint32_t first = bus.create_track(core::TrackCategory::Instrument, "A");
    const std::uint32_t second = bus.create_track(core::TrackCategory::Instrument, "B");
    engine.sync_from_project(bus.model());
    std::array<float, 256> left{};
    std::array<float, 256> right{};
    engine.process_block(left.data(), right.data(), 256); // the audio thread now plays both tracks

    REQUIRE(bus.remove_track(first));
    engine.sync_from_project(bus.model()); // not taken by the audio thread yet
    REQUIRE(bus.remove_track(second));
    engine.sync_from_project(bus.model()); // still the old plan on the audio thread

    // Live MIDI is handled before the next block swaps plans: the strip must still exist.
    engine.set_active_midi_track_id(second);
    const std::array<std::uint8_t, 3> note_on{0x90, 60, 100};
    engine.handle_midi_message_rt(note_on.data(), note_on.size());
    engine.process_block(left.data(), right.data(), 256);
    engine.process_block(left.data(), right.data(), 256);
    engine.graveyard().drain();
    CHECK(engine.graph().find_strip(second) == nullptr);
}

namespace {

/// A plugin that behaves like the CLAP and VST3 hosts: it reports the size it wanted to write.
struct LargeStateDevice final : baccan::audio::AudioDevice {
    explicit LargeStateDevice(std::size_t bytes) : size(bytes) {}
    std::size_t size;
    const char* id() const noexcept override { return "test.large"; }
    const char* name() const noexcept override { return "Large"; }
    baccan::audio::DeviceKind kind() const noexcept override { return baccan::audio::DeviceKind::AudioEffect; }
    void activate(double, std::uint32_t) noexcept override {}
    void reset() noexcept override {}
    void process(const baccan::audio::ProcessContext&) noexcept override {}
    std::uint32_t param_count() const noexcept override { return 0; }
    baccan::audio::ParamInfo param_info(std::uint32_t) const noexcept override { return {}; }
    float get_param_normalized(std::uint32_t) const noexcept override { return 0.0F; }
    void set_param_normalized(std::uint32_t, float) noexcept override {}
    void format_param(std::uint32_t, float, char*, std::size_t) const noexcept override {}
    bool has_state_stream() const noexcept override { return true; }
    std::size_t save_state_to_buffer(std::uint8_t* dst, std::size_t capacity) const noexcept override {
        std::fill_n(dst, std::min(capacity, size), std::uint8_t{7});
        return size;
    }
};

} // namespace

TEST_CASE("a plugin state larger than the usual buffer is saved whole", "[audio][presets]") {
    const LargeStateDevice device((16U << 20) + 5U);
    const auto state = baccan::audio::save_device_state(device);
    REQUIRE(state.size() == device.size);
    CHECK(state.back() == 7);
    CHECK(baccan::audio::save_device_state(LargeStateDevice(std::size_t{1} << 40)).empty());
}


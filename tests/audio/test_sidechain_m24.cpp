// M24 stage 2: sidechain keying (D-016): graph ordering, key tap, built-in compressor.
#include "audio/audio_graph.hpp"
#include "audio/device_editing.hpp"
#include "audio/devices/device.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "baccan_fx/fx_suite_dsp.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "plugins/clap_host.hpp"
#include "plugins/vst3_host.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <map>

using namespace baccan;
using Catch::Approx;

namespace {

constexpr std::uint32_t kFrames = 256;

core::TrackModel audio_track(std::uint32_t id) {
    core::TrackModel t;
    t.track_id = id;
    t.kind = core::TrackCategory::Audio;
    t.name = "T" + std::to_string(id);
    return t;
}

core::DeviceInstanceModel compressor(std::uint32_t instance, std::uint32_t key) {
    core::DeviceInstanceModel d;
    d.instance_id = instance;
    d.plugin_id = "baccan.compressor";
    // threshold -18 dB, ratio 20:1, attack/release as fast as possible, no makeup / limiter, 100 % wet
    d.params = {{0, 0.62F}, {1, 1.0F}, {2, 0.0F}, {3, 0.0F}, {4, 0.0F}, {5, 0.0F}, {6, 1.0F}};
    d.sidechain_track_id = key;
    return d;
}

struct Rig {
    audio::AudioGraph graph;
    audio::Graveyard graveyard;
    std::array<float, kFrames> out_l{};
    std::array<float, kFrames> out_r{};

    explicit Rig(const core::ProjectModel& project, bool multicore = false) {
        graph.prepare(48000.0, kFrames);
        graph.set_multicore_enabled(multicore, 3U);
        graph.sync_from_project(project);
        graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
    }
    ~Rig() { graph.set_multicore_enabled(false); }

    float run(const std::map<std::uint32_t, float>& inputs, int blocks = 1) {
        std::array<float, kFrames> dc{};
        for (int b = 0; b < blocks; ++b) {
            for (const auto& [tid, level] : inputs) {
                dc.fill(level);
                graph.find_strip(tid)->accumulate_input(dc.data(), dc.data(), kFrames, 1.0F);
            }
            graph.process_rt(out_l.data(), out_r.data(), kFrames, 48000.0, 120.0, graveyard);
        }
        return out_l[kFrames - 1];
    }
};

} // namespace

TEST_CASE("Sidechain: the compressor on a track ducks on another track's signal",
          "[audio][graph][m24][sidechain]") {
    // The keyed track (2) is listed BEFORE its key (1): the graph must still process 1 first.
    core::ProjectModel p;
    core::TrackModel pad = audio_track(2);
    pad.inserts[0] = compressor(1, 0);
    core::TrackModel kick = audio_track(1);
    p.tracks.push_back(pad);
    p.tracks.push_back(kick);

    SECTION("without a key the quiet pad is under the threshold and passes unchanged") {
        Rig rig(p);
        CHECK(rig.run({{2, 0.05F}}, 8) == Approx(0.05F).margin(1e-4F));
    }
    SECTION("a loud key reduces the pad while the key itself is not in the mix") {
        p.tracks[0].inserts[0]->sidechain_track_id = 1;
        Rig rig(p);
        rig.graph.apply_command_rt(audio::EngineCommand::make_strip_mute(1, true)); // keys while muted
        const float ducked = rig.run({{1, 0.8F}, {2, 0.05F}}, 16);
        // key at -1.9 dB, threshold -18.2 dB, ratio 20:1 -> about -15.5 dB of gain reduction
        CHECK(ducked < 0.05F * 0.25F);
        CHECK(ducked > 0.0F);
        // and it recovers once the key stops
        CHECK(rig.run({{2, 0.05F}}, 64) == Approx(0.05F).margin(2e-3F));
    }
    SECTION("a key track with no signal changes nothing") {
        p.tracks[0].inserts[0]->sidechain_track_id = 1;
        Rig rig(p);
        CHECK(rig.run({{2, 0.05F}}, 8) == Approx(0.05F).margin(1e-4F));
    }
}

TEST_CASE("Sidechain keys from a Source also work on Group and Master inserts",
          "[audio][graph][m24][sidechain]") {
    core::ProjectModel p;
    core::TrackModel pad = audio_track(2);
    pad.output_track_id = 3;
    core::TrackModel grp;
    grp.track_id = 3;
    grp.kind = core::TrackCategory::Group;
    grp.name = "Bus";
    grp.inserts[0] = compressor(1, 1);
    p.tracks = {audio_track(1), pad, grp};
    Rig rig(p);
    rig.graph.apply_command_rt(audio::EngineCommand::make_strip_mute(1, true));
    CHECK(rig.run({{1, 0.8F}, {2, 0.05F}}, 16) < 0.05F * 0.25F);

    core::ProjectModel q;
    q.tracks = {audio_track(1), audio_track(2)};
    q.master.inserts[0] = compressor(1, 1);
    Rig rig2(q);
    rig2.graph.apply_command_rt(audio::EngineCommand::make_strip_mute(1, true));
    CHECK(rig2.run({{1, 0.8F}, {2, 0.05F}}, 16) < 0.05F * 0.25F);
}

TEST_CASE("Sidechain keeps multi-core bit-identical", "[audio][graph][m24][sidechain]") {
    const auto render = [](bool multicore) {
        core::ProjectModel p;
        core::TrackModel a = audio_track(1);
        core::TrackModel b = audio_track(2);
        b.inserts[0] = compressor(1, 1);
        core::TrackModel c = audio_track(3);
        core::TrackModel d = audio_track(4);
        d.inserts[0] = compressor(2, 3);
        p.tracks = {d, b, a, c};
        Rig rig(p, multicore);
        std::array<float, 12> out{};
        for (auto& o : out) {
            o = rig.run({{1, 0.7F}, {2, 0.08F}, {3, 0.5F}, {4, 0.09F}});
        }
        return out;
    };
    const auto single = render(false);
    const auto multi = render(true);
    for (std::size_t i = 0; i < single.size(); ++i) {
        CHECK(single[i] == multi[i]);
    }
}

TEST_CASE("Sidechain: CommandBus rules, deletion, persistence", "[core][m24][sidechain]") {
    using namespace baccan::core;
    CommandBus bus{make_empty_project()};
    const std::uint32_t a = bus.create_track(TrackCategory::Audio, "A", 0xFF0000FF, "");
    const std::uint32_t b = bus.create_track(TrackCategory::Audio, "B", 0x00FF00FF, "");
    const std::uint32_t g = bus.create_track(TrackCategory::Group, "G", 0x9A6FD0FF, "");
    const std::uint32_t aux = bus.create_track(TrackCategory::Aux, "Aux", 0x408CE6FF, "");
    REQUIRE(bus.load_device(a, 0, "baccan.compressor"));
    REQUIRE(bus.load_device(b, 0, "baccan.compressor"));
    REQUIRE(bus.load_device(g, 0, "baccan.compressor"));
    REQUIRE(bus.load_device(0, 0, "baccan.compressor"));
    const auto& m = [&]() -> const ProjectModel& { return bus.model(); };

    CHECK(bus.set_sidechain(b, 0, a));
    CHECK(m().find_track(b)->inserts[0]->sidechain_track_id == a);
    CHECK_FALSE(bus.set_sidechain(b, 0, a));         // unchanged is not an undo step
    CHECK_FALSE(bus.set_sidechain(a, 0, b));         // Source <-> Source loop
    CHECK_FALSE(bus.set_sidechain(a, 0, a));         // itself
    CHECK_FALSE(bus.set_sidechain(a, 0, g));         // a Group is not a key
    CHECK_FALSE(bus.set_sidechain(a, 0, aux));
    CHECK_FALSE(bus.set_sidechain(a, 0, 9999));
    CHECK_FALSE(bus.set_sidechain(a, 1, b));         // empty slot
    CHECK_FALSE(bus.set_sidechain(a, 7, b));         // no such slot
    CHECK(bus.set_sidechain(g, 0, a));               // a Group may be keyed from a Source
    CHECK(bus.set_sidechain(0, 0, b));               // so may the Master
    CHECK(m().find_track(g)->inserts[0]->sidechain_track_id == a);
    CHECK(m().master.inserts[0]->sidechain_track_id == b);

    // Round trip
    const auto loaded = project_from_json_string(project_to_json_string(m()), {}, nullptr);
    REQUIRE(loaded.has_value());
    CHECK(*loaded == m());

    // Undo / redo
    REQUIRE(bus.undo());
    CHECK(m().master.inserts[0]->sidechain_track_id == 0);
    REQUIRE(bus.redo());
    CHECK(m().master.inserts[0]->sidechain_track_id == b);

    // Deleting the key clears every insert keyed from it, in one undo step
    REQUIRE(bus.remove_track(a));
    CHECK(m().find_track(b)->inserts[0]->sidechain_track_id == 0);
    CHECK(m().find_track(g)->inserts[0]->sidechain_track_id == 0);
    REQUIRE(bus.undo());
    CHECK(m().find_track(b)->inserts[0]->sidechain_track_id == a);

    // Loading from a hand-edited file drops invalid keys
    ProjectModel bad = m();
    bad.find_track(a)->inserts[0]->sidechain_track_id = b; // loop a <-> b
    bad.find_track(b)->inserts[0]->sidechain_track_id = a;
    bad.find_track(g)->inserts[0]->sidechain_track_id = g;
    CHECK(bad.sanitize_routing());
    CHECK(bad.find_track(g)->inserts[0]->sidechain_track_id == 0);
    CHECK((bad.find_track(a)->inserts[0]->sidechain_track_id == 0 ||
           bad.find_track(b)->inserts[0]->sidechain_track_id == 0));
}

TEST_CASE("CLAP hosting: all ports have buffers without routing auxiliary output to the mix",
          "[plugins][m24][sidechain][clap-ports]") {
    auto host = baccan::plugins::ClapHost::create(BACCAN_TEST_SIDECHAIN_CLAP,
                                                  "org.baccan.test.clap_sidechain_fx");
    REQUIRE(host != nullptr);
    REQUIRE(host->supports_sidechain());
    host->activate(48000.0, 256);
    CHECK(host->latency_samples() == 100U);

    constexpr std::uint32_t n = 256;
    std::array<float, n> in_l{};
    std::array<float, n> key{};
    in_l.fill(0.4F);
    key.fill(0.8F);
    std::array<float, n> out_l{};
    std::array<float, n> out_r{};

    const auto run = [&](bool with_key) {
        baccan::audio::ProcessContext ctx{};
        ctx.in_l = in_l.data();
        ctx.in_r = in_l.data();
        ctx.out_l = out_l.data();
        ctx.out_r = out_r.data();
        ctx.nframes = n;
        ctx.sample_rate = 48000.0;
        if (with_key) {
            ctx.sidechain_l = key.data();
            ctx.sidechain_r = key.data();
        }
        audio::reset_rt_alloc_violations();
        {
            audio::ScopedRtAudioGuard rt;
            host->process(ctx);
        }
        CHECK(audio::rt_alloc_violations() == 0U);
        CHECK(out_r[n - 1] == Approx(out_l[n - 1]));
        return out_l[n - 1];
    };
    CHECK(run(false) == Approx(0.4F)); // key port fed with silence; no auxiliary output in the mix
    CHECK(run(true) == Approx(0.04F)); // the key opens the duck
    CHECK(run(false) == Approx(0.4F)); // no input leaks from the previous block
}

TEST_CASE("VST3 hosting: an auxiliary input bus is the sidechain and the latency is reported",
          "[plugins][m24][sidechain][vst3]") {
    const std::string path = std::string(BACCAN_TEST_SIDECHAIN_DIR) + "/test_vst3_sidechain.vst3";
    auto host = baccan::plugins::Vst3Host::create(path);
    REQUIRE(host != nullptr);
    CHECK(host->kind() == baccan::audio::DeviceKind::AudioEffect);
    REQUIRE(host->supports_sidechain());
    host->activate(48000.0, 256);
    CHECK(host->latency_samples() == 100U);

    constexpr std::uint32_t n = 256;
    std::array<float, n> in{};
    std::array<float, n> key{};
    in.fill(0.4F);
    key.fill(0.8F);
    std::array<float, n> out_l{};
    std::array<float, n> out_r{};
    const auto run = [&](bool with_key) {
        baccan::audio::ProcessContext ctx{};
        ctx.in_l = in.data();
        ctx.in_r = in.data();
        ctx.out_l = out_l.data();
        ctx.out_r = out_r.data();
        ctx.nframes = n;
        ctx.sample_rate = 48000.0;
        if (with_key) {
            ctx.sidechain_l = key.data();
            ctx.sidechain_r = key.data();
        }
        host->process(ctx);
        return out_l[n - 1];
    };
    CHECK(run(false) == Approx(0.4F)); // the aux bus gets silence: untouched
    CHECK(run(true) == Approx(0.04F)); // the key ducks it
    CHECK(run(false) == Approx(0.4F)); // and the effect lets go again
}

TEST_CASE("Editor frame: a bypassed insert passes its input through and adds no latency",
          "[audio][graph][frame]") {
    core::ProjectModel p;
    core::TrackModel t = audio_track(1);
    core::DeviceInstanceModel c = compressor(1, 0);
    c.params.push_back({4, 1.0F}); // +24 dB makeup: impossible to miss when it runs
    t.inserts[0] = c;
    p.tracks.push_back(t);
    {
        Rig rig(p);
        CHECK(rig.run({{1, 0.01F}}, 8) > 0.1F); // the effect runs
    }
    p.tracks[0].inserts[0]->bypassed = true;
    Rig rig(p);
    CHECK(rig.graph.find_strip(1)->is_insert_bypassed(0));
    CHECK(rig.graph.find_strip(1)->own_latency_samples() == 0U);
    CHECK(rig.run({{1, 0.01F}}, 8) == Approx(0.01F).margin(1e-6F)); // untouched
    // turning it on again through a project sync
    p.tracks[0].inserts[0]->bypassed = false;
    rig.graph.sync_from_project(p);
    CHECK_FALSE(rig.graph.find_strip(1)->is_insert_bypassed(0));
    CHECK(rig.run({{1, 0.01F}}, 8) > 0.1F);
}

TEST_CASE("Editor frame: an effect turned back on does not replay what it held before the bypass",
          "[audio][graph][frame]") {
    core::ProjectModel p;
    core::TrackModel t = audio_track(1);
    core::DeviceInstanceModel d;
    d.instance_id = 1;
    d.plugin_id = "baccan.delay";
    d.params = {{0, 0.2F}, {1, 0.8F}, {3, 1.0F}}; // short time, long feedback, fully wet
    t.inserts[0] = d;
    p.tracks.push_back(t);
    Rig rig(p);
    rig.run({{1, 0.8F}}, 2); // something into the delay line
    rig.run({}, 2);
    p.tracks[0].inserts[0]->bypassed = true;
    rig.graph.sync_from_project(p);
    rig.run({}, 4); // bypassed: silence passes
    p.tracks[0].inserts[0]->bypassed = false;
    rig.graph.sync_from_project(p);
    float loudest = 0.0F;
    for (int b = 0; b < 200; ++b) {
        rig.run({}, 1);
        for (const float v : rig.out_l) {
            loudest = std::max(loudest, std::abs(v));
        }
    }
    CHECK(loudest == 0.0F); // the old echoes are gone
}

TEST_CASE("Editor frame: a bypassed compressor shows no activity and says it is bypassed",
          "[audio][graph][frame]") {
    core::ProjectModel p;
    core::TrackModel t = audio_track(1);
    t.inserts[0] = compressor(1, 0);
    p.tracks.push_back(t);
    Rig rig(p);
    rig.run({{1, 0.8F}}, 40);
    auto* comp = static_cast<fx::BaccanCompressor*>(rig.graph.find_strip(1)->insert(0));
    comp->update_analysis();
    CHECK(comp->analyzer().readings().compressor.db < -6.0F);
    CHECK_FALSE(comp->analyzer().readings().bypassed);
    p.tracks[0].inserts[0]->bypassed = true;
    rig.graph.sync_from_project(p);
    rig.run({{1, 0.8F}}, 40);
    comp->update_analysis();
    const auto& r = comp->analyzer().readings();
    CHECK(r.bypassed);
    CHECK(r.compressor.db == 0.0F);
    CHECK(r.input.db <= fx::DynamicsAnalyzer::kSilenceDb);
    CHECK(r.output.db <= fx::DynamicsAnalyzer::kSilenceDb);
}

TEST_CASE("Editor frame: randomise leaves output levels alone", "[audio][frame]") {
    for (const char* id : {"baccan.compressor", "baccan.synth", "baccan.drums", "baccan.eq3", "baccan.voice"}) {
        auto dev = audio::create_builtin_device(id);
        REQUIRE(dev != nullptr);
        INFO(id);
        const auto values = audio::random_params(*dev, 1.0F, 7U);
        CHECK_FALSE(values.empty());
        for (const auto& [pid, v] : values) {
            std::string name;
            for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
                if (dev->param_info(i).id == pid) {
                    name = dev->param_info(i).name;
                }
            }
            INFO(name);
            CHECK(name.find("Makeup") == std::string::npos);
            CHECK(name.find("Output") == std::string::npos);
            CHECK(name.find("Master Gain") == std::string::npos);
            CHECK(name != "Gain");
            CHECK_FALSE(name.ends_with(" Level"));
        }
    }
}

// M24 stage 3: plugin delay compensation (D-016): every parallel path reaches each summing node
// aligned, in the live graph and in the offline export.
#include "audio/audio_engine.hpp"
#include "audio/audio_graph.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"
#include "plugins/plugin_scanner.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

using namespace baccan;
using Catch::Approx;

namespace {

constexpr std::uint32_t kFrames = 512;

/// Test effect that delays its input by exactly `latency` samples and reports it.
class LatentDevice final : public audio::AudioDevice {
public:
    explicit LatentDevice(std::uint32_t latency) : latency_(latency), l_(latency + 1U), r_(latency + 1U) {}
    const char* id() const noexcept override { return "test.latent"; }
    const char* name() const noexcept override { return "Latent"; }
    audio::DeviceKind kind() const noexcept override { return audio::DeviceKind::AudioEffect; }
    void activate(double, std::uint32_t) noexcept override {}
    void reset() noexcept override {}
    std::uint32_t latency_samples() const noexcept override { return latency_; }
    void process(const audio::ProcessContext& ctx) noexcept override {
        for (std::uint32_t i = 0; i < ctx.nframes; ++i) {
            const float in_l = ctx.in_l[i];
            const float in_r = ctx.in_r[i];
            l_[pos_] = in_l;
            r_[pos_] = in_r;
            const std::size_t rd = (pos_ + 1U) % l_.size(); // latency samples behind the write
            ctx.out_l[i] = latency_ == 0U ? in_l : l_[rd];
            ctx.out_r[i] = latency_ == 0U ? in_r : r_[rd];
            pos_ = (pos_ + 1U) % l_.size();
        }
    }
    std::uint32_t param_count() const noexcept override { return 0; }
    audio::ParamInfo param_info(std::uint32_t) const noexcept override { return {}; }
    float get_param_normalized(std::uint32_t) const noexcept override { return 0.0F; }
    void set_param_normalized(std::uint32_t, float) noexcept override {}
    void format_param(std::uint32_t, float, char* buf, std::size_t n) const noexcept override {
        if (n > 0) {
            buf[0] = '\0';
        }
    }

private:
    std::uint32_t latency_;
    std::vector<float> l_;
    std::vector<float> r_;
    std::size_t pos_ = 0;
};

core::TrackModel track(std::uint32_t id, core::TrackCategory kind, std::uint32_t output = 0) {
    core::TrackModel t;
    t.track_id = id;
    t.kind = kind;
    t.name = "T" + std::to_string(id);
    t.output_track_id = output;
    return t;
}

struct Rig {
    audio::AudioGraph graph;
    audio::Graveyard graveyard;
    std::vector<float> out; ///< Master left output, all blocks concatenated

    explicit Rig(const core::ProjectModel& p) {
        graph.prepare(48000.0, kFrames);
        graph.sync_from_project(p);
    }
    void latent(std::uint32_t track_id, std::uint32_t samples, std::size_t slot = 0) {
        REQUIRE(graph.set_track_insert(track_id, slot, std::make_unique<LatentDevice>(samples)));
    }
    /// Feeds a unit impulse at frame `at` of the first block into each track, renders `blocks`.
    void run(const std::vector<std::uint32_t>& impulse_tracks, std::uint32_t at, int blocks = 2) {
        std::array<float, kFrames> l{};
        std::array<float, kFrames> r{};
        for (int b = 0; b < blocks; ++b) {
            for (const std::uint32_t tid : impulse_tracks) {
                std::array<float, kFrames> imp{};
                if (b == 0) {
                    imp[at] = 1.0F;
                }
                graph.find_strip(tid)->accumulate_input(imp.data(), imp.data(), kFrames, 1.0F);
            }
            graph.process_rt(l.data(), r.data(), kFrames, 48000.0, 120.0, graveyard);
            out.insert(out.end(), l.begin(), l.end());
        }
    }
    [[nodiscard]] std::size_t peak_index() const {
        return static_cast<std::size_t>(std::ranges::max_element(out) - out.begin());
    }
};

} // namespace

TEST_CASE("PDC: a latent track and a plain one reach the Master aligned",
          "[audio][graph][m24][pdc]") {
    core::ProjectModel p;
    p.tracks = {track(1, core::TrackCategory::Audio), track(2, core::TrackCategory::Audio)};
    Rig rig(p);
    rig.latent(1, 64);
    rig.run({1, 2}, 10);
    CHECK(rig.graph.total_latency_samples() == 64U);
    CHECK(rig.out[10] == Approx(0.0F));        // the plain track did not play early
    CHECK(rig.out[74] == Approx(2.0F));        // both land together, 64 samples late
    CHECK(std::ranges::count_if(rig.out, [](float v) { return std::fabs(v) > 1e-6F; }) == 1);
}

TEST_CASE("PDC: through a Group, siblings and a plain path stay aligned",
          "[audio][graph][m24][pdc]") {
    core::ProjectModel p;
    p.tracks = {track(1, core::TrackCategory::Audio, 4), // latent 64, in the Group
                track(2, core::TrackCategory::Audio, 4), // plain, in the Group
                track(3, core::TrackCategory::Audio),    // plain, straight to the Master
                track(4, core::TrackCategory::Group)};   // latent 32
    Rig rig(p);
    rig.latent(1, 64);
    rig.latent(4, 32);
    rig.run({1, 2, 3}, 10);
    CHECK(rig.graph.total_latency_samples() == 96U);
    CHECK(rig.out[10 + 96] == Approx(3.0F));
    CHECK(std::ranges::count_if(rig.out, [](float v) { return std::fabs(v) > 1e-6F; }) == 1);
}

TEST_CASE("PDC: sends and the direct path line up at the Master", "[audio][graph][m24][pdc]") {
    core::ProjectModel p;
    core::TrackModel a = track(1, core::TrackCategory::Audio);
    a.sends.push_back({2, true, 0.0F, false});
    p.tracks = {a, track(2, core::TrackCategory::Aux)};
    Rig rig(p);
    rig.latent(1, 64);   // source: 64
    rig.latent(2, 32);   // aux insert: 64 + 32 = 96 at the aux output
    rig.run({1}, 10);
    CHECK(rig.graph.total_latency_samples() == 96U);
    // direct path (64 + 32 of compensation) and the send path (64 + aux 32) coincide
    CHECK(rig.out[10 + 96] == Approx(2.0F));
    CHECK(std::ranges::count_if(rig.out, [](float v) { return std::fabs(v) > 1e-6F; }) == 1);
}

TEST_CASE("PDC: a muted or disabled edge never replays stale audio", "[audio][graph][m24][pdc]") {
    core::ProjectModel p;
    p.tracks = {track(1, core::TrackCategory::Audio), track(2, core::TrackCategory::Audio)};
    Rig rig(p);
    rig.latent(1, 600); // longer than a block: track 2 is delayed by 600 samples
    std::array<float, kFrames> l{};
    std::array<float, kFrames> r{};
    std::array<float, kFrames> imp{};
    imp[400] = 1.0F;
    rig.graph.process_rt(nullptr, nullptr, 0, 48000.0, 120.0, rig.graveyard); // swap the plan in

    // Block 1: the impulse enters the compensation delay (it would come out 600 frames later).
    rig.graph.find_strip(2)->accumulate_input(imp.data(), imp.data(), kFrames, 1.0F);
    rig.graph.process_rt(l.data(), r.data(), kFrames, 48000.0, 120.0, rig.graveyard);
    // Block 2 muted: the impulse leaves the delay while the track is silenced...
    rig.graph.apply_command_rt(audio::EngineCommand::make_strip_mute(2, true));
    rig.graph.process_rt(l.data(), r.data(), kFrames, 48000.0, 120.0, rig.graveyard);
    // ...so unmuting must not bring it back.
    rig.graph.apply_command_rt(audio::EngineCommand::make_strip_mute(2, false));
    float energy = 0.0F;
    for (int b = 0; b < 4; ++b) {
        rig.graph.process_rt(l.data(), r.data(), kFrames, 48000.0, 120.0, rig.graveyard);
        for (const float v : l) {
            energy += std::fabs(v);
        }
    }
    CHECK(energy == Approx(0.0F).margin(1e-6F));
}

TEST_CASE("PDC: delay lines survive an unrelated recompile and follow a latency change",
          "[audio][graph][m24][pdc]") {
    core::ProjectModel p;
    p.tracks = {track(1, core::TrackCategory::Audio), track(2, core::TrackCategory::Audio)};
    Rig rig(p);
    rig.latent(1, 64);
    rig.graph.process_rt(nullptr, nullptr, 0, 48000.0, 120.0, rig.graveyard); // swap the plan in
    const audio::DelayLine* before = rig.graph.active_plan_rt()->routed[1].out_delay;
    REQUIRE(before != nullptr);
    CHECK(before->delay_samples() == 64U);

    rig.graph.publish_plan();                       // e.g. any fader edit
    rig.graph.process_rt(nullptr, nullptr, 0, 48000.0, 120.0, rig.graveyard);
    CHECK(rig.graph.active_plan_rt()->routed[1].out_delay == before);

    rig.latent(1, 128);                             // plugin changed: new latency
    rig.graph.process_rt(nullptr, nullptr, 0, 48000.0, 120.0, rig.graveyard);
    REQUIRE(rig.graph.active_plan_rt()->routed[1].out_delay != nullptr);
    CHECK(rig.graph.active_plan_rt()->routed[1].out_delay->delay_samples() == 128U);
    CHECK(rig.graph.total_latency_samples() == 128U);

    rig.latent(1, 0);                               // no latency left: compensation disappears
    rig.graph.process_rt(nullptr, nullptr, 0, 48000.0, 120.0, rig.graveyard);
    CHECK(rig.graph.active_plan_rt()->routed[1].out_delay == nullptr);
    CHECK(rig.graph.total_latency_samples() == 0U);
    rig.graveyard.drain();
}

TEST_CASE("PDC: offline export lines up latent and plain tracks with the timeline",
          "[audio][m24][pdc][plugins]") {
    auto& scanner = plugins::PluginScanner::global();
    (void)scanner.scan_directories({BACCAN_TEST_SIDECHAIN_DIR}, /*out_of_process=*/false);

    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t a = bus.create_track(core::TrackCategory::Audio, "latent", 0xFF0000FF, "");
    const std::uint32_t b = bus.create_track(core::TrackCategory::Audio, "plain", 0x00FF00FF, "");
    REQUIRE(bus.load_device(a, 0, "org.baccan.test.clap_sidechain_fx"));

    auto impulse = std::make_shared<core::AudioClipBuffer>();
    impulse->sample_rate = 48000;
    impulse->samples_l.assign(4800, 0.0F);
    impulse->samples_r.assign(4800, 0.0F);
    impulse->samples_l[0] = 0.5F;
    impulse->samples_r[0] = 0.5F;
    // 1 beat = 24000 samples at 120 BPM / 48 kHz
    REQUIRE(bus.create_audio_clip(a, "i", 1.0, 0.5, "", impulse) != 0);
    REQUIRE(bus.create_audio_clip(b, "i", 1.0, 0.5, "", impulse) != 0);

    const auto dir = std::filesystem::temp_directory_path() / "baccan_pdc_export";
    std::filesystem::create_directories(dir);
    audio::AudioEngine::ExportOptions opts;
    opts.sample_rate = 48000;
    opts.format = core::AudioExportFormat::WavFloat32;
    opts.tail_beats = 1.0;
    REQUIRE(audio::AudioEngine::render_to_wav(bus.model(), dir / "pdc.wav", opts));
    const auto wav = core::load_audio_file(dir / "pdc.wav");
    REQUIRE(wav != nullptr);

    std::vector<std::size_t> hits;
    for (std::size_t i = 0; i < wav->samples_l.size(); ++i) {
        if (std::fabs(wav->samples_l[i]) > 1e-4F) {
            hits.push_back(i);
        }
    }
    // Both impulses must sit exactly at beat 1 = frame 24000, summed (0.5 + 0.5).
    REQUIRE(hits.size() == 1);
    CHECK(hits[0] == 24000U);
    CHECK(wav->samples_l[24000] == Approx(1.0F).margin(1e-3F));
    std::filesystem::remove_all(dir);
}

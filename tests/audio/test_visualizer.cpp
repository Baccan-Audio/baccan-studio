// 0.2: Baccan Visualizer (analysis, picture, software renderer) and File > Export Video.
#include "audio/visualizer_export.hpp"
#include "baccan_fx/analyzers.hpp"
#include "core/audio_codecs.hpp"
#include "core/project_model.hpp"
#include "core/project_session.hpp"
#include "core/video_encoder.hpp"

#include "../player_test_utils.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

using namespace baccan;

namespace {

std::vector<float> sine(double hz, double sr, std::size_t n, float amp) {
    std::vector<float> v(n);
    for (std::size_t i = 0; i < n; ++i) {
        v[i] = amp * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / sr));
    }
    return v;
}

/// The band whose level is highest.
std::size_t loudest_band(const fx::VisualizerAnalyzer& a) {
    const auto& lv = a.levels();
    return static_cast<std::size_t>(std::distance(lv.begin(), std::ranges::max_element(lv)));
}

} // namespace

TEST_CASE("Visualizer: parameters, presets and the pass-through", "[visualizer]") {
    fx::BaccanVisualizer dev;
    CHECK(std::string(dev.id()) == "baccan.visualizer");
    CHECK(dev.param_count() == fx::BaccanVisualizer::ParamCount);
    CHECK(dev.preset_count() >= 4);
    char text[64];
    for (std::uint32_t i = 0; i < dev.param_count(); ++i) {
        dev.format_param(i, dev.param_info(i).default_normalized, text, sizeof(text));
        CHECK(std::string(text).size() > 0);
    }
    const fx::VisualSettings defaults = dev.settings();
    CHECK(defaults.style == fx::VisualStyle::Bars);
    CHECK(defaults.bands == 64);
    CHECK(defaults.background == fx::VisualBackground::Gradient);
    REQUIRE(dev.load_preset(2)); // Ocean Ring
    CHECK(dev.settings().style == fx::VisualStyle::Radial);
    CHECK(dev.settings().palette == fx::VisualPalette::Ocean);
    CHECK(dev.settings().background == fx::VisualBackground::Stars);

    dev.activate(48000.0, 256);
    const auto in = sine(440.0, 48000.0, 256, 0.5F);
    auto l = in;
    auto r = in;
    audio::ProcessContext ctx{};
    ctx.in_l = ctx.out_l = l.data();
    ctx.in_r = ctx.out_r = r.data();
    ctx.nframes = 256;
    dev.process(ctx);
    CHECK(l == in);
    CHECK(r == in);
}

TEST_CASE("Visualizer: a tone lights the band of its frequency; silence lights nothing", "[visualizer]") {
    fx::VisualSettings s;
    s.bands = 32;
    const double sr = 48000.0;
    const float ratio = std::log(fx::VisualizerAnalyzer::kHighHz / fx::VisualizerAnalyzer::kLowHz);
    for (const double hz : {100.0, 1000.0, 6000.0}) {
        INFO(hz);
        fx::VisualizerAnalyzer a;
        const auto tone = sine(hz, sr, 8192, 0.5F);
        for (int i = 0; i < 10; ++i) {
            a.update(tone.data(), tone.data(), tone.size(), sr, s, 1.0F / 30.0F);
        }
        const auto expected = static_cast<std::size_t>(
            std::log(static_cast<float>(hz) / fx::VisualizerAnalyzer::kLowHz) / ratio * 32.0F);
        CHECK(std::abs(static_cast<long>(loudest_band(a)) - static_cast<long>(expected)) <= 1);
        CHECK(a.levels()[loudest_band(a)] > 0.5F);
    }
    fx::VisualizerAnalyzer quiet;
    const std::vector<float> zero(4096, 0.0F);
    quiet.update(zero.data(), zero.data(), zero.size(), sr, s, 1.0F / 30.0F);
    CHECK(*std::ranges::max_element(quiet.levels()) == 0.0F);
    CHECK(quiet.bass() == 0.0F);
}

TEST_CASE("Visualizer: the bass drives the beat pulse and the levels fall after the sound stops", "[visualizer]") {
    fx::VisualSettings s;
    fx::VisualizerAnalyzer a;
    const auto kick = sine(60.0, 48000.0, 4096, 0.8F);
    a.update(kick.data(), kick.data(), kick.size(), 48000.0, s, 1.0F / 30.0F);
    CHECK(a.bass() > 0.3F);
    const float lit = a.levels()[loudest_band(a)];
    const std::vector<float> zero(4096, 0.0F);
    for (int i = 0; i < 60; ++i) {
        a.update(zero.data(), zero.data(), zero.size(), 48000.0, s, 1.0F / 30.0F);
    }
    CHECK(*std::ranges::max_element(a.levels()) < lit * 0.1F);
    CHECK(a.bass() < 0.05F);
}

TEST_CASE("Visualizer: every style draws a picture, the same one every time", "[visualizer]") {
    const auto music = sine(110.0, 48000.0, 4096, 0.6F);
    for (int style = 0; style < 4; ++style) {
        for (int bg = 0; bg < 4; ++bg) {
            INFO("style " << style << " background " << bg);
            fx::VisualSettings s;
            s.style = static_cast<fx::VisualStyle>(style);
            s.background = static_cast<fx::VisualBackground>(bg);
            fx::VisImage first;
            fx::VisImage second;
            for (fx::VisImage* img : {&first, &second}) {
                fx::VisualizerAnalyzer a;
                for (int i = 0; i < 3; ++i) {
                    a.update(music.data(), music.data(), music.size(), 48000.0, s, 1.0F / 30.0F);
                }
                fx::VisualScene scene;
                fx::build_visual_scene(a, s, 160.0F, 90.0F, scene);
                CHECK((!scene.quads.empty() || !scene.lines.empty()));
                fx::VisualRasterizer().render(scene, *img);
            }
            REQUIRE(first.rgb.size() == 160U * 90U * 3U);
            CHECK(first.rgb == second.rgb);
            // Something brighter than the background was drawn.
            CHECK(*std::ranges::max_element(first.rgb) > 120);
        }
    }
}

TEST_CASE("Visualizer: the export takes the first visualizer, Master first", "[visualizer]") {
    core::ProjectModel p = core::make_empty_project();
    CHECK_FALSE(audio::find_visualizer(p).found);
    REQUIRE_FALSE(p.tracks.empty());
    core::DeviceInstanceModel on_track;
    on_track.instance_id = 41;
    on_track.plugin_id = "baccan.visualizer";
    on_track.params = {{fx::BaccanVisualizer::Style, 1.0F}};
    p.tracks.front().inserts[1] = on_track;
    auto found = audio::find_visualizer(p);
    CHECK(found.found);
    CHECK(found.track_id == p.tracks.front().track_id);
    CHECK(found.params[fx::BaccanVisualizer::Style] == 1.0F);
    CHECK(found.params[fx::BaccanVisualizer::Glow] == Catch::Approx(0.6F)); // unset: the default
    core::DeviceInstanceModel on_master = on_track;
    on_master.instance_id = 42;
    p.master.inserts[3] = on_master;
    found = audio::find_visualizer(p);
    CHECK(found.track_id == 0);
    CHECK(found.instance_id == 42);
}

TEST_CASE("Visualizer: Export Video writes an MP4 whose sound is the mix", "[visualizer][video]") {
    if (!core::video_export_available()) {
        SKIP("this FFmpeg cannot write videos");
    }
    const test::TempDir dir{"visualizer-video"};
    core::ProjectModel p = core::make_empty_project();
    audio::VideoExportOptions o;
    o.start_beat = 0.0;
    o.end_beat = 2.0; // 1 s at 120 BPM
    o.width = 256;
    o.height = 144;
    o.fps = 20;
    const auto file = dir.path / "v.mp4";
    float last = -1.0F;
    const auto r = audio::export_visualizer_video(p, file, o, [&last](float f) {
        CHECK(f >= last);
        last = f;
        return true;
    });
    REQUIRE(r.ok);
    CHECK(last == 1.0F);
    CHECK(r.frames == static_cast<std::size_t>(std::ceil(r.seconds * 20.0)));
    CHECK(std::filesystem::file_size(file) > 500);
    const auto sound = core::decode_audio_with_ffmpeg(file);
    REQUIRE(sound != nullptr);
    CHECK(static_cast<double>(sound->frame_count()) / sound->sample_rate == Catch::Approx(r.seconds).margin(0.1));

    // Cancelled: no file is left.
    const auto stopped = dir.path / "stopped.mp4";
    const auto c = audio::export_visualizer_video(p, stopped, o, [](float f) { return f < 0.5F; });
    CHECK_FALSE(c.ok);
    CHECK(c.error == "cancelled");
    CHECK_FALSE(std::filesystem::exists(stopped));
}

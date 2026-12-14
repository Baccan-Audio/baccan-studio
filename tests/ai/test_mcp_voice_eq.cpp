// Baccan Voice and Baccan Equalizer through MCP (the tools the CLI uses), the CommandBus (undo,
// project round trip, user presets, coalesced editor gestures), the offline export and the CLAP.
#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "audio/device_presets.hpp"
#include "audio/voice_signals.hpp"
#include "baccan_fx/equalizer.hpp"
#include "baccan_fx/voice.hpp"
#include "core/command_bus.hpp"
#include "core/device_gesture.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"
#include "plugins/plugin_scanner.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

using namespace baccan;
using Catch::Approx;
using nlohmann::json;
using Eq = fx::BaccanEq3;
using Voice = fx::BaccanVoice;

namespace {

json call(ai::McpServer& mcp, const std::string& tool, const json& args) {
    const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                   {"params", {{"name", tool}, {"arguments", args}}}};
    return json::parse(mcp.handle_jsonrpc_message(req.dump()))["result"]["structuredContent"];
}

json read(ai::McpServer& mcp, const std::string& uri) {
    const json req{{"jsonrpc", "2.0"}, {"id", 2}, {"method", "resources/read"}, {"params", {{"uri", uri}}}};
    const json res = json::parse(mcp.handle_jsonrpc_message(req.dump()));
    return json::parse(res["result"]["contents"][0]["text"].get<std::string>());
}

float stored(const core::ProjectModel& project, std::uint32_t track, std::size_t slot, std::uint32_t param,
             float fallback = -1.0F) {
    const core::TrackModel* t = project.find_track(track);
    if (t == nullptr || !t->inserts[slot].has_value()) {
        return fallback;
    }
    for (const auto& [id, value] : t->inserts[slot]->params) {
        if (id == param) {
            return value;
        }
    }
    return fallback;
}

struct Session {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    ai::McpServer mcp{bus, engine};
    std::uint32_t track = 0;

    Session() {
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        engine.sync_from_project(bus.model());
        track = bus.model().tracks.front().track_id;
    }
    const audio::AudioDevice& insert(std::size_t slot) {
        return *engine.graph().find_strip(track)->insert(slot);
    }
};

std::filesystem::path temp_dir(const char* name) {
    const auto dir = std::filesystem::temp_directory_path() / (std::string(name) + "-" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

} // namespace

TEST_CASE("MCP: voice and equalizer are in the catalog and controllable by name", "[voice][eq][mcp]") {
    Session s;
    const json catalog = read(s.mcp, "baccan://plugins/catalog");
    for (const auto& [id, params, presets] : {std::tuple{"baccan.voice", 28, 10}, std::tuple{"baccan.eq3", 37, 10}}) {
        INFO(id);
        int found = 0;
        for (const auto& p : catalog["plugins"]) {
            if (p["plugin_id"] != id) {
                continue;
            }
            ++found;
            CHECK(p["is_first_party"].get<bool>());
            CHECK(p["parameter_count"].get<int>() == params);
            CHECK(p["preset_count"].get<int>() == presets);
            for (const auto& param : p["parameters"]) {
                CHECK_FALSE(param["slug"].get<std::string>().empty());
                CHECK_FALSE(param["group"].get<std::string>().empty());
                CHECK_FALSE(param["default_display"].get<std::string>().empty());
            }
        }
        CHECK(found == 1);
    }

    const json voice = call(s.mcp, "plugin_load", {{"track_id", s.track}, {"slot_role", "insert_fx"},
                                                   {"slot_index", 0}, {"plugin_id", "baccan.voice"}});
    REQUIRE(voice["ok"].get<bool>());
    REQUIRE(call(s.mcp, "plugin_load", {{"track_id", s.track}, {"slot_role", "insert_fx"}, {"slot_index", 1},
                                        {"plugin_id", "baccan.eq3"}})["ok"]
                .get<bool>());

    // By slug: every parameter name resolves to its own id.
    const json thr = call(s.mcp, "plugin_set_param", {{"track_id", s.track}, {"slot_index", 0},
                                                      {"param_name", "de_ess_threshold"}, {"normalized_value", 0.5}});
    REQUIRE(thr["ok"].get<bool>());
    CHECK(thr["param_id"].get<int>() == Voice::DeEssThreshold);
    CHECK(thr["display"] == "-15.0 dB");
    const json listen = call(s.mcp, "plugin_set_param", {{"track_id", s.track}, {"slot_index", 0},
                                                         {"param_name", "Listen"}, {"normalized_value", 0.5}});
    CHECK(listen["display"] == "Sibilance");
    CHECK(s.insert(0).get_param_normalized(Voice::Listen) == 0.5F);

    // A batch is one undo step.
    const std::size_t undo_before = s.bus.undo_count();
    const json batch = call(s.mcp, "plugin_set_params_batch",
                            {{"track_id", s.track}, {"slot_index", 1},
                             {"params", {{"band_3_on", 1.0}, {"band_3_frequency", Eq::norm_band_hz(900.0F)},
                                         {"Band 3 Gain", Eq::norm_band_gain_db(-6.0F)}, {"band_3_q", 0.6}}}});
    REQUIRE(batch["ok"].get<bool>());
    CHECK(batch["updated_count"].get<int>() == 4);
    CHECK(s.bus.undo_count() == undo_before + 1);
    CHECK(s.insert(1).get_param_normalized(Eq::band_param(2, Eq::BandOn)) == 1.0F);
    REQUIRE(s.bus.undo());
    CHECK(stored(s.bus.model(), s.track, 1, Eq::band_param(2, Eq::BandOn), 0.0F) == 0.0F);
    CHECK(s.insert(1).get_param_normalized(Eq::band_param(2, Eq::BandOn)) == 0.0F);
    REQUIRE(s.bus.redo());
    CHECK(s.insert(1).get_param_normalized(Eq::band_param(2, Eq::BandOn)) == 1.0F);

    // Presets by name, every parameter, one undo step; Listen goes back off.
    const json preset = call(s.mcp, "plugin_load_preset",
                             {{"track_id", s.track}, {"slot_index", 0}, {"preset_name", "Spoken - Podcast"}});
    REQUIRE(preset["ok"].get<bool>());
    CHECK(preset["parameter_count"].get<int>() == 28);
    CHECK(s.insert(0).get_param_normalized(Voice::GateOn) == 1.0F);
    CHECK(s.insert(0).get_param_normalized(Voice::Listen) == 0.0F);
    REQUIRE(s.bus.undo());
    CHECK(s.insert(0).get_param_normalized(Voice::GateOn) == 0.0F);
    CHECK(s.insert(0).get_param_normalized(Voice::Listen) == 0.5F);
    REQUIRE(s.bus.redo());
    const json eq_preset = call(s.mcp, "plugin_load_preset",
                                {{"track_id", s.track}, {"slot_index", 1}, {"preset_name", "Mains Hum 50 Hz"}});
    REQUIRE(eq_preset["ok"].get<bool>());
    CHECK(stored(s.bus.model(), s.track, 1, Eq::band_param(0, Eq::BandType)) ==
          Approx(Eq::norm_band_shape(Eq::BandShape::Notch)));

    const json instance =
        read(s.mcp, "baccan://plugins/" + std::to_string(voice["instance_id"].get<int>()) + "/parameters");
    CHECK(instance["plugin_id"] == "baccan.voice");
    CHECK(instance["parameters"].size() == 28);
    CHECK(instance["presets"].size() == 10);

    // Both have an editor the application can open.
    std::vector<int> opened;
    s.mcp.set_plugin_editor_opener([&opened](std::uint32_t, int slot, bool) {
        opened.push_back(slot);
        return true;
    });
    for (const int slot : {0, 1}) {
        CHECK(call(s.mcp, "plugin_open_editor", {{"track_id", s.track}, {"slot_index", slot}})["ok"].get<bool>());
    }
    CHECK(opened == std::vector<int>{0, 1});
}

TEST_CASE("Voice and equalizer settings and automation survive saving the project", "[voice][eq][project]") {
    Session s;
    REQUIRE(s.bus.load_device(s.track, 0, "baccan.voice"));
    REQUIRE(s.bus.load_device(s.track, 1, "baccan.eq3"));
    REQUIRE(s.bus.set_device_param(s.track, 0, Voice::DeEssFreq, 0.7F));
    REQUIRE(s.bus.set_device_param(s.track, 1, Eq::MidGainDb, 0.8F));
    REQUIRE(s.bus.set_device_param(s.track, 1, Eq::band_param(5, Eq::BandOn), 1.0F));
    REQUIRE(s.bus.set_automation_lane_points(s.track, core::AutomationTargetKind::DeviceParam, 1, Eq::MidGainDb,
                                             {{0.0, 0.2F}, {4.0, 0.9F}}) != 0);
    const auto dir = temp_dir("baccan-voice-eq");
    const auto file = dir / "p.baccan";
    std::string error;
    REQUIRE(core::save_project_file(s.bus.model(), file, &error));
    const auto loaded = core::load_project_file(file, &error);
    REQUIRE(loaded.has_value());
    CHECK(stored(*loaded, s.track, 0, Voice::DeEssFreq) == Approx(0.7F));
    CHECK(stored(*loaded, s.track, 1, Eq::band_param(5, Eq::BandOn)) == 1.0F);
    audio::AudioEngine engine;
    engine.sync_from_project(*loaded);
    CHECK(engine.graph().find_strip(s.track)->insert(0)->get_param_normalized(Voice::DeEssFreq) == Approx(0.7F));
    CHECK(engine.graph().find_strip(s.track)->insert(1)->get_param_normalized(Eq::MidGainDb) == Approx(0.8F));
    std::filesystem::remove_all(dir);
}

TEST_CASE("A user preset saved before the parametric bands switches them off", "[eq][presets]") {
    Session s;
    REQUIRE(s.bus.load_device(s.track, 0, "baccan.eq3"));
    REQUIRE(s.bus.set_device_param(s.track, 0, Eq::band_param(1, Eq::BandOn), 1.0F));
    core::UserPresetData old;
    old.name = "from 0.1.5";
    old.plugin_id = "baccan.eq3";
    old.params = {{0, 0.2F}, {1, 0.6F}, {2, 0.5F}, {3, 0.5F}, {4, 0.5F}, {5, 0.0F}, {6, 0.5F}};
    audio::AudioDevice* dev = s.engine.graph().find_strip(s.track)->insert(0);
    REQUIRE(audio::apply_user_preset(*dev, s.track, 0, old, s.bus, s.engine));
    CHECK(dev->get_param_normalized(Eq::LowGainDb) == Approx(0.6F));
    CHECK(dev->get_param_normalized(Eq::band_param(1, Eq::BandOn)) == 0.0F);
    CHECK(stored(s.bus.model(), s.track, 0, Eq::band_param(1, Eq::BandOn)) == 0.0F);
}

TEST_CASE("An editor gesture over several parameters is one undo step and feeds the automation recorder",
          "[voice][eq][undo]") {
    Session s;
    REQUIRE(s.bus.load_device(s.track, 0, "baccan.eq3"));
    std::vector<std::uint32_t> observed;
    s.bus.set_edit_observer([&observed](const core::CommandBus::ParamEdit& e) { observed.push_back(e.param_id); });
    const std::uint32_t freq = Eq::band_param(2, Eq::BandFreq);
    const std::uint32_t gain = Eq::band_param(2, Eq::BandGain);
    const std::size_t before = s.bus.undo_count();
    for (int i = 1; i <= 100; ++i) { // a drag
        const std::array<std::pair<std::uint32_t, float>, 2> values{
            {{freq, 0.3F + 0.001F * static_cast<float>(i)}, {gain, 0.5F + 0.002F * static_cast<float>(i)}}};
        REQUIRE(core::set_device_params_gesture(s.bus, s.track, 0, values, "Move EQ Band", true));
    }
    CHECK(s.bus.undo_count() == before + 1);
    CHECK(observed.size() == 200U);
    s.bus.break_coalescing(); // the mouse button is released
    const std::array<std::pair<std::uint32_t, float>, 2> again{{{freq, 0.9F}, {gain, 0.1F}}};
    REQUIRE(core::set_device_params_gesture(s.bus, s.track, 0, again, "Move EQ Band", true));
    CHECK(s.bus.undo_count() == before + 2);
    REQUIRE(s.bus.undo());
    CHECK(stored(s.bus.model(), s.track, 0, freq) == Approx(0.4F));
    REQUIRE(s.bus.undo());
    CHECK(stored(s.bus.model(), s.track, 0, freq, -1.0F) == -1.0F); // never set before the drag
    // No device, or a frozen track: refused.
    CHECK_FALSE(core::set_device_params_gesture(s.bus, s.track, 3, again, "x", false));
    CHECK_FALSE(core::set_device_params_gesture(s.bus, 9999, 0, again, "x", false));
}

TEST_CASE("The offline export applies Baccan Voice and the equalizer, aligned with the timeline",
          "[voice][eq][render]") {
    constexpr double kRate = 48000.0;
    voice_test::Take take(kRate);
    take.silence(0.25);
    const auto vowel = take.add(voice_test::vowel(kRate, 0.5, 120.0, -18.0));
    take.silence(0.1);
    const auto hiss = take.add(voice_test::sibilant(kRate, 0.15, 5000, 9000, -20.0));
    take.silence(0.25);
    const auto pop = take.add(voice_test::plosive(kRate, -6.0));
    take.silence(0.4);
    auto buffer = std::make_shared<core::AudioClipBuffer>();
    buffer->sample_rate = 48000;
    buffer->samples_l = take.samples;
    buffer->samples_r = take.samples;

    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t track = bus.create_track(core::TrackCategory::Audio, "voice", 0xFF0000FF, "");
    // One beat is half a second at 120 BPM: the clip starts at beat 1.
    REQUIRE(bus.create_audio_clip(track, "take", 1.0, static_cast<double>(take.samples.size()) / 24000.0, "",
                                  buffer) != 0);
    for (const core::TrackModel& t : bus.model().tracks) {
        if (t.track_id != track) {
            (void)bus.set_strip_mute(t.track_id, true);
        }
    }
    const auto dir = temp_dir("baccan-voice-render");
    const auto render = [&](const char* name) {
        const auto file = dir / name;
        audio::AudioEngine::ExportOptions options;
        options.sample_rate = 48000;
        options.format = core::AudioExportFormat::WavFloat32;
        options.tail_beats = 1.0;
        REQUIRE(audio::AudioEngine::render_to_wav(bus.model(), file, options));
        const auto out = core::load_audio_file(file);
        REQUIRE(out != nullptr);
        return out->samples_l;
    };
    const auto dry = render("dry.wav");
    REQUIRE(bus.load_device(track, 0, "baccan.voice"));
    REQUIRE(bus.set_device_param(track, 0, Voice::HighPassOn, 0.0F));
    const auto wet = render("wet.wav");
    REQUIRE(wet.size() == dry.size());
    const std::size_t at = 24000; // the clip
    const voice_test::Span v{at + vowel.begin, at + vowel.end};
    const voice_test::Span s{at + hiss.begin, at + hiss.end};
    const voice_test::Span p{at + pop.begin, at + pop.end};
    const double null = voice_test::residual_db(dry, wet, v);
    const double deess = voice_test::band_change_db(dry, wet, s, kRate, 4000, 10000);
    const double deplosive = voice_test::band_change_db(dry, wet, p, kRate, 20, 120);
    std::printf("[export] vowel null %.1f dB, sibilant 4-10 kHz %.2f dB, pop 20-120 Hz %.2f dB\n", null, deess,
                deplosive);
    CHECK(null < -90.0); // sample aligned: the 5 ms look-ahead is compensated
    CHECK(deess < -8.0);
    CHECK(deplosive < -18.0);

    // The equalizer in the same export: a high shelf of -12 dB from 2 kHz.
    REQUIRE(bus.load_device(track, 0, "baccan.eq3"));
    const std::array<std::pair<std::uint32_t, float>, 4> shelf{
        {{Eq::band_param(4, Eq::BandOn), 1.0F},
         {Eq::band_param(4, Eq::BandType), Eq::norm_band_shape(Eq::BandShape::HighShelf)},
         {Eq::band_param(4, Eq::BandFreq), Eq::norm_band_hz(2000.0F)},
         {Eq::band_param(4, Eq::BandGain), Eq::norm_band_gain_db(-12.0F)}}};
    REQUIRE(bus.set_device_params_batch(track, 0, {shelf.begin(), shelf.end()}));
    const auto equalized = render("eq.wav");
    const double high = voice_test::band_change_db(dry, equalized, s, kRate, 5000, 9000);
    const double low = voice_test::band_change_db(dry, equalized, v, kRate, 60, 400);
    std::printf("[export] equalizer high shelf -12 dB: 5-9 kHz %.2f dB, 60-400 Hz %+.3f dB\n", high, low);
    CHECK(high == Approx(-12.0).margin(0.5));
    CHECK(std::fabs(low) < 0.1);
    std::filesystem::remove_all(dir);
}

#ifdef BACCAN_TEST_FX_CLAP
TEST_CASE("baccan-fx.clap hosts Baccan Voice with its latency, and the equalizer", "[voice][eq][clap]") {
    auto& scanner = plugins::PluginScanner::global();
    const auto found = plugins::scan_single_binary_in_process(BACCAN_TEST_FX_CLAP);
    const auto has = [&](const char* id) {
        return std::ranges::any_of(found, [id](const plugins::PluginDescriptor& d) { return d.id == id; });
    };
    CHECK(found.size() == 10U); // reverb, delay, chorus, equalizer, compressor, voice, limiter, effector, vocoder, live tune
    CHECK(has("baccan.effector.clap"));
    CHECK(has("baccan.vocoder.clap"));
    CHECK(has("baccan.livetune.clap"));
    REQUIRE(has("baccan.voice.clap"));
    REQUIRE(has("baccan.eq3.clap"));
    (void)scanner.scan_directories({std::filesystem::path(BACCAN_TEST_FX_CLAP).parent_path()},
                                   /*out_of_process=*/false);
    auto voice = scanner.create_device("baccan.voice.clap", false);
    REQUIRE(voice != nullptr);
    voice->activate(48000.0, 256);
    voice->refresh_latency();
    CHECK(voice->param_count() == Voice::ParamCount);
    CHECK(voice->latency_samples() == 240U);
    auto eq = scanner.create_device("baccan.eq3.clap", false);
    REQUIRE(eq != nullptr);
    CHECK(eq->param_count() == Eq::ParamCount);
    // the limiter's look-ahead is its latency in the CLAP build too (1.5 ms by default)
    REQUIRE(has("baccan.limiter.clap"));
    auto limiter = scanner.create_device("baccan.limiter.clap", false);
    REQUIRE(limiter != nullptr);
    limiter->activate(48000.0, 256);
    limiter->refresh_latency();
    CHECK(limiter->param_count() == 6U);
    CHECK(limiter->latency_samples() == 72U);
}
#endif

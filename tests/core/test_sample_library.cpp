#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/sample_library.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>

using namespace baccan::core;
using Catch::Approx;
namespace fs = std::filesystem;

namespace {

/// One second of a ramp at 48 kHz, so every frame value tells where it came from.
ClipModel ramp_clip() {
    auto buf = std::make_shared<AudioClipBuffer>();
    buf->sample_rate = 48000;
    buf->samples_l.resize(48000);
    for (std::size_t i = 0; i < buf->samples_l.size(); ++i) {
        buf->samples_l[i] = static_cast<float>(i) / 48000.0F;
    }
    buf->samples_r = buf->samples_l;
    ClipModel c;
    c.kind = ClipKind::Audio;
    c.name = "Ramp";
    c.length_beats = 2.0; // one second at 120 BPM
    c.audio_buffer = buf;
    return c;
}

} // namespace

TEST_CASE("render_clip_sample copies the trimmed region with gain", "[samples]") {
    TransportModel t; // 120 BPM
    ClipModel c = ramp_clip();
    c.source_offset_beats = 0.5; // 0.25 s into the source
    c.length_beats = 0.5;        // 0.25 s
    c.gain_db = -6.0206F;        // half
    const auto s = render_clip_sample(c, t);
    REQUIRE(s != nullptr);
    CHECK(s->sample_rate == 48000);
    CHECK(s->frame_count() == 12000);
    CHECK(s->samples_l[0] == Approx(0.5 * 0.25).margin(1e-4));
    CHECK(s->samples_l[11999] == Approx(0.5 * (23999.0 / 48000.0)).margin(1e-4));
}

TEST_CASE("render_clip_sample applies linear fades and stops at the end of the source", "[samples]") {
    TransportModel t;
    ClipModel c = ramp_clip();
    for (auto* ch : {&c}) {
        auto buf = std::make_shared<AudioClipBuffer>(*ch->audio_buffer);
        std::fill(buf->samples_l.begin(), buf->samples_l.end(), 1.0F);
        buf->samples_r = buf->samples_l;
        ch->audio_buffer = buf;
    }
    c.length_beats = 8.0; // longer than the source
    c.fade_in_beats = 1.0;
    const auto s = render_clip_sample(c, t);
    REQUIRE(s != nullptr);
    CHECK(s->frame_count() == 48000); // no trailing silence
    CHECK(s->samples_l[0] == Approx(0.0).margin(1e-4));
    CHECK(s->samples_l[12000] == Approx(0.5).margin(1e-3)); // half way through the 0.5 s fade
    CHECK(s->samples_l[30000] == Approx(1.0).margin(1e-4));
}

TEST_CASE("render_clip_sample refuses MIDI clips and empty ranges", "[samples]") {
    TransportModel t;
    ClipModel midi;
    CHECK(render_clip_sample(midi, t) == nullptr);
    ClipModel past = ramp_clip();
    past.source_offset_beats = 4.0; // beyond the source
    CHECK(render_clip_sample(past, t) == nullptr);
}

TEST_CASE("save_sample sanitises names and never overwrites", "[samples]") {
    const fs::path dir = fs::temp_directory_path() / "baccan_sample_library_test";
    fs::remove_all(dir);
    const auto buf = render_clip_sample(ramp_clip(), TransportModel{});
    REQUIRE(buf != nullptr);
    const fs::path a = save_sample(*buf, dir / "nested", "../Kick: \"A\"");
    REQUIRE_FALSE(a.empty());
    CHECK(a.parent_path() == dir / "nested"); // the name cannot escape the folder
    CHECK(a.extension() == ".wav");
    const fs::path b = save_sample(*buf, dir / "nested", "../Kick: \"A\"");
    CHECK(b != a);
    CHECK(fs::exists(a));
    CHECK(fs::exists(b));
    const auto back = load_audio_file(a);
    REQUIRE(back != nullptr);
    CHECK(back->frame_count() == buf->frame_count());
    std::string error;
    std::ofstream(dir / "file") << "x";
    CHECK(save_sample(*buf, dir / "file" / "sub", "x", &error).empty());
    CHECK_FALSE(error.empty());
    fs::remove_all(dir);
}

TEST_CASE("effective_sample_dir prefers the configured folder", "[samples]") {
    CHECK(effective_sample_dir("/data/lib") == fs::path("/data/lib"));
    CHECK(effective_sample_dir("") == default_sample_dir());
    CHECK(default_sample_dir().filename() == "Samples");
}

TEST_CASE("MCP clip_save_sample writes the clip into the sample folder", "[samples][mcp]") {
    const fs::path dir = fs::temp_directory_path() / "baccan_sample_mcp_test";
    fs::remove_all(dir);
    ProjectModel project = make_empty_project();
    TrackModel track;
    track.track_id = 900;
    track.kind = TrackCategory::Audio;
    ClipModel clip = ramp_clip();
    clip.clip_id = 901;
    track.clips.push_back(clip);
    project.tracks.push_back(track);
    CommandBus bus(std::move(project));
    baccan::audio::AudioEngine engine;
    baccan::ai::McpServer mcp(bus, engine);
    int saved = 0;
    mcp.set_sample_dir_provider([dir] { return dir; }, [&saved] { ++saved; });

    const auto call = [&mcp](const nlohmann::json& args) {
        const nlohmann::json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                                    {"params", {{"name", "clip_save_sample"}, {"arguments", args}}}};
        return nlohmann::json::parse(mcp.handle_jsonrpc_message(req.dump()))["result"]["structuredContent"];
    };
    const auto ok = call({{"track_id", 900}, {"clip_id", 901}, {"name", "My kick"}});
    REQUIRE(ok["ok"] == true);
    CHECK(fs::path(ok["path"].get<std::string>()) == dir / "My kick.wav");
    CHECK(fs::exists(dir / "My kick.wav"));
    CHECK(saved == 1);
    CHECK(call({{"track_id", 900}, {"clip_id", 999}})["ok"] == false);
    CHECK(saved == 1);
    fs::remove_all(dir);
}

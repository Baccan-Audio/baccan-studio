// The Audio Editor on a Baccan Sampler zone (docs/SAMPLER.md): the zone's sample is edited into a new
// file, every zone that plays it follows, and the points move with the audio.

#include "pad_sample_test_utils.hpp"

#include "ai/mcp_server.hpp"
#include "audio/audio_edit_service.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/sampler_zones.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <string>

using nlohmann::json;
using namespace baccan;
using namespace std::chrono_literals;
using baccan::test::TempDir;
using Catch::Approx;
using Op = core::AudioEditOp;

namespace {

/// 1 s at 48 kHz, each frame naming itself.
core::AudioClipBuffer numbered() {
    core::AudioClipBuffer b;
    b.sample_rate = 48000;
    for (std::size_t i = 0; i < 48000; ++i) {
        b.samples_l.push_back(0.5F * static_cast<float>(i) / 48000.0F);
    }
    b.samples_r = b.samples_l;
    return b;
}

struct Bench {
    TempDir dir{"sampler-edit"};
    core::CommandBus bus{core::make_empty_project()};
    audio::AudioEditService service{bus};
    std::filesystem::path wav;
    std::uint32_t track = 0;

    Bench() {
        service.set_output_directory([this] { return dir.path / "edits"; });
        service.set_sample_directory([this] { return dir.path / "samples"; }, [] {});
        wav = baccan::test::write_float_wav(dir.path / "break.wav", numbered());
        core::SampleSlotModel one = core::make_sampler_zone(wav);
        core::SampleSlotModel two = one;
        one.zone.key_high = 59;
        one.zone.end = 20000;
        one.zone.loop = core::ZoneLoop::Forward;
        one.zone.loop_start = 5000;
        one.zone.loop_end = 15000;
        two.zone.key_low = 60;
        two.zone.start = 30000;
        two.zone.gain_db = -3.0F;
        track = bus.create_sampler_track("break", {one, two});
        REQUIRE(track != 0U);
    }
    const core::SampleSlotModel& zone(std::uint32_t id) const {
        return *bus.model().find_track(track)->instrument->find_sample(id);
    }
    audio::AudioEditStatus edit(std::uint32_t zone_id, Op op, core::FrameRange selection,
                                const core::AudioEditParams& params = {}) {
        audio::AudioEditStatus status = service.start(track, 0, op, selection, params, zone_id);
        if (status.state == audio::AudioEditState::Running) {
            REQUIRE(service.wait(30s));
            status = service.status();
        }
        return status;
    }
};

} // namespace

TEST_CASE("Audio Editor on a zone: delete moves the points of every zone that shares the file",
          "[audio][sampler][audio-edit]") {
    Bench b;
    const core::SampleCredit credit{"Ada Example", "https://example.org", "CC0 1.0"};
    REQUIRE(b.bus.set_sample_credits(b.track, {0, 1}, credit));
    const std::size_t steps = b.bus.undo_count();
    const auto status = b.edit(0, Op::Delete, {8000, 10000});
    REQUIRE(status.state == audio::AudioEditState::Done);
    CHECK(status.zone_id == 0U);
    CHECK(b.bus.undo_count() == steps + 1);
    CHECK(b.zone(0).audio_path != b.wav.string());
    CHECK(b.zone(1).audio_path == b.zone(0).audio_path); // both follow
    CHECK(b.zone(0).buffer == b.zone(1).buffer);
    CHECK(b.zone(0).credit == credit); // an edit keeps who made the sound
    CHECK(b.zone(1).credit == credit);
    CHECK(b.zone(0).buffer->frame_count() == 46000U);
    CHECK(b.zone(0).zone.end == 18000U);
    CHECK(b.zone(0).zone.loop_start == 5000U);
    CHECK(b.zone(0).zone.loop_end == 13000U);
    CHECK(b.zone(1).zone.start == 28000U);
    CHECK(b.zone(1).zone.end == 0U);
    CHECK(b.zone(1).zone.gain_db == -3.0F);
    CHECK(b.zone(0).buffer->samples_l[9000] == Approx(0.5F * 11000.0F / 48000.0F));
    CHECK(std::filesystem::exists(b.wav)); // never overwritten
    REQUIRE(b.bus.undo());
    CHECK(b.zone(0).audio_path == b.wav.string());
    CHECK(b.zone(0).buffer->frame_count() == 48000U);
    CHECK(b.zone(1).zone.start == 30000U);
}

TEST_CASE("Audio Editor on a zone: level edits keep the points, trim sets start and end",
          "[audio][sampler][audio-edit]") {
    Bench b;
    REQUIRE(b.edit(0, Op::NormalizePeak, {}, {.peak_db = 0.0}).state == audio::AudioEditState::Done);
    CHECK(b.zone(0).buffer->frame_count() == 48000U);
    CHECK(b.zone(0).buffer->samples_l.back() == Approx(1.0F).epsilon(0.001));
    CHECK(b.zone(0).zone.loop_end == 15000U);
    CHECK(b.zone(1).zone.start == 30000U);

    const std::string file = b.zone(1).audio_path;
    REQUIRE(b.edit(1, Op::Trim, {31000, 40000}).state == audio::AudioEditState::Done);
    CHECK(b.zone(1).audio_path == file); // no new file
    CHECK(b.zone(1).zone.start == 31000U);
    CHECK(b.zone(1).zone.end == 40000U);
    CHECK(b.zone(0).zone.end == 20000U); // only that zone

    // Pasting more audio in shifts what follows.
    REQUIRE(b.edit(0, Op::Copy, {0, 1000}).state == audio::AudioEditState::Done);
    REQUIRE(b.edit(0, Op::Paste, {16000, 16000}).state == audio::AudioEditState::Done);
    CHECK(b.zone(0).buffer->frame_count() == 49000U);
    CHECK(b.zone(0).zone.end == 21000U);
    CHECK(b.zone(0).zone.loop_end == 15000U);
    CHECK(b.zone(1).zone.start == 32000U);
}

TEST_CASE("Audio Editor on a zone: clip-only operations are refused, saving a sample works",
          "[audio][sampler][audio-edit]") {
    Bench b;
    const std::size_t steps = b.bus.undo_count();
    for (const Op op : {Op::Split, Op::ToNewClip, Op::BakePitch}) {
        CHECK(b.edit(0, op, {1000, 2000}).state == audio::AudioEditState::Failed);
    }
    CHECK(b.edit(7, Op::Reverse, {}).state == audio::AudioEditState::Failed);
    CHECK(b.bus.undo_count() == steps);
    const auto saved = b.service.save_selection(b.track, 0, {0, 4800}, 1U);
    REQUIRE(saved.job != 0U);
    REQUIRE(b.service.wait(30s));
    CHECK(b.service.status().state == audio::AudioEditState::Done);
    CHECK(std::filesystem::exists(b.service.status().file));
    REQUIRE(b.bus.create_midi_clip(b.track, "line", 0.0, 4.0) != 0U);
    REQUIRE(b.bus.freeze_track(b.track, {}));
    CHECK(b.edit(0, Op::Reverse, {}).state == audio::AudioEditState::Failed);
}

TEST_CASE("MCP: the audio tools edit a sampler zone through zone_id", "[mcp][sampler][audio-edit]") {
    Bench b;
    audio::AudioEngine engine;
    ai::McpServer mcp(b.bus, engine);
    mcp.set_audio_edit_service(&b.service);
    const auto call = [&](const std::string& tool, const json& args) {
        const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                       {"params", {{"name", tool}, {"arguments", args}}}};
        return json::parse(mcp.handle_jsonrpc_message(req.dump()))["result"]["structuredContent"];
    };
    auto info = call("audio_clip_info", {{"track_id", b.track}, {"zone_id", 0}, {"wait_ms", 50}});
    REQUIRE(info["ok"] == true);
    CHECK(info["zone_id"] == 0);
    const auto edit = call("audio_clip_edit", {{"track_id", b.track}, {"zone_id", 0}, {"operation", "reverse"},
                                               {"wait_ms", 50}});
    REQUIRE(edit["ok"] == true);
    REQUIRE(b.service.wait(30s));
    CHECK(b.zone(0).buffer->samples_l.front() == Approx(0.5F * 47999.0F / 48000.0F));
    CHECK(call("audio_clip_edit", {{"track_id", b.track}, {"zone_id", 0}, {"clip_id", 1},
                                   {"operation", "reverse"}})["ok"] == false);
    CHECK(call("audio_clip_edit", {{"track_id", b.track}, {"zone_id", 9}, {"operation", "reverse"}})["ok"] == false);
    CHECK(call("audio_editor_open", {{"track_id", b.track}, {"zone_id", 0}})["ok"] == false); // no window
}

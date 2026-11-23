// M24 stage 4: capture, stems, bounce and freeze (offline renders aligned with the timeline).
#include "audio/audio_engine.hpp"
#include "audio/track_render.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"
#include "plugins/plugin_scanner.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <vector>

using namespace baccan;
using Catch::Approx;

namespace {

constexpr const char* kLatentFx = "org.baccan.test.clap_sidechain_fx"; // 100 samples of latency
constexpr std::size_t kImpulseFrame = 24000;                            // beat 1 at 120 BPM / 48 kHz

std::shared_ptr<core::AudioClipBuffer> impulse(float level) {
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = 48000;
    b->samples_l.assign(4800, 0.0F);
    b->samples_r.assign(4800, 0.0F);
    b->samples_l[0] = level;
    b->samples_r[0] = level;
    return b;
}

std::filesystem::path temp(const char* name) {
    const auto dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

std::vector<std::size_t> hits(const core::AudioClipBuffer& buf, float threshold = 1e-4F) {
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < buf.samples_l.size(); ++i) {
        if (std::fabs(buf.samples_l[i]) > threshold) {
            out.push_back(i);
        }
    }
    return out;
}

struct Session {
    core::CommandBus bus{core::make_empty_project()};
    std::uint32_t latent = 0;
    std::uint32_t plain = 0;
    std::uint32_t group = 0;
    std::uint32_t aux = 0;

    Session() {
        auto& scanner = plugins::PluginScanner::global();
        (void)scanner.scan_directories({BACCAN_TEST_SIDECHAIN_DIR}, /*out_of_process=*/false);
        latent = bus.create_track(core::TrackCategory::Audio, "latent", 0xFF0000FF, "");
        plain = bus.create_track(core::TrackCategory::Audio, "plain", 0x00FF00FF, "");
        REQUIRE(bus.load_device(latent, 0, kLatentFx));
        REQUIRE(bus.create_audio_clip(latent, "i", 1.0, 0.5, "", impulse(0.5F)) != 0);
        REQUIRE(bus.create_audio_clip(plain, "i", 1.0, 0.5, "", impulse(0.25F)) != 0);
        // The default demo track must not interfere.
        for (const core::TrackModel& t : bus.model().tracks) {
            if (t.track_id != latent && t.track_id != plain) {
                (void)bus.set_strip_mute(t.track_id, true);
            }
        }
    }
};

} // namespace

TEST_CASE("capture_tracks: every capture lines up with the timeline despite latency",
          "[audio][m24][render][plugins]") {
    Session s;
    const auto cap = audio::capture_tracks(s.bus.model(), {s.latent, s.plain, 0U},
                                           audio::TapPoint::PreFader, 0.0, 3.0, 48000);
    REQUIRE(cap.size() == 3);
    for (const auto& c : cap) {
        REQUIRE(c.buffer != nullptr);
        CHECK(c.buffer->frame_count() == 72000);          // 3 beats
        const auto h = hits(*c.buffer);
        REQUIRE(h.size() == 1);
        CHECK(h[0] == kImpulseFrame);                      // not 100 samples late
    }
    CHECK(cap[0].buffer->samples_l[kImpulseFrame] == Approx(0.5F));
    CHECK(cap[1].buffer->samples_l[kImpulseFrame] == Approx(0.25F));
    CHECK(cap[2].buffer->samples_l[kImpulseFrame] == Approx(0.75F)); // master: both added
}

TEST_CASE("export_stems: one aligned file per track, mute ignored, stems sum to the master",
          "[audio][m24][render][plugins]") {
    Session s;
    s.group = s.bus.create_track(core::TrackCategory::Group, "Bus", 0x9A6FD0FF, "");
    s.aux = s.bus.create_track(core::TrackCategory::Aux, "Verb", 0x408CE6FF, "");
    REQUIRE(s.bus.set_track_output(s.plain, s.group));
    REQUIRE(s.bus.set_strip_mute(s.plain, true)); // muted tracks are still exported
    const auto dir = temp("baccan_stems_test");

    audio::StemOptions opt;
    opt.format = core::AudioExportFormat::WavFloat32;
    opt.tail_beats = 1.0;
    const auto files = audio::export_stems(s.bus.model(), dir, opt);
    // latent, plain, the demo tracks (2), group, aux, master
    REQUIRE(files.size() >= 6);
    CHECK(files.front().filename().string().starts_with("01 - "));
    CHECK(files.back().filename().string() == std::to_string(files.size()).insert(0, files.size() < 10 ? "0" : "") + " - Master.wav");

    std::map<std::string, std::shared_ptr<core::AudioClipBuffer>> by_name;
    for (const auto& f : files) {
        auto buf = core::load_audio_file(f);
        REQUIRE(buf != nullptr);
        by_name[f.stem().string().substr(5)] = buf;
    }
    const auto lat = by_name.at("latent");
    const auto pl = by_name.at("plain");
    const auto grp = by_name.at("Bus");
    const auto mst = by_name.at("Master");
    for (const auto& b : {lat, pl, grp, mst}) {
        REQUIRE(hits(*b).size() == 1);
        CHECK(hits(*b)[0] == kImpulseFrame);
        CHECK(b->frame_count() == lat->frame_count());
    }
    CHECK(lat->samples_l[kImpulseFrame] == Approx(0.5F));
    CHECK(pl->samples_l[kImpulseFrame] == Approx(0.25F));
    CHECK(grp->samples_l[kImpulseFrame] == Approx(0.25F)); // the Group holds `plain`
    CHECK(mst->samples_l[kImpulseFrame] == Approx(0.75F)); // master = latent + group
    std::filesystem::remove_all(dir);
}

TEST_CASE("freeze: renders after the inserts, bypasses them, locks the track, undoes",
          "[audio][m24][render][plugins]") {
    Session s;
    const auto dir = temp("baccan_freeze_test");
    const core::ProjectModel before = s.bus.model();
    REQUIRE(audio::freeze_track(s.bus, s.latent, dir, 48000));

    const core::TrackModel* t = s.bus.model().find_track(s.latent);
    REQUIRE(t != nullptr);
    CHECK(t->frozen);
    REQUIRE(t->frozen_clips.size() == 1);
    CHECK(t->frozen_clips[0].audio_buffer != nullptr);
    CHECK(std::filesystem::exists(t->frozen_clips[0].audio_path));

    // The track is locked: clips, devices and arming are refused until it is unfrozen.
    CHECK(s.bus.create_audio_clip(s.latent, "x", 3.0, 1.0, "", impulse(0.1F)) == 0);
    CHECK_FALSE(s.bus.load_device(s.latent, 0, ""));
    CHECK_FALSE(s.bus.set_device_param(s.latent, 0, 0, 0.3F, false));
    CHECK_FALSE(s.bus.set_track_armed(s.latent, true));
    CHECK_FALSE(audio::freeze_track(s.bus, s.latent, dir, 48000)); // already frozen
    CHECK(s.bus.set_strip_gain_db(s.latent, -3.0F, false));         // the mixer stays live
    CHECK(s.bus.set_strip_gain_db(s.latent, 0.0F, false));

    // The mix is unchanged by the freeze (same impulse, same place), and the latency is gone.
    audio::AudioEngine engine;
    engine.graph().prepare(48000.0, 256);
    engine.sync_from_project(s.bus.model());
    CHECK(engine.graph().total_latency_samples() == 0U);
    const auto cap = audio::capture_tracks(s.bus.model(), {0U}, audio::TapPoint::PostFader, 0.0, 3.0, 48000);
    REQUIRE(cap.size() == 1);
    REQUIRE(hits(*cap[0].buffer).size() == 1);
    CHECK(hits(*cap[0].buffer)[0] == kImpulseFrame);
    CHECK(cap[0].buffer->samples_l[kImpulseFrame] == Approx(0.75F));

    // Saves and loads (the rendered audio comes back from its file).
    const auto loaded = core::project_from_json_string(core::project_to_json_string(s.bus.model()), dir, nullptr);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->find_track(s.latent)->frozen);
    REQUIRE(loaded->find_track(s.latent)->frozen_clips.size() == 1);
    CHECK(loaded->find_track(s.latent)->frozen_clips[0].audio_buffer != nullptr);

    // Unfreeze restores editing and the live chain; undo / redo walk through it.
    REQUIRE(s.bus.unfreeze_track(s.latent));
    CHECK_FALSE(s.bus.model().find_track(s.latent)->frozen);
    CHECK(s.bus.model().find_track(s.latent)->frozen_clips.empty());
    CHECK(s.bus.create_audio_clip(s.latent, "x", 3.0, 1.0, "", impulse(0.1F)) != 0);
    REQUIRE(s.bus.undo()); // the new clip
    REQUIRE(s.bus.undo()); // the unfreeze
    CHECK(s.bus.model().find_track(s.latent)->frozen);
    while (s.bus.model().find_track(s.latent)->frozen) { // back through the fader edits to the freeze
        REQUIRE(s.bus.undo());
    }
    CHECK(s.bus.model() == before);
    std::filesystem::remove_all(dir);
}

TEST_CASE("freeze: deleting a key track is not blocked by the lock", "[core][m24][render]") {
    core::CommandBus bus{core::make_empty_project()};
    const auto key = bus.create_track(core::TrackCategory::Audio, "key", 0xFF0000FF, "");
    const auto pad = bus.create_track(core::TrackCategory::Audio, "pad", 0x00FF00FF, "");
    REQUIRE(bus.load_device(pad, 0, "baccan.compressor"));
    REQUIRE(bus.set_sidechain(pad, 0, key));
    REQUIRE(bus.create_audio_clip(pad, "i", 0.0, 1.0, "", impulse(0.1F)) != 0);
    core::ClipModel rendered;
    rendered.kind = core::ClipKind::Audio;
    rendered.audio_buffer = impulse(0.1F);
    rendered.length_beats = 1.0;
    REQUIRE(bus.freeze_track(pad, {rendered}));
    REQUIRE(bus.remove_track(key)); // clears the key inside the frozen track's insert
    CHECK(bus.model().find_track(pad)->inserts[0]->sidechain_track_id == 0);
    CHECK(bus.model().find_track(pad)->frozen);
}

TEST_CASE("bounce: a new audio track holds the render, the original goes silent, one undo step",
          "[audio][m24][render][plugins]") {
    Session s;
    const auto dir = temp("baccan_bounce_test");
    REQUIRE(s.bus.set_strip_gain_db(s.latent, -4.0F, false));
    const core::ProjectModel before = s.bus.model();
    const std::uint32_t copy = audio::bounce_track(s.bus, s.latent, dir, 48000);
    REQUIRE(copy != 0);

    const core::TrackModel* b = s.bus.model().find_track(copy);
    REQUIRE(b != nullptr);
    CHECK(b->kind == core::TrackCategory::Audio);
    CHECK(b->name == "latent (bounce)");
    CHECK(b->strip.gain_db == Approx(-4.0F));          // fader / pan / sends carry over
    CHECK(s.bus.model().find_track(s.latent)->strip.mute); // the original is muted
    REQUIRE(b->clips.size() == 1);
    CHECK(b->clips[0].start_beat == Approx(1.0));
    CHECK(b->clips[0].audio_buffer != nullptr);
    // placed right after the original
    const auto& ts = s.bus.model().tracks;
    const auto it = std::ranges::find_if(ts, [&](const core::TrackModel& t) { return t.track_id == s.latent; });
    REQUIRE(it != ts.end());
    CHECK((it + 1)->track_id == copy);

    REQUIRE(s.bus.undo());
    CHECK(s.bus.model() == before);
    std::filesystem::remove_all(dir);
}

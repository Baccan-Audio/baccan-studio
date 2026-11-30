#include "ai/ai_dsp_worker_pool.hpp"
#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "audio/channel_strip.hpp"
#include "audio/devices/device.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "core/command_bus.hpp"
#include "core/project_model.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

namespace {

std::shared_ptr<baccan::core::AudioClipBuffer> make_sine_buffer(std::uint32_t sample_rate,
                                                                double duration_sec,
                                                                double freq_hz, float amplitude) {
    const auto frames = static_cast<std::size_t>(static_cast<double>(sample_rate) * duration_sec);
    auto buf = std::make_shared<baccan::core::AudioClipBuffer>();
    buf->sample_rate = sample_rate;
    buf->samples_l.resize(frames);
    buf->samples_r.resize(frames);
    const double two_pi_f = 2.0 * std::numbers::pi * freq_hz;
    const double inv_sr = 1.0 / static_cast<double>(sample_rate);
    for (std::size_t i = 0; i < frames; ++i) {
        const float s = amplitude * static_cast<float>(std::sin(two_pi_f * static_cast<double>(i) * inv_sr));
        buf->samples_l[i] = s;
        buf->samples_r[i] = s;
    }
    return buf;
}

double compute_low_band_rms(const baccan::core::AudioClipBuffer& buf) {
    const std::size_t n = buf.frame_count();
    if (n == 0U) {
        return 0.0;
    }
    const double sr = (buf.sample_rate > 1000U) ? static_cast<double>(buf.sample_rate) : 48000.0;
    const double alpha = 1.0 - std::exp((-2.0 * std::numbers::pi * 250.0) / sr);
    double lp = 0.0;
    double sum_sq = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double mono = 0.5 * (static_cast<double>(buf.samples_l[i]) +
                                   static_cast<double>(buf.samples_r[i]));
        lp += alpha * (mono - lp);
        sum_sq += lp * lp;
    }
    return std::sqrt(sum_sq / static_cast<double>(n));
}

double compute_total_rms(const baccan::core::AudioClipBuffer& buf) {
    const std::size_t n = buf.frame_count();
    if (n == 0U) {
        return 0.0;
    }
    double sum_sq = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double l = static_cast<double>(buf.samples_l[i]);
        const double r = static_cast<double>(buf.samples_r[i]);
        sum_sq += 0.5 * (l * l + r * r);
    }
    return std::sqrt(sum_sq / static_cast<double>(n));
}

} // namespace

TEST_CASE("ChannelStrip computes LUFS, True Peak, and 3-band spectral telemetry on RT thread with 0 allocations",
          "[ai][m11]") {
    constexpr std::uint32_t kFrames = 2048U;
    constexpr double kSampleRate = 48000.0;

    baccan::audio::ChannelStrip strip(1U, baccan::audio::TrackKind::Audio, "Telemetry Strip");
    strip.prepare(kSampleRate, kFrames);
    strip.set_gain_db(0.0F);
    strip.set_pan(0.0F);

    std::vector<float> low_l(kFrames, 0.0F);
    std::vector<float> low_r(kFrames, 0.0F);
    std::vector<float> high_l(kFrames, 0.0F);
    std::vector<float> high_r(kFrames, 0.0F);
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        const double t = static_cast<double>(i) / kSampleRate;
        const float s_low = 0.8F * static_cast<float>(std::sin(2.0 * std::numbers::pi * 100.0 * t));
        const float s_high =
            0.8F * static_cast<float>(std::sin(2.0 * std::numbers::pi * 8000.0 * t));
        low_l[i] = s_low;
        low_r[i] = s_low;
        high_l[i] = s_high;
        high_r[i] = s_high;
    }

    baccan::audio::reset_rt_alloc_violations();
    {
        const baccan::audio::ScopedRtAudioGuard rt_guard;
        strip.clear_buffers(kFrames);
        strip.accumulate_input(low_l.data(), low_r.data(), kFrames, 1.0F);
        strip.process_post_fader(kFrames, true);
    }
    REQUIRE(baccan::audio::rt_alloc_violations() == 0U);

    const auto low_snap = strip.analysis_snapshot();
    CHECK(low_snap.lufs_momentary > -20.0F);
    CHECK(low_snap.true_peak_db > -6.0F);
    CHECK(low_snap.band_low_db > low_snap.band_high_db + 10.0F);

    baccan::audio::reset_rt_alloc_violations();
    {
        const baccan::audio::ScopedRtAudioGuard rt_guard;
        strip.clear_buffers(kFrames);
        strip.accumulate_input(high_l.data(), high_r.data(), kFrames, 1.0F);
        strip.process_post_fader(kFrames, true);
    }
    REQUIRE(baccan::audio::rt_alloc_violations() == 0U);

    const auto high_snap = strip.analysis_snapshot();
    CHECK(high_snap.lufs_momentary > -20.0F);
    CHECK(high_snap.band_high_db > high_snap.band_low_db + 10.0F);
}

TEST_CASE("AiDspWorkerPool audio-to-midi transcribes pitched sine melody accurately via MCP with Undo/Redo",
          "[ai][m11]") {
    constexpr std::uint32_t kSampleRate = 48000U;
    constexpr std::size_t kOneSecFrames = 48000U;
    auto melody_buf = std::make_shared<baccan::core::AudioClipBuffer>();
    melody_buf->sample_rate = kSampleRate;
    melody_buf->samples_l.resize(2U * kOneSecFrames);
    melody_buf->samples_r.resize(2U * kOneSecFrames);

    for (std::size_t i = 0; i < kOneSecFrames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(kSampleRate);
        const float a4 = 0.75F * static_cast<float>(std::sin(2.0 * std::numbers::pi * 440.0 * t));
        melody_buf->samples_l[i] = a4;
        melody_buf->samples_r[i] = a4;

        const float c5 =
            0.75F * static_cast<float>(std::sin(2.0 * std::numbers::pi * 523.2511306 * t));
        melody_buf->samples_l[kOneSecFrames + i] = c5;
        melody_buf->samples_r[kOneSecFrames + i] = c5;
    }

    baccan::audio::AudioEngine engine;
    baccan::core::ProjectModel proj;
    proj.title = "AudioToMidi M11";
    proj.transport.bpm = 120.0;
    baccan::core::CommandBus bus(std::move(proj));
    bus.set_change_listener(
        [&engine](const baccan::core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());

    const std::uint32_t audio_tid =
        bus.create_track(baccan::core::TrackCategory::Audio, "Lead Audio");
    REQUIRE(audio_tid > 0U);
    const std::uint32_t audio_cid = bus.create_audio_clip(audio_tid, "A4_C5", 0.0, 4.0, "", melody_buf);
    REQUIRE(audio_cid > 0U);

    baccan::ai::McpServer mcp(bus, engine);
    const nlohmann::json req = {
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "tools/call"},
        {"params",
         {
             {"name", "ai_audio_to_midi"},
             {"arguments",
              {
                  {"track_id", audio_tid},
                  {"clip_id", audio_cid},
              }},
         }},
    };
    const auto resp = nlohmann::json::parse(mcp.handle_jsonrpc_message(req.dump()));
    REQUIRE(resp.contains("result"));
    const auto& sc = resp["result"]["structuredContent"];
    REQUIRE(sc["ok"].get<bool>());
    REQUIRE(sc["note_count"].get<std::size_t>() >= 2U);

    const std::uint32_t target_tid = sc["target_track_id"].get<std::uint32_t>();
    const std::uint32_t midi_cid = sc["clip_id"].get<std::uint32_t>();
    REQUIRE(target_tid > 0U);
    REQUIRE(midi_cid > 0U);

    const baccan::core::ClipModel* midi_clip = bus.model().find_clip(target_tid, midi_cid);
    REQUIRE(midi_clip != nullptr);
    REQUIRE(midi_clip->kind == baccan::core::ClipKind::Midi);

    bool found_69 = false;
    bool found_72 = false;
    for (const auto& note : midi_clip->notes) {
        if (note.pitch == 69U) {
            found_69 = true;
        }
        if (note.pitch == 72U) {
            found_72 = true;
        }
    }
    CHECK(found_69);
    CHECK(found_72);

    REQUIRE(bus.undo());
    CHECK(bus.model().find_clip(target_tid, midi_cid) == nullptr);
    REQUIRE(bus.redo());
    CHECK(bus.model().find_clip(target_tid, midi_cid) != nullptr);
}

TEST_CASE("AiDspWorkerPool separates stems into Bass, Mid, and High WAV tracks via MCP",
          "[ai][m11]") {
    constexpr std::uint32_t kSampleRate = 48000U;
    constexpr std::size_t kFrames = 24000U; // 0.5 s
    auto mix_buf = std::make_shared<baccan::core::AudioClipBuffer>();
    mix_buf->sample_rate = kSampleRate;
    mix_buf->samples_l.resize(kFrames);
    mix_buf->samples_r.resize(kFrames);
    for (std::size_t i = 0; i < kFrames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(kSampleRate);
        const float s = 0.35F * static_cast<float>(std::sin(2.0 * std::numbers::pi * 100.0 * t)) +
                        0.30F * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * t)) +
                        0.30F * static_cast<float>(std::sin(2.0 * std::numbers::pi * 8000.0 * t));
        mix_buf->samples_l[i] = s;
        mix_buf->samples_r[i] = s;
    }

    const std::filesystem::path stems_dir =
        std::filesystem::temp_directory_path() / "baccan_m11_stems";
    std::error_code ec;
    std::filesystem::remove_all(stems_dir, ec);

    baccan::audio::AudioEngine engine;
    baccan::core::ProjectModel proj;
    proj.title = "StemSep M11";
    baccan::core::CommandBus bus(std::move(proj));
    bus.set_change_listener(
        [&engine](const baccan::core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());

    const std::uint32_t audio_tid =
        bus.create_track(baccan::core::TrackCategory::Audio, "Full Mix");
    const std::uint32_t audio_cid = bus.create_audio_clip(audio_tid, "Mix", 0.0, 1.0, "", mix_buf);
    REQUIRE(audio_cid > 0U);

    baccan::ai::McpServer mcp(bus, engine);
    const nlohmann::json req = {
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "tools/call"},
        {"params",
         {
             {"name", "ai_separate_stems"},
             {"arguments",
              {
                  {"track_id", audio_tid},
                  {"clip_id", audio_cid},
                  {"output_dir", stems_dir.string()},
              }},
         }},
    };
    const auto resp = nlohmann::json::parse(mcp.handle_jsonrpc_message(req.dump()));
    REQUIRE(resp.contains("result"));
    const auto& sc = resp["result"]["structuredContent"];
    REQUIRE(sc["ok"].get<bool>());
    REQUIRE(sc["stems"].size() == 3U);

    std::shared_ptr<baccan::core::AudioClipBuffer> bass_wav;
    std::shared_ptr<baccan::core::AudioClipBuffer> high_wav;
    for (const auto& stem : sc["stems"]) {
        const std::uint32_t stem_tid = stem["track_id"].get<std::uint32_t>();
        const std::uint32_t stem_cid = stem["clip_id"].get<std::uint32_t>();
        const std::filesystem::path wav_path = stem["wav_path"].get<std::string>();
        const std::string stem_name = stem["stem"].get<std::string>();

        CHECK(bus.model().find_track(stem_tid) != nullptr);
        CHECK(bus.model().find_clip(stem_tid, stem_cid) != nullptr);
        REQUIRE(std::filesystem::exists(wav_path));

        auto loaded = baccan::core::load_wav_file(wav_path);
        REQUIRE(loaded != nullptr);
        REQUIRE(loaded->frame_count() == kFrames);
        CHECK(compute_total_rms(*loaded) > 0.01);

        if (stem_name == "Bass") {
            bass_wav = loaded;
        } else if (stem_name == "High") {
            high_wav = loaded;
        }
    }

    REQUIRE(bass_wav != nullptr);
    REQUIRE(high_wav != nullptr);
    CHECK(compute_low_band_rms(*bass_wav) > compute_low_band_rms(*high_wav) * 5.0);

    std::filesystem::remove_all(stems_dir, ec);
}

TEST_CASE("McpServer baccan://mixer/analysis and ai_auto_mix balance levels and EQ with Undo/Redo",
          "[ai][m11]") {
    baccan::audio::AudioEngine engine;
    baccan::core::ProjectModel proj;
    proj.title = "AutoMix M11";
    baccan::core::CommandBus bus(std::move(proj));
    bus.set_change_listener(
        [&engine](const baccan::core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());

    // Track 1: quiet bass-heavy audio clip (amplitude 0.05 @ 100 Hz -> gain up + EQ)
    const std::uint32_t quiet_tid =
        bus.create_track(baccan::core::TrackCategory::Audio, "Quiet Bass");
    auto quiet_buf = make_sine_buffer(48000U, 0.5, 100.0, 0.05F);
    REQUIRE(bus.create_audio_clip(quiet_tid, "QuietClip", 0.0, 1.0, "", quiet_buf) > 0U);

    // Track 2: loud balanced mid+high audio clip (amplitude ~0.7 -> gain down, no EQ needed)
    const std::uint32_t loud_tid =
        bus.create_track(baccan::core::TrackCategory::Audio, "Loud Lead");
    auto loud_buf = std::make_shared<baccan::core::AudioClipBuffer>();
    loud_buf->sample_rate = 48000U;
    loud_buf->samples_l.resize(24000U);
    loud_buf->samples_r.resize(24000U);
    for (std::size_t i = 0; i < 24000U; ++i) {
        const double t = static_cast<double>(i) / 48000.0;
        const float s = 0.50F * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * t)) +
                        0.45F * static_cast<float>(std::sin(2.0 * std::numbers::pi * 6000.0 * t));
        loud_buf->samples_l[i] = s;
        loud_buf->samples_r[i] = s;
    }
    REQUIRE(bus.create_audio_clip(loud_tid, "LoudClip", 0.0, 1.0, "", loud_buf) > 0U);

    baccan::ai::McpServer mcp(bus, engine);

    // Read baccan://mixer/analysis resource
    const auto analysis_resp = nlohmann::json::parse(mcp.handle_jsonrpc_message(
        R"({"jsonrpc":"2.0","id":10,"method":"resources/read","params":{"uri":"baccan://mixer/analysis"}})"));
    REQUIRE(analysis_resp.contains("result"));
    const auto analysis =
        nlohmann::json::parse(analysis_resp["result"]["contents"][0]["text"].get<std::string>());
    REQUIRE(analysis["tracks"].size() == 2U);
    REQUIRE(analysis.contains("master"));
    CHECK(analysis["master"].contains("lufs_momentary"));
    CHECK(analysis["master"].contains("true_peak_db"));
    CHECK(analysis["master"].contains("band_low_db"));
    CHECK(analysis["master"].contains("band_mid_db"));
    CHECK(analysis["master"].contains("band_high_db"));

    const std::size_t undo_before_automix = bus.undo_count();

    // Call ai_auto_mix
    const auto automix_resp = nlohmann::json::parse(mcp.handle_jsonrpc_message(
        R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"ai_auto_mix","arguments":{"target_lufs":-14.0,"apply_eq":true}}})"));
    REQUIRE(automix_resp.contains("result"));
    const auto& sc = automix_resp["result"]["structuredContent"];
    REQUIRE(sc["ok"].get<bool>());
    REQUIRE(sc["adjusted_tracks"].get<std::size_t>() == 2U);

    const baccan::core::TrackModel* quiet_trk = bus.model().find_track(quiet_tid);
    const baccan::core::TrackModel* loud_trk = bus.model().find_track(loud_tid);
    REQUIRE(quiet_trk != nullptr);
    REQUIRE(loud_trk != nullptr);
    CHECK(quiet_trk->strip.gain_db > 0.0F);
    CHECK(loud_trk->strip.gain_db < 0.0F);

    // The bass-heavy track gets an equalizer: low shelf -3.6 dB, high shelf +3.6 dB; nothing else moves
    // (the high-pass filter and the mid frequency stay where they were: AUDIT_2).
    const auto eq_value = [&](std::uint32_t param) -> std::optional<float> {
        for (const auto& slot : bus.model().find_track(quiet_tid)->inserts) {
            if (slot.has_value() && slot->plugin_id == "baccan.eq3") {
                for (const auto& [id, value] : slot->params) {
                    if (id == param) {
                        return value;
                    }
                }
                const auto probe = baccan::audio::create_builtin_device("baccan.eq3", false);
                return probe->param_info(param).default_normalized;
            }
        }
        return std::nullopt;
    };
    REQUIRE(eq_value(1U).has_value());                              // Low Gain
    CHECK(*eq_value(1U) == Catch::Approx((15.0 - 3.6) / 30.0).margin(0.003));
    CHECK(*eq_value(0U) == Catch::Approx(0.0F));                    // High-Pass: off
    CHECK(*eq_value(2U) == Catch::Approx(0.5F));                    // Mid Freq
    CHECK(*eq_value(3U) == Catch::Approx(0.5F));                    // Mid Gain: 0 dB
    CHECK(*eq_value(4U) == Catch::Approx((15.0 + 3.6) / 30.0).margin(0.003)); // High Gain: dull top lifted
    for (const auto& slot : loud_trk->inserts) {
        CHECK_FALSE(slot.has_value());
    }

    // Verify Undo reverts strip gain change (first undo reverts loud_tid gain_db; remaining undos revert quiet_tid EQ & gain_db)
    REQUIRE(bus.undo());
    CHECK(bus.model().find_track(loud_tid)->strip.gain_db == Catch::Approx(0.0F));
    while (bus.undo_count() > undo_before_automix) {
        REQUIRE(bus.undo());
    }
    CHECK(bus.model().find_track(quiet_tid)->strip.gain_db == Catch::Approx(0.0F));
    CHECK(bus.model().find_track(loud_tid)->strip.gain_db == Catch::Approx(0.0F));
    CHECK_FALSE(eq_value(1U).has_value()); // the equalizer it added is gone again

    // Verify Redo restores the balanced gains
    while (bus.can_redo()) {
        REQUIRE(bus.redo());
    }
    CHECK(bus.model().find_track(quiet_tid)->strip.gain_db > 0.0F);
    CHECK(bus.model().find_track(loud_tid)->strip.gain_db < 0.0F);
    REQUIRE(eq_value(1U).has_value());
    CHECK(*eq_value(1U) == Catch::Approx((15.0 - 3.6) / 30.0).margin(0.003));
}

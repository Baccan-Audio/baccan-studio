#include "core/asset_cache.hpp"
#include "core/audio_codecs.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"
#include "core/zip_archive.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <numbers>

using namespace baccan::core;
namespace fs = std::filesystem;

namespace {

fs::path fresh_dir(const char* name) {
    const fs::path dir = fs::temp_directory_path() / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::shared_ptr<AudioClipBuffer> tone(double hz, std::uint32_t rate = 44100, double seconds = 0.5) {
    auto b = std::make_shared<AudioClipBuffer>();
    b->sample_rate = rate;
    const auto n = static_cast<std::size_t>(rate * seconds);
    b->samples_l.resize(n);
    b->samples_r.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto v = static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
        b->samples_l[i] = v;
        b->samples_r[i] = -v;
    }
    return b;
}

void use_private_cache(const fs::path& dir) {
    ::setenv("BACCAN_CACHE_DIR", dir.string().c_str(), 1);
}

} // namespace

TEST_CASE("ZIP writer and reader round-trip stored and deflated entries", "[m21]") {
    const auto dir = fresh_dir("baccan_zip_test");
    const std::string text(100000, 'x');
    {
        std::ofstream(dir / "blob.bin", std::ios::binary) << std::string(3'000'000, '\x7f');
    }
    ZipWriter w;
    REQUIRE(w.open(dir / "a.zip"));
    REQUIRE(w.add_data("hello.txt", "hello world", false));
    REQUIRE(w.add_data("big.txt", text, true));
    REQUIRE(w.add_file("audio/001-blob.bin", dir / "blob.bin"));
    REQUIRE(w.close());
    CHECK_FALSE(fs::exists(dir / "a.zip.tmp"));
    CHECK(is_zip_file(dir / "a.zip"));

    ZipReader r;
    REQUIRE(r.open(dir / "a.zip"));
    REQUIRE(r.entries().size() == 3);
    std::string got;
    REQUIRE(r.read(*r.find("hello.txt"), got));
    CHECK(got == "hello world");
    REQUIRE(r.read(*r.find("big.txt"), got));
    CHECK(got == text);
    CHECK(r.find("big.txt")->comp_size < 1000); // deflate worked
    REQUIRE(r.extract(*r.find("audio/001-blob.bin"), dir / "out.bin"));
    CHECK(fs::file_size(dir / "out.bin") == 3'000'000);
    CHECK(r.find("nope") == nullptr);
}

TEST_CASE("ZIP reader rejects corrupt archives", "[m21]") {
    const auto dir = fresh_dir("baccan_zip_corrupt_test");
    ZipWriter w;
    REQUIRE(w.open(dir / "a.zip"));
    REQUIRE(w.add_data("x.txt", std::string(5000, 'q'), false));
    REQUIRE(w.close());

    {   // flip a byte inside the stored data: the CRC check catches it
        std::fstream f(dir / "a.zip", std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(200);
        f.put('Z');
    }
    ZipReader r;
    REQUIRE(r.open(dir / "a.zip"));
    std::string got;
    CHECK_FALSE(r.read(*r.find("x.txt"), got));
    CHECK(r.error().find("Checksum") != std::string::npos);

    {   // truncated file: no central directory
        std::ofstream(dir / "t.zip", std::ios::binary) << "PK\x03\x04 truncated";
    }
    ZipReader t;
    CHECK_FALSE(t.open(dir / "t.zip"));
}

TEST_CASE("Container: recorded WAV, MP3 and a RAM-only clip survive deleting the originals", "[m21]") {
    const auto dir = fresh_dir("baccan_container_test");
    use_private_cache(dir / "cache");

    // Sources: a "recorded" WAV on disk, an MP3 on disk (skipped if no encoder), a RAM-only clip.
    const auto wav_buf = tone(440.0);
    REQUIRE(write_wav_file(dir / "take1.wav", wav_buf->samples_l.data(), wav_buf->samples_r.data(),
                           wav_buf->frame_count(), wav_buf->sample_rate, WavBitDepth::Pcm16));
    const bool have_mp3 = audio_export_available(AudioExportFormat::Mp3);
    if (have_mp3) {
        const auto mp3_buf = tone(880.0);
        REQUIRE(write_audio_file(dir / "loop.mp3", mp3_buf->samples_l.data(), mp3_buf->samples_r.data(),
                                 mp3_buf->frame_count(), mp3_buf->sample_rate, AudioExportFormat::Mp3));
    }
    const auto ram_buf = tone(220.0, 48000, 0.25);

    CommandBus bus{make_empty_project()};
    const auto track = bus.create_track(TrackCategory::Audio, "Audio 1");
    REQUIRE(track != 0);
    REQUIRE(bus.create_audio_clip(track, "take", 0.0, 2.0, (dir / "take1.wav").string(),
                                  load_audio_file(dir / "take1.wav")) != 0);
    if (have_mp3) {
        REQUIRE(bus.create_audio_clip(track, "loop", 2.0, 2.0, (dir / "loop.mp3").string(),
                                      load_audio_file(dir / "loop.mp3")) != 0);
    }
    REQUIRE(bus.create_audio_clip(track, "ram", 4.0, 1.0, "", ram_buf) != 0);

    const fs::path project = dir / "song.baccan";
    std::string err;
    REQUIRE(save_project_file(bus.model(), project, &err));
    CHECK(is_zip_file(project));
    CHECK_FALSE(fs::exists(dir / "song.baccan.tmp"));

    // Everything is inside the file: delete the originals and the cache, then open it.
    fs::remove(dir / "take1.wav");
    fs::remove(dir / "loop.mp3");
    fs::remove_all(dir / "cache");

    auto loaded = load_project_file(project, &err);
    REQUIRE(loaded.has_value());
    const TrackModel* t = nullptr;
    for (const auto& trk : loaded->tracks) {
        if (trk.kind == TrackCategory::Audio) {
            t = &trk;
        }
    }
    REQUIRE(t != nullptr);
    REQUIRE(t->clips.size() == (have_mp3 ? 3U : 2U));
    for (const ClipModel& c : t->clips) {
        REQUIRE(c.audio_buffer != nullptr);
        CHECK(c.audio_buffer->frame_count() > 5000);
        CHECK(fs::exists(c.audio_path));                       // extracted to the cache
        CHECK(c.audio_path.find((dir / "cache").string()) == 0); // never next to the project
    }
    const ClipModel& take = t->clips[0];
    CHECK(take.audio_buffer->frame_count() == wav_buf->frame_count());
    CHECK(std::fabs(take.audio_buffer->samples_l[1000] - wav_buf->samples_l[1000]) < 1e-3F);
    const ClipModel& ram = t->clips.back();
    CHECK(ram.audio_buffer->sample_rate == 48000);
    CHECK(std::fabs(ram.audio_buffer->samples_l[500] - ram_buf->samples_l[500]) < 1e-6F); // float WAV: exact

    // Saving the loaded project again (its audio now lives in the cache) works and stays small.
    REQUIRE(save_project_file(*loaded, dir / "again.baccan", &err));
    auto again = load_project_file(dir / "again.baccan", &err);
    REQUIRE(again.has_value());
    CHECK(again->tracks.size() == loaded->tracks.size());
}

TEST_CASE("Text projects (.baccan text, .baccan.json) still open next to the container", "[m21]") {
    const auto dir = fresh_dir("baccan_container_text_test");
    use_private_cache(dir / "cache");
    const ProjectModel project = make_first_playable_demo_project();
    std::string err;
    for (const char* name : {"text.baccan", "legacy.baccan.json"}) {
        REQUIRE(save_project_text_file(project, dir / name, &err));
        CHECK_FALSE(is_zip_file(dir / name));
        auto loaded = load_project_file(dir / name, &err);
        REQUIRE(loaded.has_value());
        CHECK(loaded->tracks.size() == project.tracks.size());
    }
    // Plain names keep text; only `.baccan` becomes a container.
    REQUIRE(save_project_file(project, dir / "plain.baccan.json", &err));
    CHECK_FALSE(is_zip_file(dir / "plain.baccan.json"));
    REQUIRE(save_project_file(project, dir / "box.baccan", &err));
    CHECK(is_zip_file(dir / "box.baccan"));
    // project.json inside the container is the same text format ("format" marker included).
    ZipReader z;
    REQUIRE(z.open(dir / "box.baccan"));
    std::string json;
    REQUIRE(z.read(*z.find("project.json"), json));
    CHECK(json.find("\"format\": \"baccan-project\"") != std::string::npos);
}

TEST_CASE("Asset cache: work directory is per project, garbage collection keeps recent files", "[m21]") {
    const auto dir = fresh_dir("baccan_cache_test");
    use_private_cache(dir);
    CHECK(project_work_dir("/a/b.baccan") != project_work_dir("/a/c.baccan"));
    CHECK(project_work_dir("/a/b.baccan") == project_work_dir("/a/b.baccan"));
    CHECK(project_work_dir("").filename() == "untitled");
    CHECK(project_work_dir("/a/b.baccan").string().find(dir.string()) == 0);

    fs::create_directories(asset_cache_dir() / "old");
    std::ofstream(asset_cache_dir() / "old" / "x.wav") << "x";
    fs::last_write_time(asset_cache_dir() / "old" / "x.wav",
                        fs::file_time_type::clock::now() - std::chrono::hours(24 * 60));
    fs::last_write_time(asset_cache_dir() / "old", fs::file_time_type::clock::now() - std::chrono::hours(24 * 60));
    fs::create_directories(asset_cache_dir() / "new");
    std::ofstream(asset_cache_dir() / "new" / "y.wav") << "y";
    CHECK(collect_cache_garbage(std::chrono::hours(24 * 30)) == 1);
    CHECK_FALSE(fs::exists(asset_cache_dir() / "old"));
    CHECK(fs::exists(asset_cache_dir() / "new"));
}

TEST_CASE("Extracted audio shares a SHA-256 cache entry across archives with the same payload", "[m21][container]") {
    const auto dir = fresh_dir("baccan_asset_key_test");
    use_private_cache(dir / "cache");
    const auto make_zip = [&](const fs::path& path, std::string_view text, std::string_view payload) {
        ZipWriter zip;
        REQUIRE(zip.open(path));
        REQUIRE(zip.add_data("project.json", text, true));
        REQUIRE(zip.add_data("audio/001-test.wav", payload, false));
        REQUIRE(zip.close());
    };
    make_zip(dir / "a.baccan", "first", "fixture audio");
    make_zip(dir / "b.baccan", "second", "fixture audio");
    make_zip(dir / "c.baccan", "third", "second sample");
    const auto extract = [](ZipReader& zip) {
        const auto* entry = zip.find("audio/001-test.wav");
        REQUIRE(entry != nullptr);
        return extract_asset(zip, *entry);
    };
    ZipReader a, b, c;
    REQUIRE(a.open(dir / "a.baccan"));
    REQUIRE(b.open(dir / "b.baccan"));
    REQUIRE(c.open(dir / "c.baccan"));
    const auto cached = extract(a);
    REQUIRE(fs::is_regular_file(cached));
    CHECK(cached.parent_path().filename().string().size() == 64);
    CHECK(extract(b) == cached);
    const auto other = extract(c);
    REQUIRE(fs::is_regular_file(other));
    CHECK(other != cached);
}

TEST_CASE("Opening an old text project with relative audio and saving it embeds that audio", "[m21]") {
    const auto dir = fresh_dir("baccan_container_relative_test");
    use_private_cache(dir / "cache");
    const auto buf = tone(330.0);
    REQUIRE(write_wav_file(dir / "sample.wav", buf->samples_l.data(), buf->samples_r.data(),
                           buf->frame_count(), buf->sample_rate));
    CommandBus bus{make_empty_project()};
    const auto track = bus.create_track(TrackCategory::Audio, "Audio 1");
    REQUIRE(bus.create_audio_clip(track, "rel", 0.0, 2.0, "sample.wav", load_audio_file(dir / "sample.wav")) != 0);
    std::string err;
    REQUIRE(save_project_text_file(bus.model(), dir / "old.baccan.json", &err));

    auto old = load_project_file(dir / "old.baccan.json", &err); // relative path resolved against the folder
    REQUIRE(old.has_value());
    REQUIRE(save_project_file(*old, dir / "new.baccan", &err));
    fs::remove(dir / "sample.wav");
    fs::remove(dir / "old.baccan.json");
    auto moved = load_project_file(dir / "new.baccan", &err);
    REQUIRE(moved.has_value());
    const TrackModel* t = nullptr;
    for (const auto& trk : moved->tracks) {
        if (trk.kind == TrackCategory::Audio) {
            t = &trk;
        }
    }
    REQUIRE(t != nullptr);
    REQUIRE(t->clips.size() == 1);
    REQUIRE(t->clips[0].audio_buffer != nullptr);
    CHECK(t->clips[0].audio_buffer->frame_count() == buf->frame_count());
}

TEST_CASE("Received projects do not resolve external audio; private recovery retains it", "[m21][project-audio]") {
    const auto dir = fresh_dir("baccan_project_audio_trust_test");
    const auto project_dir = dir / "received";
    fs::create_directories(project_dir);
    const auto audio = tone(330.0);
    const auto wav = dir / "local-take.wav";
    REQUIRE(write_wav_file(wav, audio->samples_l.data(), audio->samples_r.data(),
                           audio->frame_count(), audio->sample_rate));
    const auto linked = project_dir / "linked.wav";
    fs::create_symlink(wav, linked);
    std::string error;
    for (const auto& reference : {wav, fs::path("../local-take.wav"), fs::path("linked.wav")}) {
        CommandBus bus{make_empty_project()};
        const auto track = bus.create_track(TrackCategory::Audio, "Take");
        REQUIRE(bus.create_audio_clip(track, "Take", 0.0, 2.0, reference.string(), audio) != 0);
        const auto text_project = project_dir / "song.baccan.json";
        REQUIRE(save_project_text_file(bus.model(), text_project, &error));
        CHECK_FALSE(load_project_file(text_project, &error));
        CHECK(error.find("External audio reference refused") != std::string::npos);

        if (reference == wav) {
            const auto container = project_dir / "song.baccan";
            ZipWriter zip;
            REQUIRE(zip.open(container));
            REQUIRE(zip.add_data("project.json", project_to_json_string(bus.model()), true));
            REQUIRE(zip.close());
            CHECK_FALSE(load_project_file(container, &error));
            CHECK(error.find("must embed its audio") != std::string::npos);

            const auto config = dir / "config";
            REQUIRE(write_autosave(config, 42, bus.model(), text_project, &error));
            const auto snapshots = find_recoverable_autosaves(config, [](long) { return false; });
            REQUIRE(snapshots.size() == 1);
            const auto loaded = load_trusted_recovery_snapshot(snapshots[0].project_file, &error);
            REQUIRE(loaded);
            REQUIRE(loaded->find_track(track)->clips.front().audio_buffer != nullptr);
        }
    }
}

TEST_CASE("Container: a frozen track keeps its rendered audio across reopen and save", "[m21]") {
    const auto dir = fresh_dir("baccan_container_frozen_test");
    use_private_cache(dir / "cache");
    const auto original = tone(440.0, 48000, 0.25);
    const auto rendered = tone(220.0, 48000, 0.25);
    REQUIRE(write_wav_file(dir / "take.wav", original->samples_l.data(), original->samples_r.data(),
                           original->frame_count(), original->sample_rate, WavBitDepth::Float32));

    CommandBus bus{make_empty_project()};
    const auto track = bus.create_track(TrackCategory::Audio, "Audio 1");
    REQUIRE(bus.create_audio_clip(track, "take", 0.0, 0.5, (dir / "take.wav").string(),
                                  load_audio_file(dir / "take.wav")) != 0);
    ClipModel render;
    render.kind = ClipKind::Audio;
    render.name = "frozen render";
    render.length_beats = 0.5;
    render.audio_buffer = rendered;
    REQUIRE(bus.freeze_track(track, {render}));

    std::string err;
    REQUIRE(save_project_file(bus.model(), dir / "frozen.baccan", &err));
    fs::remove(dir / "take.wav");
    // Reopen, save to another file, forget every extracted file, and open that one.
    auto loaded = load_project_file(dir / "frozen.baccan", &err);
    REQUIRE(loaded.has_value());
    REQUIRE(save_project_file(*loaded, dir / "second.baccan", &err));
    fs::remove_all(dir / "cache");
    auto again = load_project_file(dir / "second.baccan", &err);
    REQUIRE(again.has_value());

    const TrackModel* t = nullptr;
    for (const auto& trk : again->tracks) {
        if (trk.frozen) {
            t = &trk;
        }
    }
    REQUIRE(t != nullptr);
    REQUIRE(t->frozen_clips.size() == 1);
    const ClipModel& kept = t->frozen_clips.front();
    REQUIRE(kept.audio_buffer != nullptr);
    CHECK(kept.audio_buffer->frame_count() == rendered->frame_count());
    CHECK(std::fabs(kept.audio_buffer->samples_l[500] - rendered->samples_l[500]) < 1e-6F);
    REQUIRE(t->clips.size() == 1); // the original clip is still there for Unfreeze
    REQUIRE(t->clips.front().audio_buffer != nullptr);
    CHECK(std::fabs(t->clips.front().audio_buffer->samples_l[500] - original->samples_l[500]) < 1e-6F);
}

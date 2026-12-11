// 0.2 Video panel: the project's video, its placement and the decoder (docs/VIDEO.md).

#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_model.hpp"
#include "core/video_decoder.hpp"
#include "core/video_project.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <string>

using namespace baccan::core;

TEST_CASE("Video: placement maps the Timeline into the file", "[video]") {
    CHECK(video_time_at(10.0, 4.0, 0.0) == Catch::Approx(6.0));
    CHECK(video_time_at(10.0, 4.0, 2.5) == Catch::Approx(8.5));
    CHECK(video_time_at(4.0, 4.0, 1.0) == Catch::Approx(1.0));
    CHECK(video_time_at(3.9, 4.0, 1.0) < 0.0); // before the start: black

    int w = 0;
    int h = 0;
    fit_video_size(1920, 1080, 1280, 720, w, h);
    CHECK((w == 1280 && h == 720));
    fit_video_size(320, 240, 1280, 720, w, h); // never upscaled
    CHECK((w == 320 && h == 240));
    fit_video_size(1920, 1080, 641, 1000, w, h); // even sizes, aspect kept
    CHECK((w == 640 && h == 360));
    fit_video_size(0, 0, 0, 0, w, h);
    CHECK((w >= 2 && h >= 2));
}

TEST_CASE("Video: set, edit, undo and remove through the CommandBus", "[video]") {
    CommandBus bus(make_first_playable_demo_project());
    CHECK_FALSE(bus.clear_video()); // nothing to remove
    CHECK_FALSE(bus.set_video(VideoModel{})); // no path

    VideoModel v;
    v.path = "/films/scene.mp4";
    v.start_beat = 8.0;
    v.offset_seconds = 1.5;
    REQUIRE(bus.set_video(v));
    REQUIRE(bus.model().video.has_value());
    CHECK(bus.model().video->start_beat == 8.0);
    CHECK_FALSE(bus.set_video(v)); // nothing changes

    VideoModel odd = v;
    odd.start_beat = -3.0;
    odd.offset_seconds = -1.0;
    odd.opacity = 7.0F;
    REQUIRE(bus.set_video(odd));
    CHECK(bus.model().video->start_beat == 0.0);
    CHECK(bus.model().video->offset_seconds == 0.0);
    CHECK(bus.model().video->opacity == 1.0F);

    // A drag is one undo step.
    VideoModel drag = *bus.model().video;
    for (int i = 1; i <= 5; ++i) {
        drag.start_beat = i;
        REQUIRE(bus.set_video(drag, true));
    }
    REQUIRE(bus.undo());
    CHECK(bus.model().video->start_beat == 0.0);
    REQUIRE(bus.undo());
    CHECK(bus.model().video->start_beat == 8.0);

    REQUIRE(bus.clear_video());
    CHECK_FALSE(bus.model().video.has_value());
    REQUIRE(bus.undo());
    CHECK(bus.model().video.has_value());
}

TEST_CASE("Video: the project keeps its video", "[video]") {
    ProjectModel project = make_first_playable_demo_project();
    const std::string plain = project_to_json_string(project);
    CHECK(plain.find("\"video\"") == std::string::npos); // projects without one stay as they were

    project.video = VideoModel{"clips/scene.mp4", 12.5, 3.25, 0.75F};
    const auto loaded = project_from_json_string(project_to_json_string(project));
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->video.has_value());
    CHECK(*loaded->video == *project.video);
    CHECK(*loaded == project);

    // Hostile values are tamed, a video without a path is dropped.
    auto bad = project_from_json_string(R"({"format":"baccan-project","format_version":1,
        "video":{"path":"a.mp4","start_beat":-4,"offset_seconds":"x","opacity":9}})");
    REQUIRE(bad.has_value());
    REQUIRE(bad->video.has_value());
    CHECK(bad->video->start_beat == 0.0);
    CHECK(bad->video->offset_seconds == 0.0);
    CHECK(bad->video->opacity == 1.0F);
    auto none = project_from_json_string(R"({"format":"baccan-project","format_version":1,"video":{"path":""}})");
    REQUIRE(none.has_value());
    CHECK_FALSE(none->video.has_value());

    ProjectModel rel;
    rel.source_dir = "/work/film";
    CHECK(resolve_video_path(rel, "cut.mp4") == std::filesystem::path("/work/film/cut.mp4"));
    CHECK(resolve_video_path(rel, "/abs/cut.mp4") == std::filesystem::path("/abs/cut.mp4"));
}

TEST_CASE("Video: a missing file is refused with a reason", "[video]") {
    std::string why;
    CHECK(VideoDecoder::open("/nonexistent/baccan-video.mp4", &why) == nullptr);
    CHECK_FALSE(why.empty());

    CommandBus bus(make_first_playable_demo_project());
    std::string error;
    CHECK(import_video_sound(bus, &error).clip_id == 0U);
    CHECK(error == "the project has no video");
}

TEST_CASE("Video: decodes an H.264 MP4 and imports its sound", "[video][ffmpeg]") {
    if (!VideoDecoder::available() || std::system("ffmpeg -version > /dev/null 2>&1") != 0) {
        SKIP("needs a build with video support and the ffmpeg command");
    }
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "baccan-video-test";
    std::filesystem::create_directories(dir);
    const std::filesystem::path file = dir / "clip.mp4";
    const std::string cmd = "ffmpeg -v error -y -f lavfi -i testsrc=size=320x240:rate=25:duration=3 "
                            "-f lavfi -i sine=frequency=440:duration=3 -c:v libx264 -g 25 -pix_fmt yuv420p "
                            "-c:a aac -shortest '" + file.string() + "'";
    if (std::system(cmd.c_str()) != 0) {
        SKIP("ffmpeg could not make an H.264 test clip (no libx264?)");
    }
    std::string why;
    auto decoder = VideoDecoder::open(file, &why);
    REQUIRE(decoder != nullptr);
    CHECK(decoder->info().width == 320);
    CHECK(decoder->info().height == 240);
    CHECK(decoder->info().codec == "h264");
    CHECK(decoder->info().frame_rate == Catch::Approx(25.0));
    CHECK(decoder->info().duration_seconds == Catch::Approx(3.0).margin(0.1));
    CHECK(decoder->info().has_audio);

    VideoFrame frame;
    REQUIRE(decoder->frame_at(0.0, frame, 1280, 720));
    CHECK((frame.width == 320 && frame.height == 240));
    CHECK(frame.rgba.size() == 320U * 240U * 4U);
    CHECK(frame.seconds == Catch::Approx(0.0).margin(0.001));
    // Forward, a jump ahead, and back: always the frame on screen at that time.
    REQUIRE(decoder->frame_at(0.5, frame, 160, 160)); // between frames 12 (0.48 s) and 13 (0.52 s)
    CHECK(frame.seconds == Catch::Approx(0.48).margin(0.001));
    CHECK((frame.width == 160 && frame.height == 120));
    REQUIRE(decoder->frame_at(0.53, frame, 160, 160));
    CHECK(frame.seconds == Catch::Approx(0.52).margin(0.001));
    REQUIRE(decoder->frame_at(2.5, frame, 160, 160));
    CHECK(frame.seconds == Catch::Approx(2.48).margin(0.05));
    REQUIRE(decoder->frame_at(1.0, frame, 160, 160));
    CHECK(frame.seconds == Catch::Approx(1.0).margin(0.001));
    CHECK_FALSE(decoder->frame_at(10.0, frame, 160, 160)); // past the end
    const std::atomic<bool> cancelled{true};
    CHECK_FALSE(decoder->frame_at(0.2, frame, 160, 160, &cancelled)); // a newer time is wanted
    REQUIRE(decoder->frame_at(0.2, frame, 160, 160));
    CHECK(frame.seconds == Catch::Approx(0.2).margin(0.001));

    CommandBus bus(make_first_playable_demo_project());
    REQUIRE(bus.set_video(VideoModel{file.string(), 4.0, 1.0, 1.0F}));
    std::string error;
    const auto made = import_video_sound(bus, &error);
    INFO(error);
    REQUIRE(made.clip_id != 0U);
    const ClipModel* clip = bus.model().find_clip(made.track_id, made.clip_id);
    REQUIRE(clip != nullptr);
    CHECK(clip->start_beat == 4.0);
    CHECK(clip->source_offset_beats == Catch::Approx(1.0 * bus.model().transport.bpm / 60.0));
    std::filesystem::remove_all(dir);
}

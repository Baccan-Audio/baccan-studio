// Convert to mono: the new audio, undo, shared sources, stretched clips and the project round trip.
#include "core/clip_channels.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <filesystem>
#include <memory>
#include <string>

using Catch::Approx;
namespace core = baccan::core;
namespace fs = std::filesystem;

namespace {

/// A silent left channel and a signal on the right, like a microphone on the second input.
struct Take {
    fs::path dir;
    fs::path file;
    core::CommandBus bus{core::make_empty_project()};
    std::uint32_t track = 0;
    std::uint32_t clip = 0;

    explicit Take(const std::string& name, double rate = 1.0)
        : dir(fs::temp_directory_path() / ("baccan-mono-" + name + "-" + std::to_string(::getpid()))) {
        fs::remove_all(dir);
        fs::create_directories(dir);
        file = dir / "take.wav";
        auto buffer = std::make_shared<core::AudioClipBuffer>();
        buffer->sample_rate = 48000;
        buffer->samples_l.assign(48000, 0.0F);
        buffer->samples_r.assign(48000, 0.5F);
        REQUIRE(core::write_wav_file(file, buffer->samples_l.data(), buffer->samples_r.data(), 48000));
        track = bus.create_track(core::TrackCategory::Audio, "Voice");
        clip = bus.create_audio_clip(track, "take", 0.0, 2.0 / rate, file.string(), core::load_audio_file(file), 0.0,
                                     rate, true);
        REQUIRE(clip != 0U);
    }
    Take(const Take&) = delete;
    Take& operator=(const Take&) = delete;
    ~Take() { fs::remove_all(dir); }

    [[nodiscard]] const core::ClipModel& model() const { return *bus.model().find_clip(track, clip); }
    [[nodiscard]] std::size_t files() const {
        std::size_t n = 0;
        for (const auto& entry : fs::directory_iterator(dir)) {
            n += entry.is_regular_file() ? 1U : 0U;
        }
        return n;
    }
};

} // namespace

TEST_CASE("Mono conversion keeps or mixes the chosen channel", "[core][mono]") {
    core::AudioClipBuffer in;
    in.samples_l = {0.2F, -0.4F};
    in.samples_r = {0.6F, 0.4F};
    CHECK_FALSE(core::is_dual_mono(in));
    CHECK(core::to_mono(in, core::MonoSource::Left).samples_r == in.samples_l);
    CHECK(core::to_mono(in, core::MonoSource::Right).samples_l == in.samples_r);
    const auto mix = core::to_mono(in, core::MonoSource::Mix);
    CHECK(mix.samples_l[0] == Approx(0.4F));
    CHECK(mix.samples_l[1] == Approx(0.0F));
    CHECK(core::is_dual_mono(mix));
}

TEST_CASE("Convert to mono writes a new file and is one undo step", "[core][mono]") {
    Take t("undo");
    const std::string original = t.model().audio_path;
    const auto result =
        core::convert_clips_to_mono(t.bus, {{t.track, t.clip, 0.0}}, core::MonoSource::Right, t.dir);
    REQUIRE(result.error.empty());
    CHECK(result.converted == 1);
    const std::string converted = t.model().audio_path;
    CHECK(converted != original);
    CHECK(fs::exists(original));
    CHECK(t.model().audio_buffer->samples_l[100] == Approx(0.5F).margin(1e-4));
    CHECK(core::is_dual_mono(*t.model().audio_buffer));
    CHECK(t.bus.undo_description() == "Convert to Mono");

    REQUIRE(t.bus.undo());
    CHECK(t.model().audio_path == original);
    CHECK_FALSE(core::is_dual_mono(*t.model().audio_buffer));
    REQUIRE(t.bus.redo());
    CHECK(t.model().audio_path == converted);

    // Nothing left to do: no new file, no new undo step.
    const std::size_t files = t.files();
    const auto again = core::convert_clips_to_mono(t.bus, {{t.track, t.clip, 0.0}}, core::MonoSource::Mix, t.dir);
    CHECK(again.converted == 0);
    CHECK_FALSE(again.error.empty());
    CHECK(t.files() == files);
}

TEST_CASE("Pieces of one take share the converted file", "[core][mono]") {
    Take t("split");
    const std::uint32_t right = t.bus.split_clip(t.track, t.clip, 1.0);
    REQUIRE(right != 0U);
    const auto result = core::convert_clips_to_mono(
        t.bus, {{t.track, t.clip, 0.0}, {t.track, right, 1.0}}, core::MonoSource::Right, t.dir);
    CHECK(result.converted == 2);
    CHECK(t.files() == 2U); // the take and one mono file
    CHECK(t.model().audio_path == t.bus.model().find_clip(t.track, right)->audio_path);
    REQUIRE(t.bus.undo());
    CHECK(t.model().audio_path == t.file.string());
    CHECK(t.bus.model().find_clip(t.track, right)->audio_path == t.file.string());
}

TEST_CASE("A time-stretched clip stays stretched after the conversion", "[core][mono]") {
    Take t("stretch", 0.5);
    const std::size_t stretched_frames = t.model().audio_buffer->frame_count();
    REQUIRE(stretched_frames > 90000U);
    const auto result =
        core::convert_clips_to_mono(t.bus, {{t.track, t.clip, 0.0}}, core::MonoSource::Right, t.dir);
    REQUIRE(result.converted == 1);
    CHECK(t.model().audio_buffer->frame_count() == stretched_frames);
    const auto file = core::load_audio_file(t.model().audio_path);
    REQUIRE(file != nullptr);
    CHECK(file->frame_count() == 48000U); // the source at its own speed, not the stretched rendering
}

TEST_CASE("The mono audio survives saving and reopening the project", "[core][mono]") {
    Take t("save");
    REQUIRE(core::convert_clips_to_mono(t.bus, {{t.track, t.clip, 0.0}}, core::MonoSource::Right, t.dir)
                .converted == 1);
    const fs::path project = t.dir / "song.baccan.json";
    std::string error;
    REQUIRE(core::save_project_file(t.bus.model(), project, &error));
    const auto loaded = core::load_project_file(project, &error);
    REQUIRE(loaded.has_value());
    const core::ClipModel* clip = loaded->find_clip(t.track, t.clip);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->audio_buffer != nullptr);
    CHECK(core::is_dual_mono(*clip->audio_buffer));
    CHECK(clip->audio_buffer->samples_l[100] == Approx(0.5F).margin(1e-4));
}

TEST_CASE("Mono conversion leaves other clips alone", "[core][mono]") {
    Take t("skip");
    const std::uint32_t keys = t.bus.create_track(core::TrackCategory::Instrument, "Keys");
    const std::uint32_t midi = t.bus.create_midi_clip(keys, "notes", 0.0, 4.0);
    const auto result =
        core::convert_clips_to_mono(t.bus, {{keys, midi, 0.0}}, core::MonoSource::Mix, t.dir);
    CHECK(result.converted == 0);
    CHECK_FALSE(result.error.empty());
    CHECK(t.files() == 1U);
}

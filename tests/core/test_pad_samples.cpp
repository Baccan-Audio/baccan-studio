// Drum pad samples in the project (ROADMAP M29): clean-up helpers, commands,
// undo / redo and save / load.

#include "pad_sample_test_utils.hpp"

#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/sample_processing.hpp"
#include "core/zip_archive.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>

using namespace baccan;
using baccan::test::TempDir;
using Catch::Approx;

namespace {

/// A project whose first track plays the drum machine.
std::uint32_t add_drum_track(core::CommandBus& bus) {
    return bus.create_track(core::TrackCategory::Instrument, "Drums", 0xE0A030FF, "baccan.drums");
}

const core::SampleSlotModel* pad(const core::CommandBus& bus, std::uint32_t track, std::uint32_t slot) {
    const core::TrackModel* t = bus.model().find_track(track);
    return t != nullptr && t->instrument.has_value() ? t->instrument->find_sample(slot) : nullptr;
}

core::AudioClipBuffer buffer_of(std::vector<float> l, std::vector<float> r, std::uint32_t rate = 1000) {
    core::AudioClipBuffer b;
    b.sample_rate = rate;
    b.samples_l = std::move(l);
    b.samples_r = std::move(r);
    return b;
}

} // namespace

// ---- Clean-up helpers -------------------------------------------------------------------------

TEST_CASE("Sample clean-up: DC removal subtracts each channel's mean", "[core][pads][processing]") {
    const auto in = buffer_of({0.3F, 0.5F, 0.3F, 0.5F}, {-0.2F, -0.2F, -0.2F, -0.2F});
    const auto out = core::remove_dc_offset(in);
    CHECK(out.sample_rate == 1000U);
    CHECK(out.samples_l[0] == Approx(-0.1F));
    CHECK(out.samples_l[1] == Approx(0.1F));
    for (const float v : out.samples_r) {
        CHECK(v == Approx(0.0F).margin(1e-6));
    }
    CHECK(in.samples_l[0] == 0.3F); // the input is untouched
}

TEST_CASE("Sample clean-up: trim cuts silence at both ends, on either channel", "[core][pads][processing]") {
    // -60 dB is 0.001: 0.0005 counts as silence, 0.002 does not.
    const auto in = buffer_of({0.0F, 0.0005F, 0.0F, 0.5F, 0.0F, 0.0F, 0.0F},
                              {0.0F, 0.0F, 0.0F, 0.0F, 0.0F, -0.002F, 0.0005F});
    const auto out = core::trim_silence(in);
    REQUIRE(out.frame_count() == 3U);
    CHECK(out.samples_l == std::vector<float>{0.5F, 0.0F, 0.0F});
    CHECK(out.samples_r == std::vector<float>{0.0F, 0.0F, -0.002F});

    const auto silent = buffer_of({0.0F, 0.0F}, {0.0F, 0.0F});
    CHECK(core::trim_silence(silent).frame_count() == 2U); // never an empty sample
    CHECK(core::trim_silence(buffer_of({}, {})).frame_count() == 0U);
}

TEST_CASE("Sample clean-up: normalise scales both channels to -1 dBFS", "[core][pads][processing]") {
    const auto out = core::normalize_peak(buffer_of({0.1F, -0.2F}, {0.05F, 0.0F}));
    const float target = std::pow(10.0F, -1.0F / 20.0F);
    CHECK(out.samples_l[1] == Approx(-target));
    CHECK(out.samples_l[0] == Approx(target * 0.5F));
    CHECK(out.samples_r[0] == Approx(target * 0.25F));
    CHECK(core::normalize_peak(buffer_of({0.0F}, {0.0F})).samples_l[0] == 0.0F);
}

TEST_CASE("Sample clean-up: fades start and end at zero and stay inside half the sample",
          "[core][pads][processing]") {
    const auto ones = buffer_of(std::vector<float>(20, 1.0F), std::vector<float>(20, 1.0F), 1000);
    const auto out = core::apply_fades(ones, 4.0, 5.0); // 4 and 5 frames at 1 kHz
    CHECK(out.samples_l[0] == 0.0F);
    CHECK(out.samples_l[2] == Approx(0.5F));
    CHECK(out.samples_l[4] == 1.0F);
    CHECK(out.samples_l[19] == 0.0F);
    CHECK(out.samples_r[17] == Approx(0.4F));
    CHECK(out.samples_r[14] == 1.0F);
    // Longer than the sample: each fade takes at most half of it.
    const auto tiny = core::apply_fades(buffer_of({1.0F, 1.0F}, {1.0F, 1.0F}), 100.0, 100.0);
    CHECK(tiny.samples_l == std::vector<float>{0.0F, 0.0F});
}

TEST_CASE("Sample clean-up: process_sample applies only what was asked, in order",
          "[core][pads][processing]") {
    const auto source = std::make_shared<const core::AudioClipBuffer>(
        buffer_of({0.0F, 0.0F, 0.4F, 0.2F, 0.0F}, {0.0F, 0.0F, 0.4F, 0.2F, 0.0F}));
    CHECK(core::process_sample(source, {}) == source); // nothing selected: the same buffer
    CHECK(core::process_sample(nullptr, {.normalize = true}) == nullptr);
    const auto both = core::process_sample(source, {.trim_silence = true, .normalize = true});
    REQUIRE(both->frame_count() == 2U);
    CHECK(both->samples_l[0] == Approx(std::pow(10.0F, -0.05F)));
    CHECK(source->frame_count() == 5U);
}

TEST_CASE("A pad sample is decoded with non-finite values silenced", "[core][pads]") {
    TempDir dir("nan");
    auto bad = test::step_sample(8, 0.5F);
    bad->samples_l[1] = std::numeric_limits<float>::quiet_NaN();
    bad->samples_r[2] = std::numeric_limits<float>::infinity();
    const auto file = test::write_float_wav(dir.path / "bad.wav", *bad);
    const auto slot = core::make_sample_slot(3, file);
    REQUIRE_FALSE(slot.missing());
    CHECK(slot.name == "bad.wav");
    CHECK(slot.buffer->samples_l[1] == 0.0F);
    CHECK(slot.buffer->samples_r[2] == 0.0F);
    CHECK(slot.buffer->samples_l[0] == 0.5F);

    CHECK(core::make_sample_slot(0, dir.path / "nothing.wav").missing());
    std::ofstream(dir.path / "text.wav") << "not audio";
    CHECK(core::make_sample_slot(0, dir.path / "text.wav").missing());
}

// ---- Commands ---------------------------------------------------------------------------------

TEST_CASE("Pad samples: assign, replace, clear, each one undo step", "[core][pads][commands]") {
    TempDir dir("cmd");
    const auto a = test::write_float_wav(dir.path / "a.wav", *test::sine_sample(100));
    const auto b = test::write_float_wav(dir.path / "b.wav", *test::sine_sample(200));
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t track = add_drum_track(bus);
    const std::size_t steps = bus.undo_count();

    REQUIRE(bus.set_sample_slot(track, core::make_sample_slot(10, a)));
    REQUIRE(bus.set_sample_slot(track, core::make_sample_slot(0, a)));
    CHECK(bus.undo_count() == steps + 2);
    REQUIRE(pad(bus, track, 0) != nullptr);
    CHECK(pad(bus, track, 0)->buffer->frame_count() == 100U);
    // kept sorted by pad
    CHECK(bus.model().find_track(track)->instrument->samples.front().slot == 0U);

    REQUIRE(bus.set_sample_slot(track, core::make_sample_slot(0, b)));
    CHECK(pad(bus, track, 0)->name == "b.wav");
    CHECK(bus.model().find_track(track)->instrument->samples.size() == 2U);

    REQUIRE(bus.undo());
    CHECK(pad(bus, track, 0)->name == "a.wav");
    CHECK(pad(bus, track, 0)->buffer->frame_count() == 100U);
    REQUIRE(bus.undo()); // one step gives the synth voice back
    CHECK(pad(bus, track, 0) == nullptr);
    CHECK(pad(bus, track, 10) != nullptr);
    REQUIRE(bus.redo());
    REQUIRE(pad(bus, track, 0) != nullptr);
    CHECK_FALSE(pad(bus, track, 0)->missing());

    REQUIRE(bus.clear_sample_slot(track, 0));
    CHECK(pad(bus, track, 0) == nullptr);
    CHECK_FALSE(bus.clear_sample_slot(track, 0)); // already empty: no undo step
    REQUIRE(bus.undo());
    CHECK(pad(bus, track, 0) != nullptr);

    // Duplicating the track copies the samples (they share the audio).
    const std::uint32_t copy = bus.duplicate_track(track);
    REQUIRE(copy != 0);
    CHECK(pad(bus, copy, 0)->buffer == pad(bus, track, 0)->buffer);
}

TEST_CASE("Pad samples: refused requests change nothing", "[core][pads][commands]") {
    TempDir dir("refuse");
    const auto a = test::write_float_wav(dir.path / "a.wav", *test::sine_sample(100));
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t synth =
        bus.create_track(core::TrackCategory::Instrument, "Synth", 0xE0A030FF, "builtin.basic_synth");
    const std::uint32_t audio = bus.create_track(core::TrackCategory::Audio, "Audio", 0xE0A030FF, "");
    const std::uint32_t drums = add_drum_track(bus);
    const std::size_t steps = bus.undo_count();

    CHECK_FALSE(bus.set_sample_slot(synth, core::make_sample_slot(0, a)));
    CHECK_FALSE(bus.set_sample_slot(audio, core::make_sample_slot(0, a)));
    CHECK_FALSE(bus.set_sample_slot(9999, core::make_sample_slot(0, a)));
    CHECK_FALSE(bus.set_sample_slot(drums, core::make_sample_slot(16, a)));
    CHECK_FALSE(bus.set_sample_slot(drums, core::make_sample_slot(0, dir.path / "gone.wav")));
    CHECK_FALSE(bus.clear_sample_slot(drums, 0));
    CHECK(bus.undo_count() == steps);

    // A frozen track keeps its devices as they were rendered, even for an identical entry.
    REQUIRE(bus.set_sample_slot(drums, core::make_sample_slot(0, a)));
    REQUIRE(bus.create_midi_clip(drums, "beat", 0.0, 4.0) != 0); // only tracks with clips freeze
    REQUIRE(bus.freeze_track(drums, {}));
    const std::size_t frozen_steps = bus.undo_count();
    CHECK_FALSE(bus.set_sample_slot(drums, core::make_sample_slot(0, a)));
    CHECK_FALSE(bus.set_sample_slot(drums, core::make_sample_slot(1, a)));
    CHECK_FALSE(bus.clear_sample_slot(drums, 0));
    CHECK(bus.undo_count() == frozen_steps);
}

// ---- Save and load ----------------------------------------------------------------------------

TEST_CASE("Pad samples survive a .baccan container with the source file deleted",
          "[core][pads][io]") {
    TempDir dir("container");
    ::setenv("BACCAN_CACHE_DIR", (dir.path / "cache").string().c_str(), 1);
    auto quiet = test::sine_sample(300, 0.2F);
    quiet->samples_l.insert(quiet->samples_l.begin(), 50, 0.0F); // leading silence to trim
    quiet->samples_r.insert(quiet->samples_r.begin(), 50, 0.0F);
    const auto kick = test::write_float_wav(dir.path / "kick.wav", *quiet);
    const auto hat = test::write_float_wav(dir.path / "hat.wav", *test::sine_sample(64, 0.7F, 900.0));

    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t drums = add_drum_track(bus);
    REQUIRE(bus.set_sample_slot(
        drums, core::make_sample_slot(0, kick, {.trim_silence = true, .normalize = true, .fade = true})));
    REQUIRE(bus.set_sample_slot(drums, core::make_sample_slot(6, hat)));
    const core::SampleSlotModel before = *pad(bus, drums, 0);
    const auto hat_before = *pad(bus, drums, 6)->buffer;
    REQUIRE(before.buffer->frame_count() < 350U);

    const auto project_file = dir.path / "song.baccan";
    std::string error;
    REQUIRE(core::save_project_file(bus.model(), project_file, &error));
    std::filesystem::remove(kick); // only the container can provide the audio now
    std::filesystem::remove(hat);

    core::ZipReader zip;
    REQUIRE(zip.open(project_file));
    std::size_t audio_entries = 0;
    for (const auto& entry : zip.entries()) {
        audio_entries += entry.name.starts_with("audio/") ? 1U : 0U;
    }
    CHECK(audio_entries == 2U);

    const auto loaded = core::load_project_file(project_file, &error);
    REQUIRE(loaded.has_value());
    const core::TrackModel* track = loaded->find_track(drums);
    REQUIRE(track != nullptr);
    REQUIRE(track->instrument->samples.size() == 2U);
    const core::SampleSlotModel* after = track->instrument->find_sample(0);
    REQUIRE(after != nullptr);
    REQUIRE_FALSE(after->missing());
    CHECK(after->name == "kick.wav");
    CHECK(after->processing == before.processing);
    // The clean-up was applied once, to the original audio.
    CHECK(*after->buffer == *before.buffer);
    CHECK(*after->source == *before.source);
    CHECK(*track->instrument->find_sample(6)->buffer == hat_before);

    // Saving the loaded project again (from the extracted cache) keeps everything.
    const auto second = dir.path / "again.baccan";
    REQUIRE(core::save_project_file(*loaded, second, &error));
    const auto reloaded = core::load_project_file(second, &error);
    REQUIRE(reloaded.has_value());
    CHECK(*reloaded->find_track(drums)->instrument->find_sample(0)->buffer == *before.buffer);
    ::unsetenv("BACCAN_CACHE_DIR");
}

TEST_CASE("Pad samples: a file shared by a clip and a pad is embedded once; RAM audio is kept",
          "[core][pads][io]") {
    TempDir dir("shared");
    ::setenv("BACCAN_CACHE_DIR", (dir.path / "cache").string().c_str(), 1);
    const auto wav = test::write_float_wav(dir.path / "loop.wav", *test::sine_sample(96));
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t drums = add_drum_track(bus);
    const std::uint32_t audio = bus.create_track(core::TrackCategory::Audio, "Audio", 0xE0A030FF, "");
    const auto sample = core::make_sample_slot(2, wav);
    REQUIRE(bus.create_audio_clip(audio, "loop", 0.0, 1.0, sample.audio_path, sample.source) != 0);
    REQUIRE(bus.set_sample_slot(drums, sample));
    const auto file = dir.path / "song.baccan";
    REQUIRE(core::save_project_file(bus.model(), file));
    core::ZipReader zip;
    REQUIRE(zip.open(file));
    std::size_t audio_entries = 0;
    for (const auto& entry : zip.entries()) {
        audio_entries += entry.name.starts_with("audio/") ? 1U : 0U;
    }
    CHECK(audio_entries == 1U);

    // The file disappears while the project is open: saving writes the decoded audio into it.
    std::filesystem::remove(wav);
    const auto rescued = dir.path / "rescued.baccan";
    REQUIRE(core::save_project_file(bus.model(), rescued));
    const auto loaded = core::load_project_file(rescued);
    REQUIRE(loaded.has_value());
    const auto* slot = loaded->find_track(drums)->instrument->find_sample(2);
    REQUIRE_FALSE(slot->missing());
    CHECK(slot->buffer->samples_l == sample.buffer->samples_l);
    ::unsetenv("BACCAN_CACHE_DIR");
}

TEST_CASE("Pad samples: text projects reference files, and a missing one is kept and reported",
          "[core][pads][io]") {
    TempDir dir("text");
    const auto wav = test::write_float_wav(dir.path / "clap.wav", *test::sine_sample(80));
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t drums = add_drum_track(bus);
    REQUIRE(bus.set_sample_slot(drums, core::make_sample_slot(3, wav, {.remove_dc = true})));
    const auto file = dir.path / "song.baccan.json";
    REQUIRE(core::save_project_file(bus.model(), file));

    const auto present = core::load_project_file(file);
    REQUIRE(present.has_value());
    CHECK(*present == bus.model());
    CHECK_FALSE(present->find_track(drums)->instrument->find_sample(3)->missing());

    std::filesystem::remove(wav);
    std::string error;
    const auto gone = core::load_project_file(file, &error);
    REQUIRE(gone.has_value()); // the project still opens
    const auto* slot = gone->find_track(drums)->instrument->find_sample(3);
    REQUIRE(slot != nullptr);
    CHECK(slot->missing());
    CHECK(slot->name == "clap.wav");
    CHECK(slot->processing.remove_dc);

    // A portable container preserves the pad and its label, not a missing external file path.
    const auto again = dir.path / "again.baccan";
    REQUIRE(core::save_project_file(*gone, again));
    const auto reloaded = core::load_project_file(again);
    REQUIRE(reloaded.has_value());
    const auto* kept = reloaded->find_track(drums)->instrument->find_sample(3);
    REQUIRE(kept != nullptr);
    CHECK(kept->missing());
    CHECK(kept->name == slot->name);
    CHECK(kept->audio_path.empty());
}

TEST_CASE("Pad samples: relative paths resolve against the project folder; junk is ignored",
          "[core][pads][io]") {
    TempDir dir("relative");
    (void)test::write_float_wav(dir.path / "rim.wav", *test::sine_sample(32));
    const std::string text = R"({
      "format": "baccan-project", "format_version": 1,
      "tracks": [{"id": 1, "kind": "instrument", "name": "Drums", "instrument": {
        "instance_id": 1, "plugin_id": "baccan.drums", "params": [],
        "samples": [
          {"slot": 1, "audio_path": "rim.wav"},
          {"slot": 1, "audio_path": "duplicate.wav"},
          {"slot": 99, "audio_path": "rim.wav"},
          {"slot": -1, "audio_path": "rim.wav"},
          {"audio_path": "rim.wav"},
          "nonsense"
        ]}}]
    })";
    std::string error;
    const auto project = core::project_from_json_string(text, dir.path, &error);
    REQUIRE(project.has_value());
    const auto& samples = project->find_track(1)->instrument->samples;
    REQUIRE(samples.size() == 1U);
    CHECK(samples[0].slot == 1U);
    CHECK(samples[0].name == "rim.wav");
    CHECK(samples[0].audio_path == "rim.wav");
    CHECK_FALSE(samples[0].missing());
}

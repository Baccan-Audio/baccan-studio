// Baccan Sampler in the project (docs/SAMPLER.md): zone commands and undo, save / reopen, the
// ready-made mappings, root detection and slicing.

#include "pad_sample_test_utils.hpp"

#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/sample_analysis.hpp"
#include "core/sample_processing.hpp"
#include "core/utf8.hpp"
#include "core/sampler_zones.hpp"
#include "core/wav_io.hpp"
#include "core/wav_smpl.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <numbers>
#include <random>

using namespace baccan;
using baccan::test::TempDir;
using Catch::Approx;

namespace {

core::AudioClipBuffer tone(double hz, double seconds, double rate = 48000.0, float amplitude = 0.5F) {
    core::AudioClipBuffer b;
    b.sample_rate = static_cast<std::uint32_t>(rate);
    const auto n = static_cast<std::size_t>(seconds * rate);
    b.samples_l.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        // a few harmonics, like an instrument
        const double t = 2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate;
        b.samples_l[i] = static_cast<float>(amplitude * (std::sin(t) + 0.4 * std::sin(2 * t) + 0.2 * std::sin(3 * t)) / 1.6);
    }
    b.samples_r = b.samples_l;
    return b;
}

/// Noise bursts (like drum hits) starting at `hits` seconds, each decaying within 120 ms.
core::AudioClipBuffer hits_at(const std::vector<double>& hits, double seconds) {
    core::AudioClipBuffer b;
    b.sample_rate = 48000;
    b.samples_l.assign(static_cast<std::size_t>(seconds * 48000), 0.0F);
    std::mt19937 random(7);
    std::uniform_real_distribution<float> noise(-0.7F, 0.7F);
    for (const double at : hits) {
        const auto first = static_cast<std::size_t>(at * 48000);
        for (std::size_t i = 0; i < 5760 && first + i < b.samples_l.size(); ++i) {
            b.samples_l[first + i] += noise(random) * std::exp(-static_cast<float>(i) / 900.0F);
        }
    }
    b.samples_r = b.samples_l;
    return b;
}

std::filesystem::path write(const TempDir& dir, const std::string& name, const core::AudioClipBuffer& b) {
    return baccan::test::write_float_wav(dir.path / name, b);
}

const core::DeviceInstanceModel& sampler_of(const core::CommandBus& bus, std::uint32_t track) {
    return *bus.model().find_track(track)->instrument;
}

std::uint32_t add_sampler(core::CommandBus& bus) {
    return bus.create_track(core::TrackCategory::Instrument, "Sampler", 0xE0A030FF, "baccan.sampler");
}

} // namespace

TEST_CASE("Sampler zones: add, edit and remove are each one undo step", "[core][sampler]") {
    TempDir dir("sampler-cmd");
    const auto a = write(dir, "a.wav", tone(220.0, 0.2));
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t track = add_sampler(bus);
    const std::size_t steps = bus.undo_count();

    core::SampleSlotModel zone = core::make_sampler_zone(a);
    REQUIRE_FALSE(zone.missing());
    zone.zone.key_high = 59;
    const auto first = bus.set_sampler_zone(track, zone);
    REQUIRE(first == 0U);
    zone.zone.key_low = 60;
    zone.zone.key_high = 127;
    const auto second = bus.set_sampler_zone(track, zone);
    REQUIRE(second == 1U);
    CHECK(bus.undo_count() == steps + 2);

    core::SampleSlotModel edit = *sampler_of(bus, track).find_sample(0);
    edit.zone.gain_db = -6.0F;
    edit.zone.loop = core::ZoneLoop::Forward;
    edit.zone.loop_start = 100;
    edit.zone.loop_end = 5000;
    REQUIRE(bus.set_sampler_zone(track, edit));
    CHECK(sampler_of(bus, track).find_sample(0)->zone.gain_db == -6.0F);
    CHECK_FALSE(bus.set_sampler_zone(track, edit)); // nothing changes, no empty step
    CHECK(bus.undo_count() == steps + 3);

    REQUIRE(bus.undo());
    CHECK(sampler_of(bus, track).find_sample(0)->zone.gain_db == 0.0F);
    REQUIRE(bus.redo());
    REQUIRE(bus.remove_sampler_zone(track, 0));
    CHECK(sampler_of(bus, track).samples.size() == 1U);
    CHECK_FALSE(bus.remove_sampler_zone(track, 0));
    // A new zone takes the free id.
    CHECK(bus.set_sampler_zone(track, zone) == 0U);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(sampler_of(bus, track).samples.size() == 2U);

    // Values are brought into range.
    core::SampleSlotModel wild = zone;
    wild.zone.key_low = 90;
    wild.zone.key_high = 40;
    wild.zone.velocity_low = 0;
    wild.zone.gain_db = 400.0F;
    wild.zone.pan = std::numeric_limits<float>::quiet_NaN();
    wild.zone.start = 1'000'000;
    const auto id = bus.set_sampler_zone(track, wild);
    REQUIRE(id);
    const core::SampleZone& z = sampler_of(bus, track).find_sample(*id)->zone;
    CHECK(z.key_low == 40);
    CHECK(z.key_high == 90);
    CHECK(z.velocity_low == 1);
    CHECK(z.gain_db == core::kZoneGainCeilingDb);
    CHECK(z.pan == 0.0F);
    CHECK(z.start == 9599U);
}

TEST_CASE("Sampler zones: other instruments, missing audio and frozen tracks refuse", "[core][sampler]") {
    TempDir dir("sampler-refuse");
    const auto a = write(dir, "a.wav", tone(220.0, 0.1));
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t synth = bus.create_track(core::TrackCategory::Instrument, "Synth", 0xE0A030FF, "baccan.synth");
    const std::uint32_t drums = bus.create_track(core::TrackCategory::Instrument, "Drums", 0xE0A030FF, "baccan.drums");
    const std::uint32_t track = add_sampler(bus);
    const core::SampleSlotModel zone = core::make_sampler_zone(a);
    CHECK_FALSE(bus.set_sampler_zone(synth, zone));
    CHECK_FALSE(bus.set_sampler_zone(drums, zone));
    CHECK_FALSE(bus.set_sample_slot(track, core::SampleSlotModel{0, "a", a.string(), {}, zone.source, zone.buffer, {}, {}}));
    CHECK_FALSE(bus.set_sampler_zone(track, core::make_sampler_zone(dir.path / "none.wav")));
    core::SampleSlotModel unknown = zone;
    unknown.slot = 5;
    CHECK_FALSE(bus.set_sampler_zone(track, unknown));
    REQUIRE(bus.set_sampler_zone(track, zone));
    REQUIRE(bus.create_midi_clip(track, "line", 0.0, 4.0) != 0U); // a frozen track needs clips
    REQUIRE(bus.freeze_track(track, {}));
    core::SampleSlotModel edit = *sampler_of(bus, track).find_sample(0);
    edit.zone.gain_db = -3.0F;
    CHECK_FALSE(bus.set_sampler_zone(track, edit));
    CHECK_FALSE(bus.remove_sampler_zone(track, 0));
    CHECK_FALSE(bus.set_sampler_zones(track, {}, "Clear"));
}

TEST_CASE("Sampler zones survive a .baccan container with the sources deleted", "[core][sampler][container]") {
    TempDir dir("sampler-container");
    const auto a = write(dir, "low.wav", tone(110.0, 0.2));
    const auto b = write(dir, "high.wav", tone(880.0, 0.1, 44100.0));
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t track = add_sampler(bus);
    core::SampleCache cache;
    core::SampleSlotModel one = core::make_sampler_zone(a, &cache);
    one.zone = {.key_low = 0, .key_high = 59, .root_key = 45, .velocity_low = 1, .velocity_high = 100,
                .key_track = false, .tune_cents = -12.5F, .gain_db = -4.0F, .pan = 0.25F, .start = 10, .end = 9000,
                .loop = core::ZoneLoop::UntilRelease, .loop_start = 1000, .loop_end = 8000, .crossfade_ms = 12.0F,
                .one_shot = true, .reverse = true, .choke_group = 3, .rr_group = 2};
    core::SampleSlotModel two = core::make_sampler_zone(b, &cache);
    two.zone.key_low = 60;
    core::SampleSlotModel three = core::make_sampler_zone(a, &cache); // the same file again
    three.zone.velocity_low = 101;
    three.zone.key_high = 59;
    CHECK(three.buffer == one.buffer);
    REQUIRE(bus.set_sampler_zones(track, {one, two, three}, "Load"));
    const core::DeviceInstanceModel before = sampler_of(bus, track);

    const auto file = dir.path / "song.baccan";
    std::string error;
    REQUIRE(core::save_project_file(bus.model(), file, &error));
    std::filesystem::remove(a);
    std::filesystem::remove(b);
    auto loaded = core::load_project_file(file, &error);
    REQUIRE(loaded);
    const core::DeviceInstanceModel& after = *loaded->find_track(track)->instrument;
    REQUIRE(after.samples.size() == 3U);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(after.samples[i].zone == before.samples[i].zone);
        CHECK(after.samples[i].name == before.samples[i].name);
        REQUIRE_FALSE(after.samples[i].missing());
        CHECK(*after.samples[i].buffer == *before.samples[i].buffer);
    }
    CHECK(after.samples[0].buffer == after.samples[2].buffer); // shared, loaded once

    // Saved again from the extracted copies, it still holds the audio.
    const auto again = dir.path / "again.baccan";
    REQUIRE(core::save_project_file(*loaded, again, &error));
    const auto twice = core::load_project_file(again, &error);
    REQUIRE(twice);
    CHECK_FALSE(twice->find_track(track)->instrument->samples[1].missing());
}

TEST_CASE("Sampler zones in a text project: missing files keep their zones; junk is ignored",
          "[core][sampler]") {
    TempDir dir("sampler-text");
    const auto a = write(dir, "a.wav", tone(220.0, 0.1));
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t track = add_sampler(bus);
    core::SampleSlotModel zone = core::make_sampler_zone(a);
    zone.zone.start = 500;
    zone.zone.loop_start = 600;
    zone.zone.loop_end = 900;
    zone.zone.loop = core::ZoneLoop::Forward;
    REQUIRE(bus.set_sampler_zone(track, zone));
    std::string text = core::project_to_json_string(bus.model());
    std::filesystem::remove(a);
    std::string error;
    auto loaded = core::project_from_json_string(text, {}, &error);
    REQUIRE(loaded);
    const core::SampleSlotModel& kept = loaded->find_track(track)->instrument->samples.at(0);
    CHECK(kept.missing());
    CHECK(kept.zone.start == 500U);
    CHECK(kept.zone.loop_end == 900U);

    const auto replace = [&](const std::string& from, const std::string& to) {
        const auto at = text.find(from);
        REQUIRE(at != std::string::npos);
        text.replace(at, from.size(), to);
    };
    replace("\"root_key\": 60", "\"root_key\": \"C4\"");
    replace("\"loop\": 1", "\"loop\": 99");
    loaded = core::project_from_json_string(text, {}, &error);
    REQUIRE(loaded);
    CHECK(loaded->find_track(track)->instrument->samples.at(0).zone.root_key == 60);
    CHECK(loaded->find_track(track)->instrument->samples.at(0).zone.loop == core::ZoneLoop::Off);
}

TEST_CASE("Note names parse and print", "[core][sampler]") {
    CHECK(core::note_name(60) == "C4");
    CHECK(core::note_name(0) == "C-1");
    CHECK(core::note_name(127) == "G9");
    CHECK(core::parse_note("C4") == 60);
    CHECK(core::parse_note("f#3") == 54);
    CHECK(core::parse_note("Bb2") == 46);
    CHECK(core::parse_note("C-1") == 0);
    CHECK(core::parse_note("61") == 61);
    CHECK_FALSE(core::parse_note("H4"));
    CHECK_FALSE(core::parse_note("128"));
    CHECK_FALSE(core::parse_note("C99"));
    CHECK_FALSE(core::parse_note(""));
}

TEST_CASE("Multisample key ranges spread half way between the roots", "[core][sampler]") {
    std::vector<core::SampleSlotModel> zones(4);
    zones[0].zone.root_key = 72;
    zones[1].zone.root_key = 48;
    zones[2].zone.root_key = 60;
    zones[3].zone.root_key = 60; // a velocity layer shares the range
    core::spread_key_ranges(zones);
    CHECK(zones[1].zone.key_low == 0);
    CHECK(zones[1].zone.key_high == 54);
    CHECK(zones[2].zone.key_low == 55);
    CHECK(zones[2].zone.key_high == 66);
    CHECK(zones[3].zone.key_low == 55);
    CHECK(zones[3].zone.key_high == 66);
    CHECK(zones[0].zone.key_low == 67);
    CHECK(zones[0].zone.key_high == 127);
}

TEST_CASE("Auto trim keeps the sound and a short lead and tail", "[core][sampler]") {
    core::SampleSlotModel zone;
    auto audio = std::make_shared<core::AudioClipBuffer>();
    audio->sample_rate = 48000;
    audio->samples_l.assign(48000, 0.0F);
    for (std::size_t i = 10000; i < 20000; ++i) {
        audio->samples_l[i] = 0.5F;
    }
    audio->samples_r = audio->samples_l;
    zone.source = zone.buffer = audio;
    REQUIRE(core::auto_trim_zone(zone));
    CHECK(zone.zone.start == 10000U - 48U);
    CHECK(zone.zone.end == 20000U + 480U);
    auto silent = std::make_shared<core::AudioClipBuffer>();
    silent->samples_l.assign(100, 0.0F);
    silent->samples_r = silent->samples_l;
    zone.buffer = silent;
    CHECK_FALSE(core::auto_trim_zone(zone));
}

TEST_CASE("Root key detection finds the note and the detuning of pitched samples", "[core][sampler][pitch]") {
    struct Case {
        double midi;
        double seconds;
        double rate;
    };
    for (const Case c : {Case{36.0, 0.6, 48000.0}, Case{48.2, 0.5, 44100.0}, Case{60.0, 0.3, 48000.0},
                         Case{69.0, 1.0, 48000.0}, Case{84.35, 0.4, 48000.0}, Case{57.6, 0.5, 96000.0}}) {
        CAPTURE(c.midi);
        const double hz = 440.0 * std::pow(2.0, (c.midi - 69.0) / 12.0);
        const auto audio = tone(hz, c.seconds, c.rate);
        const auto root = core::detect_root_key(audio, 0, audio.frame_count());
        REQUIRE(root);
        CHECK(root->key == static_cast<int>(std::lround(c.midi)));
        CHECK(root->cents == Approx((c.midi - std::lround(c.midi)) * 100.0).margin(6.0));
        core::SampleSlotModel zone;
        zone.source = zone.buffer = std::make_shared<core::AudioClipBuffer>(audio);
        REQUIRE(core::apply_detected_root(zone));
        CHECK(zone.zone.root_key == std::lround(c.midi));
        CHECK(zone.zone.tune_cents == Approx(-(c.midi - std::lround(c.midi)) * 100.0).margin(6.0));
    }
    const auto drums = hits_at({0.0, 0.25}, 0.5);
    CHECK_FALSE(core::detect_root_key(drums, 0, drums.frame_count()));
    core::AudioClipBuffer silence;
    silence.samples_l.assign(48000, 0.0F);
    silence.samples_r = silence.samples_l;
    CHECK_FALSE(core::detect_root_key(silence, 0, silence.frame_count()));
}

TEST_CASE("Slicing on transients finds every hit within a millisecond or two", "[core][sampler][slice]") {
    const std::vector<double> hits{0.0, 0.25, 0.5, 0.625, 0.75, 1.25, 1.5};
    const auto audio = hits_at(hits, 2.0);
    core::SliceOptions options;
    const auto starts = core::find_slices(audio, 0, audio.frame_count(), options, 92);
    REQUIRE(starts.size() == hits.size());
    for (std::size_t i = 0; i < hits.size(); ++i) {
        CHECK(std::fabs(static_cast<double>(starts[i]) - hits[i] * 48000.0) < 96.0);
    }
    // The strongest survive when there is room for fewer.
    CHECK(core::find_slices(audio, 0, audio.frame_count(), options, 3).size() == 3U);
    CHECK(core::find_slices(audio, 0, audio.frame_count(), options, 3).front() == 0U);

    // A steady tone has no onsets after its start.
    const auto steady = tone(440.0, 1.0);
    CHECK(core::find_slices(steady, 0, steady.frame_count(), options, 92).size() == 1U);
}

TEST_CASE("Slicing by beats and in equal parts", "[core][sampler][slice]") {
    const auto audio = tone(220.0, 2.0); // four beats at 120 BPM
    core::SliceOptions beats;
    beats.method = core::SliceMethod::Beats;
    beats.bpm = 120.0;
    beats.beats_per_slice = 1.0;
    CHECK(core::find_slices(audio, 0, audio.frame_count(), beats, 92) ==
          std::vector<std::uint64_t>{0, 24000, 48000, 72000});
    beats.beats_per_slice = 0.5;
    CHECK(core::find_slices(audio, 1000, audio.frame_count(), beats, 92).size() == 8U);
    beats.bpm = 0.0;
    CHECK(core::find_slices(audio, 0, audio.frame_count(), beats, 92).empty());
    core::SliceOptions equal;
    equal.method = core::SliceMethod::Equal;
    equal.count = 3;
    CHECK(core::find_slices(audio, 0, 900, equal, 92) == std::vector<std::uint64_t>{0, 300, 600});
    CHECK(core::find_slices(audio, 0, 900, equal, 2).size() == 2U);
}

TEST_CASE("Slices become one-key zones and a MIDI clip that plays them in time", "[core][sampler][slice]") {
    TempDir dir("sampler-slices");
    const auto file = write(dir, "break.wav", tone(220.0, 2.0));
    core::SampleSlotModel source = core::make_sampler_zone(file);
    source.zone.gain_db = -2.0F;
    const auto zones = core::make_slice_zones(source, {0, 24000, 36000, 72000}, 0, {});
    REQUIRE(zones.size() == 4U);
    for (std::size_t i = 0; i < zones.size(); ++i) {
        CHECK(zones[i].zone.key_low == 36 + i);
        CHECK(zones[i].zone.key_high == 36 + i);
        CHECK(zones[i].zone.root_key == 36 + i);
        CHECK(zones[i].zone.one_shot);
        CHECK(zones[i].zone.choke_group == 1);
        CHECK(zones[i].zone.gain_db == -2.0F);
        CHECK(zones[i].buffer == source.buffer);
    }
    CHECK(zones[1].zone.start == 24000U);
    CHECK(zones[1].zone.end == 36000U);
    CHECK(zones[3].zone.end == 0U); // the end of the file
    const core::SamplerMidiClip clip = core::make_slice_clip(zones, 120.0, 8.0, "break slices");
    CHECK(clip.start_beat == 8.0);
    CHECK(clip.length_beats == 4.0);
    REQUIRE(clip.notes.size() == 4U);
    CHECK(clip.notes[2].pitch == 38);
    CHECK(clip.notes[2].start_beat == Approx(1.5));
    CHECK(clip.notes[2].length_beats == Approx(1.5));
    CHECK(clip.notes[2].velocity == 127);

    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t track = add_sampler(bus);
    const std::size_t steps = bus.undo_count();
    REQUIRE(bus.set_sampler_zones(track, zones, "Slice", clip));
    CHECK(bus.undo_count() == steps + 1);
    CHECK(sampler_of(bus, track).samples.size() == 4U);
    CHECK(core::sampler_layout(sampler_of(bus, track)) == core::SamplerLayout::Slices);
    REQUIRE(bus.model().find_track(track)->clips.size() == 1U);
    CHECK(bus.model().find_track(track)->clips[0].notes.size() == 4U);
    REQUIRE(bus.undo());
    CHECK(sampler_of(bus, track).samples.empty());
    CHECK(bus.model().find_track(track)->clips.empty());
}

TEST_CASE("A new sampler track holds its zones in one step", "[core][sampler]") {
    TempDir dir("sampler-track");
    const auto file = write(dir, "pad.wav", tone(330.0, 0.1));
    core::CommandBus bus(core::make_empty_project());
    const std::size_t steps = bus.undo_count();
    const std::uint32_t track = bus.create_sampler_track("pad", {core::make_sampler_zone(file)});
    REQUIRE(track != 0U);
    CHECK(bus.undo_count() == steps + 1);
    CHECK(bus.model().find_track(track)->instrument->plugin_id == "baccan.sampler");
    CHECK(sampler_of(bus, track).samples.size() == 1U);
    CHECK(core::sampler_layout(sampler_of(bus, track)) == core::SamplerLayout::Classic);
    REQUIRE(bus.undo());
    CHECK(bus.model().find_track(track) == nullptr);
    CHECK(bus.create_sampler_track("none", {core::make_sampler_zone(dir.path / "no.wav")}) == 0U);
}

TEST_CASE("Sample credits are cleaned, kept through save, slicing and edits, for pads too", "[core][sampler][credits]") {
    TempDir dir("sampler-credits");
    const auto file = write(dir, "violin.wav", tone(440.0, 1.0));
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t track = add_sampler(bus);
    core::SampleSlotModel zone = core::make_sampler_zone(file);
    zone.credit = {"  Ada Example\n", "https://example.org/violin", "CC0 1.0"};
    REQUIRE(bus.set_sampler_zone(track, zone));
    const core::SampleCredit expected{"Ada Example", "https://example.org/violin", "CC0 1.0"};
    CHECK(sampler_of(bus, track).samples[0].credit == expected);

    // Hostile text: not UTF-8, control characters, absurdly long.
    core::SampleCredit wild{std::string("Jos\xE9"), std::string(2000, 'u') + "\xff", "\x01\x02"};
    core::sanitize_credit(wild);
    CHECK(wild.author == "Jos\xC3\xA9");
    CHECK(wild.source.size() <= core::kMaxCreditSource);
    CHECK(core::is_valid_utf8(wild.source));
    CHECK(wild.licence.empty());

    // Slicing keeps the credit on every slice.
    const auto slices = core::make_slice_zones(sampler_of(bus, track).samples[0], {0, 12000, 24000}, 0, {});
    REQUIRE(bus.set_sampler_zones(track, slices, "Slice"));
    for (const core::SampleSlotModel& s : sampler_of(bus, track).samples) {
        CHECK(s.credit == expected);
    }
    CHECK(core::instrument_credits(sampler_of(bus, track)) == std::vector<core::SampleCredit>{expected});

    // One step credits several samples; undo takes it back.
    const core::SampleCredit other{"Bo Other", "", "CC BY 4.0"};
    const std::size_t steps = bus.undo_count();
    REQUIRE(bus.set_sample_credits(track, {1, 2}, other));
    CHECK(bus.undo_count() == steps + 1);
    CHECK_FALSE(bus.set_sample_credits(track, {1, 2}, other));
    CHECK(core::instrument_credits(sampler_of(bus, track)).size() == 2U);
    const core::SampleCredit mix = core::combined_credit(bus.model(), {track}, "Resampled");
    CHECK(mix.author == "Ada Example, Bo Other");
    CHECK(mix.licence == "CC0 1.0, CC BY 4.0");
    CHECK(mix.source == "Resampled; https://example.org/violin");

    // A drum pad keeps its credit as well.
    const std::uint32_t drums = bus.create_track(core::TrackCategory::Instrument, "Drums", 0, "baccan.drums");
    core::SampleSlotModel pad = core::make_sampler_zone(file);
    pad.slot = 3;
    pad.credit = other;
    REQUIRE(bus.set_sample_slot(drums, pad));

    const auto saved = dir.path / "song.baccan";
    std::string error;
    REQUIRE(core::save_project_file(bus.model(), saved, &error));
    std::filesystem::remove(file);
    auto loaded = core::load_project_file(saved, &error);
    REQUIRE(loaded);
    CHECK(loaded->find_track(track)->instrument->samples[0].credit == expected);
    CHECK(loaded->find_track(track)->instrument->samples[1].credit == other);
    CHECK(loaded->find_track(drums)->instrument->samples.at(0).credit == other);

    // Ill-typed credit data in a text project is ignored, not fatal.
    std::string text = core::project_to_json_string(bus.model());
    const auto at = text.find("\"author\": \"Ada Example\"");
    if (at != std::string::npos) {
        text.replace(at, std::string("\"author\": \"Ada Example\"").size(), "\"author\": 42");
    }
    CHECK(core::project_from_json_string(text, {}, &error));
}

// Not run by default: how long the analyses the UI runs synchronously take (docs/SAMPLER.md).
TEST_CASE("Sampler analysis timings", "[.][sampler-timing]") {
    const auto timed = [](const char* what, auto&& fn) {
        const auto start = std::chrono::steady_clock::now();
        fn();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::printf("[sampler timing] %-40s %.0f ms\n", what, ms);
    };
    const auto eight = tone(110.0, 8.0);
    timed("root detection, 8 s tone at 48 kHz", [&] { (void)core::detect_root_key(eight, 0, eight.frame_count()); });
    const auto one = tone(440.0, 1.0);
    timed("root detection, 1 s tone", [&] { (void)core::detect_root_key(one, 0, one.frame_count()); });
    std::vector<double> hits;
    for (int i = 0; i < 1200; ++i) {
        hits.push_back(i * 0.5);
    }
    const auto minute = hits_at({0.0, 0.5, 1.0, 1.5, 2.0}, 60.0);
    const auto ten = hits_at(hits, 600.0);
    core::SliceOptions options;
    timed("transient slicing, 60 s", [&] { (void)core::find_slices(minute, 0, minute.frame_count(), options, 92); });
    timed("transient slicing, 600 s", [&] { (void)core::find_slices(ten, 0, ten.frame_count(), options, 92); });
}

TEST_CASE("Slicing finds kicks among noisy hits, at every sensitivity above the middle", "[core][sampler][slice]") {
    // Eight eighth-note hits of a drum loop: swept sine kicks, noise snares and hats.
    core::AudioClipBuffer b;
    b.sample_rate = 48000;
    b.samples_l.assign(96000, 0.0F);
    std::mt19937 random(3);
    std::uniform_real_distribution<float> noise(-1.0F, 1.0F);
    const char* pattern = "khshkksh";
    for (int step = 0; step < 8; ++step) {
        const std::size_t at = static_cast<std::size_t>(step) * 12000;
        for (std::size_t i = 0; i < 10560; ++i) {
            const double t = static_cast<double>(i) / 48000.0;
            float v = 0.0F;
            if (pattern[step] == 'k') {
                v = static_cast<float>(0.9 * std::sin(2.0 * std::numbers::pi * (45.0 + 90.0 * std::exp(-t * 30.0)) * t) *
                                       std::exp(-t * 14.0));
            } else if (pattern[step] == 's') {
                v = static_cast<float>(0.6 * noise(random) * std::exp(-t * 22.0) +
                                       0.3 * std::sin(2.0 * std::numbers::pi * 190.0 * t) * std::exp(-t * 18.0));
            } else {
                v = static_cast<float>(0.35 * noise(random) * std::exp(-t * 60.0));
            }
            b.samples_l[at + i] += v;
        }
    }
    b.samples_r = b.samples_l;
    for (const double sensitivity : {0.5, 0.75}) {
        CAPTURE(sensitivity);
        core::SliceOptions options;
        options.sensitivity = sensitivity;
        const auto starts = core::find_slices(b, 0, b.frame_count(), options, 92);
        std::string found;
        for (const std::uint64_t s : starts) {
            found += std::to_string(s) + " ";
        }
        CAPTURE(found);
        REQUIRE(starts.size() == 8U);
        for (std::size_t i = 0; i < 8; ++i) {
            CHECK(std::fabs(static_cast<double>(starts[i]) - static_cast<double>(i * 12000)) < 150.0);
        }
    }
}

namespace {

/// Appends a `smpl` chunk (loops given as first / last frame and type) to a WAV file.
void add_smpl(const std::filesystem::path& file, std::uint32_t unity, std::uint32_t fraction,
              const std::vector<std::array<std::uint32_t, 3>>& loops, std::uint32_t declared = 0xFFFFFFFFU) {
    std::string chunk;
    const auto put = [](std::string& out, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            out.push_back(static_cast<char>((v >> (8 * i)) & 0xFFU));
        }
    };
    for (const std::uint32_t v : {0U, 0U, 22675U, unity, fraction, 0U, 0U,
                                  declared == 0xFFFFFFFFU ? static_cast<std::uint32_t>(loops.size()) : declared, 0U}) {
        put(chunk, v);
    }
    for (const auto& [first, last, type] : loops) {
        for (const std::uint32_t v : {0U, type, first, last, 0U, 0U}) {
            put(chunk, v);
        }
    }
    std::string whole = "smpl";
    put(whole, static_cast<std::uint32_t>(chunk.size()));
    whole += chunk;
    std::ofstream out(file, std::ios::binary | std::ios::app);
    out.write(whole.data(), static_cast<std::streamsize>(whole.size()));
    out.close();
    std::string riff;
    put(riff, static_cast<std::uint32_t>(std::filesystem::file_size(file) - 8U));
    std::fstream patch(file, std::ios::binary | std::ios::in | std::ios::out);
    patch.seekp(4);
    patch.write(riff.data(), 4);
}

} // namespace

TEST_CASE("A WAV smpl chunk gives a zone its loop and root", "[core][sampler][smpl]") {
    TempDir dir("sampler-smpl");
    // A single cycle, as waveform sets ship them: the unity note says 60, the length says D2.
    const auto cycle = write(dir, "cycle.wav", tone(73.5, 600.0 / 44100.0, 44100.0));
    add_smpl(cycle, 60, 0, {{0, 599, 0}});
    const auto info = core::read_wav_sampler_info(cycle);
    REQUIRE(info);
    REQUIRE(info->loops.size() == 1U);
    CHECK(info->loops[0].end == 600U);
    core::SampleSlotModel zone = core::make_sampler_zone(cycle);
    REQUIRE_FALSE(zone.missing());
    REQUIRE(zone.buffer->frame_count() == 600U);
    CHECK(zone.zone.loop == core::ZoneLoop::Forward);
    CHECK(zone.zone.loop_start == 0U);
    CHECK(zone.zone.loop_end == 0U); // the whole file
    CHECK(static_cast<int>(zone.zone.root_key) == 60); // make_sampler_zone maps; the root is a separate step
    REQUIRE(core::apply_root_from_file(zone));
    CHECK(static_cast<int>(zone.zone.root_key) == 38);
    CHECK(zone.zone.tune_cents == Approx(-2.0F).margin(1.0));

    // A partial loop and an authored unity note, with a quarter tone of fraction.
    const auto strings = write(dir, "strings.wav", tone(220.0, 1.0));
    add_smpl(strings, 57, 0x80000000U, {{12000, 36000, 1}, {20000, 40000, 0}});
    zone = core::make_sampler_zone(strings);
    CHECK(zone.zone.loop == core::ZoneLoop::Forward); // the alternating loop is skipped
    CHECK(zone.zone.loop_start == 20000U);
    CHECK(zone.zone.loop_end == 40001U);
    REQUIRE(core::apply_root_from_file(zone));
    CHECK(static_cast<int>(zone.zone.root_key) == 57);
    CHECK(zone.zone.tune_cents == -50.0F);
    REQUIRE(core::auto_trim_zone(zone)); // trimming keeps the loop
    CHECK(zone.zone.loop_start == 20000U);
    CHECK(zone.zone.loop_end == 40001U);

    // Default unity notes say nothing; a file without the chunk neither.
    const auto plain = write(dir, "plain.wav", tone(220.0, 0.1));
    CHECK_FALSE(core::read_wav_sampler_info(plain));
    zone = core::make_sampler_zone(plain);
    CHECK(zone.zone.loop == core::ZoneLoop::Off);
    CHECK_FALSE(core::apply_root_from_file(zone));
    add_smpl(plain, 0, 0, {});
    CHECK_FALSE(core::apply_root_from_file(zone));
    const auto a4 = write(dir, "a4.wav", tone(220.0, 0.1));
    add_smpl(a4, 69, 0, {});
    zone = core::make_sampler_zone(a4);
    CHECK_FALSE(core::apply_root_from_file(zone));

    // Damaged chunks: absurd counts, loops past the end or backwards, truncation.
    const auto damaged = write(dir, "damaged.wav", tone(220.0, 0.05));
    add_smpl(damaged, 200, 0, {{999999, 1000000, 0}, {500, 100, 0}}, 4000000000U);
    zone = core::make_sampler_zone(damaged);
    CHECK(zone.zone.loop == core::ZoneLoop::Off);
    CHECK_FALSE(core::apply_root_from_file(zone));
    std::filesystem::resize_file(damaged, std::filesystem::file_size(damaged) - 60);
    CHECK_NOTHROW((void)core::read_wav_sampler_info(damaged));
    std::filesystem::resize_file(damaged, 20);
    CHECK_FALSE(core::read_wav_sampler_info(damaged));
    CHECK_FALSE(core::read_wav_sampler_info(dir.path / "none.wav"));
}

TEST_CASE("A sample loaded from a library is credited to its authors, however deep it sits", "[core][sampler][credits]") {
    TempDir dir("sampler-library-credits");
    const auto libraries = dir.path / "Libraries";
    const auto deep = libraries / "Lib A" / "Samples" / "1" / "2" / "3" / "4" / "5" / "6"; // eight folders down
    std::filesystem::create_directories(deep);
    std::ofstream(libraries / "CREDITS.json") << R"({"licence": "CC0-1.0", "libraries": [
        {"folder": "Lib A", "authors": ["Ada Example", "Bo Other"], "url": "https://example.org/a", "commit": "abc123"}]})";
    const auto file = baccan::test::write_float_wav(deep / "note.wav", tone(220.0, 0.2));
    const core::SampleCredit expected{"Ada Example, Bo Other", "https://example.org/a (version abc123)", "CC0-1.0"};

    CHECK(core::make_sampler_zone(file).credit == expected);
    CHECK(core::make_sample_slot(0, file, {}).credit == expected); // drum pads too
    // A file no library speaks for stays without a credit: nothing is guessed.
    CHECK(core::make_sampler_zone(write(dir, "loose.wav", tone(220.0, 0.2))).credit.empty());

    // What the caller says goes over the library, field by field.
    core::SampleCredit credit = expected;
    core::overlay_credit(credit, {"Cy Third", "", ""});
    CHECK(credit == core::SampleCredit{"Cy Third", expected.source, expected.licence});
    core::overlay_credit(credit, {});
    CHECK(credit.author == "Cy Third");
}

TEST_CASE("A credits file that is a link, or cannot be read, is ignored", "[core][sampler][credits]") {
    TempDir dir("sampler-credit-links");
    const auto file = write(dir, "note.wav", tone(220.0, 0.2));
    std::filesystem::create_symlink("/proc/self/pagemap", dir.path / "credits.json");
    std::ofstream(dir.path / "real.json") << R"({"repository": "https://example.org/x"})";
    std::filesystem::create_symlink(dir.path / "real.json", dir.path / "SOURCE.json");
    core::SampleSlotModel zone;
    REQUIRE_NOTHROW(zone = core::make_sampler_zone(file));
    CHECK_FALSE(zone.missing());
    CHECK(zone.credit.empty());
}

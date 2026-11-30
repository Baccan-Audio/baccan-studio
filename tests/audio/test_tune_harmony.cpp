// Baccan Tune stage 5 in the app: the key and chord suggestion, the "Create harmony track" command
// (one undo step, copies of the clip), the audio the voices really play, and the project file.
// Nothing here opens an audio device.
#include "ai/tune_harmony.hpp"

#include "audio/audio_engine.hpp"
#include "audio/tune_render.hpp"
#include "audio/tune_service.hpp"
#include "core/command_bus.hpp"
#include "core/pitch_edit.hpp"
#include "core/project_io.hpp"
#include "core/zip_archive.hpp"
#include "tune/analysis.hpp"
#include "tune/render_metrics.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <vector>

#include <unistd.h>

using namespace baccan;
using namespace std::chrono_literals;
using Catch::Approx;
namespace fs = std::filesystem;
namespace tt = baccan::tune::testing;

namespace {

constexpr double kSr = 48000.0;

struct TempDir {
    fs::path path;
    explicit TempDir(const char* name) // per process: two test runs at once must not share it
        : path(fs::temp_directory_path() / (std::string(name) + "_" + std::to_string(::getpid()))) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

/// Sung notes 0.7 s long, one every second: `midi[i]` from 0.15 + i.
std::shared_ptr<core::AudioClipBuffer> sung(const std::vector<double>& midi) {
    std::vector<std::pair<double, double>> spans;
    for (std::size_t i = 0; i < midi.size(); ++i) {
        spans.emplace_back(0.15 + static_cast<double>(i), 0.85 + static_cast<double>(i));
    }
    const auto f0 = [midi](double t) {
        const auto i = std::min(midi.size() - 1, static_cast<std::size_t>(std::max(0.0, t)));
        return tt::hz_of_midi(midi[i]);
    };
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = static_cast<std::uint32_t>(kSr);
    b->samples_l = tt::voice(kSr, static_cast<double>(midi.size()), f0, tt::note_env(spans));
    b->samples_r = b->samples_l;
    return b;
}

/// C4 D4 E4 G4: too few notes to name a key from the melody alone.
const std::vector<double> kFourNotes{60.0, 62.0, 64.0, 67.0};

/// An audio track "Voice" with one clip of `buffer` at beat 0 (120 BPM), and its analysis.
struct Session {
    TempDir dir;
    audio::TuneService analysis;
    core::CommandBus bus;
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    std::shared_ptr<const audio::PitchAnalysis> found;

    static audio::TuneService::Options options(const fs::path& d) {
        audio::TuneService::Options o;
        o.cache_dir = d;
        return o;
    }

    Session(const char* name, const std::vector<double>& midi = kFourNotes)
        : dir(name), analysis(options(dir.path)) {
        audio::set_offline_tune_options(options(dir.path));
        track = bus.create_track(core::TrackCategory::Audio, "Voice", 0xE0A030FFU);
        auto buffer = sung(midi);
        clip = bus.create_audio_clip(track, "take", 0.0, 2.0 * static_cast<double>(midi.size()), "", buffer);
        REQUIRE(analysis.request(model().audio_buffer, 1.0).state != audio::TuneState::Failed);
        REQUIRE(analysis.wait_idle(60s));
        found = analysis.status(model().audio_buffer, 1.0).result;
        REQUIRE(found != nullptr);
        REQUIRE(found->seed->notes.size() == midi.size());
    }

    [[nodiscard]] const core::ClipModel& model() const { return *bus.model().find_clip(track, clip); }
    [[nodiscard]] const core::TrackModel& track_model(std::uint32_t id) const { return *bus.model().find_track(id); }
    [[nodiscard]] std::vector<std::uint32_t> order() const {
        std::vector<std::uint32_t> ids;
        for (const core::TrackModel& t : bus.model().tracks) {
            ids.push_back(t.track_id);
        }
        return ids;
    }
    /// One bar of C major, one of A minor, then F and G (whole-bar triads, MIDI).
    std::uint32_t add_chords(double start_beat = 0.0) {
        const std::uint32_t keys = bus.create_track(core::TrackCategory::Instrument, "Keys", 0x408CE6FFU);
        const std::array<std::array<int, 3>, 4> chords{{{48, 52, 55}, {45, 48, 52}, {41, 45, 48}, {43, 47, 50}}};
        std::vector<core::MidiNote> notes;
        for (int repeat = 0; repeat < 2; ++repeat) {
            for (std::size_t bar = 0; bar < chords.size(); ++bar) {
                for (const int pitch : chords[bar]) {
                    core::MidiNote n;
                    n.pitch = static_cast<std::uint8_t>(pitch);
                    n.start_beat = (repeat * 4 + static_cast<int>(bar)) * 4.0;
                    n.length_beats = 4.0;
                    notes.push_back(n);
                }
            }
            core::MidiNote home;
            home.pitch = 36;
            home.start_beat = (repeat * 4) * 4.0;
            home.length_beats = 4.0;
            notes.push_back(home);
        }
        REQUIRE(bus.create_midi_clip(keys, "chords", start_beat, 32.0, notes) != 0);
        return keys;
    }
};

ai::HarmonyRequest request(std::vector<ai::HarmonyVoice> voices) {
    ai::HarmonyRequest r;
    r.voices = std::move(voices);
    r.key = {0, tune::ScaleType::Major};
    r.follow_chords = false;
    r.timing_ms = 0.0F;
    r.pitch_cents = 0.0F;
    return r;
}

ai::HarmonyVoice voice(int steps, float gain = -6.0F, float pan = 0.0F) {
    ai::HarmonyVoice v;
    v.interval = {tune::IntervalKind::Diatonic, steps};
    v.gain_db = gain;
    v.pan = pan;
    return v;
}

std::vector<long> planned_pitches(const core::ClipModel& clip) {
    std::vector<long> out;
    for (const tune::EditNote& n : clip.pitch_edit->notes) {
        out.push_back(std::lround(tune::target_midi(n, clip.pitch_edit->scale)));
    }
    return out;
}

/// The pitch (MIDI) found in the middle of each one-second note of `buffer`.
std::vector<double> measured_pitches(const core::AudioClipBuffer& buffer, std::size_t notes) {
    const tune::AnalysisResult r = tune::analyze_stereo(buffer.samples_l.data(), buffer.samples_r.data(),
                                                        buffer.frame_count(), buffer.sample_rate);
    std::vector<double> out;
    for (std::size_t i = 0; i < notes; ++i) {
        std::vector<float> values;
        for (const tune::PitchFrame& f : r.frames) {
            if (f.voiced && f.time_s > static_cast<double>(i) + 0.3 && f.time_s < static_cast<double>(i) + 0.7) {
                values.push_back(f.midi);
            }
        }
        REQUIRE_FALSE(values.empty());
        std::nth_element(values.begin(), values.begin() + static_cast<long>(values.size() / 2), values.end());
        out.push_back(values[values.size() / 2]);
    }
    return out;
}

} // namespace

TEST_CASE("the harmony conversions from the analysis: key and chord notes", "[tune][harmony]") {
    CHECK(core::tune_scale_of({2, core::KeyMode::Minor}) == tune::Scale{2, tune::ScaleType::NaturalMinor});
    CHECK(core::tune_scale_of({10, core::KeyMode::Major}) == tune::Scale{10, tune::ScaleType::Major});
    for (int pc = 0; pc < 12; ++pc) { // the same pitch classes as the analysis means
        const core::MusicalKey major{pc, core::KeyMode::Major};
        CHECK(core::tune_scale_of(major).mask() == core::tune_scale_of(major.relative()).mask());
    }
    core::ChordSpan chord;
    chord.root_pc = 9;
    chord.quality = core::ChordQuality::Minor;
    CHECK(core::chord_pitch_mask(chord) == ((1U << 9U) | (1U << 0U) | (1U << 4U)));
    chord.root_pc = 7;
    chord.quality = core::ChordQuality::Dominant7;
    CHECK(core::chord_pitch_mask(chord) == ((1U << 7U) | (1U << 11U) | (1U << 2U) | (1U << 5U)));
    chord.no_chord = true;
    CHECK(core::chord_pitch_mask(chord) == 0);
}

TEST_CASE("harmony key suggestion: the project's MIDI, then the clip's scale, then the melody",
          "[tune][harmony]") {
    SECTION("four sung notes and no MIDI: no key is invented") {
        Session s("baccan_harmony_suggest_none");
        const auto none = ai::suggest_harmony(s.bus.model(), s.track, s.clip, s.found->seed.get());
        CHECK(none.suggested() == nullptr);
        CHECK(none.chords.empty());
        CHECK_FALSE(none.warnings.empty());

        // The scale chosen in the editor is offered.
        REQUIRE(s.bus.set_pitch_scale(s.track, s.clip, s.found->seed, {9, tune::ScaleType::Dorian}));
        const auto own = ai::suggest_harmony(s.bus.model(), s.track, s.clip, s.model().pitch_edit.get());
        REQUIRE(own.suggested() != nullptr);
        CHECK(own.suggested()->source == ai::HarmonyKeySource::ClipScale);
        CHECK(own.suggested()->scale == tune::Scale{9, tune::ScaleType::Dorian});
    }
    SECTION("a melody with enough notes names its own key") {
        Session s("baccan_harmony_suggest_melody", {60, 62, 64, 65, 67, 69, 71, 72, 67, 64, 62, 60});
        const auto got = ai::suggest_harmony(s.bus.model(), s.track, s.clip, s.found->seed.get());
        REQUIRE(got.suggested() != nullptr);
        CHECK(got.suggested()->source == ai::HarmonyKeySource::Melody);
        CHECK(got.suggested()->scale == tune::Scale{0, tune::ScaleType::Major});
        CHECK(got.suggested()->confidence > 0.0);
    }
    SECTION("the project's analysed key comes first, with the chords under the clip") {
        Session s("baccan_harmony_suggest_project");
        s.add_chords();
        REQUIRE(s.bus.set_pitch_scale(s.track, s.clip, s.found->seed, {9, tune::ScaleType::Dorian}));
        const auto got = ai::suggest_harmony(s.bus.model(), s.track, s.clip, s.model().pitch_edit.get());
        REQUIRE(got.keys.size() >= 2);
        CHECK(got.keys[0].source == ai::HarmonyKeySource::Project);
        CHECK(got.keys[0].scale == tune::Scale{0, tune::ScaleType::Major});
        CHECK(got.keys[1].source == ai::HarmonyKeySource::ClipScale);
        // The clip is 4 s = two bars: C, then A minor.
        REQUIRE(got.chords.size() == 2);
        CHECK(got.chords[0].symbol == "C");
        CHECK(got.chords[1].symbol == "Am");
        CHECK(got.chords[0].region.from_s == Approx(0.0));
        CHECK(got.chords[0].region.to_s == Approx(2.0));
        CHECK(got.chords[1].region.mask == ((1U << 9U) | (1U << 0U) | (1U << 4U)));
        CHECK(got.progression() == "C  Am");
    }
    SECTION("with a key change, the section the clip starts in decides") {
        Session s("baccan_harmony_suggest_change");
        const std::uint32_t keys = s.bus.create_track(core::TrackCategory::Instrument, "Keys", 0x408CE6FFU);
        // Eight bars in C major (C F G C), then eight in E major (E A B E).
        const std::array<std::array<int, 3>, 4> in_c{{{48, 52, 55}, {53, 57, 60}, {55, 59, 62}, {48, 52, 55}}};
        std::vector<core::MidiNote> notes;
        for (int bar = 0; bar < 16; ++bar) {
            for (const int pitch : in_c[static_cast<std::size_t>(bar % 4)]) {
                core::MidiNote n;
                n.pitch = static_cast<std::uint8_t>(pitch + (bar < 8 ? 0 : 4));
                n.start_beat = bar * 4.0;
                n.length_beats = 4.0;
                notes.push_back(n);
            }
        }
        REQUIRE(s.bus.create_midi_clip(keys, "song", 0.0, 64.0, notes) != 0);
        const auto first = ai::suggest_harmony(s.bus.model(), s.track, s.clip, s.found->seed.get());
        REQUIRE(first.suggested() != nullptr);
        CHECK(first.suggested()->scale == tune::Scale{0, tune::ScaleType::Major});
        REQUIRE(s.bus.move_resize_clip(s.track, s.clip, 40.0, 8.0));
        const auto second = ai::suggest_harmony(s.bus.model(), s.track, s.clip, s.found->seed.get());
        REQUIRE(second.suggested() != nullptr);
        CHECK(second.suggested()->scale == tune::Scale{4, tune::ScaleType::Major});
    }
    SECTION("chords are placed in the clip's own time") {
        Session s("baccan_harmony_suggest_moved");
        s.add_chords();
        REQUIRE(s.bus.move_resize_clip(s.track, s.clip, 8.0, 8.0)); // now under F and G
        const auto got = ai::suggest_harmony(s.bus.model(), s.track, s.clip, s.found->seed.get());
        REQUIRE(got.chords.size() == 2);
        CHECK(got.chords[0].symbol == "F");
        CHECK(got.chords[0].region.from_s == Approx(0.0));
        CHECK(got.chords[1].region.from_s == Approx(2.0));
    }
}

TEST_CASE("create harmony track: one undo step of editable copies, the source untouched",
          "[tune][harmony][project]") {
    Session s("baccan_harmony_create");
    const std::uint32_t aux = s.bus.create_track(core::TrackCategory::Aux, "Reverb", 0x408CE6FFU);
    const std::uint32_t bus_track = s.bus.create_track(core::TrackCategory::Group, "Vocals", 0x9A6FD0FFU);
    const std::uint32_t other = s.bus.create_track(core::TrackCategory::Audio, "Other", 0xE0A030FFU);
    REQUIRE(s.bus.set_track_output(s.track, bus_track));
    REQUIRE(s.bus.configure_send(s.track, 0, aux, -12.0F, false, true));
    REQUIRE(s.bus.set_strip_gain_db(s.track, -3.0F));
    REQUIRE(s.bus.set_clip_audio_params(s.track, s.clip, -2.0F, 0.25, 0.5));
    REQUIRE(s.bus.trim_clip_start(s.track, s.clip, 0.5));
    const core::ClipModel source = s.model();
    const std::vector<std::uint32_t> before = s.order();
    const std::size_t undo = s.bus.undo_count();

    auto wanted = request({voice(2, -6.0F, 0.25F), voice(4, 12.0F, -1.0F)});
    wanted.voices[1].formant_cents = 100.0F;
    const ai::HarmonyResult made = ai::create_harmony(s.bus, s.track, s.clip, s.found->seed, wanted);
    INFO(made.error);
    REQUIRE(made.ok());
    REQUIRE(made.voices.size() == 2);
    CHECK(made.group_track_id == 0);
    CHECK(made.notes == 4);
    CHECK(s.bus.undo_count() == undo + 1);
    CHECK(s.bus.undo_description() == "Create Harmony Tracks");
    CHECK(s.model() == source);
    CHECK(s.model().pitch_edit == nullptr);

    // The voices sit right after the source track, in order.
    const std::vector<std::uint32_t> after = s.order();
    REQUIRE(after.size() == before.size() + 2);
    const auto at = std::find(after.begin(), after.end(), s.track);
    CHECK(*(at + 1) == made.voices[0].track_id);
    CHECK(*(at + 2) == made.voices[1].track_id);
    CHECK(std::find(after.begin(), after.end(), other) != after.end());

    const core::TrackModel& third = s.track_model(made.voices[0].track_id);
    CHECK(third.kind == core::TrackCategory::Audio);
    CHECK(third.name == "Voice (third above)");
    CHECK(third.strip.gain_db == Approx(-9.0F));
    CHECK(third.strip.pan == Approx(0.25F));
    CHECK(third.output_track_id == bus_track);
    CHECK(third.sends == s.track_model(s.track).sends);
    CHECK_FALSE(third.instrument.has_value());
    CHECK(s.track_model(made.voices[1].track_id).strip.gain_db == Approx(6.0F)); // clamped to the fader
    REQUIRE(third.clips.size() == 1);
    const core::ClipModel& copy = third.clips.front();
    CHECK(copy.clip_id == made.voices[0].clip_id);
    CHECK(copy.clip_id != s.clip);
    CHECK(copy.audio_buffer == source.audio_buffer); // the same audio, not a copy
    CHECK(copy.start_beat == source.start_beat);
    CHECK(copy.length_beats == source.length_beats);
    CHECK(copy.source_offset_beats == source.source_offset_beats);
    CHECK(copy.gain_db == source.gain_db);
    CHECK(copy.fade_in_beats == source.fade_in_beats);
    CHECK(copy.fade_out_beats == source.fade_out_beats);
    REQUIRE(copy.pitch_edit != nullptr);
    CHECK(planned_pitches(copy) == std::vector<long>{64, 65, 67, 71});
    CHECK(planned_pitches(s.track_model(made.voices[1].track_id).clips.front()) ==
          std::vector<long>{67, 69, 71, 74});
    // The analysis of the shared recording serves the voices too.
    CHECK(s.analysis.status(copy.audio_buffer, 1.0).state == audio::TuneState::Ready);

    const core::ProjectModel with_voices = s.bus.model();
    REQUIRE(s.bus.undo());
    CHECK(s.order() == before);
    CHECK(s.model() == source);
    REQUIRE(s.bus.redo());
    CHECK(s.bus.model().tracks == with_voices.tracks);

    // Grouped: the new Group takes the source's output, the voices feed the Group.
    wanted.group = true;
    wanted.voices.resize(1);
    const ai::HarmonyResult grouped = ai::create_harmony(s.bus, s.track, s.clip, s.found->seed, wanted);
    REQUIRE(grouped.ok());
    REQUIRE(grouped.group_track_id != 0);
    CHECK(s.bus.undo_description() == "Create Harmony Track");
    const core::TrackModel& group = s.track_model(grouped.group_track_id);
    CHECK(group.kind == core::TrackCategory::Group);
    CHECK(group.name == "Voice harmony");
    CHECK(group.output_track_id == bus_track);
    CHECK(s.track_model(grouped.voices[0].track_id).output_track_id == grouped.group_track_id);
    const std::vector<std::uint32_t> order = s.order();
    const auto source_at = std::find(order.begin(), order.end(), s.track);
    CHECK(*(source_at + 1) == grouped.group_track_id);
    CHECK(*(source_at + 2) == grouped.voices[0].track_id);
    REQUIRE(s.bus.undo());
    CHECK(s.bus.model().tracks == with_voices.tracks);
}

TEST_CASE("create harmony builds on the clip's edit and refuses what it cannot do", "[tune][harmony]") {
    Session s("baccan_harmony_refuse");
    const std::size_t undo = s.bus.undo_count();
    const auto refused = [&](std::uint32_t track, std::uint32_t clip, const core::CommandBus::PitchSeed& seed,
                             const ai::HarmonyRequest& r) {
        const ai::HarmonyResult got = ai::create_harmony(s.bus, track, clip, seed, r);
        CHECK(got.voices.empty());
        CHECK(s.bus.undo_count() == undo);
        return got.error_code;
    };
    const auto good = request({voice(2)});
    CHECK(refused(s.track, 999, s.found->seed, good) == "not_an_audio_clip");
    CHECK(refused(s.track, s.clip, nullptr, good) == "not_analysed");
    CHECK(refused(s.track, s.clip, s.found->seed, request({})) == "bad_request");
    CHECK(refused(s.track, s.clip, s.found->seed, request(std::vector<ai::HarmonyVoice>(9, voice(2)))) ==
          "bad_request");
    CHECK(refused(s.track, s.clip, s.found->seed, request({voice(15)})) == "bad_request");
    CHECK(refused(s.track, s.clip, s.found->seed, request({voice(2, 20.0F)})) == "bad_request");
    CHECK(refused(s.track, s.clip, s.found->seed, request({voice(2, 0.0F, 2.0F)})) == "bad_request");
    CHECK(refused(s.track, s.clip, s.found->seed, request({voice(2, std::nanf(""))})) == "bad_request");
    auto chromatic = good;
    chromatic.key = {0, tune::ScaleType::Chromatic};
    CHECK(refused(s.track, s.clip, s.found->seed, chromatic) == "bad_key");
    auto loose = good;
    loose.timing_ms = 500.0F;
    CHECK(refused(s.track, s.clip, s.found->seed, loose) == "bad_request");
    auto keyless = good;
    keyless.key.reset();
    CHECK(refused(s.track, s.clip, s.found->seed, keyless) == "bad_key");
    keyless.voices = {voice(7)};
    const ai::HarmonyResult octave = ai::create_harmony(s.bus, s.track, s.clip, s.found->seed, keyless);
    REQUIRE(octave.ok());
    CHECK(s.bus.model()
              .find_clip(octave.voices[0].track_id, octave.voices[0].clip_id)
              ->pitch_edit->scale == s.found->seed->scale);
    REQUIRE(s.bus.undo());
    // An octave needs no seven-note scale either.
    chromatic.voices = {voice(-7)};
    REQUIRE(ai::create_harmony(s.bus, s.track, s.clip, s.found->seed, chromatic).ok());
    REQUIRE(s.bus.undo());

    // The user's own corrections are the melody: C raised to D, and the second note muted.
    std::vector<tune::EditNote> edited{s.found->seed->notes[0], s.found->seed->notes[1]};
    edited[0].offset_cents = 200.0F;
    edited[1].gain_db = tune::kMinNoteGainDb;
    REQUIRE(s.bus.update_pitch_notes(s.track, s.clip, s.found->seed, edited));
    // A frozen source can still give voices: it is only read.
    REQUIRE(s.bus.freeze_track(s.track, {s.model()}));
    const ai::HarmonyResult made = ai::create_harmony(s.bus, s.track, s.clip, nullptr, good);
    REQUIRE(made.ok());
    const core::ClipModel& copy = *s.bus.model().find_clip(made.voices[0].track_id, made.voices[0].clip_id);
    CHECK(planned_pitches(copy)[0] == 65); // a third above the corrected D
    CHECK(copy.pitch_edit->notes[1].gain_db == tune::kMinNoteGainDb);
    CHECK_FALSE(s.track_model(made.voices[0].track_id).frozen);
}

TEST_CASE("harmony voices sound their notes, following the project's chords", "[tune][harmony][render]") {
    Session s("baccan_harmony_audio");
    s.add_chords();
    ai::HarmonyRequest r = request({voice(2), voice(4), voice(-7)});
    r.follow_chords = true;
    const ai::HarmonyResult made = ai::create_harmony(s.bus, s.track, s.clip, s.found->seed, r);
    REQUIRE(made.ok());
    CHECK(made.chords == 2);
    // Melody C D | E G over C | Am. Thirds: E F | G B. Fifths: G A | B D. The sung E is a note of
    // A minor, so the G and the B above it give way to A and C; D and G are passing notes (D over C,
    // G over A minor) and keep their parallel harmony.
    const std::array<std::vector<double>, 3> expected{
        std::vector<double>{64, 65, 69, 71}, {67, 69, 72, 74}, {48, 50, 52, 55}};
    CHECK(made.voices[0].chord_adjusted == 1);
    CHECK(made.voices[1].chord_adjusted == 1);
    CHECK(made.voices[2].chord_adjusted == 0);
    const std::vector<double> lead = measured_pitches(*s.model().audio_buffer, 4);
    const core::TempoMap tempo = s.bus.model().transport.tempo_map();
    for (std::size_t v = 0; v < 3; ++v) {
        const core::ClipModel& copy = *s.bus.model().find_clip(made.voices[v].track_id, made.voices[v].clip_id);
        const auto heard = audio::tuned_clip(copy, tempo); // the offline render (export, freeze)
        REQUIRE(heard.has_value());
        const std::vector<double> pitches = measured_pitches(*heard->audio_buffer, 4);
        for (std::size_t i = 0; i < 4; ++i) {
            INFO("voice " << v << " note " << i << " lead " << lead[i]);
            CHECK(std::fabs(pitches[i] - expected[v][i]) < 0.08); // 8 cents
        }
    }

    // The same request without the chords keeps the plain fifth.
    r.follow_chords = false;
    const ai::HarmonyResult plain = ai::create_harmony(s.bus, s.track, s.clip, s.found->seed, r);
    REQUIRE(plain.ok());
    CHECK(planned_pitches(*s.bus.model().find_clip(plain.voices[0].track_id, plain.voices[0].clip_id)) ==
          std::vector<long>{64, 65, 67, 71});
    CHECK(planned_pitches(*s.bus.model().find_clip(plain.voices[1].track_id, plain.voices[1].clip_id)) ==
          std::vector<long>{67, 69, 71, 74});
}

TEST_CASE("the live renderer works through the harmony voices and reports how far it is",
          "[tune][harmony][render][preview]") {
    Session s("baccan_harmony_live");
    audio::TuneRenderService renderer(s.analysis);
    audio::AudioEngine engine;
    engine.transport().set_sample_rate(kSr);
    engine.graph().prepare(kSr, 256);
    engine.set_tune_renderer(&renderer);
    s.bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(s.bus.model());

    const ai::HarmonyResult made =
        ai::create_harmony(s.bus, s.track, s.clip, s.found->seed, request({voice(2), voice(4), voice(-2)}));
    REQUIRE(made.ok());
    std::vector<std::pair<std::uint32_t, std::uint32_t>> clips;
    for (const ai::HarmonyVoiceResult& v : made.voices) {
        clips.emplace_back(v.track_id, v.clip_id);
    }
    const ai::HarmonyRenderProgress first = ai::harmony_render_progress(renderer, clips);
    CHECK(first.total == 3);
    CHECK(first.progress >= 0.0F);
    CHECK(first.progress <= 1.0F);
    REQUIRE(renderer.wait_idle(60s));
    const ai::HarmonyRenderProgress done = ai::harmony_render_progress(renderer, clips);
    CHECK(done.ready == 3);
    CHECK(done.failed == 0);
    CHECK_FALSE(done.pending());
    CHECK(done.progress == Approx(1.0F));
    for (const auto& [track, clip] : clips) {
        CHECK(renderer.status(track, clip).state == audio::TuneRenderState::Ready);
    }
    s.bus.set_change_listener({});
    engine.set_tune_renderer(nullptr);
}

TEST_CASE("harmony voices are saved with the project, the shared audio once", "[tune][harmony][project]") {
    Session s("baccan_harmony_save");
    REQUIRE(::setenv("BACCAN_CACHE_DIR", (s.dir.path / "assets-cache").c_str(), 1) == 0);
    const struct Unset {
        ~Unset() { (void)::unsetenv("BACCAN_CACHE_DIR"); }
    } unset_afterwards;
    ai::HarmonyRequest r = request({voice(2, -6.0F, 0.3F), voice(-4)});
    r.timing_ms = 15.0F;
    r.pitch_cents = 8.0F;
    r.group = true;
    const ai::HarmonyResult made = ai::create_harmony(s.bus, s.track, s.clip, s.found->seed, r);
    REQUIRE(made.ok());

    const fs::path file = s.dir.path / "harmony.baccan";
    REQUIRE(core::save_project_file(s.bus.model(), file));
    core::ZipReader zip;
    REQUIRE(zip.open(file));
    CHECK(std::count_if(zip.entries().begin(), zip.entries().end(), [](const core::ZipReader::Entry& e) {
              return e.name.rfind("audio/", 0) == 0;
          }) == 1);
    const auto loaded = core::load_project_file(file);
    REQUIRE(loaded.has_value());
    for (const ai::HarmonyVoiceResult& v : made.voices) {
        const core::ClipModel* was = s.bus.model().find_clip(v.track_id, v.clip_id);
        const core::ClipModel* now = loaded->find_clip(v.track_id, v.clip_id);
        REQUIRE(now != nullptr);
        REQUIRE(now->pitch_edit != nullptr);
        CHECK(*now->pitch_edit == *was->pitch_edit);
        CHECK(loaded->find_track(v.track_id)->strip == s.track_model(v.track_id).strip);
        CHECK(loaded->find_track(v.track_id)->output_track_id == made.group_track_id);
    }
}

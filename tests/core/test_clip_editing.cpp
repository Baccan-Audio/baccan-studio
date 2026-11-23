#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <filesystem>
#include <set>

using namespace baccan::core;
using Catch::Approx;

namespace {

std::shared_ptr<AudioClipBuffer> dc_buffer(float level, std::uint32_t rate = 48000, double seconds = 8.0) {
    auto b = std::make_shared<AudioClipBuffer>();
    b->sample_rate = rate;
    b->samples_l.assign(static_cast<std::size_t>(rate * seconds), level);
    b->samples_r.assign(static_cast<std::size_t>(rate * seconds), level);
    return b;
}

struct Fixture {
    CommandBus bus{make_empty_project()};
    std::uint32_t inst = 0;
    std::uint32_t audio = 0;
    Fixture() {
        inst = bus.model().tracks.front().track_id;
        audio = bus.create_track(TrackCategory::Audio, "Audio 1");
    }
    std::uint32_t midi_clip() {
        std::vector<MidiNote> notes;
        notes.push_back({1, 60, 100, 0.0, 1.0});
        notes.push_back({2, 64, 90, 1.5, 2.0}); // crosses a cut at beat 2
        notes.push_back({3, 67, 80, 3.0, 0.5});
        return bus.create_midi_clip(inst, "melody", 4.0, 4.0, notes);
    }
};

} // namespace

TEST_CASE("Split a MIDI clip: notes crossing the cut are truncated and continue", "[m22]") {
    Fixture f;
    const auto cid = f.midi_clip();
    const ProjectModel before = f.bus.model();
    const auto right = f.bus.split_clip(f.inst, cid, 6.0); // 2 beats into the clip
    REQUIRE(right != 0);
    const ClipModel* l = f.bus.model().find_clip(f.inst, cid);
    const ClipModel* r = f.bus.model().find_clip(f.inst, right);
    REQUIRE(l != nullptr);
    REQUIRE(r != nullptr);
    CHECK(l->length_beats == Approx(2.0));
    CHECK(r->start_beat == Approx(6.0));
    CHECK(r->length_beats == Approx(2.0));
    REQUIRE(l->notes.size() == 2);
    CHECK(l->notes[1].length_beats == Approx(0.5)); // 1.5 .. 2.0
    REQUIRE(r->notes.size() == 2);
    CHECK(r->notes[0].start_beat == Approx(0.0));   // tail of the held note
    CHECK(r->notes[0].length_beats == Approx(1.5));
    CHECK(r->notes[1].start_beat == Approx(1.0));   // the note at beat 3 of the clip
    std::set<std::uint32_t> ids;
    for (const auto& n : l->notes) { ids.insert(n.note_id); }
    for (const auto& n : r->notes) { ids.insert(n.note_id); }
    CHECK(ids.size() == l->notes.size() + r->notes.size()); // unique ids

    CHECK_FALSE(f.bus.split_clip(f.inst, cid, 4.01)); // too close to the edge
    CHECK_FALSE(f.bus.split_clip(f.inst, cid, 20.0));
    REQUIRE(f.bus.undo());
    CHECK(f.bus.model() == before);
    REQUIRE(f.bus.redo());
    CHECK(f.bus.model().find_clip(f.inst, right) != nullptr);
}

TEST_CASE("Split an audio clip keeps the source continuous", "[m22]") {
    Fixture f;
    const auto cid = f.bus.create_audio_clip(f.audio, "a", 0.0, 8.0, "", dc_buffer(0.5), 1.0, 1.0);
    REQUIRE(cid != 0);
    REQUIRE(f.bus.set_clip_audio_params(f.audio, cid, -6.0F, 2.0, 2.0));
    const auto right = f.bus.split_clip(f.audio, cid, 3.0);
    REQUIRE(right != 0);
    const ClipModel* l = f.bus.model().find_clip(f.audio, cid);
    const ClipModel* r = f.bus.model().find_clip(f.audio, right);
    CHECK(l->source_offset_beats == Approx(1.0));
    CHECK(r->source_offset_beats == Approx(1.0 + 3.0)); // advanced by the cut position
    CHECK(l->fade_out_beats == 0.0);
    CHECK(l->fade_in_beats == Approx(2.0));
    CHECK(r->fade_in_beats == 0.0);
    CHECK(r->fade_out_beats == Approx(2.0));
    CHECK(r->gain_db == Approx(-6.0F));
}

TEST_CASE("Split at rate 2: the source advances twice as fast", "[m22]") {
    Fixture f;
    const auto cid = f.bus.create_audio_clip(f.audio, "fast", 0.0, 4.0, "", dc_buffer(0.5), 0.0, 2.0, false);
    const auto right = f.bus.split_clip(f.audio, cid, 1.0);
    REQUIRE(right != 0);
    CHECK(f.bus.model().find_clip(f.audio, right)->source_offset_beats == Approx(2.0));
}

TEST_CASE("Trim the left edge of audio and MIDI clips", "[m22]") {
    Fixture f;
    const auto a = f.bus.create_audio_clip(f.audio, "a", 4.0, 4.0, "", dc_buffer(0.5), 2.0, 1.0);
    REQUIRE(f.bus.trim_clip_start(f.audio, a, 5.0));
    const ClipModel* c = f.bus.model().find_clip(f.audio, a);
    CHECK(c->start_beat == Approx(5.0));
    CHECK(c->length_beats == Approx(3.0));     // right edge stays at beat 8
    CHECK(c->source_offset_beats == Approx(3.0));
    // Extending to the left is limited by the start of the source (offset 3 → at most 3 beats).
    REQUIRE(f.bus.trim_clip_start(f.audio, a, 0.0));
    c = f.bus.model().find_clip(f.audio, a);
    CHECK(c->start_beat == Approx(2.0));
    CHECK(c->source_offset_beats == Approx(0.0));

    const auto m = f.midi_clip();
    REQUIRE(f.bus.trim_clip_start(f.inst, m, 6.0)); // cut 2 beats off the left
    const ClipModel* mc = f.bus.model().find_clip(f.inst, m);
    CHECK(mc->length_beats == Approx(2.0));
    REQUIRE(mc->notes.size() == 2);                  // the first note (0..1) is gone
    CHECK(mc->notes[0].start_beat == Approx(0.0));   // 1.5 .. 3.5 became 0 .. 1.5
    CHECK(mc->notes[0].length_beats == Approx(1.5));
    CHECK(mc->notes[1].start_beat == Approx(1.0));
}

TEST_CASE("Duplicate, paste, rename, clip params", "[m22]") {
    Fixture f;
    const auto m = f.midi_clip();
    const auto refs = f.bus.duplicate_clips({{f.inst, m, 0.0}});
    REQUIRE(refs.size() == 1);
    CHECK(refs[0].start_beat == Approx(8.0)); // right after the original (4 .. 8)
    const ClipModel* dup = f.bus.model().find_clip(f.inst, refs[0].clip_id);
    REQUIRE(dup != nullptr);
    CHECK(dup->notes.size() == 3);
    CHECK(dup->notes[0].note_id != f.bus.model().find_clip(f.inst, m)->notes[0].note_id);

    // Paste: MIDI onto an audio track is refused; onto an instrument track it works at the target.
    std::vector<CommandBus::PasteItem> items{{f.inst, *f.bus.model().find_clip(f.inst, m)}};
    CHECK(f.bus.paste_clips(items, 20.0, f.audio).empty());
    const auto pasted = f.bus.paste_clips(items, 20.0);
    REQUIRE(pasted.size() == 1);
    CHECK(f.bus.model().find_clip(f.inst, pasted[0].clip_id)->start_beat == Approx(20.0));

    REQUIRE(f.bus.rename_clip(f.inst, m, "Hook"));
    CHECK(f.bus.model().find_clip(f.inst, m)->name == "Hook");
    CHECK_FALSE(f.bus.rename_clip(f.inst, m, ""));

    const auto a = f.bus.create_audio_clip(f.audio, "a", 0.0, 4.0, "", dc_buffer(0.5));
    CHECK_FALSE(f.bus.set_clip_audio_params(f.inst, m, 0.0F, 0.0, 0.0)); // MIDI clip: refused
    REQUIRE(f.bus.set_clip_audio_params(f.audio, a, -100.0F, 3.0, 3.0));
    const ClipModel* ac = f.bus.model().find_clip(f.audio, a);
    CHECK(ac->gain_db == Approx(-60.0F));            // clamped
    CHECK(ac->fade_in_beats + ac->fade_out_beats <= ac->length_beats + 1e-9);

    // gain and fades survive a save / load round trip
    const std::string text = project_to_json_string(f.bus.model());
    auto back = project_from_json_string(text);
    REQUIRE(back.has_value());
    const ClipModel* bc = back->find_clip(f.audio, a);
    REQUIRE(bc != nullptr);
    CHECK(bc->gain_db == Approx(ac->gain_db));
    CHECK(bc->fade_in_beats == Approx(ac->fade_in_beats));
    CHECK(bc->fade_out_beats == Approx(ac->fade_out_beats));
}

TEST_CASE("Quantize moves notes towards the grid", "[m22]") {
    Fixture f;
    std::vector<MidiNote> notes{{1, 60, 100, 0.12, 0.5}, {2, 62, 100, 1.4, 0.5}, {3, 64, 100, 2.9, 0.5}};
    const auto cid = f.bus.create_midi_clip(f.inst, "q", 0.0, 4.0, notes);
    REQUIRE(f.bus.quantize_notes(f.inst, cid, {}, 0.5, 1.0F));
    const ClipModel* c = f.bus.model().find_clip(f.inst, cid);
    CHECK(c->notes[0].start_beat == Approx(0.0));
    CHECK(c->notes[1].start_beat == Approx(1.5));
    CHECK(c->notes[2].start_beat == Approx(3.0));
    REQUIRE(f.bus.undo());
    REQUIRE(f.bus.quantize_notes(f.inst, cid, {2}, 0.5, 0.5F)); // only note 2, half way
    c = f.bus.model().find_clip(f.inst, cid);
    CHECK(c->notes[0].start_beat == Approx(0.12));
    CHECK(c->notes[1].start_beat == Approx(1.45));
    CHECK_FALSE(f.bus.quantize_notes(f.inst, cid, {}, 0.0)); // invalid grid
}

TEST_CASE("Move, duplicate and recolour tracks", "[m22]") {
    CommandBus bus{make_empty_project()};
    const auto i1 = bus.model().tracks.front().track_id;
    const auto i2 = bus.create_track(TrackCategory::Instrument, "I2");
    const auto aux = bus.create_track(TrackCategory::Aux, "Reverb");
    const auto a1 = bus.create_track(TrackCategory::Audio, "A1");
    // Sources stay before aux tracks: creation order is i1, i2, a1, aux.
    REQUIRE(bus.model().tracks.back().track_id == aux);

    REQUIRE(bus.move_track(a1, 0));
    CHECK(bus.model().tracks[0].track_id == a1);
    CHECK(bus.model().tracks.back().track_id == aux);   // aux unaffected
    CHECK_FALSE(bus.move_track(a1, 0));                 // already there
    REQUIRE(bus.move_track(a1, 99));                    // clamps to the end of the source group
    CHECK(bus.model().tracks[2].track_id == a1);
    CHECK(bus.model().tracks[3].track_id == aux);
    REQUIRE(bus.undo());
    CHECK(bus.model().tracks[0].track_id == a1);

    bus.create_midi_clip(i1, "m", 0.0, 4.0, {{1, 60, 100, 0.0, 1.0}});
    REQUIRE(bus.configure_send(i1, 0, aux, -3.0F, false, true));
    const auto copy = bus.duplicate_track(i1);
    REQUIRE(copy != 0);
    const TrackModel* orig = bus.model().find_track(i1);
    const TrackModel* dup = bus.model().find_track(copy);
    REQUIRE(dup != nullptr);
    CHECK(dup->name == "Instrument 1 (copy)");
    CHECK(dup->clips.size() == 1);
    CHECK(dup->clips[0].clip_id != orig->clips[0].clip_id);
    REQUIRE(dup->instrument.has_value());
    CHECK(dup->instrument->instance_id != orig->instrument->instance_id);
    CHECK(dup->sends.size() == orig->sends.size());
    CHECK(dup->sends[0].aux_track_id == aux);
    CHECK(bus.duplicate_track(aux) == 0);               // aux tracks are not duplicated
    CHECK(bus.model().tracks.back().track_id == aux);

    REQUIRE(bus.set_track_color(i2, 0x112233FFU));
    CHECK(bus.model().find_track(i2)->color_rgba == 0x112233FFU);
    CHECK_FALSE(bus.set_track_color(i2, 0x112233FFU));
    REQUIRE(bus.undo());
    CHECK(bus.model().find_track(i2)->color_rgba != 0x112233FFU);
}

TEST_CASE("Offline export applies clip gain and fades like playback", "[m22]") {
    using baccan::audio::AudioEngine;
    const auto dir = std::filesystem::temp_directory_path() / "baccan_fade_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    const auto render = [&](float gain_db, double fade_in, double fade_out, const char* name) {
        CommandBus bus{make_empty_project()};
        const auto t = bus.create_track(TrackCategory::Audio, "A");
        const auto c = bus.create_audio_clip(t, "dc", 0.0, 4.0, "", dc_buffer(0.5));
        REQUIRE(c != 0);
        if (gain_db != 0.0F || fade_in > 0.0 || fade_out > 0.0) {
            REQUIRE(bus.set_clip_audio_params(t, c, gain_db, fade_in, fade_out));
        }
        AudioEngine::ExportOptions o;
        o.format = AudioExportFormat::WavFloat32;
        o.sample_rate = 48000;
        REQUIRE(AudioEngine::render_to_wav(bus.model(), dir / name, o));
        auto buf = load_audio_file(dir / name);
        REQUIRE(buf != nullptr);
        return buf;
    };
    const auto ref = render(0.0F, 0.0, 0.0, "ref.wav");        // 4 beats = 2 s at 120 BPM
    const auto cut = render(-6.0206F, 1.0, 1.0, "cut.wav");    // fades of 1 beat = 0.5 s
    const auto at = [](const std::shared_ptr<AudioClipBuffer>& b, double sec) {
        return b->samples_l[static_cast<std::size_t>(sec * b->sample_rate)];
    };
    const float full = at(ref, 1.0);
    REQUIRE(full > 0.05F);
    CHECK(at(cut, 1.0) == Approx(full * 0.5F).margin(full * 0.02F));            // gain only (middle)
    CHECK(at(cut, 0.25) == Approx(full * 0.5F * 0.5F).margin(full * 0.03F));    // halfway through the fade in
    CHECK(at(cut, 1.75) == Approx(full * 0.5F * 0.5F).margin(full * 0.03F));    // halfway through the fade out
    CHECK(at(cut, 0.01) < full * 0.05F);                                         // starts silent
}

TEST_CASE("Merge MIDI clips: split then merge restores the original clip", "[m23][merge]") {
    Fixture f;
    const auto cid = f.midi_clip();
    const ProjectModel original = f.bus.model();
    const auto right = f.bus.split_clip(f.inst, cid, 6.0);
    REQUIRE(right != 0);
    const auto merged = f.bus.merge_clips(f.inst, {right, cid}); // order does not matter
    CHECK(merged == cid);
    const ClipModel* c = f.bus.model().find_clip(f.inst, cid);
    REQUIRE(c != nullptr);
    CHECK(f.bus.model().find_clip(f.inst, right) == nullptr);
    CHECK(c->start_beat == Approx(4.0));
    CHECK(c->length_beats == Approx(4.0));
    REQUIRE(c->notes.size() == 3); // the held note is one note again
    CHECK(c->notes[1].start_beat == Approx(1.5));
    CHECK(c->notes[1].length_beats == Approx(2.0));
    REQUIRE(f.bus.undo());
    CHECK(f.bus.model().find_clip(f.inst, right) != nullptr);
}

TEST_CASE("Merge MIDI clips with a gap keeps note positions", "[m23][merge]") {
    Fixture f;
    const auto a = f.bus.create_midi_clip(f.inst, "a", 0.0, 2.0, {{1, 60, 100, 0.5, 0.5}});
    const auto b = f.bus.create_midi_clip(f.inst, "b", 8.0, 2.0, {{1, 62, 100, 1.0, 0.5}});
    REQUIRE(f.bus.merge_clips(f.inst, {a, b}) == a);
    const ClipModel* c = f.bus.model().find_clip(f.inst, a);
    CHECK(c->length_beats == Approx(10.0));
    REQUIRE(c->notes.size() == 2);
    CHECK(c->notes[1].start_beat == Approx(9.0));
    CHECK(c->notes[0].note_id != c->notes[1].note_id);
}

TEST_CASE("Merge audio clips only when they are seamless", "[m23][merge]") {
    Fixture f;
    const auto cid = f.bus.create_audio_clip(f.audio, "a", 0.0, 8.0, "", dc_buffer(0.5), 1.0, 1.0);
    REQUIRE(f.bus.set_clip_audio_params(f.audio, cid, -3.0F, 1.0, 2.0));
    const auto r1 = f.bus.split_clip(f.audio, cid, 3.0);
    const auto r2 = f.bus.split_clip(f.audio, r1, 5.0);
    REQUIRE(r2 != 0);
    // Non-adjacent pair is not seamless; the whole run is.
    CHECK(f.bus.merge_clips(f.audio, {cid, r2}) == 0);
    CHECK(f.bus.merge_clips(f.audio, {cid, r1, r2}) == cid);
    const ClipModel* c = f.bus.model().find_clip(f.audio, cid);
    CHECK(c->length_beats == Approx(8.0));
    CHECK(c->source_offset_beats == Approx(1.0));
    CHECK(c->fade_in_beats == Approx(1.0));
    CHECK(c->fade_out_beats == Approx(2.0));

    // A different source cannot be merged (would need a bounce).
    const auto other = f.bus.create_audio_clip(f.audio, "b", 8.0, 4.0, "", dc_buffer(0.25), 0.0, 1.0);
    CHECK(f.bus.merge_clips(f.audio, {cid, other}) == 0);
}

TEST_CASE("Merge all clips of a track", "[m23][merge]") {
    Fixture f;
    const auto a = f.bus.create_midi_clip(f.inst, "a", 0.0, 2.0, {{1, 60, 100, 0.0, 1.0}});
    (void)f.bus.create_midi_clip(f.inst, "b", 4.0, 2.0, {{1, 62, 100, 0.0, 1.0}});
    (void)f.bus.create_midi_clip(f.inst, "c", 8.0, 2.0, {{1, 64, 100, 0.0, 1.0}});
    CHECK(f.bus.merge_track_clips(f.inst) == 2);
    REQUIRE(f.bus.model().find_track(f.inst)->clips.size() == 1);
    CHECK(f.bus.model().find_clip(f.inst, a)->notes.size() == 3);
    CHECK(f.bus.merge_track_clips(f.inst) == 0); // nothing left to merge
    REQUIRE(f.bus.undo());
    CHECK(f.bus.model().find_track(f.inst)->clips.size() == 3);

    // Audio: joins only the seamless runs, leaves other sources alone.
    const auto x = f.bus.create_audio_clip(f.audio, "x", 0.0, 8.0, "", dc_buffer(0.5), 0.0, 1.0);
    const auto xr = f.bus.split_clip(f.audio, x, 4.0);
    REQUIRE(xr != 0);
    (void)f.bus.create_audio_clip(f.audio, "y", 12.0, 2.0, "", dc_buffer(0.25), 0.0, 1.0);
    CHECK(f.bus.merge_track_clips(f.audio) == 1);
    CHECK(f.bus.model().find_track(f.audio)->clips.size() == 2);
}

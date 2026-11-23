// M25 stage 2: Standard MIDI File reader / writer and project import / export.
#include "core/command_bus.hpp"
#include "core/midi_file.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <random>
#include <vector>

using namespace baccan::core;
using Catch::Approx;

namespace {

using Bytes = std::vector<std::uint8_t>;

void be(Bytes& b, std::uint32_t v, int n) {
    for (int i = n - 1; i >= 0; --i) {
        b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
}

Bytes chunk(const char* id, const Bytes& body) {
    Bytes b(id, id + 4);
    be(b, static_cast<std::uint32_t>(body.size()), 4);
    b.insert(b.end(), body.begin(), body.end());
    return b;
}

Bytes header(int format, int tracks, int ppq) {
    Bytes body;
    be(body, static_cast<std::uint32_t>(format), 2);
    be(body, static_cast<std::uint32_t>(tracks), 2);
    be(body, static_cast<std::uint32_t>(ppq), 2);
    return chunk("MThd", body);
}

Bytes cat(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& p : parts) {
        out.insert(out.end(), p.begin(), p.end());
    }
    return out;
}

constexpr std::uint8_t kEnd[] = {0x00, 0xFF, 0x2F, 0x00};

} // namespace

TEST_CASE("MIDI file: reads tempo, signature, names, running status and note-on velocity 0",
          "[core][m25][midi]") {
    const Bytes conductor = chunk("MTrk", Bytes{
        0x00, 0xFF, 0x51, 0x03, 0x07, 0xA1, 0x20,                 // tempo 500000 us (120 BPM) at tick 0
        0x8F, 0x00, 0xFF, 0x51, 0x03, 0x03, 0xD0, 0x90,           // delta 1920: 250000 us (240 BPM)
        0x00, 0xFF, 0x58, 0x04, 0x03, 0x02, 0x18, 0x08,           // 3/4 at tick 1920
        0x00, 0xFF, 0x2F, 0x00});
    const Bytes lead = chunk("MTrk", Bytes{
        0x00, 0xFF, 0x03, 0x04, 'L', 'e', 'a', 'd',
        0x00, 0xC0, 0x28,                                         // program 40
        0x00, 0x90, 0x3C, 0x64,                                   // note on 60
        0x81, 0x70, 0x3C, 0x00,                                   // running status: note on, vel 0 = off, +240 ticks
        0x00, 0x40, 0x50,                                         // running status: note on 64 vel 80
        0x83, 0x60, 0x40, 0x00,                                   // off after 480 ticks
        0x00, 0xFF, 0x2F, 0x00});
    const Bytes data = cat({header(1, 2, 480), conductor, lead});
    std::string err;
    const auto f = parse_midi_file(data, &err);
    REQUIRE(f.has_value());
    CHECK(f->ppq == 480);
    REQUIRE(f->tempos.size() == 2);
    CHECK(f->tempos[1].tick == 1920);
    CHECK(f->tempos[1].microseconds_per_quarter == 250000);
    REQUIRE(f->signatures.size() == 1);
    CHECK(f->signatures[0].numerator == 3);
    CHECK(f->signatures[0].denominator == 4);
    REQUIRE(f->tracks.size() == 1); // the conductor track has no notes
    CHECK(f->tracks[0].name == "Lead");
    CHECK(f->tracks[0].program == 40);
    REQUIRE(f->tracks[0].notes.size() == 2);
    CHECK(f->tracks[0].notes[0].pitch == 60);
    CHECK(f->tracks[0].notes[0].length_tick == 240);
    CHECK(f->tracks[0].notes[1].pitch == 64);
    CHECK(f->tracks[0].notes[1].velocity == 80);
    CHECK(f->tracks[0].notes[1].start_tick == 240);
    CHECK(f->tracks[0].notes[1].length_tick == 480);

    const MidiImport imp = midi_file_to_import(*f);
    CHECK(imp.has_tempo);
    CHECK(imp.tempo.base_bpm == Approx(120.0));
    REQUIRE(imp.tempo.points.size() == 1);
    CHECK(imp.tempo.points[0].beat == Approx(4.0)); // 1920 / 480
    CHECK(imp.tempo.points[0].bpm == Approx(240.0));
    REQUIRE(imp.tempo.signatures.size() == 1);
    CHECK(imp.tracks[0].notes[1].length_beats == Approx(1.0));
}

TEST_CASE("MIDI file: overlapping notes pair first-on first-off, open notes end with the track, format 0 splits channels",
          "[core][m25][midi]") {
    const Bytes trk = chunk("MTrk", Bytes{
        0x00, 0x90, 0x3C, 0x60,        // ch0 note on 60
        0x0A, 0x90, 0x3C, 0x50,        // 10 ticks later another 60 (overlap)
        0x0A, 0x80, 0x3C, 0x00,        // first off at 20: ends the FIRST note
        0x0A, 0x91, 0x40, 0x70,        // ch1 note on 64 at 30, never ended
        0x14, 0xFF, 0x2F, 0x00});      // track ends at 50
    const auto f = parse_midi_file(cat({header(0, 1, 96), trk}));
    REQUIRE(f.has_value());
    REQUIRE(f->tracks.size() == 2); // one per channel
    REQUIRE(f->tracks[0].notes.size() == 2);
    CHECK(f->tracks[0].notes[0].length_tick == 20);  // 0 .. 20
    CHECK(f->tracks[0].notes[1].start_tick == 10);
    CHECK(f->tracks[0].notes[1].length_tick == 40);  // closed by the end of the track at 50
    REQUIRE(f->tracks[1].notes.size() == 1);
    CHECK(f->tracks[1].notes[0].length_tick == 20);
    CHECK(f->tracks[1].name == "Channel 2");
}

TEST_CASE("MIDI file: rejects what it cannot read and survives damaged data", "[core][m25][midi]") {
    std::string err;
    CHECK_FALSE(parse_midi_file(Bytes{'R', 'I', 'F', 'F'}, &err).has_value());
    CHECK(err == "Not a MIDI file");
    Bytes smpte = header(1, 0, 0xE728);
    CHECK_FALSE(parse_midi_file(smpte, &err).has_value());
    CHECK(err.find("SMPTE") != std::string::npos);
    CHECK_FALSE(parse_midi_file(header(1, 0, 96), &err).has_value()); // header only

    // truncated track: the notes before the cut survive, nothing is read past the end
    Bytes cut = cat({header(1, 1, 96), chunk("MTrk", Bytes{0x00, 0x90, 0x3C, 0x60, 0x20, 0x80, 0x3C, 0x00, 0x00, 0x90, 0x3E})});
    const auto f = parse_midi_file(cut, &err);
    REQUIRE(f.has_value());
    REQUIRE(f->tracks.size() == 1);
    CHECK(f->tracks[0].notes.size() == 1);

    // fuzz: random bytes and bit flips of a valid file never crash and never read out of bounds
    Bytes valid = cat({header(1, 1, 96), chunk("MTrk", Bytes{0x00, 0xFF, 0x03, 0x01, 'x', 0x00, 0x90, 0x3C, 0x60, 0x30, 0x80, 0x3C, 0x00, 0x00, 0xFF, 0x2F, 0x00})});
    std::mt19937 rng(1234);
    for (int i = 0; i < 3000; ++i) {
        Bytes m = valid;
        const int flips = 1 + static_cast<int>(rng() % 4);
        for (int k = 0; k < flips; ++k) {
            m[rng() % m.size()] = static_cast<std::uint8_t>(rng());
        }
        if (rng() % 3 == 0) {
            m.resize(rng() % m.size());
        }
        (void)parse_midi_file(m);
    }
    Bytes noise(512);
    for (auto& b : noise) {
        b = static_cast<std::uint8_t>(rng());
    }
    (void)parse_midi_file(noise);
}

TEST_CASE("MIDI file: a project survives an export / import round trip", "[core][m25][midi]") {
    CommandBus src{make_empty_project()};
    const std::uint32_t t1 = src.model().tracks.front().track_id;
    const std::uint32_t t2 = src.create_track(TrackCategory::Instrument, "Bass", 0x3A7BD5FF, "builtin.basic_synth");
    REQUIRE(src.set_tempo_point(8.0, 90.0, true));
    REQUIRE(src.set_tempo_point(12.0, 150.0));
    REQUIRE(src.set_signature_point(0.0, 3, 4));
    REQUIRE(src.set_signature_point(9.0, 7, 8));
    REQUIRE(src.create_midi_clip(t1, "m", 4.0, 4.0, {{0, 60, 100, 0.0, 1.0}, {0, 64, 80, 1.5, 0.5}, {0, 67, 90, 3.0, 1.0}}) != 0);
    REQUIRE(src.create_midi_clip(t2, "b", 0.0, 8.0, {{0, 36, 110, 0.25, 2.0}}) != 0);

    const MidiFile file = project_to_midi_file(src.model());
    REQUIRE(file.tracks.size() >= 2);
    const Bytes bytes = write_midi_file(file);
    std::string err;
    const auto parsed = parse_midi_file(bytes, &err);
    REQUIRE(parsed.has_value());
    CHECK(parsed->ppq == 960);

    CommandBus dst{make_empty_project()};
    const std::size_t before = dst.model().tracks.size();
    const auto ids = dst.import_midi(midi_file_to_import(*parsed), true);
    REQUIRE(ids.size() == 2);
    CHECK(dst.model().tracks.size() == before + 2);

    // tempo map: same tempo everywhere (the ramp became a fine staircase), same signatures
    const TempoMap a = src.model().transport.tempo_map();
    const TempoMap b = dst.model().transport.tempo_map();
    CHECK(b.base_bpm() == Approx(a.base_bpm()));
    for (double beat : {0.0, 4.0, 7.9, 8.5, 10.0, 11.99, 12.0, 20.0}) {
        CHECK(b.bpm_at(beat) == Approx(a.bpm_at(beat)).epsilon(0.04));
    }
    CHECK(b.seconds_at(20.0) == Approx(a.seconds_at(20.0)).epsilon(2e-3));
    CHECK(b.signature_points() == a.signature_points());
    CHECK(b.bar_at(0.0).num == 3);

    // notes: the Bass track and the lead track, same pitches / velocities / positions
    const TrackModel* lead = nullptr;
    const TrackModel* bass = nullptr;
    for (std::uint32_t id : ids) {
        const TrackModel* t = dst.model().find_track(id);
        (t->name == "Bass" ? bass : lead) = t;
    }
    REQUIRE(lead != nullptr);
    REQUIRE(bass != nullptr);
    REQUIRE(bass->clips.size() == 1);
    REQUIRE(bass->clips[0].notes.size() == 1);
    CHECK(bass->clips[0].notes[0].pitch == 36);
    CHECK(bass->clips[0].notes[0].velocity == 110);
    CHECK(bass->clips[0].notes[0].start_beat == Approx(0.25));
    CHECK(bass->clips[0].notes[0].length_beats == Approx(2.0));
    REQUIRE(lead->clips.size() == 1);
    REQUIRE(lead->clips[0].notes.size() == 3);
    CHECK(lead->clips[0].notes[1].start_beat == Approx(4.0 + 1.5)); // clip start folded into the song time
    CHECK(lead->clips[0].notes[1].length_beats == Approx(0.5));
    CHECK(lead->clips[0].length_beats >= 8.0 - 1e-9);

    // one undo step removes both tracks and restores the tempo map
    REQUIRE(dst.undo());
    CHECK(dst.model().tracks.size() == before);
    CHECK(dst.model().transport.tempo_points.empty());
}

TEST_CASE("MIDI import can keep the project's tempo map", "[core][m25][midi]") {
    CommandBus bus{make_empty_project()};
    REQUIRE(bus.set_tempo_point(0.0, 100.0));
    MidiImport imp;
    imp.tracks.push_back({"x", {{0, 60, 100, 0.0, 1.0}}, {}});
    imp.tempo.base_bpm = 170.0;
    imp.has_tempo = true;
    CHECK(bus.import_midi(imp, false).size() == 1);
    CHECK(bus.model().transport.bpm == Approx(100.0));
    CHECK(bus.import_midi(imp, true).size() == 1);
    CHECK(bus.model().transport.bpm == Approx(170.0));
    CHECK(bus.import_midi(MidiImport{}, true).empty());
}

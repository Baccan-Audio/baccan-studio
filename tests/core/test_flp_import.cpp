#include "core/flp_import.hpp"
#include "core/flp_reader.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using baccan::core::ClipKind;
using baccan::core::TrackCategory;

/// Minimal FLP writer used to build synthetic fixtures (FL event TLV format).
class FlpWriter {
public:
    void byte_ev(std::uint8_t id, std::uint8_t v) { data_.push_back(id), data_.push_back(v); }
    void word_ev(std::uint8_t id, std::uint16_t v) {
        data_.push_back(id);
        put16(data_, v);
    }
    void dword_ev(std::uint8_t id, std::uint32_t v) {
        data_.push_back(id);
        put32(data_, v);
    }
    void raw(std::initializer_list<std::uint8_t> bytes) { data_.insert(data_.end(), bytes); }
    void data_ev(std::uint8_t id, const std::vector<std::uint8_t>& payload) {
        data_.push_back(id);
        std::size_t n = payload.size();
        do {
            std::uint8_t b = n & 0x7FU;
            n >>= 7U;
            if (n != 0U) {
                b |= 0x80U;
            }
            data_.push_back(b);
        } while (n != 0U);
        data_.insert(data_.end(), payload.begin(), payload.end());
    }
    void ascii_ev(std::uint8_t id, const std::string& s) {
        std::vector<std::uint8_t> p(s.begin(), s.end());
        p.push_back(0);
        data_ev(id, p);
    }
    void text_ev(std::uint8_t id, const std::string& s) { // UTF-16LE (ASCII input)
        std::vector<std::uint8_t> p;
        for (const char c : s) {
            p.push_back(static_cast<std::uint8_t>(c));
            p.push_back(0);
        }
        p.push_back(0);
        p.push_back(0);
        data_ev(id, p);
    }

    [[nodiscard]] std::vector<std::uint8_t> file(std::uint16_t ppq = 96) const {
        std::vector<std::uint8_t> out{'F', 'L', 'h', 'd'};
        put32(out, 6);
        put16(out, 0);
        put16(out, 0);
        put16(out, ppq);
        out.insert(out.end(), {'F', 'L', 'd', 't'});
        put32(out, static_cast<std::uint32_t>(data_.size()));
        out.insert(out.end(), data_.begin(), data_.end());
        return out;
    }

    static void put16(std::vector<std::uint8_t>& v, std::uint16_t x) {
        v.push_back(x & 0xFFU);
        v.push_back(x >> 8U);
    }
    static void put32(std::vector<std::uint8_t>& v, std::uint32_t x) {
        for (int i = 0; i < 4; ++i) {
            v.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
        }
    }

private:
    std::vector<std::uint8_t> data_;
};

std::vector<std::uint8_t> note(std::uint32_t pos, std::uint16_t chan, std::uint32_t len,
                               std::uint8_t key, std::uint8_t vel) {
    std::vector<std::uint8_t> r;
    FlpWriter::put32(r, pos);
    FlpWriter::put16(r, 0x4000); // flags
    FlpWriter::put16(r, chan);
    FlpWriter::put32(r, len);
    FlpWriter::put16(r, key);
    FlpWriter::put16(r, 0); // group
    r.insert(r.end(), {120, 0, 64, 0, 64, vel, 128, 128});
    return r;
}

void playlist_item(std::vector<std::uint8_t>& out, std::size_t stride, std::uint32_t pos,
                   std::uint16_t item_index, std::uint32_t len, std::uint16_t track_rv,
                   std::uint32_t start_bits, std::uint16_t flags = 0x40) {
    std::vector<std::uint8_t> r;
    FlpWriter::put32(r, pos);
    FlpWriter::put16(r, 20480);
    FlpWriter::put16(r, item_index);
    FlpWriter::put32(r, len);
    FlpWriter::put16(r, track_rv);
    FlpWriter::put16(r, 0);
    r.insert(r.end(), {120, 0});
    FlpWriter::put16(r, flags);
    r.insert(r.end(), {64, 100, 128, 128});
    FlpWriter::put32(r, start_bits);
    FlpWriter::put32(r, 0xFFFFFFFFU);
    r.resize(stride, 0);
    out.insert(out.end(), r.begin(), r.end());
}

std::uint32_t float_bits(float f) {
    std::uint32_t u = 0;
    std::memcpy(&u, &f, 4);
    return u;
}

fs::path write_file(const fs::path& p, const std::vector<std::uint8_t>& bytes) {
    std::ofstream(p, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return p;
}

/// FL 26 style project: event-172 quirk, 88-byte playlist items, u16 routing, offset mixer ids.
std::vector<std::uint8_t> make_fl26_project() {
    FlpWriter w;
    w.ascii_ev(199, "26.1.6.5639");
    w.raw({172, 0x01, 0x01, 0x00}); // FL 26 quirk: 3-byte payload
    w.text_ev(192, "FL Studio 26");
    w.dword_ev(156, 128000);
    w.text_ev(194, "Synthetic Song");

    // Pattern 1 notes
    w.word_ev(65, 1);
    std::vector<std::uint8_t> notes;
    for (const auto& n : {note(0, 0, 96, 48, 100), note(96, 1, 0, 60, 110),
                          note(400, 0, 96, 50, 90)}) {
        notes.insert(notes.end(), n.begin(), n.end());
    }
    w.data_ev(224, notes);

    // Channel 0: VST bass on insert 1
    w.word_ev(64, 0);
    w.byte_ev(21, 2);
    w.text_ev(201, "Fruity Wrapper");
    w.text_ev(203, "Deep Bass");
    w.dword_ev(128, 0x000000FF); // BGR red
    std::vector<std::uint8_t> levels;
    FlpWriter::put32(levels, 6400);
    FlpWriter::put32(levels, 10000);
    FlpWriter::put32(levels, 0);
    w.data_ev(219, levels);
    w.word_ev(104, 1);

    // Pattern name (FL writes names after the first channel)
    w.word_ev(65, 1);
    w.text_ev(193, "Intro");

    // Channel 1: sampler kick (sample missing → GM drum pad)
    w.word_ev(64, 1);
    w.byte_ev(21, 0);
    w.text_ev(203, "Kick 01");
    w.text_ev(196, "%FLStudioData%\\Patches\\Kicks\\missing_kick.wav");
    w.word_ev(104, 2);

    // Channel 2: audio clip channel, sample next to the .flp
    w.word_ev(64, 2);
    w.byte_ev(21, 4);
    w.text_ev(203, "Loop");
    w.text_ev(196, "C:\\Users\\x\\Samples\\loop.wav");

    // Mixer: master (limiter), insert 1 "Bass" (reverb), insert 2
    w.data_ev(236, {0, 0, 0, 0});
    w.text_ev(201, "Fruity Limiter");
    w.word_ev(98, 9);
    w.dword_ev(147, 0xFFFFFFFFU);
    w.text_ev(204, "Bass");
    w.data_ev(236, {0, 0, 0, 0});
    w.text_ev(201, "Fruity Reeverb 2");
    w.word_ev(98, 0);
    w.dword_ev(147, 0xFFFFFFFFU);
    w.data_ev(236, {0, 0, 0, 0});
    w.dword_ev(147, 0xFFFFFFFFU);

    std::vector<std::uint8_t> params;
    const auto rec = [&params](std::uint8_t pid, int insert, std::int32_t value) {
        FlpWriter::put32(params, 0);
        params.push_back(pid);
        params.push_back(31);
        FlpWriter::put16(params, static_cast<std::uint16_t>(0x7000 + (insert << 6)));
        FlpWriter::put32(params, static_cast<std::uint32_t>(value));
    };
    rec(0xC0, 0, 12800);
    rec(0xC0, 1, 6400);
    rec(0xC1, 1, 3200);
    rec(0xC0, 2, 12800);
    w.data_ev(225, params);

    w.word_ev(99, 0); // arrangement
    w.dword_ev(148, 384U);         // time marker at beat 4
    w.text_ev(205, "Chorus");
    w.dword_ev(148, 0x08000000U);  // time-signature marker (not imported)
    std::vector<std::uint8_t> pl;
    playlist_item(pl, 88, 0, 20481, 384, 499, 0xFFFFFFFFU);               // pattern 1, full
    playlist_item(pl, 88, 384, 20481, 192, 499, 96U);                     // pattern 1, offset 1 beat
    playlist_item(pl, 88, 768, 2, 384, 498, float_bits(500.0F));          // audio, 500 ms in
    playlist_item(pl, 88, 1152, 20481, 384, 499, 0xFFFFFFFFU, 0x2040);    // muted
    w.data_ev(233, pl);
    return w.file();
}

} // namespace

TEST_CASE("FLP reader parses an FL 26 project (event-172 quirk, 88-byte playlist, mixer)",
          "[flp]") {
    const auto bytes = make_fl26_project();
    std::string err;
    const auto proj = baccan::core::flp::parse_flp(bytes, &err);
    REQUIRE(proj.has_value());
    CHECK(proj->fl_major == 26);
    CHECK(proj->tempo == Catch::Approx(128.0));
    CHECK(proj->title == "Synthetic Song");
    REQUIRE(proj->channels.size() == 3U);
    CHECK(proj->channels[0].name == "Deep Bass");
    CHECK(proj->channels[0].plugin_internal == "Fruity Wrapper");
    CHECK(proj->channels[0].mixer_insert == 1);
    CHECK(proj->channels[1].type == baccan::core::flp::ChannelType::Sampler);
    CHECK(proj->channels[2].type == baccan::core::flp::ChannelType::AudioClip);
    REQUIRE(proj->patterns.size() == 1U);
    CHECK(proj->patterns[0].name == "Intro");
    CHECK(proj->patterns[0].notes.size() == 3U);
    REQUIRE(proj->playlist.size() == 4U);
    CHECK(proj->playlist[1].start_offset == Catch::Approx(96.0));
    CHECK(proj->playlist[2].start_offset == Catch::Approx(500.0));
    CHECK_FALSE(proj->playlist[2].is_pattern);
    CHECK(proj->playlist[3].muted);
    const auto* bass_ins = proj->find_insert(1);
    REQUIRE(bass_ins != nullptr);
    CHECK(bass_ins->name == "Bass");
    CHECK(bass_ins->volume == 6400);
    CHECK(bass_ins->pan == 3200);
    REQUIRE(bass_ins->slots.size() == 1U);
    CHECK(bass_ins->slots[0].plugin_internal == "Fruity Reeverb 2");
    REQUIRE(proj->find_insert(0) != nullptr);
    CHECK(proj->find_insert(0)->slots.size() == 1U);
}

TEST_CASE("FLP import converts channels, patterns, playlist, mixer and audio clips",
          "[flp]") {
    const fs::path dir = fs::temp_directory_path() / "baccan_flp_import_test";
    fs::remove_all(dir);
    fs::create_directories(dir / "Samples");
    // 1 s of audio at 48 kHz → 128/60 beats at 128 BPM
    std::vector<float> l(48000, 0.1F);
    std::vector<float> r(48000, 0.1F);
    REQUIRE(baccan::core::write_wav_file(dir / "Samples" / "loop.wav", l.data(), r.data(),
                                         l.size(), 48000));
    const fs::path flp = write_file(dir / "song.flp", make_fl26_project());

    baccan::core::FlpImportReport rep;
    std::string err;
    const auto proj = baccan::core::import_flp_file(flp, {}, &rep, &err);
    REQUIRE(proj.has_value());
    CHECK(proj->title == "Synthetic Song");
    CHECK(proj->transport.bpm == Catch::Approx(128.0));
    REQUIRE(proj->tracks.size() == 3U);

    const auto& bass = proj->tracks[0];
    CHECK(bass.name == "Deep Bass");
    CHECK(bass.kind == TrackCategory::Instrument);
    REQUIRE(bass.instrument.has_value());
    CHECK(bass.instrument->plugin_id == "baccan.synth");
    CHECK(bass.instrument->params.size() == 27U); // "Reese Sub Bass" preset values
    CHECK(bass.color_rgba == 0xFF0000FFU);
    CHECK(bass.strip.gain_db == Catch::Approx(-12.04).margin(0.05)); // insert fader 50 %
    CHECK(bass.strip.pan == Catch::Approx(0.5));
    REQUIRE(bass.inserts[0].has_value());
    CHECK(bass.inserts[0]->plugin_id == "baccan.reverb");
    REQUIRE(bass.clips.size() == 1U); // item B (offset) contains no bass note
    CHECK(bass.clips[0].name == "Intro");
    REQUIRE(bass.clips[0].notes.size() == 1U); // note at tick 400 lies outside the 4-beat item
    CHECK(bass.clips[0].notes[0].pitch == 48);
    CHECK(bass.clips[0].notes[0].length_beats == Catch::Approx(1.0));

    const auto& kick = proj->tracks[1];
    REQUIRE(kick.instrument.has_value());
    CHECK(kick.instrument->plugin_id == "baccan.drums");
    REQUIRE(kick.clips.size() == 2U);
    CHECK(kick.clips[0].notes[0].pitch == 36); // remapped to the GM kick pad
    CHECK(kick.clips[1].start_beat == Catch::Approx(4.0));
    CHECK(kick.clips[1].notes[0].start_beat == Catch::Approx(0.0)); // offset by 1 beat

    const auto& loop = proj->tracks[2];
    CHECK(loop.kind == TrackCategory::Audio);
    REQUIRE(loop.clips.size() == 1U);
    CHECK(loop.clips[0].kind == ClipKind::Audio);
    CHECK(loop.clips[0].audio_buffer != nullptr);
    CHECK(loop.clips[0].start_beat == Catch::Approx(8.0));
    CHECK(loop.clips[0].source_offset_beats == Catch::Approx(0.5 * 128.0 / 60.0));

    REQUIRE(proj->master.inserts[0].has_value());
    CHECK(proj->master.inserts[0]->plugin_id == "baccan.limiter"); // "Fruity Limiter"

    REQUIRE(proj->markers.size() == 1U); // M14: playlist markers
    CHECK(proj->markers[0].name == "Chorus");
    CHECK(proj->markers[0].beat == Catch::Approx(4.0));

    CHECK(rep.midi_clips == 3U);
    CHECK(rep.audio_clips == 1U);
    // The kick WAV is reported as missing (adding its folder would import the real sound);
    // meanwhile the channel falls back to the GM drum pad.
    REQUIRE(rep.missing_samples.size() == 1U);
    CHECK(rep.missing_samples[0].find("missing_kick.wav") != std::string::npos);
    CHECK_FALSE(rep.warnings.empty());       // muted item reported
    CHECK_FALSE(baccan::core::format_flp_import_report(rep).empty());
    fs::remove_all(dir);
}

TEST_CASE("FLP reader handles FL 12 projects (32-byte playlist, byte routing)", "[flp]") {
    FlpWriter w;
    w.ascii_ev(199, "12.3.0.72");
    w.dword_ev(156, 140000);
    w.word_ev(65, 3);
    const auto n = note(0, 0, 48, 72, 100);
    w.data_ev(224, n);
    w.word_ev(64, 0);
    w.byte_ev(21, 2);
    w.text_ev(201, "3x Osc");
    w.text_ev(203, "Chip Lead 8bit");
    w.byte_ev(22, 5);
    std::vector<std::uint8_t> pl;
    playlist_item(pl, 32, 0, 20483, 384, 198, 0xFFFFFFFFU);
    w.data_ev(233, pl);
    const auto proj = baccan::core::flp::parse_flp(w.file());
    REQUIRE(proj.has_value());
    CHECK(proj->tempo == Catch::Approx(140.0));
    CHECK(proj->channels[0].mixer_insert == 5);
    REQUIRE(proj->playlist.size() == 1U);
    CHECK(proj->playlist[0].track == 0);

    const auto model = baccan::core::convert_flp_project(*proj, "x.flp", {}, nullptr);
    REQUIRE(model.tracks.size() == 1U);
    REQUIRE(model.tracks[0].instrument.has_value());
    // "8bit" → square-wave synth patch
    const auto& params = model.tracks[0].instrument->params;
    REQUIRE(!params.empty());
    CHECK(params[0].second == Catch::Approx(2.0F / 3.0F));
}

TEST_CASE("FLP reader rejects malformed input", "[flp]") {
    std::string err;
    CHECK_FALSE(baccan::core::flp::parse_flp(std::vector<std::uint8_t>{1, 2, 3}, &err));
    CHECK_FALSE(err.empty());
    FlpWriter w;
    w.ascii_ev(199, "20.8.0.2115");
    auto bytes = w.file();
    bytes.push_back(233); // DATA event with a truncated length / payload
    bytes.push_back(0x10);
    // Fix up the FLdt length so the truncated event is inside the chunk
    const std::uint32_t len = static_cast<std::uint32_t>(bytes.size() - 22U);
    for (int i = 0; i < 4; ++i) {
        bytes[18 + i] = static_cast<std::uint8_t>(len >> (8 * i));
    }
    CHECK_FALSE(baccan::core::flp::parse_flp(bytes, &err));
}

TEST_CASE("FLP corpus: every project in $BACCAN_FLP_CORPUS parses and converts", "[flp]") {
    const char* dir = std::getenv("BACCAN_FLP_CORPUS");
    if (dir == nullptr) {
        SUCCEED("BACCAN_FLP_CORPUS not set");
        return;
    }
    std::size_t count = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (e.path().extension() != ".flp") {
            continue;
        }
        std::string err;
        baccan::core::FlpImportReport rep;
        const auto proj = baccan::core::import_flp_file(e.path(), {}, &rep, &err);
        INFO(e.path().string() << ": " << err);
        CHECK(proj.has_value());
        ++count;
    }
    CHECK(count > 0U);
}

TEST_CASE("FLP import turns single-key Sampler channels with a found WAV into audio clips",
          "[flp]") {
    const fs::path dir = fs::temp_directory_path() / "baccan_flp_sampler_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    std::vector<float> l(24000, 0.2F); // 0.5 s at 48 kHz = 1 beat at 120 BPM
    std::vector<float> r(24000, 0.2F);
    REQUIRE(baccan::core::write_wav_file(dir / "vox_shot.wav", l.data(), r.data(), l.size(),
                                         48000));
    baccan::core::flp::Project p;
    p.fl_version = "21.0.0";
    p.fl_major = 21;
    p.tempo = 120.0;
    baccan::core::flp::Channel ch;
    ch.iid = 0;
    ch.type = baccan::core::flp::ChannelType::Sampler;
    ch.name = "Vox";
    ch.sample_path = "D:\\Stuff\\vox_shot.wav";
    p.channels.push_back(ch);
    baccan::core::flp::Pattern pat;
    pat.id = 1;
    pat.notes.push_back({0, 0, 24, 60, 100, 64});
    pat.notes.push_back({0, 192, 24, 60, 100, 64});
    p.patterns.push_back(pat);
    baccan::core::flp::PlaylistItem it;
    it.position = 96 * 4;
    it.length = 96 * 4;
    it.ref = 1;
    p.playlist.push_back(it);

    baccan::core::FlpImportReport rep;
    const auto model = baccan::core::convert_flp_project(p, dir / "x.flp", {}, &rep);
    REQUIRE(model.tracks.size() == 1U);
    CHECK(model.tracks[0].kind == TrackCategory::Audio);
    REQUIRE(model.tracks[0].clips.size() == 2U);
    CHECK(model.tracks[0].clips[0].start_beat == Catch::Approx(4.0));
    CHECK(model.tracks[0].clips[1].start_beat == Catch::Approx(6.0));
    CHECK(model.tracks[0].clips[0].length_beats == Catch::Approx(1.0));
    CHECK(rep.audio_clips == 2U);
    fs::remove_all(dir);
}

TEST_CASE("M16: FL automation clips become Automation Lanes (channel volume, insert pan)",
          "[flp][m16]") {
    namespace flp = baccan::core::flp;
    flp::Project p;
    p.fl_version = "21.0.0";
    p.fl_major = 21;
    p.tempo = 120.0;
    flp::Channel synth;
    synth.iid = 0;
    synth.type = flp::ChannelType::Generator;
    synth.name = "Lead";
    synth.plugin_internal = "3x Osc";
    synth.mixer_insert = 2;
    p.channels.push_back(synth);
    flp::Channel vol;
    vol.iid = 1;
    vol.type = flp::ChannelType::Automation;
    vol.name = "Lead - Channel volume";
    vol.automation_points = {{0.0, 0.0}, {4.0, 0.78125}}; // silence → 0 dB over 4 beats
    p.channels.push_back(vol);
    flp::Channel pan = vol;
    pan.iid = 2;
    pan.name = "Insert 2 - Pan";
    pan.automation_points = {{0.0, 0.0}, {2.0, 1.0}};       // hard left → hard right
    p.channels.push_back(pan);
    flp::Channel master = vol;
    master.iid = 3;
    master.name = "Master - Volume";
    p.channels.push_back(master);
    flp::Insert ins2;
    ins2.index = 2;
    p.inserts.push_back(ins2);

    p.remotes.push_back({1, 0x0000, 0x0000});  // channel 0 volume
    p.remotes.push_back({2, 0x1FC1, 0x2080});  // insert 2 pan  ((2 << 6) | 0x2000)
    p.remotes.push_back({3, 0x1FC0, 0x2000});  // master volume (unsupported)

    flp::Pattern pat;
    pat.id = 1;
    pat.notes.push_back({0, 0, 96, 60, 100, 64});
    p.patterns.push_back(pat);
    flp::PlaylistItem notes;
    notes.length = 96 * 8;
    notes.ref = 1;
    p.playlist.push_back(notes);
    for (const int iid : {1, 2, 3}) {
        flp::PlaylistItem a;
        a.is_pattern = false;
        a.ref = iid;
        a.position = 96 * 4;      // automation clip starts at beat 4
        a.length = 96 * 8;
        p.playlist.push_back(a);
    }

    baccan::core::FlpImportReport rep;
    const auto model = baccan::core::convert_flp_project(p, "x.flp", {}, &rep);
    REQUIRE(model.tracks.size() == 1U);
    const auto& lanes = model.tracks[0].automation_lanes;
    REQUIRE(lanes.size() == 2U);
    const auto* gain = &lanes[0];
    const auto* panl = &lanes[1];
    if (gain->target_kind != baccan::core::AutomationTargetKind::StripGain) {
        std::swap(gain, panl);
    }
    REQUIRE(gain->target_kind == baccan::core::AutomationTargetKind::StripGain);
    REQUIRE(gain->points.size() >= 2U);
    CHECK(gain->points.front().beat == Catch::Approx(4.0));
    CHECK(gain->points.front().value == Catch::Approx(0.0F)); // -60 dB
    CHECK(gain->points[1].beat == Catch::Approx(8.0));
    CHECK(gain->points[1].value ==
          Catch::Approx(baccan::core::gain_db_to_automation_norm(0.0F)).margin(1e-3));
    REQUIRE(panl->target_kind == baccan::core::AutomationTargetKind::StripPan);
    CHECK(panl->points.front().value == Catch::Approx(0.0F));  // hard left
    CHECK(panl->points[1].value == Catch::Approx(1.0F));       // hard right at beat 6

    bool master_warned = false;
    for (const auto& w : rep.warnings) {
        master_warned |= w.find("master automation") != std::string::npos;
    }
    CHECK(master_warned);
}

TEST_CASE("M16: FL audio clips stretched to the project tempo get a playback rate",
          "[flp][m16]") {
    namespace flp = baccan::core::flp;
    const fs::path dir = fs::temp_directory_path() / "baccan_flp_rate_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    // 85 BPM one-bar loop: 4 beats = 2.8235 s
    std::vector<float> l(static_cast<std::size_t>(48000 * 4 * 60 / 85), 0.1F);
    REQUIRE(baccan::core::write_wav_file(dir / "hats_85.wav", l.data(), l.data(), l.size(), 48000));
    flp::Project p;
    p.fl_version = "26.1.6";
    p.fl_major = 26;
    p.tempo = 144.0;
    flp::Channel ch;
    ch.iid = 0;
    ch.type = flp::ChannelType::AudioClip;
    ch.name = "Hats";
    ch.sample_path = "C:\\x\\hats_85.wav";
    ch.stretch_mode = 5;
    p.channels.push_back(ch);
    flp::PlaylistItem whole; // no window: rate learned from the other item
    whole.is_pattern = false;
    whole.ref = 0;
    whole.length = 96 * 4;
    p.playlist.push_back(whole);
    flp::PlaylistItem windowed = whole;
    windowed.position = 96 * 4;
    windowed.start_offset = 0.0;
    windowed.end_offset = 2823.53;
    p.playlist.push_back(windowed);

    baccan::core::FlpImportReport rep;
    const auto model = baccan::core::convert_flp_project(p, dir / "x.flp", {}, &rep);
    REQUIRE(model.tracks.size() == 1U);
    REQUIRE(model.tracks[0].clips.size() == 2U);
    for (const auto& c : model.tracks[0].clips) {
        CHECK(c.playback_rate == Catch::Approx(144.0 / 85.0).margin(0.002));
        CHECK(c.preserve_pitch);
        CHECK(c.length_beats == Catch::Approx(4.0));
    }
    fs::remove_all(dir);
}

TEST_CASE("M16: playlist track names replace generic channel names; disabled tracks skipped",
          "[flp][m16]") {
    namespace flp = baccan::core::flp;
    flp::Project p;
    p.fl_version = "20.8.0";
    p.fl_major = 20;
    flp::Channel ch;
    ch.iid = 0;
    ch.type = flp::ChannelType::Generator;
    ch.name = "Pattern 3"; // generic
    ch.plugin_internal = "3x Osc";
    p.channels.push_back(ch);
    flp::Pattern pat;
    pat.id = 1;
    pat.notes.push_back({0, 0, 96, 60, 100, 64});
    p.patterns.push_back(pat);
    p.playlist_tracks = {{"Lead Guitar", true}, {"Muted stuff", false}};
    flp::PlaylistItem a;
    a.ref = 1;
    a.length = 384;
    a.track = 0;
    p.playlist.push_back(a);
    flp::PlaylistItem b = a;
    b.position = 384;
    b.track = 1; // disabled playlist track
    p.playlist.push_back(b);

    baccan::core::FlpImportReport rep;
    const auto model = baccan::core::convert_flp_project(p, "x.flp", {}, &rep);
    REQUIRE(model.tracks.size() == 1U);
    CHECK(model.tracks[0].name == "Lead Guitar");
    CHECK(model.tracks[0].clips.size() == 1U); // item on the disabled track is skipped
}

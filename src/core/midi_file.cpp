#include "core/utf8.hpp"
#include "core/midi_file.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace baccan::core {

namespace {

constexpr std::uint16_t kWritePpq = 960;

struct Reader {
    std::span<const std::uint8_t> d;
    std::size_t pos = 0;
    bool ok = true;

    [[nodiscard]] bool has(std::size_t n) const noexcept { return pos + n <= d.size(); }
    std::uint8_t u8() {
        if (!has(1)) {
            ok = false;
            return 0;
        }
        return d[pos++];
    }
    std::uint32_t be(std::size_t n) {
        std::uint32_t v = 0;
        for (std::size_t i = 0; i < n; ++i) {
            v = (v << 8U) | u8();
        }
        return v;
    }
    std::uint32_t vlq() {
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const std::uint8_t b = u8();
            v = (v << 7U) | (b & 0x7FU);
            if ((b & 0x80U) == 0U) {
                return v;
            }
        }
        ok = false; // longer than 4 bytes
        return v;
    }
    void skip(std::size_t n) {
        if (!has(n)) {
            ok = false;
            pos = d.size();
            return;
        }
        pos += n;
    }
};

struct Open {
    std::uint64_t start = 0;
    std::uint8_t velocity = 0;
};

} // namespace

std::optional<MidiFile> parse_midi_file(std::span<const std::uint8_t> data, std::string* error) {
    const auto fail = [&](const char* why) -> std::optional<MidiFile> {
        if (error != nullptr) {
            *error = why;
        }
        return std::nullopt;
    };
    Reader r{data};
    if (!r.has(14) || data[0] != 'M' || data[1] != 'T' || data[2] != 'h' || data[3] != 'd') {
        return fail("Not a MIDI file");
    }
    r.pos = 4;
    const std::uint32_t header_len = r.be(4);
    const std::uint32_t format = r.be(2);
    const std::uint32_t track_count = r.be(2);
    const std::uint32_t division = r.be(2);
    if (!r.ok || header_len < 6) {
        return fail("Damaged MIDI header");
    }
    r.pos = 8 + header_len;
    if ((division & 0x8000U) != 0U) {
        return fail("SMPTE time division is not supported");
    }
    if (division == 0U) {
        return fail("Invalid time division");
    }
    if (format > 2) {
        return fail("Unknown MIDI file format");
    }

    MidiFile file;
    file.ppq = static_cast<std::uint16_t>(division);
    std::size_t parsed_tracks = 0;
    while (r.has(8) && parsed_tracks < track_count + 64U) {
        const std::size_t chunk_start = r.pos;
        const std::uint32_t id = r.be(4);
        const std::uint32_t len = r.be(4);
        const std::size_t body = r.pos;
        const std::size_t end = std::min<std::size_t>(data.size(), body + static_cast<std::size_t>(len));
        if (id != 0x4D54726BU) { // not "MTrk": skip unknown chunks
            r.pos = end;
            (void)chunk_start;
            continue;
        }
        ++parsed_tracks;

        MidiFileTrack track;
        std::map<std::pair<int, int>, std::vector<Open>> open; // (channel, pitch) -> stack of note-ons
        std::map<int, MidiFileTrack> by_channel;              // format 0: one track per channel
        std::uint64_t tick = 0;
        std::uint8_t running = 0;
        r.pos = body;
        const auto finish_note = [&](int channel, int pitch, std::uint64_t at) {
            auto it = open.find({channel, pitch});
            if (it == open.end() || it->second.empty()) {
                return;
            }
            const Open o = it->second.front(); // FIFO: the oldest sounding note ends first
            it->second.erase(it->second.begin());
            MidiFileNote n;
            n.start_tick = o.start;
            n.length_tick = at > o.start ? at - o.start : 1;
            n.pitch = static_cast<std::uint8_t>(pitch);
            n.velocity = o.velocity;
            n.channel = static_cast<std::uint8_t>(channel);
            track.notes.push_back(n);
        };
        while (r.pos < end && r.ok) {
            Reader local{data.subspan(0, end), r.pos};
            const std::uint32_t delta = local.vlq();
            tick += delta;
            std::uint8_t status = local.u8();
            if (!local.ok) {
                break;
            }
            if (status < 0x80U) { // running status: this byte is data
                if (running == 0U) {
                    return fail("Damaged MIDI track (data without status)");
                }
                --local.pos;
                status = running;
            } else if (status < 0xF0U) {
                running = status;
            }
            if (status == 0xFFU) {
                const std::uint8_t type = local.u8();
                const std::uint32_t mlen = local.vlq();
                const std::size_t mstart = local.pos;
                if (!local.has(mlen)) {
                    r.pos = end;
                    break;
                }
                if (type == 0x03 && track.name.empty()) {
                    track.name = text_to_utf8(
                        {reinterpret_cast<const char*>(data.data() + mstart), mlen});
                } else if (type == 0x51 && mlen == 3) {
                    file.tempos.push_back({tick, (static_cast<std::uint32_t>(data[mstart]) << 16U) |
                                                     (static_cast<std::uint32_t>(data[mstart + 1]) << 8U) |
                                                     data[mstart + 2]});
                } else if (type == 0x58 && mlen >= 2) {
                    const auto exp = static_cast<unsigned>(std::min<std::uint8_t>(data[mstart + 1], 7));
                    file.signatures.push_back({tick, data[mstart], static_cast<std::uint8_t>(1U << exp)});
                } else if (type == 0x2F) {
                    local.skip(mlen);
                    r.pos = local.pos;
                    break;
                }
                local.skip(mlen);
            } else if (status == 0xF0U || status == 0xF7U) {
                local.skip(local.vlq());
            } else {
                const std::uint8_t kind = status & 0xF0U;
                const int channel = status & 0x0FU;
                const std::uint8_t a = local.u8();
                const std::uint8_t b = (kind == 0xC0U || kind == 0xD0U) ? 0 : local.u8();
                if (!local.ok) {
                    break;
                }
                if (kind == 0x90U && b > 0U) {
                    open[{channel, a}].push_back({tick, b});
                } else if (kind == 0x80U || kind == 0x90U) {
                    finish_note(channel, a, tick);
                } else if (kind == 0xC0U && track.program < 0) {
                    track.program = a;
                } else if (kind == 0xB0U && a < 120U) {
                    track.controllers.push_back({tick, ControllerKind::CC, a, static_cast<std::uint8_t>(channel),
                                                 static_cast<float>(b) / 127.0F});
                } else if (kind == 0xD0U) {
                    track.controllers.push_back({tick, ControllerKind::ChannelPressure, 0, static_cast<std::uint8_t>(channel),
                                                 static_cast<float>(a) / 127.0F});
                } else if (kind == 0xE0U) {
                    track.controllers.push_back({tick, ControllerKind::PitchBend, 0, static_cast<std::uint8_t>(channel),
                                                 static_cast<float>((static_cast<unsigned>(b) << 7U) | a) / 16383.0F});
                }
            }
            r.pos = local.pos;
            if (!local.ok) {
                break;
            }
        }
        // notes still sounding at the end of the track end with it
        for (auto& [key, stack] : open) {
            for (const Open& o : stack) {
                MidiFileNote n;
                n.start_tick = o.start;
                n.length_tick = std::max<std::uint64_t>(1, tick > o.start ? tick - o.start : 1);
                n.pitch = static_cast<std::uint8_t>(key.second);
                n.velocity = o.velocity;
                n.channel = static_cast<std::uint8_t>(key.first);
                track.notes.push_back(n);
            }
        }
        r.pos = end;
        r.ok = true;
        if (track.notes.empty()) {
            continue; // conductor / empty tracks carry no notes
        }
        std::ranges::stable_sort(track.notes, [](const MidiFileNote& x, const MidiFileNote& y) {
            return x.start_tick != y.start_tick ? x.start_tick < y.start_tick : x.pitch < y.pitch;
        });
        if (format == 0) {
            for (const MidiFileNote& n : track.notes) {
                MidiFileTrack& t = by_channel[n.channel];
                if (t.name.empty()) {
                    t.name = "Channel " + std::to_string(n.channel + 1);
                    t.program = track.program;
                }
                t.notes.push_back(n);
            }
            for (const MidiFileController& c : track.controllers) {
                if (auto it = by_channel.find(c.channel); it != by_channel.end()) {
                    it->second.controllers.push_back(c);
                }
            }
            for (auto& [ch, t] : by_channel) {
                file.tracks.push_back(std::move(t));
            }
        } else {
            file.tracks.push_back(std::move(track));
        }
    }
    if (parsed_tracks == 0) {
        return fail("The MIDI file has no tracks");
    }
    std::ranges::stable_sort(file.tempos, {}, &MidiFileTempo::tick);
    std::ranges::stable_sort(file.signatures, {}, &MidiFileSignature::tick);
    return file;
}

// ---- writing -----------------------------------------------------------------------------------

namespace {

void put_be(std::vector<std::uint8_t>& out, std::uint32_t v, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) {
        out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFU));
    }
}

void put_vlq(std::vector<std::uint8_t>& out, std::uint64_t v) {
    std::uint8_t tmp[10];
    int n = 0;
    tmp[n++] = static_cast<std::uint8_t>(v & 0x7FU);
    while ((v >>= 7U) != 0U) {
        tmp[n++] = static_cast<std::uint8_t>((v & 0x7FU) | 0x80U);
    }
    while (n > 0) {
        out.push_back(tmp[--n]);
    }
}

struct Ev {
    std::uint64_t tick = 0;
    int order = 0; ///< same tick: note-offs before note-ons
    std::vector<std::uint8_t> bytes;
};

void finish_track(std::vector<std::uint8_t>& out, std::vector<Ev>& events) {
    std::ranges::stable_sort(events, [](const Ev& a, const Ev& b) {
        return a.tick != b.tick ? a.tick < b.tick : a.order < b.order;
    });
    std::vector<std::uint8_t> body;
    std::uint64_t last = 0;
    for (const Ev& e : events) {
        put_vlq(body, e.tick - last);
        last = e.tick;
        body.insert(body.end(), e.bytes.begin(), e.bytes.end());
    }
    put_vlq(body, 0);
    body.insert(body.end(), {0xFF, 0x2F, 0x00});
    out.insert(out.end(), {'M', 'T', 'r', 'k'});
    put_be(out, static_cast<std::uint32_t>(body.size()), 4);
    out.insert(out.end(), body.begin(), body.end());
}

} // namespace

std::vector<std::uint8_t> write_midi_file(const MidiFile& file) {
    std::vector<std::uint8_t> out{'M', 'T', 'h', 'd'};
    put_be(out, 6, 4);
    put_be(out, 1, 2);
    put_be(out, static_cast<std::uint32_t>(file.tracks.size() + 1), 2);
    put_be(out, file.ppq, 2);

    std::vector<Ev> conductor;
    for (const MidiFileTempo& t : file.tempos) {
        Ev e{t.tick, 0, {0xFF, 0x51, 0x03, static_cast<std::uint8_t>((t.microseconds_per_quarter >> 16U) & 0xFFU),
                         static_cast<std::uint8_t>((t.microseconds_per_quarter >> 8U) & 0xFFU),
                         static_cast<std::uint8_t>(t.microseconds_per_quarter & 0xFFU)}};
        conductor.push_back(std::move(e));
    }
    for (const MidiFileSignature& s : file.signatures) {
        std::uint8_t dd = 0;
        while ((1U << dd) < s.denominator && dd < 7) {
            ++dd;
        }
        conductor.push_back({s.tick, 0, {0xFF, 0x58, 0x04, s.numerator, dd, 24, 8}});
    }
    finish_track(out, conductor);

    for (const MidiFileTrack& t : file.tracks) {
        std::vector<Ev> ev;
        if (!t.name.empty()) {
            Ev name{0, -2, {0xFF, 0x03, static_cast<std::uint8_t>(std::min<std::size_t>(t.name.size(), 127))}};
            name.bytes.insert(name.bytes.end(), t.name.begin(), t.name.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(t.name.size(), 127)));
            ev.push_back(std::move(name));
        }
        if (t.program >= 0) {
            ev.push_back({0, -1, {static_cast<std::uint8_t>(0xC0U | (t.notes.empty() ? 0U : t.notes.front().channel)),
                                  static_cast<std::uint8_t>(t.program & 0x7F)}});
        }
        for (const MidiFileController& c : t.controllers) {
            const auto ch = static_cast<std::uint8_t>(c.channel & 0x0FU);
            if (c.kind == ControllerKind::PitchBend) {
                const auto v = static_cast<unsigned>(std::lround(std::clamp(c.value, 0.0F, 1.0F) * 16383.0F));
                ev.push_back({c.tick, 0, {static_cast<std::uint8_t>(0xE0U | ch), static_cast<std::uint8_t>(v & 0x7FU),
                                          static_cast<std::uint8_t>((v >> 7U) & 0x7FU)}});
            } else if (c.kind == ControllerKind::ChannelPressure) {
                ev.push_back({c.tick, 0, {static_cast<std::uint8_t>(0xD0U | ch),
                                          static_cast<std::uint8_t>(std::lround(std::clamp(c.value, 0.0F, 1.0F) * 127.0F))}});
            } else {
                ev.push_back({c.tick, 0, {static_cast<std::uint8_t>(0xB0U | ch), static_cast<std::uint8_t>(c.number & 0x7FU),
                                          static_cast<std::uint8_t>(std::lround(std::clamp(c.value, 0.0F, 1.0F) * 127.0F))}});
            }
        }
        for (const MidiFileNote& n : t.notes) {
            const auto ch = static_cast<std::uint8_t>(n.channel & 0x0FU);
            ev.push_back({n.start_tick, 1, {static_cast<std::uint8_t>(0x90U | ch), n.pitch, std::max<std::uint8_t>(1, n.velocity)}});
            ev.push_back({n.start_tick + std::max<std::uint64_t>(1, n.length_tick), 0,
                          {static_cast<std::uint8_t>(0x80U | ch), n.pitch, 0}});
        }
        finish_track(out, ev);
    }
    return out;
}

// ---- conversion --------------------------------------------------------------------------------

MidiImport midi_file_to_import(const MidiFile& file) {
    MidiImport imp;
    const double ppq = static_cast<double>(std::max<std::uint16_t>(1, file.ppq));
    for (const MidiFileTrack& t : file.tracks) {
        MidiImportTrack it;
        it.name = t.name;
        for (const MidiFileNote& n : t.notes) {
            MidiNote m;
            m.pitch = n.pitch;
            m.velocity = std::clamp<std::uint8_t>(n.velocity, 1, 127);
            m.start_beat = static_cast<double>(n.start_tick) / ppq;
            m.length_beats = std::max(1.0 / 960.0, static_cast<double>(n.length_tick) / ppq);
            it.notes.push_back(m);
        }
        // controller curves, thinned (a mod-wheel sweep is thousands of events)
        std::map<std::pair<int, int>, std::vector<const MidiFileController*>> groups;
        for (const MidiFileController& c : t.controllers) {
            groups[{static_cast<int>(c.kind), c.number}].push_back(&c);
        }
        for (const auto& [key, list] : groups) {
            ControllerLane lane;
            lane.kind = static_cast<ControllerKind>(key.first);
            lane.number = static_cast<std::uint8_t>(key.second);
            const bool bend = lane.kind == ControllerKind::PitchBend;
            const float min_step = bend ? 1.0F / 256.0F : 1.0F / 127.0F;
            for (std::size_t i = 0; i < list.size(); ++i) {
                const double beat = static_cast<double>(list[i]->tick) / ppq;
                const bool last = i + 1 == list.size();
                if (lane.points.empty() || last ||
                    (beat - lane.points.back().beat >= 1.0 / 32.0 &&
                     std::fabs(list[i]->value - lane.points.back().value) >= min_step)) {
                    if (!lane.points.empty() && std::fabs(beat - lane.points.back().beat) < 1e-9) {
                        lane.points.back().value = list[i]->value;
                    } else {
                        lane.points.push_back({0, beat, list[i]->value});
                    }
                }
            }
            it.controllers.push_back(std::move(lane));
        }
        imp.tracks.push_back(std::move(it));
    }
    if (!file.tempos.empty() || !file.signatures.empty()) {
        imp.has_tempo = true;
    }
    for (const MidiFileTempo& t : file.tempos) {
        const double bpm = 60'000'000.0 / static_cast<double>(std::max<std::uint32_t>(1, t.microseconds_per_quarter));
        const double beat = static_cast<double>(t.tick) / ppq;
        if (beat < 1e-9) {
            imp.tempo.base_bpm = bpm;
        } else if (imp.tempo.points.empty() ? std::fabs(bpm - imp.tempo.base_bpm) > 1e-6
                                            : std::fabs(bpm - imp.tempo.points.back().bpm) > 1e-6) {
            imp.tempo.points.push_back({beat, bpm, false});
        }
    }
    bool first_sig = true;
    for (const MidiFileSignature& s : file.signatures) {
        const double beat = static_cast<double>(s.tick) / ppq;
        if (beat < 1e-9 && first_sig) {
            imp.tempo.num = s.numerator;
            imp.tempo.den = s.denominator;
        } else {
            imp.tempo.signatures.push_back({beat, s.numerator, s.denominator});
        }
        first_sig = false;
    }
    return imp;
}

MidiFile project_to_midi_file(const ProjectModel& project) {
    MidiFile file;
    file.ppq = kWritePpq;
    const double ppq = static_cast<double>(kWritePpq);
    const auto tick_of = [&](double beat) {
        return static_cast<std::uint64_t>(std::llround(std::max(0.0, beat) * ppq));
    };
    const auto us_of = [](double bpm) {
        return static_cast<std::uint32_t>(std::llround(60'000'000.0 / std::max(1.0, bpm)));
    };

    const TempoMap map = project.transport.tempo_map();
    file.tempos.push_back({0, us_of(map.base_bpm())});
    const auto& pts = map.tempo_points();
    for (std::size_t i = 0; i < pts.size(); ++i) {
        file.tempos.push_back({tick_of(pts[i].beat), us_of(pts[i].bpm)});
        if (pts[i].ramp && i + 1 < pts.size()) {
            // SMF has no ramps: a staircase every 1/8 beat, ending at the next point
            for (double b = pts[i].beat + 0.125; b < pts[i + 1].beat - 1e-9; b += 0.125) {
                file.tempos.push_back({tick_of(b), us_of(map.bpm_at(b))});
            }
        }
    }
    file.signatures.push_back({0, map.bar_at(0.0).num, map.bar_at(0.0).den});
    for (const SignaturePoint& s : map.signature_points()) {
        file.signatures.push_back({tick_of(s.beat), s.num, s.den});
    }

    int next_channel = 0;
    for (const TrackModel& t : project.tracks) {
        if (t.kind != TrackCategory::Instrument) {
            continue;
        }
        MidiFileTrack ft;
        ft.name = t.name;
        const int channel = next_channel % 16 == 9 ? ++next_channel % 16 : next_channel % 16; // keep 10 for drums
        ++next_channel;
        for (const ClipModel& c : t.clips) {
            if (c.kind != ClipKind::Midi) {
                continue;
            }
            for (const MidiNote& n : c.notes) {
                MidiFileNote m;
                m.start_tick = tick_of(c.start_beat + n.start_beat);
                m.length_tick = std::max<std::uint64_t>(1, tick_of(n.length_beats));
                m.pitch = n.pitch;
                m.velocity = n.velocity;
                m.channel = static_cast<std::uint8_t>(channel);
                ft.notes.push_back(m);
            }
            for (const ControllerLane& lane : c.controllers) {
                const auto emit = [&](double rel_beat, float value) {
                    if (rel_beat < 0.0 || rel_beat > c.length_beats + 1e-9) {
                        return;
                    }
                    ft.controllers.push_back({tick_of(c.start_beat + rel_beat), lane.kind, lane.number,
                                              static_cast<std::uint8_t>(channel), value});
                };
                for (std::size_t i = 0; i < lane.points.size(); ++i) {
                    emit(lane.points[i].beat, lane.points[i].value);
                    if (i + 1 < lane.points.size()) { // a straight segment becomes a staircase (1/16 beat)
                        const auto& a = lane.points[i];
                        const auto& b = lane.points[i + 1];
                        for (double t = a.beat + 1.0 / 16.0; t < b.beat - 1e-9; t += 1.0 / 16.0) {
                            emit(t, a.value + static_cast<float>((t - a.beat) / (b.beat - a.beat)) * (b.value - a.value));
                        }
                    }
                }
            }
        }
        std::ranges::stable_sort(ft.controllers, {}, &MidiFileController::tick);
        if (!ft.notes.empty()) {
            std::ranges::stable_sort(ft.notes, {}, &MidiFileNote::start_tick);
            file.tracks.push_back(std::move(ft));
        }
    }
    return file;
}

} // namespace baccan::core

#include "audio/recording_session.hpp"
#include "core/asset_cache.hpp"

#include "core/clip_channels.hpp"
#include "core/wav_io.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <system_error>

namespace baccan::audio {

namespace {

/// Turns the captured note on / off events into a MIDI clip (one undo step).
std::size_t commit_midi_take(core::CommandBus& bus, const AudioEngine::RecordedMidi& take,
                             const RecordingSession& session) {
    // Pair note-ons with their note-offs per key; notes still held at the end stop there.
    struct Open {
        double start;
        float velocity;
    };
    std::vector<std::pair<std::uint8_t, Open>> open;
    std::vector<core::MidiNote> notes;
    const double clip_start = std::floor(take.start_beat * 4.0) / 4.0; // quarter-beat resolution
    double last_beat = take.end_beat;
    const auto close_note = [&](std::uint8_t key, const Open& o, double end) {
        core::MidiNote n;
        n.pitch = key;
        n.velocity = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(o.velocity * 127.0F)), 1, 127));
        n.start_beat = o.start - clip_start;
        n.length_beats = std::max(0.0625, end - o.start);
        notes.push_back(n);
    };
    // M26: controller streams (CC, pitch bend, channel pressure) become lanes of the clip
    std::vector<core::ControllerLane> lanes;
    const auto lane_for = [&](core::ControllerKind kind, std::uint8_t number) -> core::ControllerLane& {
        for (core::ControllerLane& l : lanes) {
            if (l.same_target(kind, number)) {
                return l;
            }
        }
        lanes.push_back({kind, kind == core::ControllerKind::CC ? number : std::uint8_t{0}, {}});
        return lanes.back();
    };
    using Kind = AudioEngine::MidiCaptureEvent::Kind;
    for (const auto& ev : take.events) {
        last_beat = std::max(last_beat, ev.beat);
        if (ev.kind != Kind::Note) {
            const core::ControllerKind ck = ev.kind == Kind::PitchBend ? core::ControllerKind::PitchBend
                                            : ev.kind == Kind::ChannelPressure ? core::ControllerKind::ChannelPressure
                                                                               : core::ControllerKind::CC;
            core::ControllerLane& lane = lane_for(ck, ev.key);
            const double rel = ev.beat - clip_start;
            if (!lane.points.empty() && rel - lane.points.back().beat < 1e-6) {
                lane.points.back().value = ev.velocity; // same instant: the later value wins
            } else {
                lane.points.push_back({0, rel, ev.velocity});
            }
            continue;
        }
        if (ev.on) {
            open.push_back({ev.key, Open{ev.beat, ev.velocity}});
        } else if (const auto it = std::ranges::find_if(open, [&](const auto& o) { return o.first == ev.key; });
                   it != open.end()) {
            close_note(it->first, it->second, ev.beat);
            open.erase(it);
        }
    }
    for (const auto& o : open) {
        close_note(o.first, o.second, take.end_beat);
    }
    if (session.punch) { // keep [punch_start, punch_end)
        std::erase_if(notes, [&](const core::MidiNote& n) {
            const double abs_start = clip_start + n.start_beat;
            return abs_start < session.punch_start || abs_start >= session.punch_end;
        });
    }
    if (session.punch) {
        for (core::ControllerLane& l : lanes) {
            std::erase_if(l.points, [&](const core::ControllerPoint& p) {
                return clip_start + p.beat < session.punch_start || clip_start + p.beat >= session.punch_end;
            });
        }
    }
    std::erase_if(lanes, [](const core::ControllerLane& l) { return l.points.empty(); });
    if (notes.empty()) {
        return 0;
    }
    std::ranges::sort(notes, [](const core::MidiNote& a, const core::MidiNote& b) {
        return a.start_beat < b.start_beat;
    });
    double end = 0.0;
    for (const auto& n : notes) {
        end = std::max(end, n.start_beat + n.length_beats);
    }
    for (const auto& l : lanes) {
        end = std::max(end, l.points.back().beat);
    }
    end = std::max(end, last_beat - clip_start);
    const double length = std::max(1.0, std::ceil(end)); // whole beats
    return bus.create_midi_clip(take.track_id, "MIDI take", clip_start, length, std::move(notes), std::move(lanes)) != 0U ? 1U : 0U;
}

} // namespace

std::size_t start_recording(AudioEngine& engine, core::CommandBus& bus, RecordingSession& session,
                            const RecordOptions& options) {
    if (session.active || engine.is_capturing_audio() || engine.is_capturing_midi()) {
        return 0;
    }
    std::vector<AudioEngine::CaptureTarget> targets;
    for (const core::TrackModel& t : bus.model().tracks) {
        if (t.kind == core::TrackCategory::Audio && t.armed) {
            targets.push_back({t.track_id, t.input.first_channel, t.input.stereo});
        }
    }
    // MIDI: the live MIDI target when it is an armed Instrument track, else the first armed one.
    std::uint32_t midi_target = 0;
    for (const core::TrackModel& t : bus.model().tracks) {
        if (t.kind == core::TrackCategory::Instrument && t.armed) {
            if (midi_target == 0 || t.track_id == engine.active_midi_track_id()) {
                midi_target = t.track_id;
            }
        }
    }
    if (targets.empty() && midi_target == 0) {
        // Nothing armed: arm the selected-looking first Audio track or create one.
        std::uint32_t tid = 0;
        for (const core::TrackModel& t : bus.model().tracks) {
            if (t.kind == core::TrackCategory::Audio) {
                tid = t.track_id;
                break;
            }
        }
        if (tid == 0U) {
            tid = bus.create_track(core::TrackCategory::Audio, "Audio 1", 0xD45555FF, "");
        }
        if (tid == 0U || !(bus.set_track_armed(tid, true) || bus.model().find_track(tid)->armed)) {
            return 0;
        }
        const core::TrackModel* t = bus.model().find_track(tid);
        targets.push_back({tid, t->input.first_channel, t->input.stereo});
    }

    const auto& tp = bus.model().transport;
    session = {};
    session.active = true;
    session.tempo = tp.tempo_map();
    session.punch = options.punch && tp.loop_end_beats > tp.loop_start_beats;
    session.punch_start = tp.loop_start_beats;
    session.punch_end = tp.loop_end_beats;
    if (session.punch && tp.loop_enabled) {
        // Record straight through the punch range instead of looping over it.
        engine.submit_command(EngineCommand::make_loop(false, static_cast<float>(tp.loop_start_beats),
                                                       static_cast<float>(tp.loop_end_beats)));
        session.restore_loop = true;
    }

    std::size_t n = targets.size();
    if (!targets.empty() &&
        !engine.begin_recording(std::move(targets), engine.transport().beat_position())) {
        session = {};
        return 0;
    }
    if (midi_target != 0) {
        engine.set_active_midi_track_id(midi_target); // hardware / keyboard notes go to this track
        if (engine.begin_midi_capture(midi_target)) {
            session.midi_track = midi_target;
            ++n;
        }
    }
    if (n == 0) {
        session = {};
        return 0;
    }
    if (options.count_in && !engine.transport().is_playing()) {
        const auto beats = static_cast<float>(std::max<std::uint8_t>(1, tp.time_sig_num));
        engine.submit_command(EngineCommand::make_count_in(beats, true));
    } else {
        engine.submit_command(EngineCommand::make_recording(true));
    }
    return n;
}

std::size_t stop_recording_and_commit(AudioEngine& engine, core::CommandBus& bus,
                                      RecordingSession& session,
                                      const std::filesystem::path& directory) {
    if (!session.active) {
        return 0; // a capture this session did not start (the sampler's) is not its to stop
    }
    engine.submit_command(EngineCommand::make_recording(false));
    auto takes = engine.stop_recording();
    auto midi_take = engine.stop_midi_capture();
    const RecordingSession s = session;
    session = {};
    session.dropped_frames = engine.capture_dropped_frames();
    if (s.restore_loop) {
        const auto& tp = bus.model().transport;
        engine.submit_command(EngineCommand::make_loop(tp.loop_enabled,
                                                       static_cast<float>(tp.loop_start_beats),
                                                       static_cast<float>(tp.loop_end_beats)));
    }
    std::size_t created = 0;
    if (midi_take.has_value()) {
        created += commit_midi_take(bus, *midi_take, s);
    }
    if (takes.empty()) {
        return created;
    }
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);

    const core::TempoMap tempo = bus.model().transport.tempo_map(); // D-017: beats <-> seconds
    const auto stamp = static_cast<long long>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    for (AudioEngine::RecordedTake& take : takes) {
        if (take.buffer == nullptr || take.buffer->frame_count() == 0U) {
            continue;
        }
        core::AudioClipBuffer& buf = *take.buffer;
        const auto sample_rate = static_cast<double>(buf.sample_rate);
        double start = take.start_beat;
        const double start_seconds = tempo.seconds_at(start);
        // frames between two timeline beats, following the tempo map
        const auto frames_between = [&](double from_beat, double to_beat) {
            return (tempo.seconds_at(to_beat) - tempo.seconds_at(from_beat)) * sample_rate;
        };
        if (s.punch) { // keep [punch_start, punch_end)
            const double take_end = tempo.beat_at_seconds(
                start_seconds + static_cast<double>(buf.frame_count()) / sample_rate);
            const double a = std::max(start, s.punch_start);
            const double b = std::min(take_end, s.punch_end);
            if (b <= a) {
                continue;
            }
            const auto f0 = static_cast<std::size_t>(std::llround(frames_between(start, a)));
            const auto f1 = std::min(buf.frame_count(),
                                     static_cast<std::size_t>(std::llround(frames_between(start, b))));
            buf.samples_l = std::vector<float>(buf.samples_l.begin() + static_cast<std::ptrdiff_t>(f0),
                                               buf.samples_l.begin() + static_cast<std::ptrdiff_t>(f1));
            buf.samples_r = std::vector<float>(buf.samples_r.begin() + static_cast<std::ptrdiff_t>(f0),
                                               buf.samples_r.begin() + static_cast<std::ptrdiff_t>(f1));
            start = a;
        }
        const core::TrackModel* trk = bus.model().find_track(take.track_id);
        std::string base = trk != nullptr ? trk->name : "Take";
        std::ranges::replace_if(base, [](char c) { return c == '/' || c == '\\'; }, '_');
        const std::filesystem::path wav = directory / (base + " " + std::to_string(stamp) + "-" +
                                                       std::to_string(take.track_id) + ".wav");
        // A mono input is on both channels: store one (loading restores both, nothing is lost).
        const bool written =
            core::is_dual_mono(buf)
                ? core::write_mono_wav_file(wav, buf.samples_l.data(), buf.frame_count(), buf.sample_rate)
                : core::write_wav_file(wav, buf.samples_l.data(), buf.samples_r.data(), buf.frame_count(),
                                       buf.sample_rate);
        if (!written) {
            continue;
        }
        const double length = std::max(
            0.25, tempo.beat_at_seconds(tempo.seconds_at(start) +
                                        static_cast<double>(buf.frame_count()) / sample_rate) - start);
        // D-022: the take follows the tempo it was played to. A tempo edited during the take leaves
        // no single description of it: it then keeps its own speed (the user can set the BPM).
        const bool steady = s.tempo.base_bpm() == tempo.base_bpm() && s.tempo.tempo_points() == tempo.tempo_points();
        core::SourceTempo made_at = core::source_tempo_from_project(
            s.tempo, s.tempo.seconds_at(start), static_cast<double>(buf.frame_count()) / sample_rate);
        if (bus.create_audio_clip(take.track_id, wav.stem().string(), start, length, wav.string(),
                                  std::move(take.buffer), 0.0, 1.0, true, std::move(made_at), steady) != 0U) {
            ++created;
        }
    }
    return created;
}

std::filesystem::path recordings_directory(const std::filesystem::path& project_file,
                                           const std::filesystem::path& config_dir) {
    if (!project_file.empty() && project_file.has_parent_path()) {
        // Container projects (`.baccan`, D-014): takes go to a per-project working directory in the
        // cache and are embedded when the project is saved, so they are never stored twice next to
        // the project. Legacy `.baccan.json` projects keep "<name> Recordings" beside the file.
        std::string ext = project_file.extension().string();
        std::ranges::transform(ext, ext.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (ext == ".baccan") {
            return core::project_work_dir(project_file) / "Recordings";
        }
        std::string stem = project_file.stem().string();
        if (stem.ends_with(".baccan")) {
            stem.resize(stem.size() - 7);
        }
        return project_file.parent_path() / (stem + " Recordings");
    }
    return config_dir / "recordings";
}

} // namespace baccan::audio

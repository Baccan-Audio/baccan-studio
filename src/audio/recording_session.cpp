#include "audio/recording_session.hpp"
#include "core/asset_cache.hpp"

#include "core/wav_io.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <system_error>

namespace baccan::audio {

std::size_t start_recording(AudioEngine& engine, core::CommandBus& bus, RecordingSession& session,
                            const RecordOptions& options) {
    if (session.active || engine.is_capturing_audio()) {
        return 0;
    }
    std::vector<AudioEngine::CaptureTarget> targets;
    for (const core::TrackModel& t : bus.model().tracks) {
        if (t.kind == core::TrackCategory::Audio && t.armed) {
            targets.push_back({t.track_id, t.input.first_channel, t.input.stereo});
        }
    }
    if (targets.empty()) {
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
    session.punch = options.punch && tp.loop_end_beats > tp.loop_start_beats;
    session.punch_start = tp.loop_start_beats;
    session.punch_end = tp.loop_end_beats;
    if (session.punch && tp.loop_enabled) {
        // Record straight through the punch range instead of looping over it.
        engine.submit_command(EngineCommand::make_loop(false, static_cast<float>(tp.loop_start_beats),
                                                       static_cast<float>(tp.loop_end_beats)));
        session.restore_loop = true;
    }

    const std::size_t n = targets.size();
    if (!engine.begin_recording(std::move(targets), engine.transport().beat_position())) {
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
    engine.submit_command(EngineCommand::make_recording(false));
    auto takes = engine.stop_recording();
    const RecordingSession s = session;
    session = {};
    session.dropped_frames = engine.capture_dropped_frames();
    if (s.restore_loop) {
        const auto& tp = bus.model().transport;
        engine.submit_command(EngineCommand::make_loop(tp.loop_enabled,
                                                       static_cast<float>(tp.loop_start_beats),
                                                       static_cast<float>(tp.loop_end_beats)));
    }
    if (takes.empty()) {
        return 0;
    }
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);

    const double bpm = std::max(1.0, bus.model().transport.bpm);
    const auto stamp = static_cast<long long>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    std::size_t created = 0;
    for (AudioEngine::RecordedTake& take : takes) {
        if (take.buffer == nullptr || take.buffer->frame_count() == 0U) {
            continue;
        }
        core::AudioClipBuffer& buf = *take.buffer;
        const double frames_per_beat = 60.0 / bpm * static_cast<double>(buf.sample_rate);
        double start = take.start_beat;
        if (s.punch) { // keep [punch_start, punch_end)
            const double take_end =
                start + static_cast<double>(buf.frame_count()) / frames_per_beat;
            const double a = std::max(start, s.punch_start);
            const double b = std::min(take_end, s.punch_end);
            if (b <= a) {
                continue;
            }
            const auto f0 = static_cast<std::size_t>(std::llround((a - start) * frames_per_beat));
            const auto f1 = std::min(buf.frame_count(),
                                     static_cast<std::size_t>(std::llround((b - start) * frames_per_beat)));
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
        if (!core::write_wav_file(wav, buf.samples_l.data(), buf.samples_r.data(),
                                  buf.frame_count(), buf.sample_rate)) {
            continue;
        }
        const double length = std::max(0.25, static_cast<double>(buf.frame_count()) / frames_per_beat);
        if (bus.create_audio_clip(take.track_id, wav.stem().string(), start, length, wav.string(),
                                  std::move(take.buffer)) != 0U) {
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

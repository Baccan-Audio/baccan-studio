#include "core/video_project.hpp"

#include "core/wav_io.hpp"

#include <algorithm>

namespace baccan::core {

std::filesystem::path resolve_video_path(const ProjectModel& project, const std::string& path) {
    std::filesystem::path p(path);
    if (p.is_relative() && !project.source_dir.empty()) {
        p = project.source_dir / p;
    }
    return p;
}

CommandBus::NewAudioTrackResult import_video_sound(CommandBus& bus, std::string* error) {
    const auto fail = [error](const char* why) {
        if (error != nullptr) {
            *error = why;
        }
        return CommandBus::NewAudioTrackResult{};
    };
    if (!bus.model().video.has_value()) {
        return fail("the project has no video");
    }
    const VideoModel video = *bus.model().video;
    const std::filesystem::path file = resolve_video_path(bus.model(), video.path);
    std::shared_ptr<AudioClipBuffer> buffer = load_audio_file(file);
    if (buffer == nullptr || buffer->frame_count() == 0U || buffer->sample_rate == 0U) {
        return fail("the video file has no sound this build can decode");
    }
    const double total = static_cast<double>(buffer->frame_count()) / static_cast<double>(buffer->sample_rate);
    if (video.offset_seconds >= total) {
        return fail("the video's start in the file is past the end of its sound");
    }
    const TempoMap map = bus.model().transport.tempo_map();
    const double start_seconds = map.seconds_at(video.start_beat);
    const double length_beats =
        std::max(0.25, map.beat_at_seconds(start_seconds + total - video.offset_seconds) - video.start_beat);
    // Audio clips play in real time; the offset is counted in beats at the tempo of beat 0 (D-017).
    const double offset_beats = video.offset_seconds * map.base_bpm() / 60.0;
    const std::string name = file.stem().string() + " (video sound)";
    CommandBus::NewAudioTrackResult result;
    result.track_id = bus.create_track(TrackCategory::Audio, name, 0x5B8DEFFF, "");
    if (result.track_id == 0U) {
        return fail("the audio track could not be created");
    }
    result.clip_id = bus.create_audio_clip(result.track_id, name, video.start_beat, length_beats, file.string(),
                                           std::move(buffer), offset_beats);
    if (result.clip_id == 0U) {
        return fail("the audio clip could not be created");
    }
    return result;
}

} // namespace baccan::core

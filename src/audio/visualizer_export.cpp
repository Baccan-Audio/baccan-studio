#include "audio/visualizer_export.hpp"

#include "audio/track_render.hpp"
#include "core/video_encoder.hpp"

#include "baccan_fx/visualizer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace baccan::audio {

namespace {

constexpr const char* kVisualizerId = "baccan.visualizer";

std::array<float, 8> params_of(const core::DeviceInstanceModel& device) {
    std::array<float, 8> v{};
    const auto defaults = fx::BaccanVisualizer::default_values();
    std::copy(defaults.begin(), defaults.end(), v.begin());
    for (const auto& [id, value] : device.params) {
        if (id < v.size()) {
            v[id] = std::clamp(value, 0.0F, 1.0F);
        }
    }
    return v;
}

} // namespace

VisualizerSource find_visualizer(const core::ProjectModel& project) {
    VisualizerSource out;
    const auto defaults = fx::BaccanVisualizer::default_values();
    std::copy(defaults.begin(), defaults.end(), out.params.begin());
    const auto take = [&out](const core::DeviceInstanceModel& d, std::uint32_t track) {
        out.found = true;
        out.track_id = track;
        out.instance_id = d.instance_id;
        out.params = params_of(d);
    };
    for (const auto& slot : project.master.inserts) {
        if (slot.has_value() && slot->plugin_id == kVisualizerId) {
            take(*slot, 0);
            return out;
        }
    }
    for (const core::TrackModel& t : project.tracks) {
        for (const auto& slot : t.inserts) {
            if (slot.has_value() && slot->plugin_id == kVisualizerId) {
                take(*slot, t.track_id);
                return out;
            }
        }
    }
    return out;
}

VideoExportResult export_visualizer_video(const core::ProjectModel& project, const std::filesystem::path& file,
                                          const VideoExportOptions& o, const VideoProgress& progress) {
    VideoExportResult result;
    if (!core::video_export_available()) {
        result.error = "this build cannot write MP4 videos (FFmpeg with an H.264 or MPEG-4 encoder is needed)";
        return result;
    }
    if (!(o.end_beat > o.start_beat) || o.start_beat < 0.0) {
        result.error = "the range is empty";
        return result;
    }

    // Which look, and which signal it follows.
    VisualizerSource source = find_visualizer(project);
    if (o.instance_id != 0 && o.instance_id != source.instance_id) {
        bool matched = false;
        const auto check = [&](const std::optional<core::DeviceInstanceModel>& slot, std::uint32_t track) {
            if (!matched && slot.has_value() && slot->instance_id == o.instance_id && slot->plugin_id == kVisualizerId) {
                source.found = true;
                source.track_id = track;
                source.instance_id = slot->instance_id;
                source.params = params_of(*slot);
                matched = true;
            }
        };
        for (const auto& slot : project.master.inserts) {
            check(slot, 0);
        }
        for (const core::TrackModel& t : project.tracks) {
            for (const auto& slot : t.inserts) {
                check(slot, t.track_id);
            }
        }
        if (!matched) {
            result.error = "instance " + std::to_string(o.instance_id) + " is not a Baccan Visualizer";
            return result;
        }
    }
    std::array<float, fx::BaccanVisualizer::ParamCount> values{};
    std::copy_n(source.params.begin(), values.size(), values.begin());
    const fx::VisualSettings settings = fx::BaccanVisualizer::settings_for(values);

    // One offline pass: the Master mix (the sound) and the visualizer's track (the picture).
    if (progress && !progress(0.0F)) {
        result.error = "cancelled";
        return result;
    }
    std::vector<std::uint32_t> ids{0};
    if (source.track_id != 0) {
        ids.push_back(source.track_id);
    }
    const auto captured = capture_tracks(project, ids, TapPoint::PostFader, o.start_beat, o.end_beat, o.sample_rate);
    if (captured.size() != ids.size() || captured.front().buffer == nullptr) {
        result.error = "the song could not be rendered";
        return result;
    }
    const core::AudioClipBuffer& mix = *captured.front().buffer;
    const core::AudioClipBuffer& watched = *captured.back().buffer;
    const std::size_t audio_frames = mix.frame_count();
    if (audio_frames == 0) {
        result.error = "the song could not be rendered";
        return result;
    }
    const double rate = mix.sample_rate > 0 ? static_cast<double>(mix.sample_rate) : static_cast<double>(o.sample_rate);
    const double seconds = static_cast<double>(audio_frames) / rate;
    const auto frame_count = static_cast<std::size_t>(std::max(1.0, std::ceil(seconds * o.fps)));

    fx::VisualizerAnalyzer analyzer;
    fx::VisualScene scene;
    fx::VisualRasterizer rasterizer;
    fx::VisImage image;
    const float dt = 1.0F / static_cast<float>(o.fps);
    const auto draw = [&](std::size_t index, std::uint8_t* rgb) {
        // The picture of frame i shows the audio up to the middle of the frame.
        const auto end = static_cast<std::size_t>(
            std::min<double>(static_cast<double>(watched.frame_count()), (static_cast<double>(index) + 0.5) * rate / o.fps));
        const std::size_t count = std::min(end, fx::VisualizerAnalyzer::kFftSize);
        const float* l = watched.samples_l.data() + (end - count);
        const float* r = watched.samples_r.size() >= watched.samples_l.size() ? watched.samples_r.data() + (end - count) : l;
        analyzer.update(l, r, count, rate, settings, dt);
        fx::build_visual_scene(analyzer, settings, static_cast<float>(o.width), static_cast<float>(o.height), scene);
        rasterizer.render(scene, image);
        std::memcpy(rgb, image.rgb.data(), std::min(image.rgb.size(), static_cast<std::size_t>(o.width) * static_cast<std::size_t>(o.height) * 3U));
        if (progress && (index % 8U) == 0U) {
            return progress(0.1F + 0.9F * static_cast<float>(index) / static_cast<float>(frame_count));
        }
        return true;
    };

    core::VideoEncodeOptions enc;
    enc.width = o.width;
    enc.height = o.height;
    enc.fps = o.fps;
    enc.audio_kbps = o.audio_kbps;
    if (progress && !progress(0.1F)) {
        result.error = "cancelled";
        return result;
    }
    std::string error;
    if (!core::write_mp4(file, enc, frame_count, draw, mix.samples_l.data(), mix.samples_r.data(), audio_frames,
                         static_cast<std::uint32_t>(rate), error)) {
        result.error = error;
        return result;
    }
    if (progress) {
        progress(1.0F);
    }
    result.ok = true;
    result.seconds = seconds;
    result.frames = frame_count;
    result.encoder = core::video_encoder_name();
    result.track_id = source.track_id;
    result.used_visualizer = source.found;
    return result;
}

} // namespace baccan::audio

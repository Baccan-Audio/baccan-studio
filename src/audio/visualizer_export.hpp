// 0.2: File > Export Video. Renders the song offline and draws the Baccan Visualizer's picture
// for every video frame into an MP4 (H.264 + AAC) with the Master mix as its sound.
#pragma once

#include "core/project_model.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace baccan::audio {

/// The Baccan Visualizer whose look a video takes: the first one on the Master's inserts, else the
/// first on a track (in track order). Without one, the default look draws the Master mix.
struct VisualizerSource {
    bool found = false;
    std::uint32_t track_id = 0;    ///< 0 = Master: the signal the picture follows
    std::uint32_t instance_id = 0; ///< 0 when not found
    std::array<float, 8> params{}; ///< normalized, by BaccanVisualizer::ParamId
};
[[nodiscard]] VisualizerSource find_visualizer(const core::ProjectModel& project);

struct VideoExportOptions {
    double start_beat = 0.0;
    double end_beat = 0.0; ///< > start_beat
    int width = 1920;
    int height = 1080;
    int fps = 30;
    std::uint32_t sample_rate = 48000;
    int audio_kbps = 192;
    /// When set, the look of this visualizer instance instead of the one find_visualizer() picks.
    std::uint32_t instance_id = 0;
};

struct VideoExportResult {
    bool ok = false;
    std::string error;
    double seconds = 0.0;
    std::size_t frames = 0;
    std::string encoder;            ///< "libx264", "mpeg4", ...
    std::uint32_t track_id = 0;     ///< the signal the picture followed (0 = Master)
    bool used_visualizer = false;   ///< false: the default look (no Baccan Visualizer in the project)
};

/// `progress` (0..1) is called now and then from the exporting thread; returning false cancels.
using VideoProgress = std::function<bool(float)>;

/// Renders `[start_beat, end_beat)` and writes the video to `file` (non-RT, any thread when the
/// project holds only Baccan's own devices; see renders_off_main_thread()).
[[nodiscard]] VideoExportResult export_visualizer_video(const core::ProjectModel& project,
                                                        const std::filesystem::path& file,
                                                        const VideoExportOptions& options,
                                                        const VideoProgress& progress = {});

} // namespace baccan::audio

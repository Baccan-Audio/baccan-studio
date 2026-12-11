// 0.2: writes MP4 videos (H.264 picture, AAC sound) with FFmpeg, for File > Export Video (the
// Baccan Visualizer). Without FFmpeg and libswscale, or without an H.264 / MPEG-4 encoder,
// nothing is written.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace baccan::core {

struct VideoEncodeOptions {
    int width = 1920;  ///< even, 16..7680
    int height = 1080; ///< even, 16..4320
    int fps = 30;      ///< 1..120
    int audio_kbps = 192;
    int quality = 20;  ///< x264 CRF (lower is better, 18..28 is sensible)
};

/// True when this build can write MP4 videos (FFmpeg with an H.264 or MPEG-4 Part 2 encoder and AAC).
[[nodiscard]] bool video_export_available() noexcept;
/// The video encoder that would be used ("libx264", "libopenh264", "mpeg4"), empty when none.
[[nodiscard]] std::string video_encoder_name();

/// Draws frame `index` (0-based) as `width * height * 3` bytes of RGB (rows top to bottom) into
/// `rgb`; false cancels the export.
using VideoFrameSource = std::function<bool(std::size_t index, std::uint8_t* rgb)>;

/// Writes `frame_count` frames from `source` and the stereo float `left` / `right` audio
/// (`audio_frames` long at `sample_rate`) to `path` (an .mp4 file). The picture and the sound start
/// together. `error` says why it failed. A cancelled export removes the partial file.
bool write_mp4(const std::filesystem::path& path, const VideoEncodeOptions& options, std::size_t frame_count,
               const VideoFrameSource& source, const float* left, const float* right, std::size_t audio_frames,
               std::uint32_t sample_rate, std::string& error);

} // namespace baccan::core

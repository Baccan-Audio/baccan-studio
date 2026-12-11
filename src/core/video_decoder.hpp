#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace baccan::core {

/// What a video file holds (0.2, docs/VIDEO.md).
struct VideoInfo {
    int width = 0;               ///< size of the decoded picture
    int height = 0;
    double duration_seconds = 0; ///< 0 when the container does not say
    double frame_rate = 0;       ///< average frames per second, 0 when unknown
    std::string codec;           ///< "h264", "hevc", "vp9", ...
    bool has_audio = false;      ///< the file also carries sound (Video panel offers to import it)
};

/// One decoded picture, RGBA8, rows tightly packed.
struct VideoFrame {
    int width = 0;
    int height = 0;
    double seconds = -1.0; ///< presentation time of this frame in the file, -1 = none
    std::vector<std::uint8_t> rgba;
};

/// Sequential video decoder (FFmpeg). Not thread-safe: one thread owns an instance. Never use it
/// on the audio thread (it allocates and does I/O).
///
/// Built without FFmpeg (`-DBACCAN_WITH_FFMPEG=OFF`) or without libswscale, `open()` always fails
/// with a message that says so.
class VideoDecoder {
public:
    virtual ~VideoDecoder() = default;

    /// Opens `path`; on failure returns null and fills `error` (when given).
    static std::unique_ptr<VideoDecoder> open(const std::filesystem::path& path, std::string* error = nullptr);

    /// true when this build can decode video at all.
    static bool available() noexcept;

    /// File extensions offered in the Video panel's file dialog ("mp4;mov;m4v;mkv;webm;avi").
    static const char* file_extensions() noexcept;

    [[nodiscard]] virtual const VideoInfo& info() const noexcept = 0;

    /// Decodes the frame shown at `seconds` (the last frame whose time is <= `seconds`) into `out`,
    /// scaled to fit within `max_width` x `max_height` with its aspect ratio kept. Seeks when the
    /// time is behind the last decoded frame or far ahead of it, decodes forward otherwise, so
    /// playback costs one frame per frame. Returns false past the end or on a decoding error;
    /// `out` keeps what it had then. When `cancel` is given and becomes true while decoding (a newer
    /// time is wanted), it stops early and returns false.
    virtual bool frame_at(double seconds, VideoFrame& out, int max_width, int max_height,
                          const std::atomic<bool>* cancel = nullptr) = 0;

protected:
    VideoDecoder() = default;
};

/// Pure helper (tested): the time in the video file for a Timeline position, or a negative value
/// when the picture should be black (before the video's start). `playhead_seconds` and
/// `start_seconds` are Timeline times from the tempo map.
[[nodiscard]] constexpr double video_time_at(double playhead_seconds, double start_seconds,
                                             double offset_seconds) noexcept {
    if (playhead_seconds < start_seconds) {
        return -1.0;
    }
    return playhead_seconds - start_seconds + offset_seconds;
}

/// Fits `w` x `h` inside `max_w` x `max_h` (never upscales); both results at least 2 and even, as
/// the scaler wants. Pure helper (tested).
void fit_video_size(int w, int h, int max_w, int max_h, int& out_w, int& out_h) noexcept;

} // namespace baccan::core

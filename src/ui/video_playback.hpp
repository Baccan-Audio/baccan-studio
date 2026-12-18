#pragma once

#include "core/video_decoder.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

struct ImTextureData;

namespace baccan::ui {

/// Decodes the project's video on a thread of its own, one wanted time at a time (0.2, docs/VIDEO.md).
/// The UI thread calls `open()`, `request()` and `take_frame()`; the worker only ever decodes the
/// latest wanted time, so a slow file drops frames instead of falling behind.
class VideoPlayback {
public:
    enum class State : std::uint8_t { Empty, Opening, Ready, Failed };

    VideoPlayback();
    ~VideoPlayback();
    VideoPlayback(const VideoPlayback&) = delete;
    VideoPlayback& operator=(const VideoPlayback&) = delete;
    VideoPlayback(VideoPlayback&&) = delete;
    VideoPlayback& operator=(VideoPlayback&&) = delete;

    /// Opens `path` in the background (an empty path closes the video).
    void open(const std::filesystem::path& path);
    /// The time in the file to show next; negative = black.
    void request(double seconds, int max_width, int max_height);
    /// Moves the newest decoded frame into `out`; false when there is nothing new.
    bool take_frame(core::VideoFrame& out);

    [[nodiscard]] State state() const;
    [[nodiscard]] std::string error() const;
    [[nodiscard]] core::VideoInfo info() const;

private:
    void run();

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::filesystem::path open_path_; ///< what the worker should open next
    bool open_pending_ = false;
    double wanted_ = -1.0;
    int max_w_ = 1280;
    int max_h_ = 720;
    bool request_pending_ = false;
    std::atomic<bool> newer_{false}; ///< set by request(): the worker drops what it is decoding
    bool stop_ = false;
    State state_ = State::Empty;
    std::string error_;
    core::VideoInfo info_;
    core::VideoFrame ready_; ///< last decoded frame, waiting for take_frame()
    bool frame_pending_ = false;
    std::thread thread_;
};

/// A picture the UI draws with ImGui::Image, updated in place (ImGui 1.92 managed texture: the
/// OpenGL and Vulkan backends upload it). Must be used on the UI thread.
class VideoTexture {
public:
    VideoTexture() = default;
    ~VideoTexture();
    VideoTexture(const VideoTexture&) = delete;
    VideoTexture& operator=(const VideoTexture&) = delete;
    VideoTexture(VideoTexture&&) = delete;
    VideoTexture& operator=(VideoTexture&&) = delete;

    /// Copies the frame into the texture (recreating it when the size changes).
    void upload(const core::VideoFrame& frame);
    /// Frees textures the backend has let go of; call once per frame.
    void collect();
    [[nodiscard]] ImTextureData* texture() const noexcept { return tex_; }

private:
    ImTextureData* tex_ = nullptr;
    std::vector<ImTextureData*> retired_;
};

} // namespace baccan::ui

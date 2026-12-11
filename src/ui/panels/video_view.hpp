#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"
#include "ui/video_playback.hpp"

#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace baccan::ui {

/// 0.2 Video panel: shows the project's video in sync with the Timeline playhead, for scoring to
/// picture (docs/VIDEO.md). The placement (Timeline start, offset into the file, opacity) lives in
/// the project (`ProjectModel::video`) and changes through the CommandBus.
class VideoView final : public Panel {
public:
    VideoView(audio::AudioEngine& engine, core::CommandBus& bus);

    [[nodiscard]] const char* id() const override { return "video"; }
    [[nodiscard]] const char* title() const override { return "Video"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {640.0F, 460.0F}; }
    [[nodiscard]] bool visible_by_default() const override { return false; }
    void draw_toolbar() override;
    void draw() override;

    /// Loads `file` as the project's video, starting at the playhead (or keeping the current
    /// placement when a video is already set). Also used by drag and drop.
    void load_file(const std::filesystem::path& file);

private:
    struct DialogMailbox {
        std::mutex mutex;
        std::optional<std::filesystem::path> file;
    };

    void open_file_dialog();
    void poll_dialog();
    void sync_with_project();
    void draw_placement(const core::VideoModel& video);

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    std::shared_ptr<DialogMailbox> mailbox_ = std::make_shared<DialogMailbox>();
    VideoPlayback playback_;
    VideoTexture texture_;
    core::VideoFrame frame_;
    std::string opened_; ///< the model path the playback was opened with
    double shown_seconds_ = -1.0;
    bool have_picture_ = false;
    std::string error_;
};

/// "HH:MM:SS:FF" for a time in the file at `fps` frames per second (25 when unknown).
std::string video_timecode(double seconds, double fps);

} // namespace baccan::ui

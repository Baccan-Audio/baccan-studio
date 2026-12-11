#include "ui/panels/video_view.hpp"

#include "core/video_project.hpp"
#include "ui/icons.hpp"
#include "ui/kit.hpp"
#include "ui/theme.hpp"

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_keyboard.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace baccan::ui {

std::string video_timecode(double seconds, double fps) {
    if (!(fps > 0.0)) {
        fps = 25.0;
    }
    seconds = std::max(0.0, seconds);
    const auto whole = static_cast<long long>(seconds);
    const auto frames = static_cast<int>((seconds - static_cast<double>(whole)) * fps + 1e-6);
    char buf[32]{};
    std::snprintf(buf, sizeof buf, "%02lld:%02lld:%02lld:%02d", whole / 3600, (whole / 60) % 60, whole % 60, frames);
    return buf;
}

VideoView::VideoView(audio::AudioEngine& engine, core::CommandBus& bus) : engine_(engine), bus_(bus) {}

void VideoView::open_file_dialog() {
    struct Request {
        std::shared_ptr<DialogMailbox> mailbox;
    };
    // SDL calls back exactly once (also on cancel) and owns the request from then on; the mailbox
    // is shared, so a late answer is harmless even if the panel is gone.
    auto* request = new Request{mailbox_}; // NOLINT(cppcoreguidelines-owning-memory)
    static const SDL_DialogFileFilter kFilters[] = {
        {"Video files", core::VideoDecoder::file_extensions()},
        {"All files", "*"},
    };
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* files, int) {
            const std::unique_ptr<Request> owned(static_cast<Request*>(userdata));
            if (files != nullptr && files[0] != nullptr) {
                const std::scoped_lock lock(owned->mailbox->mutex);
                owned->mailbox->file = std::filesystem::path(files[0]);
            }
        },
        request, SDL_GetKeyboardFocus(), kFilters, 2, nullptr, false);
}

void VideoView::poll_dialog() {
    std::optional<std::filesystem::path> file;
    {
        const std::scoped_lock lock(mailbox_->mutex);
        file.swap(mailbox_->file);
    }
    if (file.has_value()) {
        load_file(*file);
    }
}

void VideoView::load_file(const std::filesystem::path& file) {
    error_.clear();
    std::string why;
    if (!core::VideoDecoder::available()) {
        error_ = "This build has no video support (it needs FFmpeg with libswscale).";
        return;
    }
    if (core::VideoDecoder::open(file, &why) == nullptr) {
        error_ = "Cannot play " + file.filename().string() + ": " + why;
        return;
    }
    core::VideoModel video;
    if (bus_.model().video.has_value()) {
        video = *bus_.model().video; // keep the placement, change the picture
        video.offset_seconds = 0.0;
    } else {
        video.start_beat = std::max(0.0, engine_.transport().beat_position());
    }
    video.path = file.string();
    if (!bus_.set_video(std::move(video))) {
        error_ = "The video could not be set.";
    }
}

void VideoView::sync_with_project() {
    const auto& video = bus_.model().video;
    const std::string want = video.has_value() ? video->path : std::string{};
    if (want == opened_) {
        return;
    }
    opened_ = want;
    have_picture_ = false;
    shown_seconds_ = -1.0;
    playback_.open(want.empty() ? std::filesystem::path{} : core::resolve_video_path(bus_.model(), want));
}

void VideoView::draw_toolbar() {
    if (kit::icon_button("##video_open", icons::kFolderOpen, "Open a video file (MP4, MOV, MKV, WebM)")) {
        open_file_dialog();
    }
    const auto& video = bus_.model().video;
    if (video.has_value()) {
        ImGui::SameLine();
        if (kit::icon_button("##video_remove", icons::kX, "Remove the video from the project")) {
            bus_.clear_video();
        }
        ImGui::SameLine();
        kit::text_fit(std::filesystem::path(video->path).filename().string());
    }
}

void VideoView::draw_placement(const core::VideoModel& video) {
    const core::TempoMap map = bus_.model().transport.tempo_map();
    const core::TempoMap::BarPosition bar = map.bar_at(video.start_beat);
    kit::caption("Placement");

    // Where it sits on the Timeline, as bar + beat like everywhere else.
    double start = video.start_beat;
    const double start_seconds = map.seconds_at(start);
    char label[64]{};
    std::snprintf(label, sizeof label, "bar %d beat %.2f (%s)", bar.bar, bar.beat_in_bar + 1.0,
                  video_timecode(start_seconds, 1000.0).substr(0, 8).c_str());
    ImGui::SetNextItemWidth(160.0F * kit::scale());
    if (ImGui::DragScalar("Timeline start##video_start", ImGuiDataType_Double, &start, 0.05F, nullptr, nullptr,
                          label)) {
        core::VideoModel v = video;
        v.start_beat = std::max(0.0, start);
        bus_.set_video(std::move(v), true);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Drag, or double-click to type a beat. The video's first frame plays here.");
    }
    kit::same_line_or_wrap(kit::button_width("At playhead"));
    if (kit::button("At playhead")) {
        core::VideoModel v = video;
        v.start_beat = std::max(0.0, engine_.transport().beat_position());
        bus_.set_video(std::move(v));
    }

    double offset = video.offset_seconds;
    ImGui::SetNextItemWidth(160.0F * kit::scale());
    if (ImGui::DragScalar("Start in file (s)##video_offset", ImGuiDataType_Double, &offset, 0.01F, nullptr,
                          nullptr, "%.3f s")) {
        core::VideoModel v = video;
        v.offset_seconds = std::max(0.0, offset);
        bus_.set_video(std::move(v), true);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Skips the head of the file: playback starts this far into it.");
    }
    kit::same_line_or_wrap(kit::button_width("Use current frame"));
    if (kit::button("Use current frame") && shown_seconds_ >= 0.0) {
        // The frame on screen becomes the one at the Timeline start.
        core::VideoModel v = video;
        v.offset_seconds = shown_seconds_;
        bus_.set_video(std::move(v));
    }

    float opacity = video.opacity;
    ImGui::SetNextItemWidth(160.0F * kit::scale());
    if (ImGui::SliderFloat("Opacity##video_opacity", &opacity, 0.0F, 1.0F, "%.2f")) {
        core::VideoModel v = video;
        v.opacity = opacity;
        bus_.set_video(std::move(v), true);
    }
}

void VideoView::draw() {
    poll_dialog();
    sync_with_project();
    texture_.collect();

    const auto& video = bus_.model().video;
    if (!video.has_value()) {
        ImGui::TextWrapped("No video. Open a file (MP4 with H.264 works everywhere; MOV, MKV and WebM too) to "
                           "score to picture: it plays in sync with the Timeline.");
        if (kit::button("Open video...")) {
            open_file_dialog();
        }
        if (!error_.empty()) {
            ImGui::TextColored(ImVec4(1.0F, 0.45F, 0.4F, 1.0F), "%s", error_.c_str());
        }
        return;
    }

    // What to show: the Timeline time of the playhead mapped into the file.
    const core::TempoMap map = bus_.model().transport.tempo_map();
    const double playhead = map.seconds_at(engine_.transport().beat_position());
    const double start = map.seconds_at(video->start_beat);
    const double file_time = core::video_time_at(playhead, start, video->offset_seconds);

    const float placement_h = ImGui::GetFrameHeightWithSpacing() * 6.0F + ImGui::GetTextLineHeightWithSpacing() * 2.0F;
    ImVec2 avail = ImGui::GetContentRegionAvail();
    avail.y = std::max(avail.y - placement_h, 60.0F * kit::scale());
    const float dpi = ImGui::GetWindowDpiScale() > 0.0F ? ImGui::GetWindowDpiScale() : 1.0F;
    playback_.request(file_time, std::clamp(static_cast<int>(avail.x * dpi), 64, 1920),
                      std::clamp(static_cast<int>(avail.y * dpi), 64, 1080));
    if (playback_.take_frame(frame_)) {
        if (frame_.width > 0) {
            texture_.upload(frame_);
            have_picture_ = true;
            shown_seconds_ = frame_.seconds;
        } else {
            have_picture_ = false;
            shown_seconds_ = -1.0;
        }
    }

    // The picture, letterboxed on black.
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, ImVec2(origin.x + avail.x, origin.y + avail.y), IM_COL32(0, 0, 0, 255));
    const VideoPlayback::State state = playback_.state();
    const core::VideoInfo info = playback_.info();
    if (have_picture_ && texture_.texture() != nullptr && video->opacity > 0.0F) {
        const float tw = static_cast<float>(texture_.texture()->Width);
        const float th = static_cast<float>(texture_.texture()->Height);
        const float aspect = info.width > 0 && info.height > 0 ? static_cast<float>(info.width) / info.height : tw / th;
        float w = avail.x;
        float h = w / aspect;
        if (h > avail.y) {
            h = avail.y;
            w = h * aspect;
        }
        const ImVec2 p0(origin.x + (avail.x - w) * 0.5F, origin.y + (avail.y - h) * 0.5F);
        const auto alpha = static_cast<int>(std::lround(std::clamp(video->opacity, 0.0F, 1.0F) * 255.0F));
        draw->AddImage(texture_.texture()->GetTexRef(), p0, ImVec2(p0.x + w, p0.y + h), ImVec2(0, 0), ImVec2(1, 1),
                       IM_COL32(255, 255, 255, alpha));
    }
    // Status / timecode overlay.
    std::string overlay;
    if (state == VideoPlayback::State::Opening) {
        overlay = "Opening...";
    } else if (state == VideoPlayback::State::Failed) {
        overlay = "Cannot play " + std::filesystem::path(video->path).filename().string() + ": " + playback_.error();
    } else if (file_time < 0.0) {
        overlay = "Starts in " + video_timecode(start - playhead, info.frame_rate);
    } else if (info.duration_seconds > 0.0 && file_time > info.duration_seconds) {
        overlay = "End of video";
    } else {
        overlay = video_timecode(file_time, info.frame_rate);
    }
    const ImVec2 pad(6.0F * kit::scale(), 4.0F * kit::scale());
    const ImVec2 text_size = ImGui::CalcTextSize(overlay.c_str());
    const ImVec2 box0(origin.x + pad.x, origin.y + pad.y);
    draw->AddRectFilled(box0, ImVec2(box0.x + text_size.x + pad.x * 2.0F, box0.y + text_size.y + pad.y * 2.0F),
                        IM_COL32(0, 0, 0, 160), 3.0F);
    draw->AddText(ImVec2(box0.x + pad.x, box0.y + pad.y), IM_COL32(255, 255, 255, 230), overlay.c_str());
    ImGui::Dummy(avail);

    if (state == VideoPlayback::State::Ready && info.width > 0) {
        char line[160]{};
        std::snprintf(line, sizeof line, "%dx%d  %s  %.3g fps  %s%s", info.width, info.height, info.codec.c_str(),
                      info.frame_rate, video_timecode(info.duration_seconds, info.frame_rate).c_str(),
                      info.has_audio ? "  with sound" : "");
        if (info.has_audio) {
            if (kit::button("Import sound")) {
                std::string why;
                if (core::import_video_sound(bus_, &why).clip_id == 0U) {
                    error_ = "Cannot import the sound: " + why;
                } else {
                    error_.clear();
                }
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Puts the video's sound on a new audio track, lined up with the picture.");
            }
            ImGui::SameLine();
        }
        kit::text_fit(line, 0.0F, ImGui::GetColorU32(ImGuiCol_TextDisabled));
    }
    if (!error_.empty()) {
        ImGui::TextColored(ImVec4(1.0F, 0.45F, 0.4F, 1.0F), "%s", error_.c_str());
    }
    draw_placement(*video);
}

} // namespace baccan::ui

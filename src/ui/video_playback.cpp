#include "ui/video_playback.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cstring>

namespace baccan::ui {

VideoPlayback::VideoPlayback() : thread_([this] { run(); }) {}

VideoPlayback::~VideoPlayback() {
    {
        const std::scoped_lock lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

void VideoPlayback::open(const std::filesystem::path& path) {
    {
        const std::scoped_lock lock(mutex_);
        open_path_ = path;
        open_pending_ = true;
        frame_pending_ = false;
        state_ = path.empty() ? State::Empty : State::Opening;
        error_.clear();
        info_ = {};
    }
    wake_.notify_all();
}

void VideoPlayback::request(double seconds, int max_width, int max_height) {
    {
        const std::scoped_lock lock(mutex_);
        if (wanted_ == seconds && max_w_ == max_width && max_h_ == max_height) {
            return;
        }
        // A jump (back, or well ahead) makes the frame being decoded pointless; small steps forward
        // (playback) never do, or a slow seek would restart on every UI frame and never finish.
        if (seconds < wanted_ - 1e-3 || seconds > wanted_ + 2.0 || (seconds < 0.0) != (wanted_ < 0.0)) {
            newer_.store(true, std::memory_order_relaxed);
        }
        wanted_ = seconds;
        max_w_ = max_width;
        max_h_ = max_height;
        request_pending_ = true;
    }
    wake_.notify_all();
}

bool VideoPlayback::take_frame(core::VideoFrame& out) {
    const std::scoped_lock lock(mutex_);
    if (!frame_pending_) {
        return false;
    }
    std::swap(out, ready_);
    frame_pending_ = false;
    return true;
}

VideoPlayback::State VideoPlayback::state() const {
    const std::scoped_lock lock(mutex_);
    return state_;
}

std::string VideoPlayback::error() const {
    const std::scoped_lock lock(mutex_);
    return error_;
}

core::VideoInfo VideoPlayback::info() const {
    const std::scoped_lock lock(mutex_);
    return info_;
}

void VideoPlayback::run() {
    std::unique_ptr<core::VideoDecoder> decoder;
    core::VideoFrame scratch;
    std::unique_lock lock(mutex_);
    while (true) {
        wake_.wait(lock, [this] { return stop_ || open_pending_ || request_pending_; });
        if (stop_) {
            return;
        }
        if (open_pending_) {
            const std::filesystem::path path = open_path_;
            open_pending_ = false;
            lock.unlock();
            decoder.reset();
            std::string error;
            if (!path.empty()) {
                decoder = core::VideoDecoder::open(path, &error);
            }
            lock.lock();
            if (open_pending_) {
                continue; // opened something else meanwhile
            }
            if (!path.empty()) {
                state_ = decoder != nullptr ? State::Ready : State::Failed;
                error_ = std::move(error);
                info_ = decoder != nullptr ? decoder->info() : core::VideoInfo{};
            }
            request_pending_ = decoder != nullptr; // decode what is wanted now
            continue;
        }
        request_pending_ = false;
        newer_.store(false, std::memory_order_relaxed);
        if (decoder == nullptr) {
            continue;
        }
        const double wanted = wanted_;
        const int max_w = max_w_;
        const int max_h = max_h_;
        lock.unlock();
        bool ok = false;
        if (wanted >= 0.0) {
            ok = decoder->frame_at(wanted, scratch, max_w, max_h, &newer_);
        }
        lock.lock();
        if (open_pending_ || (!ok && request_pending_)) {
            continue; // cancelled or superseded: decode the newer time instead
        }
        if (ok) {
            std::swap(ready_, scratch);
        } else {
            ready_.width = ready_.height = 0; // black: before the start or past the end
            ready_.seconds = -1.0;
            ready_.rgba.clear();
        }
        frame_pending_ = true;
    }
}

// ---- VideoTexture ------------------------------------------------------------------------------

VideoTexture::~VideoTexture() {
    // After ImGui shuts down (the app shell's order) the backend has already freed GPU copies.
    const bool live = ImGui::GetCurrentContext() != nullptr;
    if (tex_ != nullptr) {
        retired_.push_back(tex_);
    }
    for (ImTextureData* t : retired_) {
        if (live) {
            ImGui::UnregisterUserTexture(t);
        }
        delete t; // NOLINT(cppcoreguidelines-owning-memory)
    }
}

void VideoTexture::upload(const core::VideoFrame& frame) {
    if (frame.width <= 0 || frame.height <= 0 ||
        frame.rgba.size() < static_cast<std::size_t>(frame.width) * static_cast<std::size_t>(frame.height) * 4U) {
        return;
    }
    if (tex_ != nullptr && (tex_->Width != frame.width || tex_->Height != frame.height)) {
        tex_->WantDestroyNextFrame = true;
        retired_.push_back(tex_);
        tex_ = nullptr;
    }
    if (tex_ == nullptr) {
        tex_ = new ImTextureData(); // NOLINT(cppcoreguidelines-owning-memory)
        tex_->Create(ImTextureFormat_RGBA32, frame.width, frame.height);
        tex_->UseColors = true;
        ImGui::RegisterUserTexture(tex_);
        std::memcpy(tex_->GetPixels(), frame.rgba.data(), static_cast<std::size_t>(tex_->GetSizeInBytes()));
        return; // WantCreate uploads the whole picture
    }
    if (tex_->Status == ImTextureStatus_WantDestroy || tex_->Status == ImTextureStatus_Destroyed) {
        return;
    }
    std::memcpy(tex_->GetPixels(), frame.rgba.data(), static_cast<std::size_t>(tex_->GetSizeInBytes()));
    ImTextureDataQueueUpload(tex_, 0, 0, frame.width, frame.height);
}

void VideoTexture::collect() {
    std::erase_if(retired_, [](ImTextureData* t) {
        if (t->Status != ImTextureStatus_Destroyed) {
            return false;
        }
        ImGui::UnregisterUserTexture(t);
        delete t; // NOLINT(cppcoreguidelines-owning-memory)
        return true;
    });
}

} // namespace baccan::ui

#include "core/video_decoder.hpp"

#include <algorithm>
#include <cmath>

#if defined(BACCAN_HAVE_FFMPEG) && defined(BACCAN_HAVE_SWSCALE)
#define BACCAN_VIDEO_DECODING 1
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libswscale/swscale.h>
}
#endif

namespace baccan::core {

void fit_video_size(int w, int h, int max_w, int max_h, int& out_w, int& out_h) noexcept {
    w = std::max(w, 2);
    h = std::max(h, 2);
    max_w = std::max(max_w, 2);
    max_h = std::max(max_h, 2);
    const double scale = std::min({1.0, static_cast<double>(max_w) / w, static_cast<double>(max_h) / h});
    out_w = std::max(2, static_cast<int>(std::lround(w * scale)) & ~1);
    out_h = std::max(2, static_cast<int>(std::lround(h * scale)) & ~1);
}

const char* VideoDecoder::file_extensions() noexcept { return "mp4;m4v;mov;mkv;webm;avi"; }

#ifdef BACCAN_VIDEO_DECODING

namespace {

/// How far ahead (seconds) decoding forward beats a seek. Keyframes in ordinary H.264 files are a
/// few seconds apart, so a seek costs about as much as this many seconds of decoding.
constexpr double kForwardWindow = 1.5;

std::string av_error_text(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, buf, sizeof buf);
    return buf;
}

class FfmpegVideoDecoder final : public VideoDecoder {
public:
    FfmpegVideoDecoder() = default;
    FfmpegVideoDecoder(const FfmpegVideoDecoder&) = delete;
    FfmpegVideoDecoder& operator=(const FfmpegVideoDecoder&) = delete;
    FfmpegVideoDecoder(FfmpegVideoDecoder&&) = delete;
    FfmpegVideoDecoder& operator=(FfmpegVideoDecoder&&) = delete;

    ~FfmpegVideoDecoder() override {
        sws_freeContext(sws_);
        av_frame_free(&frame_);
        av_frame_free(&pending_);
        av_packet_free(&packet_);
        avcodec_free_context(&codec_);
        avformat_close_input(&format_);
    }

    bool open(const std::filesystem::path& path, std::string& error) {
        av_log_set_level(AV_LOG_ERROR);
        int rc = avformat_open_input(&format_, path.string().c_str(), nullptr, nullptr);
        if (rc < 0) {
            error = "cannot open " + path.filename().string() + ": " + av_error_text(rc);
            return false;
        }
        if ((rc = avformat_find_stream_info(format_, nullptr)) < 0) {
            error = "cannot read " + path.filename().string() + ": " + av_error_text(rc);
            return false;
        }
        const AVCodec* decoder = nullptr;
        stream_ = av_find_best_stream(format_, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
        if (stream_ < 0 || decoder == nullptr) {
            error = path.filename().string() + " has no video this build can decode";
            return false;
        }
        info_.has_audio = av_find_best_stream(format_, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0) >= 0;
        AVStream* st = format_->streams[stream_];
        codec_ = avcodec_alloc_context3(decoder);
        if (codec_ == nullptr || avcodec_parameters_to_context(codec_, st->codecpar) < 0) {
            error = "cannot set up the video decoder";
            return false;
        }
        codec_->thread_count = 0; // let FFmpeg pick (frame threads keep 1080p H.264 real-time)
        if ((rc = avcodec_open2(codec_, decoder, nullptr)) < 0) {
            error = "cannot open the " + std::string(decoder->name) + " decoder: " + av_error_text(rc);
            return false;
        }
        frame_ = av_frame_alloc();
        pending_ = av_frame_alloc();
        packet_ = av_packet_alloc();
        if (frame_ == nullptr || pending_ == nullptr || packet_ == nullptr) {
            error = "out of memory";
            return false;
        }
        time_base_ = av_q2d(st->time_base);
        start_ = st->start_time != AV_NOPTS_VALUE ? static_cast<double>(st->start_time) * time_base_ : 0.0;
        info_.width = codec_->width;
        info_.height = codec_->height;
        info_.codec = decoder->name;
        if (st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0) {
            info_.frame_rate = av_q2d(st->avg_frame_rate);
        }
        if (st->duration != AV_NOPTS_VALUE) {
            info_.duration_seconds = static_cast<double>(st->duration) * time_base_;
        } else if (format_->duration != AV_NOPTS_VALUE) {
            info_.duration_seconds = static_cast<double>(format_->duration) / AV_TIME_BASE;
        }
        if (info_.width <= 0 || info_.height <= 0) {
            error = path.filename().string() + " has a video stream with no picture size";
            return false;
        }
        return true;
    }

    [[nodiscard]] const VideoInfo& info() const noexcept override { return info_; }

    bool frame_at(double seconds, VideoFrame& out, int max_width, int max_height,
                  const std::atomic<bool>* cancel) override {
        const double frame_len = info_.frame_rate > 0.0 ? 1.0 / info_.frame_rate : 0.04;
        if (!std::isfinite(seconds) || seconds < 0.0 ||
            (info_.duration_seconds > 0.0 && seconds >= info_.duration_seconds + frame_len)) {
            return false;
        }
        // Already showing it?
        int fit_w = 0;
        int fit_h = 0;
        fit_video_size(info_.width, info_.height, max_width, max_height, fit_w, fit_h);
        if (have_current_ && seconds >= current_ && seconds < current_ + frame_len * 0.999 &&
            out.seconds == current_ && out.width == fit_w && out.height == fit_h && (!have_pending_ || pending_time_ > seconds)) {
            return true;
        }
        if (!have_current_ || seconds < current_ || seconds > current_ + kForwardWindow) {
            if (!seek(seconds)) {
                return false;
            }
        }
        // Decode forward until the next frame would be after `seconds`.
        bool any = have_current_ && current_ <= seconds;
        while (true) {
            if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
                return false; // a newer time is wanted: leave the rest to that request
            }
            if (!have_pending_ && !decode_next()) {
                break; // end of file: keep the last frame we have
            }
            if (pending_time_ > seconds + 1e-6 && any) {
                break; // `frame_` is the one on screen at `seconds`
            }
            std::swap(frame_, pending_);
            current_ = pending_time_;
            have_current_ = true;
            have_pending_ = false;
            any = true;
            if (current_ > seconds + 1e-6) {
                break; // a seek landed after `seconds` (first frame): show it rather than nothing
            }
        }
        if (!have_current_) {
            return false;
        }
        return convert(out, max_width, max_height);
    }

private:
    bool seek(double seconds) {
        const auto target = static_cast<std::int64_t>((seconds + start_) / time_base_);
        if (av_seek_frame(format_, stream_, target, AVSEEK_FLAG_BACKWARD) < 0 &&
            av_seek_frame(format_, stream_, 0, AVSEEK_FLAG_BACKWARD) < 0) {
            return false;
        }
        avcodec_flush_buffers(codec_);
        have_current_ = false;
        have_pending_ = false;
        eof_ = false;
        return true;
    }

    /// Decodes the next frame into `pending_`; false at the end of the stream or on error.
    bool decode_next() {
        while (true) {
            const int rc = avcodec_receive_frame(codec_, pending_);
            if (rc == 0) {
                const std::int64_t pts =
                    pending_->best_effort_timestamp != AV_NOPTS_VALUE ? pending_->best_effort_timestamp : pending_->pts;
                pending_time_ = pts != AV_NOPTS_VALUE ? static_cast<double>(pts) * time_base_ - start_
                                                      : (have_current_ ? current_ + 0.04 : 0.0);
                have_pending_ = true;
                return true;
            }
            if (rc == AVERROR_EOF) {
                return false;
            }
            if (rc != AVERROR(EAGAIN)) {
                return false;
            }
            if (eof_) {
                return false;
            }
            // Feed one more packet of our stream.
            while (true) {
                const int rd = av_read_frame(format_, packet_);
                if (rd < 0) {
                    eof_ = true;
                    avcodec_send_packet(codec_, nullptr); // drain
                    break;
                }
                if (packet_->stream_index == stream_) {
                    const int sent = avcodec_send_packet(codec_, packet_);
                    av_packet_unref(packet_);
                    if (sent < 0 && sent != AVERROR(EAGAIN)) {
                        return false;
                    }
                    break;
                }
                av_packet_unref(packet_);
            }
        }
    }

    bool convert(VideoFrame& out, int max_width, int max_height) {
        int w = 0;
        int h = 0;
        fit_video_size(frame_->width, frame_->height, max_width, max_height, w, h);
        sws_ = sws_getCachedContext(sws_, frame_->width, frame_->height, static_cast<AVPixelFormat>(frame_->format),
                                    w, h, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (sws_ == nullptr) {
            return false;
        }
        out.rgba.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U);
        std::uint8_t* dst[4] = {out.rgba.data(), nullptr, nullptr, nullptr};
        int dst_stride[4] = {w * 4, 0, 0, 0};
        sws_scale(sws_, frame_->data, frame_->linesize, 0, frame_->height, dst, dst_stride);
        out.width = w;
        out.height = h;
        out.seconds = current_;
        return true;
    }

    AVFormatContext* format_ = nullptr;
    AVCodecContext* codec_ = nullptr;
    AVFrame* frame_ = nullptr;   ///< the frame on screen (time `current_`)
    AVFrame* pending_ = nullptr; ///< the next decoded frame (time `pending_time_`)
    AVPacket* packet_ = nullptr;
    SwsContext* sws_ = nullptr;
    int stream_ = -1;
    double time_base_ = 0.0;
    double start_ = 0.0;
    double current_ = 0.0;
    double pending_time_ = 0.0;
    bool have_current_ = false;
    bool have_pending_ = false;
    bool eof_ = false;
    VideoInfo info_;
};

} // namespace

bool VideoDecoder::available() noexcept { return true; }

std::unique_ptr<VideoDecoder> VideoDecoder::open(const std::filesystem::path& path, std::string* error) {
    auto decoder = std::make_unique<FfmpegVideoDecoder>();
    std::string message;
    if (!decoder->open(path, message)) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return nullptr;
    }
    return decoder;
}

#else

bool VideoDecoder::available() noexcept { return false; }

std::unique_ptr<VideoDecoder> VideoDecoder::open(const std::filesystem::path&, std::string* error) {
    if (error != nullptr) {
        *error = "this build of Baccan Studio has no video support (it needs FFmpeg with libswscale)";
    }
    return nullptr;
}

#endif

} // namespace baccan::core

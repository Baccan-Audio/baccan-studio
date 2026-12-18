#include "core/video_encoder.hpp"

#include <algorithm>
#include <memory>
#include <system_error>
#include <vector>

#if defined(BACCAN_HAVE_FFMPEG) && defined(BACCAN_HAVE_SWSCALE)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}
#endif

namespace baccan::core {

#if !defined(BACCAN_HAVE_FFMPEG) || !defined(BACCAN_HAVE_SWSCALE)

bool video_export_available() noexcept { return false; }
std::string video_encoder_name() { return {}; }
bool write_mp4(const std::filesystem::path&, const VideoEncodeOptions&, std::size_t, const VideoFrameSource&,
               const float*, const float*, std::size_t, std::uint32_t, std::string& error) {
    error = "this build has no FFmpeg with libswscale, which video export needs";
    return false;
}

#else

namespace {

const AVCodec* find_video_encoder() {
    for (const char* name : {"libx264", "libopenh264"}) {
        if (const AVCodec* c = avcodec_find_encoder_by_name(name)) {
            return c;
        }
    }
    return avcodec_find_encoder(AV_CODEC_ID_MPEG4); // FFmpeg's own: always there, larger files
}

struct CodecCtxDeleter {
    void operator()(AVCodecContext* c) const noexcept { avcodec_free_context(&c); }
};
struct FrameDeleter {
    void operator()(AVFrame* f) const noexcept { av_frame_free(&f); }
};
struct PacketDeleter {
    void operator()(AVPacket* p) const noexcept { av_packet_free(&p); }
};
struct SwsDeleter {
    void operator()(SwsContext* s) const noexcept { sws_freeContext(s); }
};
struct OutDeleter {
    void operator()(AVFormatContext* c) const noexcept {
        if (c != nullptr) {
            if ((c->oformat->flags & AVFMT_NOFILE) == 0 && c->pb != nullptr) {
                avio_closep(&c->pb);
            }
            avformat_free_context(c);
        }
    }
};
using CodecCtx = std::unique_ptr<AVCodecContext, CodecCtxDeleter>;
using Frame = std::unique_ptr<AVFrame, FrameDeleter>;
using Packet = std::unique_ptr<AVPacket, PacketDeleter>;
using Sws = std::unique_ptr<SwsContext, SwsDeleter>;

std::string av_error(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, buf, sizeof(buf));
    return buf;
}

/// Sends `frame` (nullptr: flush) to `enc` and writes every packet it gives back.
bool drain(AVFormatContext* out, AVCodecContext* enc, AVStream* st, AVFrame* frame, AVPacket* pkt,
           std::string& error) {
    int ret = avcodec_send_frame(enc, frame);
    if (ret < 0 && ret != AVERROR_EOF) {
        error = "the encoder refused a frame: " + av_error(ret);
        return false;
    }
    while (true) {
        ret = avcodec_receive_packet(enc, pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            return true;
        }
        if (ret < 0) {
            error = "encoding failed: " + av_error(ret);
            return false;
        }
        av_packet_rescale_ts(pkt, enc->time_base, st->time_base);
        pkt->stream_index = st->index;
        ret = av_interleaved_write_frame(out, pkt);
        if (ret < 0) {
            error = "the file could not be written: " + av_error(ret);
            return false;
        }
    }
}

} // namespace

bool video_export_available() noexcept {
    return find_video_encoder() != nullptr && avcodec_find_encoder(AV_CODEC_ID_AAC) != nullptr &&
           av_guess_format("mp4", nullptr, nullptr) != nullptr;
}

std::string video_encoder_name() {
    const AVCodec* c = find_video_encoder();
    return c != nullptr ? std::string(c->name) : std::string{};
}

bool write_mp4(const std::filesystem::path& path, const VideoEncodeOptions& o, std::size_t frame_count,
               const VideoFrameSource& source, const float* left, const float* right, std::size_t audio_frames,
               std::uint32_t sample_rate, std::string& error) {
    av_log_set_level(AV_LOG_ERROR);
    if (o.width < 16 || o.height < 16 || o.width > 7680 || o.height > 4320 || (o.width % 2) != 0 ||
        (o.height % 2) != 0 || o.fps < 1 || o.fps > 120) {
        error = "the size must be even, 16x16 to 7680x4320, and the frame rate 1 to 120";
        return false;
    }
    if (frame_count == 0 || !source) {
        error = "there is nothing to render";
        return false;
    }
    const AVCodec* vcodec = find_video_encoder();
    const AVCodec* acodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (vcodec == nullptr || acodec == nullptr) {
        error = "this FFmpeg has no H.264 / MPEG-4 or AAC encoder";
        return false;
    }

    AVFormatContext* raw_out = nullptr;
    if (avformat_alloc_output_context2(&raw_out, nullptr, "mp4", nullptr) < 0 || raw_out == nullptr) {
        error = "FFmpeg cannot write MP4 files";
        return false;
    }
    std::unique_ptr<AVFormatContext, OutDeleter> out(raw_out);
    const bool global_header = (out->oformat->flags & AVFMT_GLOBALHEADER) != 0;

    // Picture.
    CodecCtx venc(avcodec_alloc_context3(vcodec));
    if (!venc) {
        error = "out of memory";
        return false;
    }
    venc->width = o.width;
    venc->height = o.height;
    venc->time_base = AVRational{1, o.fps};
    venc->framerate = AVRational{o.fps, 1};
    venc->pix_fmt = AV_PIX_FMT_YUV420P;
    venc->gop_size = o.fps * 2;
    venc->color_range = AVCOL_RANGE_MPEG;
    venc->colorspace = AVCOL_SPC_BT709;
    venc->color_primaries = AVCOL_PRI_BT709;
    venc->color_trc = AVCOL_TRC_BT709;
    if (global_header) {
        venc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    AVDictionary* vopts = nullptr;
    const std::string name = vcodec->name;
    if (name == "libx264") {
        av_dict_set(&vopts, "preset", "medium", 0);
        av_dict_set(&vopts, "crf", std::to_string(std::clamp(o.quality, 0, 51)).c_str(), 0);
        av_dict_set(&vopts, "profile", "high", 0);
    } else {
        // Bit rate for the others: about 0.12 bit per pixel per frame (good for moving graphics).
        venc->bit_rate = static_cast<std::int64_t>(0.12 * o.width * o.height * o.fps);
        if (name == "mpeg4") {
            venc->max_b_frames = 2;
        }
    }
    int ret = avcodec_open2(venc.get(), vcodec, &vopts);
    av_dict_free(&vopts);
    if (ret < 0) {
        error = "the video encoder (" + name + ") could not start: " + av_error(ret);
        return false;
    }
    AVStream* vst = avformat_new_stream(out.get(), nullptr);
    if (vst == nullptr || avcodec_parameters_from_context(vst->codecpar, venc.get()) < 0) {
        error = "out of memory";
        return false;
    }
    vst->time_base = venc->time_base;
    vst->avg_frame_rate = venc->framerate;

    // Sound.
    const bool has_audio = left != nullptr && right != nullptr && audio_frames > 0 && sample_rate >= 8000;
    CodecCtx aenc;
    AVStream* ast = nullptr;
    if (has_audio) {
        aenc.reset(avcodec_alloc_context3(acodec));
        if (!aenc) {
            error = "out of memory";
            return false;
        }
        aenc->sample_fmt = AV_SAMPLE_FMT_FLTP; // FFmpeg's AAC encoder takes planar float
        aenc->sample_rate = static_cast<int>(sample_rate);
        av_channel_layout_default(&aenc->ch_layout, 2);
        aenc->bit_rate = static_cast<std::int64_t>(std::clamp(o.audio_kbps, 64, 512)) * 1000;
        aenc->time_base = AVRational{1, aenc->sample_rate};
        if (global_header) {
            aenc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        ret = avcodec_open2(aenc.get(), acodec, nullptr);
        if (ret < 0) {
            error = "the AAC encoder could not start: " + av_error(ret);
            return false;
        }
        ast = avformat_new_stream(out.get(), nullptr);
        if (ast == nullptr || avcodec_parameters_from_context(ast->codecpar, aenc.get()) < 0) {
            error = "out of memory";
            return false;
        }
        ast->time_base = aenc->time_base;
    }

    AVDictionary* io_opts = nullptr;
    av_dict_set(&io_opts, "protocol_whitelist", "file", 0);
    const std::string url = "file:" + path.string(); // never a network destination
    out->url = av_strdup(url.c_str()); // +faststart opens the file again by this name
    ret = avio_open2(&out->pb, url.c_str(), AVIO_FLAG_WRITE, nullptr, &io_opts);
    av_dict_free(&io_opts);
    if (ret < 0) {
        error = "the file could not be created: " + path.string();
        return false;
    }
    AVDictionary* mux_opts = nullptr;
    av_dict_set(&mux_opts, "movflags", "+faststart", 0); // plays while it downloads
    ret = avformat_write_header(out.get(), &mux_opts);
    av_dict_free(&mux_opts);
    if (ret < 0) {
        error = "the MP4 header could not be written: " + av_error(ret);
        return false;
    }

    const auto fail_and_remove = [&]() {
        out.reset();
        std::error_code ec;
        std::filesystem::remove(path, ec);
        return false;
    };

    Frame vframe(av_frame_alloc());
    Packet pkt(av_packet_alloc());
    if (!vframe || !pkt) {
        error = "out of memory";
        return fail_and_remove();
    }
    vframe->format = AV_PIX_FMT_YUV420P;
    vframe->width = o.width;
    vframe->height = o.height;
    vframe->color_range = AVCOL_RANGE_MPEG;
    vframe->colorspace = AVCOL_SPC_BT709;
    if (av_frame_get_buffer(vframe.get(), 0) < 0) {
        error = "out of memory";
        return fail_and_remove();
    }
    Sws sws(sws_getContext(o.width, o.height, AV_PIX_FMT_RGB24, o.width, o.height, AV_PIX_FMT_YUV420P,
                           SWS_BICUBIC, nullptr, nullptr, nullptr));
    if (!sws) {
        error = "the colour converter could not start";
        return fail_and_remove();
    }
    {
        // RGB (full range) to BT.709 limited-range YUV, matching what the stream says it is.
        const int* coeffs = sws_getCoefficients(SWS_CS_ITU709);
        sws_setColorspaceDetails(sws.get(), coeffs, 1, coeffs, 0, 0, 1 << 16, 1 << 16);
    }

    Frame aframe;
    int audio_chunk = 1024;
    if (has_audio) {
        aframe.reset(av_frame_alloc());
        audio_chunk = aenc->frame_size > 0 ? aenc->frame_size : 1024;
        aframe->format = AV_SAMPLE_FMT_FLTP;
        aframe->sample_rate = aenc->sample_rate;
        aframe->nb_samples = audio_chunk;
        av_channel_layout_default(&aframe->ch_layout, 2);
        if (av_frame_get_buffer(aframe.get(), 0) < 0) {
            error = "out of memory";
            return fail_and_remove();
        }
    }
    std::size_t audio_sent = 0;
    // Sends the sound up to `until` frames (the end: a final partial chunk, padded with silence).
    const auto send_audio = [&](std::size_t until) {
        until = std::min(until, audio_frames);
        while (audio_sent < until && (until - audio_sent >= static_cast<std::size_t>(audio_chunk) || until == audio_frames)) {
            if (av_frame_make_writable(aframe.get()) < 0) {
                error = "out of memory";
                return false;
            }
            const std::size_t n = std::min<std::size_t>(static_cast<std::size_t>(audio_chunk), audio_frames - audio_sent);
            auto* l = reinterpret_cast<float*>(aframe->data[0]);
            auto* r = reinterpret_cast<float*>(aframe->data[1]);
            std::copy(left + audio_sent, left + audio_sent + n, l);
            std::copy(right + audio_sent, right + audio_sent + n, r);
            std::fill(l + n, l + audio_chunk, 0.0F);
            std::fill(r + n, r + audio_chunk, 0.0F);
            aframe->pts = static_cast<std::int64_t>(audio_sent);
            audio_sent += n;
            if (!drain(out.get(), aenc.get(), ast, aframe.get(), pkt.get(), error)) {
                return false;
            }
        }
        return true;
    };

    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(o.width) * static_cast<std::size_t>(o.height) * 3U);
    for (std::size_t i = 0; i < frame_count; ++i) {
        if (!source(i, rgb.data())) {
            error = "cancelled";
            return fail_and_remove();
        }
        if (av_frame_make_writable(vframe.get()) < 0) {
            error = "out of memory";
            return fail_and_remove();
        }
        const std::uint8_t* src[1] = {rgb.data()};
        const int stride[1] = {o.width * 3};
        sws_scale(sws.get(), src, stride, 0, o.height, vframe->data, vframe->linesize);
        vframe->pts = static_cast<std::int64_t>(i);
        if (!drain(out.get(), venc.get(), vst, vframe.get(), pkt.get(), error)) {
            return fail_and_remove();
        }
        if (has_audio) {
            const auto until = static_cast<std::size_t>(static_cast<double>(i + 1) * sample_rate / o.fps);
            if (!send_audio(until)) {
                return fail_and_remove();
            }
        }
    }
    if (has_audio && (!send_audio(audio_frames) || !drain(out.get(), aenc.get(), ast, nullptr, pkt.get(), error))) {
        return fail_and_remove();
    }
    if (!drain(out.get(), venc.get(), vst, nullptr, pkt.get(), error)) {
        return fail_and_remove();
    }
    ret = av_write_trailer(out.get());
    if (ret < 0) {
        error = "the MP4 file could not be finished: " + av_error(ret);
        return fail_and_remove();
    }
    return true;
}

#endif

} // namespace baccan::core

#include "core/audio_codecs.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

#ifdef BACCAN_HAVE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
}
#endif

namespace baccan::core {

const std::vector<AudioExportFormatInfo>& audio_export_formats() {
    static const std::vector<AudioExportFormatInfo> kFormats{
        {AudioExportFormat::Wav16, "WAV 16-bit", ".wav", false},
        {AudioExportFormat::Wav24, "WAV 24-bit", ".wav", false},
        {AudioExportFormat::WavFloat32, "WAV 32-bit float", ".wav", false},
        {AudioExportFormat::Flac, "FLAC (lossless)", ".flac", false},
        {AudioExportFormat::OggVorbis, "Ogg Vorbis", ".ogg", true},
        {AudioExportFormat::Opus, "Opus", ".opus", true},
        {AudioExportFormat::Mp3, "MP3", ".mp3", true},
        {AudioExportFormat::Aac, "AAC (M4A)", ".m4a", true},
    };
    return kFormats;
}

const AudioExportFormatInfo& audio_export_info(AudioExportFormat format) {
    for (const auto& info : audio_export_formats()) {
        if (info.format == format) {
            return info;
        }
    }
    return audio_export_formats().front();
}

const std::vector<std::string>& ffmpeg_input_extensions() {
    // Audio formats worth listing in file pickers; FFmpeg itself probes the real content.
    static const std::vector<std::string> kExt{
        ".m4a", ".aac", ".mp4", ".m4b", ".mov", ".mkv", ".mka", ".webm", ".opus", ".wma",
        ".aif", ".aiff", ".aifc", ".caf", ".wv", ".ape", ".tta", ".ac3", ".eac3", ".dts",
        ".amr", ".3gp", ".mp2", ".mpa", ".au", ".snd", ".w64", ".rf64", ".voc", ".spx",
        ".mpc", ".tak", ".oma", ".wav", ".mp3", ".flac", ".ogg", ".oga"};
    return kExt;
}

std::optional<AudioExportFormat> audio_export_format_for_path(const std::filesystem::path& path) {
    std::string ext = path.extension().string();
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".wav") {
        return AudioExportFormat::Wav16;
    }
    for (const auto& info : audio_export_formats()) {
        if (ext == info.extension) {
            return info.format;
        }
    }
    if (ext == ".oga") {
        return AudioExportFormat::OggVorbis;
    }
    return std::nullopt;
}

std::uint32_t audio_export_sample_rate(AudioExportFormat format, std::uint32_t requested) {
    const auto nearest = [requested](std::initializer_list<std::uint32_t> allowed) {
        std::uint32_t best = *allowed.begin();
        std::uint32_t best_diff = ~0U;
        for (const std::uint32_t r : allowed) {
            const std::uint32_t diff = r > requested ? r - requested : requested - r;
            if (diff < best_diff || (diff == best_diff && r < best)) {
                best = r;
                best_diff = diff;
            }
        }
        return best;
    };
    switch (format) {
    case AudioExportFormat::Opus:
        return nearest({8000U, 12000U, 16000U, 24000U, 48000U});
    case AudioExportFormat::Mp3:
        return nearest({8000U, 11025U, 12000U, 16000U, 22050U, 24000U, 32000U, 44100U, 48000U});
    case AudioExportFormat::Aac:
        return nearest({8000U, 11025U, 12000U, 16000U, 22050U, 24000U, 32000U, 44100U, 48000U,
                        64000U, 88200U, 96000U});
    default:
        return requested;
    }
}

#ifdef BACCAN_HAVE_FFMPEG

namespace {

struct FormatCtxDeleter {
    void operator()(AVFormatContext* c) const noexcept { avformat_close_input(&c); }
};
struct CodecCtxDeleter {
    void operator()(AVCodecContext* c) const noexcept { avcodec_free_context(&c); }
};
struct SwrDeleter {
    void operator()(SwrContext* s) const noexcept { swr_free(&s); }
};
struct FrameDeleter {
    void operator()(AVFrame* f) const noexcept { av_frame_free(&f); }
};
struct PacketDeleter {
    void operator()(AVPacket* p) const noexcept { av_packet_free(&p); }
};
using FormatCtx = std::unique_ptr<AVFormatContext, FormatCtxDeleter>;
using CodecCtx = std::unique_ptr<AVCodecContext, CodecCtxDeleter>;
using Swr = std::unique_ptr<SwrContext, SwrDeleter>;
using Frame = std::unique_ptr<AVFrame, FrameDeleter>;
using Packet = std::unique_ptr<AVPacket, PacketDeleter>;

constexpr std::size_t kMaxDecodedFrames = 48000ULL * 3600ULL * 2ULL; // two hours at 48 kHz

/// Appends the converted samples of one decoded frame (or the swr flush when `frame` is null).
bool convert_into(SwrContext* swr, const AVFrame* frame, std::vector<float>& l,
                  std::vector<float>& r) {
    const int in_samples = frame != nullptr ? frame->nb_samples : 0;
    const int out_cap = swr_get_out_samples(swr, in_samples) + 256;
    if (out_cap <= 0) {
        return true;
    }
    const std::size_t old = l.size();
    l.resize(old + static_cast<std::size_t>(out_cap));
    r.resize(old + static_cast<std::size_t>(out_cap));
    uint8_t* out[2] = {reinterpret_cast<uint8_t*>(l.data() + old),
                       reinterpret_cast<uint8_t*>(r.data() + old)};
    const int got = swr_convert(swr, out, out_cap,
                                frame != nullptr
                                    ? const_cast<const uint8_t**>(frame->extended_data) // NOLINT
                                    : nullptr,
                                in_samples);
    if (got < 0) {
        l.resize(old);
        r.resize(old);
        return false;
    }
    l.resize(old + static_cast<std::size_t>(got));
    r.resize(old + static_cast<std::size_t>(got));
    return l.size() <= kMaxDecodedFrames;
}

const AVCodec* find_encoder_for(AudioExportFormat format) {
    switch (format) {
    case AudioExportFormat::Flac:
        return avcodec_find_encoder(AV_CODEC_ID_FLAC);
    case AudioExportFormat::OggVorbis: {
        const AVCodec* c = avcodec_find_encoder_by_name("libvorbis");
        return c != nullptr ? c : avcodec_find_encoder(AV_CODEC_ID_VORBIS);
    }
    case AudioExportFormat::Opus: {
        const AVCodec* c = avcodec_find_encoder_by_name("libopus");
        return c != nullptr ? c : avcodec_find_encoder(AV_CODEC_ID_OPUS);
    }
    case AudioExportFormat::Mp3: {
        const AVCodec* c = avcodec_find_encoder_by_name("libmp3lame");
        return c != nullptr ? c : avcodec_find_encoder(AV_CODEC_ID_MP3);
    }
    case AudioExportFormat::Aac:
        return avcodec_find_encoder(AV_CODEC_ID_AAC);
    default:
        return nullptr;
    }
}

AVSampleFormat pick_sample_format(const AVCodec* codec, AudioExportFormat format) {
    const AVSampleFormat* fmts = nullptr;
    int count = 0;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
    if (avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0,
                                     reinterpret_cast<const void**>(&fmts), &count) < 0) {
        fmts = nullptr;
    }
#else
    fmts = codec->sample_fmts;
    if (fmts != nullptr) {
        while (fmts[count] != AV_SAMPLE_FMT_NONE) {
            ++count;
        }
    }
#endif
    if (fmts == nullptr || count == 0) {
        return AV_SAMPLE_FMT_FLTP;
    }
    // FLAC: prefer 32-bit integers (24-bit content); otherwise float, then the first one offered.
    const auto has = [&](AVSampleFormat f) {
        for (int i = 0; i < count; ++i) {
            if (fmts[i] == f) {
                return true;
            }
        }
        return false;
    };
    if (format == AudioExportFormat::Flac) {
        if (has(AV_SAMPLE_FMT_S32)) {
            return AV_SAMPLE_FMT_S32;
        }
    }
    for (const AVSampleFormat f : {AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_S32P,
                                   AV_SAMPLE_FMT_S32, AV_SAMPLE_FMT_S16P, AV_SAMPLE_FMT_S16}) {
        if (has(f)) {
            return f;
        }
    }
    return fmts[0];
}

} // namespace

namespace {
void quiet_ffmpeg_logs() {
    static const bool once = [] {
        av_log_set_level(AV_LOG_ERROR); // priming / padding notices are not errors
        return true;
    }();
    (void)once;
}
} // namespace

bool ffmpeg_available() noexcept {
    return true;
}

std::shared_ptr<AudioClipBuffer> decode_audio_with_ffmpeg(const std::filesystem::path& path) {
    quiet_ffmpeg_logs();
    AVFormatContext* raw_fmt = nullptr;
    std::error_code file_error;
    if (!std::filesystem::is_regular_file(path, file_error)) {
        return nullptr;
    }
    // A playlist-like file could name URLs: nothing but local files may be opened.
    AVDictionary* options = nullptr;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    const std::string url = "file:" + path.string(); // a ':' in a name is not a protocol
    const int opened = avformat_open_input(&raw_fmt, url.c_str(), nullptr, &options);
    av_dict_free(&options);
    if (opened < 0) {
        return nullptr;
    }
    FormatCtx fmt(raw_fmt);
    if (avformat_find_stream_info(fmt.get(), nullptr) < 0) {
        return nullptr;
    }
    const AVCodec* decoder = nullptr;
    const int stream_idx = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
    if (stream_idx < 0 || decoder == nullptr) {
        return nullptr;
    }
    const AVStream* stream = fmt->streams[stream_idx];
    CodecCtx ctx(avcodec_alloc_context3(decoder));
    if (!ctx || avcodec_parameters_to_context(ctx.get(), stream->codecpar) < 0 ||
        avcodec_open2(ctx.get(), decoder, nullptr) < 0) {
        return nullptr;
    }
    if (ctx->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC && ctx->ch_layout.nb_channels > 0) {
        av_channel_layout_default(&ctx->ch_layout, ctx->ch_layout.nb_channels);
    }
    if (ctx->sample_rate <= 0 || ctx->ch_layout.nb_channels <= 0) {
        return nullptr;
    }

    AVChannelLayout stereo{};
    av_channel_layout_default(&stereo, 2);
    SwrContext* raw_swr = nullptr;
    if (swr_alloc_set_opts2(&raw_swr, &stereo, AV_SAMPLE_FMT_FLTP, ctx->sample_rate,
                            &ctx->ch_layout, ctx->sample_fmt, ctx->sample_rate, 0, nullptr) < 0) {
        return nullptr;
    }
    Swr swr(raw_swr);
    if (swr_init(swr.get()) < 0) {
        return nullptr;
    }

    Packet packet(av_packet_alloc());
    Frame frame(av_frame_alloc());
    if (!packet || !frame) {
        return nullptr;
    }
    auto buf = std::make_shared<AudioClipBuffer>();
    buf->sample_rate = static_cast<std::uint32_t>(ctx->sample_rate);

    const auto drain = [&]() {
        while (true) {
            const int r = avcodec_receive_frame(ctx.get(), frame.get());
            if (r < 0) {
                return r == AVERROR(EAGAIN) || r == AVERROR_EOF;
            }
            const bool ok = convert_into(swr.get(), frame.get(), buf->samples_l, buf->samples_r);
            av_frame_unref(frame.get());
            if (!ok) {
                return false;
            }
        }
    };

    bool ok = true;
    while (ok && av_read_frame(fmt.get(), packet.get()) >= 0) {
        if (packet->stream_index == stream_idx) {
            ok = avcodec_send_packet(ctx.get(), packet.get()) >= 0 && drain();
        }
        av_packet_unref(packet.get());
    }
    if (ok) {
        (void)avcodec_send_packet(ctx.get(), nullptr); // flush
        ok = drain();
    }
    if (ok) {
        (void)convert_into(swr.get(), nullptr, buf->samples_l, buf->samples_r); // swr tail
    }
    if (!ok || buf->frame_count() == 0) {
        return nullptr;
    }
    const std::size_t n = buf->frame_count();
    buf->samples_l.resize(n);
    buf->samples_r.resize(n);
    return buf;
}

bool audio_export_available(AudioExportFormat format) {
    switch (format) {
    case AudioExportFormat::Wav16:
    case AudioExportFormat::Wav24:
    case AudioExportFormat::WavFloat32:
        return true;
    default:
        return find_encoder_for(format) != nullptr;
    }
}

namespace {

/// Encodes the whole stereo signal with FFmpeg into `path` (format guessed from the extension).
bool encode_with_ffmpeg(const std::filesystem::path& path, const float* left, const float* right,
                        std::size_t frames, std::uint32_t in_rate, AudioExportFormat format,
                        int kbps) {
    quiet_ffmpeg_logs();
    const AVCodec* codec = find_encoder_for(format);
    if (codec == nullptr || frames == 0) {
        return false;
    }
    const std::uint32_t out_rate = audio_export_sample_rate(format, in_rate);

    AVFormatContext* raw_out = nullptr;
    if (avformat_alloc_output_context2(&raw_out, nullptr, nullptr, path.string().c_str()) < 0 ||
        raw_out == nullptr) {
        return false;
    }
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
    std::unique_ptr<AVFormatContext, OutDeleter> out(raw_out);

    CodecCtx enc(avcodec_alloc_context3(codec));
    if (!enc) {
        return false;
    }
    enc->sample_fmt = pick_sample_format(codec, format);
    enc->sample_rate = static_cast<int>(out_rate);
    av_channel_layout_default(&enc->ch_layout, 2);
    if (format == AudioExportFormat::Flac && enc->sample_fmt == AV_SAMPLE_FMT_S32) {
        enc->bits_per_raw_sample = 24;
    }
    if (codec->id != AV_CODEC_ID_FLAC) {
        const int rate_kbps = kbps > 0 ? kbps : (format == AudioExportFormat::Opus ? 160 : 192);
        enc->bit_rate = static_cast<int64_t>(rate_kbps) * 1000;
    }
    if ((out->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
        enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    AVStream* st = avformat_new_stream(out.get(), nullptr);
    if (st == nullptr || avcodec_open2(enc.get(), codec, nullptr) < 0 ||
        avcodec_parameters_from_context(st->codecpar, enc.get()) < 0) {
        return false;
    }
    st->time_base = AVRational{1, enc->sample_rate};
    if ((out->oformat->flags & AVFMT_NOFILE) == 0) {
        AVDictionary* options = nullptr;
        av_dict_set(&options, "protocol_whitelist", "file", 0);
        const std::string url = "file:" + path.string(); // never a network destination
        const int opened = avio_open2(&out->pb, url.c_str(), AVIO_FLAG_WRITE, nullptr, &options);
        av_dict_free(&options);
        if (opened < 0) {
            return false;
        }
    }
    if (avformat_write_header(out.get(), nullptr) < 0) {
        return false;
    }

    // Stage 1: resample the whole signal to the output rate (float planar), if needed.
    std::vector<float> rl;
    std::vector<float> rr;
    const float* src_l = left;
    const float* src_r = right;
    std::size_t total = frames;
    if (out_rate != in_rate) {
        AVChannelLayout stereo{};
        av_channel_layout_default(&stereo, 2);
        SwrContext* raw = nullptr;
        if (swr_alloc_set_opts2(&raw, &stereo, AV_SAMPLE_FMT_FLTP, static_cast<int>(out_rate),
                                &stereo, AV_SAMPLE_FMT_FLTP, static_cast<int>(in_rate), 0,
                                nullptr) < 0) {
            return false;
        }
        Swr rs(raw);
        if (swr_init(rs.get()) < 0) {
            return false;
        }
        const auto cap = static_cast<std::size_t>(
            swr_get_out_samples(rs.get(), static_cast<int>(frames)) + 4096);
        rl.assign(cap, 0.0F);
        rr.assign(cap, 0.0F);
        const uint8_t* in[2] = {reinterpret_cast<const uint8_t*>(left),
                                reinterpret_cast<const uint8_t*>(right)};
        uint8_t* outp[2] = {reinterpret_cast<uint8_t*>(rl.data()),
                            reinterpret_cast<uint8_t*>(rr.data())};
        int got = swr_convert(rs.get(), outp, static_cast<int>(cap), in, static_cast<int>(frames));
        if (got < 0) {
            return false;
        }
        total = static_cast<std::size_t>(got);
        uint8_t* tail[2] = {reinterpret_cast<uint8_t*>(rl.data() + total),
                            reinterpret_cast<uint8_t*>(rr.data() + total)};
        const int rest = swr_convert(rs.get(), tail, static_cast<int>(cap - total), nullptr, 0);
        if (rest > 0) {
            total += static_cast<std::size_t>(rest);
        }
        src_l = rl.data();
        src_r = rr.data();
    }

    // Stage 2: convert to the encoder's sample format chunk by chunk (same rate, no delay).
    AVChannelLayout stereo{};
    av_channel_layout_default(&stereo, 2);
    SwrContext* raw_fmt = nullptr;
    if (swr_alloc_set_opts2(&raw_fmt, &enc->ch_layout, enc->sample_fmt, enc->sample_rate, &stereo,
                            AV_SAMPLE_FMT_FLTP, enc->sample_rate, 0, nullptr) < 0) {
        return false;
    }
    Swr to_enc(raw_fmt);
    if (swr_init(to_enc.get()) < 0) {
        return false;
    }

    Packet pkt(av_packet_alloc());
    Frame frame(av_frame_alloc());
    if (!pkt || !frame) {
        return false;
    }
    const int chunk = enc->frame_size > 0 ? enc->frame_size : 4096;
    frame->format = enc->sample_fmt;
    frame->sample_rate = enc->sample_rate;
    av_channel_layout_copy(&frame->ch_layout, &enc->ch_layout);

    const auto write_packets = [&]() {
        while (true) {
            const int r = avcodec_receive_packet(enc.get(), pkt.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
                return true;
            }
            if (r < 0) {
                return false;
            }
            av_packet_rescale_ts(pkt.get(), enc->time_base, st->time_base);
            pkt->stream_index = st->index;
            if (av_interleaved_write_frame(out.get(), pkt.get()) < 0) {
                return false;
            }
        }
    };

    std::vector<float> pad_l(static_cast<std::size_t>(chunk));
    std::vector<float> pad_r(static_cast<std::size_t>(chunk));
    std::int64_t pts = 0;
    for (std::size_t pos = 0; pos < total; pos += static_cast<std::size_t>(chunk)) {
        const auto n = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(chunk), total - pos));
        // Full-size frames only (some encoders reject short ones): pad the last with silence.
        std::fill(pad_l.begin(), pad_l.end(), 0.0F);
        std::fill(pad_r.begin(), pad_r.end(), 0.0F);
        std::memcpy(pad_l.data(), src_l + pos, static_cast<std::size_t>(n) * sizeof(float));
        std::memcpy(pad_r.data(), src_r + pos, static_cast<std::size_t>(n) * sizeof(float));
        frame->nb_samples = chunk;
        if (av_frame_get_buffer(frame.get(), 0) < 0 || av_frame_make_writable(frame.get()) < 0) {
            return false;
        }
        const uint8_t* in[2] = {reinterpret_cast<const uint8_t*>(pad_l.data()),
                                reinterpret_cast<const uint8_t*>(pad_r.data())};
        if (swr_convert(to_enc.get(), frame->extended_data, chunk, in, chunk) < 0) {
            return false;
        }
        frame->pts = pts;
        pts += chunk;
        if (avcodec_send_frame(enc.get(), frame.get()) < 0 || !write_packets()) {
            return false;
        }
        av_frame_unref(frame.get());
        frame->format = enc->sample_fmt;
        frame->sample_rate = enc->sample_rate;
        av_channel_layout_copy(&frame->ch_layout, &enc->ch_layout);
    }
    (void)avcodec_send_frame(enc.get(), nullptr);
    if (!write_packets()) {
        return false;
    }
    return av_write_trailer(out.get()) >= 0;
}

} // namespace

#else // !BACCAN_HAVE_FFMPEG

bool ffmpeg_available() noexcept {
    return false;
}

std::shared_ptr<AudioClipBuffer> decode_audio_with_ffmpeg(const std::filesystem::path&) {
    return nullptr;
}

bool audio_export_available(AudioExportFormat format) {
    return format == AudioExportFormat::Wav16 || format == AudioExportFormat::Wav24 ||
           format == AudioExportFormat::WavFloat32;
}

#endif // BACCAN_HAVE_FFMPEG

bool write_audio_file(const std::filesystem::path& path, const float* left, const float* right,
                      std::size_t frame_count, std::uint32_t sample_rate, AudioExportFormat format,
                      int lossy_kbps) {
    switch (format) {
    case AudioExportFormat::Wav16:
        return write_wav_file(path, left, right, frame_count, sample_rate, WavBitDepth::Pcm16);
    case AudioExportFormat::Wav24:
        return write_wav_file(path, left, right, frame_count, sample_rate, WavBitDepth::Pcm24);
    case AudioExportFormat::WavFloat32:
        return write_wav_file(path, left, right, frame_count, sample_rate, WavBitDepth::Float32);
    default:
        break;
    }
    if (left == nullptr || right == nullptr || frame_count == 0 || sample_rate == 0) {
        return false;
    }
    if (path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
    }
#ifdef BACCAN_HAVE_FFMPEG
    return encode_with_ffmpeg(path, left, right, frame_count, sample_rate, format, lossy_kbps);
#else
    (void)lossy_kbps;
    return false;
#endif
}

} // namespace baccan::core

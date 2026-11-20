#include "core/wav_io.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <string>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

#include <dr_flac.h>
#include <dr_mp3.h>
#define STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.c>

namespace baccan::core {

namespace {

std::uint16_t read_u16_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                      (static_cast<std::uint16_t>(p[1]) << 8U));
}

std::uint32_t read_u32_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) | (static_cast<std::uint32_t>(p[3]) << 24U);
}

void write_u16_le(std::ostream& out, std::uint16_t v) {
    const std::array<char, 2> bytes{{
        static_cast<char>(v & 0xFFU),
        static_cast<char>((v >> 8U) & 0xFFU),
    }};
    out.write(bytes.data(), bytes.size());
}

void write_u32_le(std::ostream& out, std::uint32_t v) {
    const std::array<char, 4> bytes{{
        static_cast<char>(v & 0xFFU),
        static_cast<char>((v >> 8U) & 0xFFU),
        static_cast<char>((v >> 16U) & 0xFFU),
        static_cast<char>((v >> 24U) & 0xFFU),
    }};
    out.write(bytes.data(), bytes.size());
}

} // namespace

std::shared_ptr<AudioClipBuffer> load_wav_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        return nullptr;
    }
    const std::streamsize file_size = in.tellg();
    if (file_size < 44 || file_size > 256LL * 1024LL * 1024LL) {
        return nullptr;
    }
    in.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> data(static_cast<std::size_t>(file_size));
    if (!in.read(reinterpret_cast<char*>(data.data()), file_size)) {
        return nullptr;
    }

    if (std::memcmp(data.data(), "RIFF", 4) != 0 || std::memcmp(data.data() + 8, "WAVE", 4) != 0) {
        return nullptr;
    }

    std::uint16_t audio_format = 0;
    std::uint16_t num_channels = 0;
    std::uint32_t sample_rate = 0;
    std::uint16_t bits_per_sample = 0;
    const std::uint8_t* pcm_data = nullptr;
    std::uint32_t pcm_size = 0;

    std::size_t offset = 12;
    while (offset + 8 <= data.size()) {
        const std::uint8_t* chunk_hdr = data.data() + offset;
        const std::uint32_t chunk_size = read_u32_le(chunk_hdr + 4);
        const std::size_t payload_offset = offset + 8;
        if (payload_offset + chunk_size > data.size()) {
            break;
        }

        if (std::memcmp(chunk_hdr, "fmt ", 4) == 0 && chunk_size >= 16) {
            const std::uint8_t* fmt = data.data() + payload_offset;
            audio_format = read_u16_le(fmt + 0);
            num_channels = read_u16_le(fmt + 2);
            sample_rate = read_u32_le(fmt + 4);
            bits_per_sample = read_u16_le(fmt + 14);
        } else if (std::memcmp(chunk_hdr, "data", 4) == 0) {
            pcm_data = data.data() + payload_offset;
            pcm_size = chunk_size;
            break;
        }
        offset = payload_offset + chunk_size + (chunk_size & 1U);
    }

    if (pcm_data == nullptr || num_channels == 0 || sample_rate == 0 || bits_per_sample == 0) {
        return nullptr;
    }
    const std::size_t bytes_per_sample = bits_per_sample / 8U;
    const std::size_t frame_stride = bytes_per_sample * num_channels;
    if (bytes_per_sample == 0 || frame_stride == 0) {
        return nullptr;
    }
    const std::size_t frame_count = pcm_size / frame_stride;

    auto buf = std::make_shared<AudioClipBuffer>();
    buf->sample_rate = sample_rate;
    buf->samples_l.resize(frame_count, 0.0F);
    buf->samples_r.resize(frame_count, 0.0F);

    const auto decode_sample = [&](const std::uint8_t* s) noexcept -> float {
        if (audio_format == 1) { // PCM
            if (bits_per_sample == 16) {
                const auto v = static_cast<std::int16_t>(read_u16_le(s));
                return static_cast<float>(v) / 32768.0F;
            }
            if (bits_per_sample == 24) {
                std::int32_t v = static_cast<std::int32_t>(s[0]) |
                                 (static_cast<std::int32_t>(s[1]) << 8) |
                                 (static_cast<std::int32_t>(s[2]) << 16);
                if ((v & 0x800000) != 0) {
                    v |= ~0xFFFFFF;
                }
                return static_cast<float>(v) / 8388608.0F;
            }
            if (bits_per_sample == 32) {
                const auto v = static_cast<std::int32_t>(read_u32_le(s));
                return static_cast<float>(static_cast<double>(v) / 2147483648.0);
            }
            if (bits_per_sample == 8) {
                return (static_cast<float>(s[0]) - 128.0F) / 128.0F;
            }
        } else if (audio_format == 3 && bits_per_sample == 32) { // IEEE float
            float f = 0.0F;
            std::memcpy(&f, s, sizeof(float));
            return f;
        }
        return 0.0F;
    };

    for (std::size_t f = 0; f < frame_count; ++f) {
        const std::uint8_t* frame_ptr = pcm_data + f * frame_stride;
        const float left = decode_sample(frame_ptr);
        const float right = num_channels >= 2 ? decode_sample(frame_ptr + bytes_per_sample) : left;
        buf->samples_l[f] = left;
        buf->samples_r[f] = right;
    }

    return buf;
}

bool write_wav_file(const std::filesystem::path& path, const float* left, const float* right,
                    std::size_t frame_count, std::uint32_t sample_rate) {
    if (left == nullptr || right == nullptr || sample_rate == 0) {
        return false;
    }
    if (path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }

    constexpr std::uint16_t kChannels = 2;
    constexpr std::uint16_t kBitsPerSample = 16;
    constexpr std::uint16_t kBlockAlign = kChannels * (kBitsPerSample / 8);
    const std::uint32_t byte_rate = sample_rate * kBlockAlign;
    const auto data_bytes = static_cast<std::uint32_t>(frame_count * kBlockAlign);
    const std::uint32_t riff_size = 36U + data_bytes;

    out.write("RIFF", 4);
    write_u32_le(out, riff_size);
    out.write("WAVE", 4);

    out.write("fmt ", 4);
    write_u32_le(out, 16U);
    write_u16_le(out, 1U); // PCM
    write_u16_le(out, kChannels);
    write_u32_le(out, sample_rate);
    write_u32_le(out, byte_rate);
    write_u16_le(out, kBlockAlign);
    write_u16_le(out, kBitsPerSample);

    out.write("data", 4);
    write_u32_le(out, data_bytes);

    for (std::size_t i = 0; i < frame_count; ++i) {
        const float cl = std::clamp(left[i], -1.0F, 1.0F);
        const float cr = std::clamp(right[i], -1.0F, 1.0F);
        const auto sl = static_cast<std::int16_t>(std::lround(cl * 32767.0F));
        const auto sr = static_cast<std::int16_t>(std::lround(cr * 32767.0F));
        write_u16_le(out, static_cast<std::uint16_t>(sl));
        write_u16_le(out, static_cast<std::uint16_t>(sr));
    }

    return out.good();
}

namespace {

std::string lower_extension(const std::filesystem::path& path) {
    std::string ext = path.extension().string();
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext;
}

/// Builds a stereo buffer from interleaved samples with `channels` channels.
template <typename Sample, typename ToFloat>
std::shared_ptr<AudioClipBuffer> from_interleaved(const Sample* data, std::uint64_t frames,
                                                  unsigned channels, unsigned sample_rate,
                                                  ToFloat to_float) {
    if (data == nullptr || frames == 0U || channels == 0U || sample_rate == 0U) {
        return nullptr;
    }
    auto buf = std::make_shared<AudioClipBuffer>();
    buf->sample_rate = sample_rate;
    buf->samples_l.resize(static_cast<std::size_t>(frames));
    buf->samples_r.resize(static_cast<std::size_t>(frames));
    for (std::uint64_t f = 0; f < frames; ++f) {
        const Sample* frame = data + f * channels;
        buf->samples_l[f] = to_float(frame[0]);
        buf->samples_r[f] = to_float(frame[channels > 1U ? 1U : 0U]);
    }
    return buf;
}

} // namespace

bool is_supported_audio_file(const std::filesystem::path& path) {
    const std::string ext = lower_extension(path);
    return ext == ".wav" || ext == ".mp3" || ext == ".flac" || ext == ".ogg" || ext == ".oga";
}

std::shared_ptr<AudioClipBuffer> load_audio_file(const std::filesystem::path& path) {
    const std::string ext = lower_extension(path);
    const std::string file = path.string();
    const auto identity = [](float v) { return v; };
    if (ext == ".wav") {
        return load_wav_file(path);
    }
    if (ext == ".mp3") {
        drmp3_config cfg{};
        drmp3_uint64 frames = 0;
        float* pcm = drmp3_open_file_and_read_pcm_frames_f32(file.c_str(), &cfg, &frames, nullptr);
        auto buf = from_interleaved(pcm, frames, cfg.channels, cfg.sampleRate, identity);
        drmp3_free(pcm, nullptr);
        return buf;
    }
    if (ext == ".flac") {
        unsigned channels = 0;
        unsigned rate = 0;
        drflac_uint64 frames = 0;
        float* pcm =
            drflac_open_file_and_read_pcm_frames_f32(file.c_str(), &channels, &rate, &frames, nullptr);
        auto buf = from_interleaved(pcm, frames, channels, rate, identity);
        drflac_free(pcm, nullptr);
        return buf;
    }
    if (ext == ".ogg" || ext == ".oga") {
        int channels = 0;
        int rate = 0;
        short* pcm = nullptr;
        const int frames = stb_vorbis_decode_filename(file.c_str(), &channels, &rate, &pcm);
        auto buf = frames > 0 ? from_interleaved(pcm, static_cast<std::uint64_t>(frames),
                                                 static_cast<unsigned>(channels),
                                                 static_cast<unsigned>(rate),
                                                 [](short v) { return static_cast<float>(v) / 32768.0F; })
                              : nullptr;
        std::free(pcm);
        return buf;
    }
    return nullptr;
}

} // namespace baccan::core

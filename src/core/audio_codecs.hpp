#pragma once

#include "core/project_model.hpp"
#include "core/wav_io.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace baccan::core {

/// Output formats of File → Export (M21). WAV is always available; the others need an FFmpeg
/// build that contains the matching encoder (see `audio_export_available`).
enum class AudioExportFormat { Wav16, Wav24, WavFloat32, Flac, OggVorbis, Opus, Mp3, Aac };

struct AudioExportFormatInfo {
    AudioExportFormat format;
    const char* label;      ///< "FLAC (lossless)"
    const char* extension;  ///< ".flac"
    bool lossy;
};

/// Every format the Export dialog can offer, in display order.
[[nodiscard]] const std::vector<AudioExportFormatInfo>& audio_export_formats();
[[nodiscard]] const AudioExportFormatInfo& audio_export_info(AudioExportFormat format);

/// Export format implied by a file extension (".flac" → Flac, ".wav" → Wav16, …), if any.
[[nodiscard]] std::optional<AudioExportFormat>
audio_export_format_for_path(const std::filesystem::path& path);

/// True when `format` can be written by this build and machine (WAV always, others need the encoder).
[[nodiscard]] bool audio_export_available(AudioExportFormat format);

/// Sample rate a format actually uses for a requested rate (Opus: 8/12/16/24/48 kHz, MP3 ≤ 48 kHz, …);
/// the exporter resamples when it differs.
[[nodiscard]] std::uint32_t audio_export_sample_rate(AudioExportFormat format,
                                                     std::uint32_t requested);

/// Writes stereo float samples in `format`. `lossy_kbps` applies to lossy formats (0 = default).
bool write_audio_file(const std::filesystem::path& path, const float* left, const float* right,
                      std::size_t frame_count, std::uint32_t sample_rate, AudioExportFormat format,
                      int lossy_kbps = 0);

/// True when this build links FFmpeg (wide input and extra export formats).
[[nodiscard]] bool ffmpeg_available() noexcept;

/// FFmpeg decoder: any container/codec FFmpeg understands (AAC / M4A, ALAC, Opus, WMA, AIFF,
/// WavPack, APE, AC-3, the audio track of MP4 / MKV / WebM, …). Stereo float at the source rate;
/// nullptr if unavailable or the file has no decodable audio. The format is probed from the
/// content, not from the extension.
[[nodiscard]] std::shared_ptr<AudioClipBuffer>
decode_audio_with_ffmpeg(const std::filesystem::path& path);

/// Extensions (lower case, with dot) offered by the Browser / import when FFmpeg is available.
[[nodiscard]] const std::vector<std::string>& ffmpeg_input_extensions();

} // namespace baccan::core

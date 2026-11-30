#pragma once

#include "core/project_model.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>

namespace baccan::core {

/// Decodes a WAV file (16/24/32-bit PCM or 32-bit IEEE float, mono or stereo) into RAM for an
/// Audio Clip (SPEC CL-2). Returns nullptr if the file cannot be read or is not a valid WAV.
std::shared_ptr<AudioClipBuffer> load_wav_file(const std::filesystem::path& path);

/// M16: decodes WAV, MP3, FLAC or Ogg Vorbis (chosen by extension, case-insensitive) into a
/// stereo float buffer (mono is duplicated, extra channels are dropped). Returns nullptr on error.
std::shared_ptr<AudioClipBuffer> load_audio_file(const std::filesystem::path& path);

/// True for extensions load_audio_file() can decode (.wav .mp3 .flac .ogg .oga).
[[nodiscard]] bool is_supported_audio_file(const std::filesystem::path& path);

/// Writes stereo floating-point samples (`[-1.0, 1.0]`) to a 16-bit PCM stereo RIFF/WAVE file
/// (SPEC PS-6, D-008).
/// Sample format of exported WAV files (M20 Export dialog).
enum class WavBitDepth { Pcm16, Pcm24, Float32 };

bool write_wav_file(const std::filesystem::path& path, const float* left, const float* right,
                    std::size_t frame_count, std::uint32_t sample_rate = 48000,
                    WavBitDepth depth = WavBitDepth::Pcm16);

/// The same for a one-channel file (loading it puts the signal on both channels).
bool write_mono_wav_file(const std::filesystem::path& path, const float* samples, std::size_t frame_count,
                         std::uint32_t sample_rate = 48000, WavBitDepth depth = WavBitDepth::Pcm16);

} // namespace baccan::core

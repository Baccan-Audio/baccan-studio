#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

/// The `smpl` chunk of a WAV file: the note a sample was recorded at and its loop points, as
/// sample editors and instrument libraries write them. Not real-time safe.
namespace baccan::core {

struct WavLoop {
    std::uint64_t start = 0;
    std::uint64_t end = 0;  ///< one past the last frame (the file stores the last frame itself)
    std::uint32_t type = 0; ///< 0 forward, 1 alternating, 2 backward
};

struct WavSamplerInfo {
    std::uint32_t unity_note = 60; ///< as stored; 0 and 60 are what editors write by default
    float unity_cents = 0.0F;      ///< the sample sounds this much above the unity note (0 .. 100)
    std::vector<WavLoop> loops;
};

/// Nullopt when the file is not a RIFF WAVE file or holds no readable `smpl` chunk. Never fails on
/// damaged data.
[[nodiscard]] std::optional<WavSamplerInfo> read_wav_sampler_info(const std::filesystem::path& file);

} // namespace baccan::core

#pragma once

// Shared helpers of the drum pad sample tests.

#include "core/project_model.hpp"
#include "core/wav_io.hpp"

#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>

#include <unistd.h>

namespace baccan::test {

/// A fresh, empty directory for one test, removed when it goes out of scope.
struct TempDir {
    std::filesystem::path path;

    explicit TempDir(const std::string& tag) {
        static int counter = 0;
        path = std::filesystem::temp_directory_path() /
               ("baccan-pads-" + tag + "-" + std::to_string(::getpid()) + "-" +
                std::to_string(++counter));
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

/// `frames` of a stereo sine: left at `amplitude`, right inverted at half of it.
inline std::shared_ptr<core::AudioClipBuffer> sine_sample(std::size_t frames, float amplitude = 0.5F,
                                                          double hz = 200.0,
                                                          std::uint32_t rate = 48000) {
    auto buf = std::make_shared<core::AudioClipBuffer>();
    buf->sample_rate = rate;
    buf->samples_l.resize(frames);
    buf->samples_r.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const auto v = static_cast<float>(
            amplitude * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
        buf->samples_l[i] = v;
        buf->samples_r[i] = -0.5F * v;
    }
    return buf;
}

/// A constant level: no synth voice can produce it, so it identifies a sample in a render.
inline std::shared_ptr<core::AudioClipBuffer> step_sample(std::size_t frames, float level = 0.25F) {
    auto buf = std::make_shared<core::AudioClipBuffer>();
    buf->sample_rate = 48000;
    buf->samples_l.assign(frames, level);
    buf->samples_r.assign(frames, level);
    return buf;
}

/// Writes `buffer` as a 32-bit float WAV, so that decoding returns the same samples.
inline std::filesystem::path write_float_wav(const std::filesystem::path& file,
                                             const core::AudioClipBuffer& buffer) {
    (void)core::write_wav_file(file, buffer.samples_l.data(), buffer.samples_r.data(),
                               buffer.frame_count(), buffer.sample_rate,
                               core::WavBitDepth::Float32);
    return file;
}

} // namespace baccan::test

#include "core/audio_codecs.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <filesystem>
#include <numbers>
#include <vector>

using namespace baccan::core;

namespace {

std::filesystem::path temp_dir(const char* name) {
    const auto dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

/// One second of a stereo test tone: 440 Hz left, 660 Hz right.
void make_tone(std::vector<float>& l, std::vector<float>& r, std::uint32_t rate, double seconds = 1.0) {
    const auto n = static_cast<std::size_t>(rate * seconds);
    l.resize(n);
    r.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / rate;
        l[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 440.0 * t));
        r[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 660.0 * t));
    }
}

double rms(const std::vector<float>& v, std::size_t from, std::size_t to) {
    double acc = 0.0;
    to = std::min(to, v.size());
    for (std::size_t i = from; i < to; ++i) {
        acc += static_cast<double>(v[i]) * v[i];
    }
    return std::sqrt(acc / static_cast<double>(std::max<std::size_t>(1, to - from)));
}

} // namespace

TEST_CASE("Export format table and sample-rate limits", "[m21]") {
    CHECK(audio_export_available(AudioExportFormat::Wav16));
    CHECK(audio_export_available(AudioExportFormat::WavFloat32));
    CHECK(audio_export_sample_rate(AudioExportFormat::Wav24, 96000) == 96000);
    CHECK(audio_export_sample_rate(AudioExportFormat::Opus, 44100) == 48000);
    CHECK(audio_export_sample_rate(AudioExportFormat::Opus, 96000) == 48000);
    CHECK(audio_export_sample_rate(AudioExportFormat::Mp3, 96000) == 48000);
    CHECK(audio_export_sample_rate(AudioExportFormat::Mp3, 44100) == 44100);
    CHECK(audio_export_format_for_path("a/b.FLAC") == AudioExportFormat::Flac);
    CHECK(audio_export_format_for_path("x.m4a") == AudioExportFormat::Aac);
    CHECK(audio_export_format_for_path("x.wav") == AudioExportFormat::Wav16);
    CHECK_FALSE(audio_export_format_for_path("x.xyz").has_value());
}

TEST_CASE("Every available export format round-trips through the loader", "[m21]") {
    const auto dir = temp_dir("baccan_codec_test");
    std::vector<float> l;
    std::vector<float> r;
    make_tone(l, r, 48000);

    for (const auto& info : audio_export_formats()) {
        if (!audio_export_available(info.format)) {
            WARN("skipping " << info.label << ": encoder not available");
            continue;
        }
        DYNAMIC_SECTION(info.label) {
            const auto file = dir / (std::string("tone") + info.extension);
            REQUIRE(write_audio_file(file, l.data(), r.data(), l.size(), 48000, info.format));
            REQUIRE(std::filesystem::file_size(file) > 1000);
            auto decoded = load_audio_file(file);
            REQUIRE(decoded != nullptr);
            // Lossy codecs add priming / padding: allow a few percent of length difference.
            const double expect = 48000.0 * decoded->sample_rate / 48000.0;
            CHECK(static_cast<double>(decoded->frame_count()) > expect * 0.93);
            CHECK(static_cast<double>(decoded->frame_count()) < expect * 1.15);
            // The tone survived: RMS of a 0.5 sine is 0.354 (lossy: within 25 %).
            const std::size_t mid = decoded->frame_count() / 4;
            const double level = rms(decoded->samples_l, mid, mid * 3);
            CHECK_THAT(level, Catch::Matchers::WithinRel(0.354, info.lossy ? 0.25 : 0.02));
            // Left and right stay different channels (440 Hz vs 660 Hz are not identical signals).
            CHECK(rms(decoded->samples_l, mid, mid + 4800) != rms(decoded->samples_r, mid, mid + 4800));
        }
    }
}

TEST_CASE("Sample-rate conversion on export (96 kHz song to Opus / MP3)", "[m21]") {
    const auto dir = temp_dir("baccan_codec_rate_test");
    std::vector<float> l;
    std::vector<float> r;
    make_tone(l, r, 96000);
    for (const AudioExportFormat f : {AudioExportFormat::Opus, AudioExportFormat::Mp3}) {
        if (!audio_export_available(f)) {
            WARN("skipping " << audio_export_info(f).label << ": encoder not available");
            continue;
        }
        const auto file = dir / (std::string("hi") + audio_export_info(f).extension);
        REQUIRE(write_audio_file(file, l.data(), r.data(), l.size(), 96000, f));
        auto decoded = load_audio_file(file);
        REQUIRE(decoded != nullptr);
        CHECK(decoded->sample_rate == 48000);
        CHECK(decoded->frame_count() > 40000);
    }
}

#ifdef BACCAN_HAVE_FFMPEG
TEST_CASE("Decoder picks the format by content, not by extension", "[m21]") {
    if (!audio_export_available(AudioExportFormat::Aac)) {
        SKIP("AAC encoder not available");
    }
    const auto dir = temp_dir("baccan_codec_probe_test");
    std::vector<float> l;
    std::vector<float> r;
    make_tone(l, r, 44100);
    REQUIRE(write_audio_file(dir / "real.m4a", l.data(), r.data(), l.size(), 44100,
                             AudioExportFormat::Aac));
    // An AAC file misnamed .wav (the built-in WAV loader fails, FFmpeg takes over) …
    std::filesystem::copy_file(dir / "real.m4a", dir / "fake.wav");
    auto decoded = load_audio_file(dir / "fake.wav");
    REQUIRE(decoded != nullptr);
    CHECK(decoded->frame_count() > 40000);
    // … and the extra extensions are offered to file pickers.
    CHECK(is_supported_audio_file("song.m4a"));
    CHECK(is_supported_audio_file("song.opus"));
    CHECK(is_supported_audio_file("song.AIF"));
    CHECK_FALSE(is_supported_audio_file("song.txt"));
}
#endif

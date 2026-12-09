#pragma once

// Test packs and SFZ programs made of generated tones, written into a temporary folder.

#include "pad_sample_test_utils.hpp"

#include "core/sha256.hpp"
#include "core/zip_archive.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace baccan::test {

inline std::filesystem::path write_text(const std::filesystem::path& file, const std::string& text) {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
    return file;
}

/// A constant level, so that a render says which zones sound.
inline void write_level(const std::filesystem::path& file, float level, std::size_t frames = 48000) {
    std::filesystem::create_directories(file.parent_path());
    (void)write_float_wav(file, *step_sample(frames, level));
}

inline nlohmann::json test_credits(const std::string& author = "Ada Example") {
    return {{"authors", {author}},
            {"source", "https://example.org/tones"},
            {"version", "abc123"},
            {"licence", "CC0-1.0"},
            {"requests", {"Please say where the tones come from."}}};
}

/// A pack with the instrument "grid": four key / velocity cells, each a different level
/// (0.1 low soft, 0.2 low loud, 0.3 high soft, 0.4 high loud), and the instrument "plain".
inline nlohmann::json grid_manifest() {
    using nlohmann::json;
    const auto zone = [](const std::string& sample, int key_low, int key_high, int vel_low, int vel_high) {
        return json{{"sample", sample},        {"key_low", key_low},       {"key_high", key_high},
                    {"velocity_low", vel_low}, {"velocity_high", vel_high}, {"root_key", key_low},
                    {"key_track", false},      {"velocity_track", 0.0}};
    };
    return json{
        {"format", 1},
        {"id", "org.example.tones"},
        {"name", "Test Tones"},
        {"version", "1.2"},
        {"credits", test_credits()},
        {"sources", {{"other", test_credits("Bo Other")}}},
        {"instruments",
         {{{"id", "grid"},
           {"name", "Grid"},
           {"category", "Test"},
           {"defaults", {{"release", 0.2}}},
           {"presets", {{{"name", "Dark"}, {"params", {{"tone", 0.4}}}}}},
           {"zones",
            {zone("samples/a.wav", 36, 59, 1, 63), zone("samples/b.wav", 36, 59, 64, 127),
             zone("samples/c.wav", 60, 83, 1, 63), zone("samples/d.wav", 60, 83, 64, 127)}}},
          {{"id", "plain"},
           {"name", "Plain"},
           {"credits", "other"},
           {"zones", {{{"sample", "samples/a.wav"}}}}}}}};
}

inline std::filesystem::path write_grid_pack(const std::filesystem::path& dir,
                                             const nlohmann::json& manifest = grid_manifest()) {
    const float levels[] = {0.1F, 0.2F, 0.3F, 0.4F};
    const char* names[] = {"a", "b", "c", "d"};
    for (int i = 0; i < 4; ++i) {
        write_level(dir / "samples" / (std::string(names[i]) + ".wav"), levels[i]);
    }
    write_text(dir / "pack.json", manifest.dump(2));
    return dir;
}

/// A small library laid out like an upstream archive (`<dir>/fixture.zip`) and its entry for a
/// sound download manifest (`downloads.json`), id "fixture", folder "Fixture Library".
struct SoundDownloadFixture {
    std::filesystem::path zip;
    nlohmann::json library;
};

inline SoundDownloadFixture write_sound_download_fixture(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    const fs::path wav = dir / "fixture-note.wav";
    write_level(wav, 0.5F, 4800);
    SoundDownloadFixture f;
    f.zip = dir / "fixture.zip";
    core::ZipWriter zip;
    const std::string licence = "CC0";
    const std::string program = "<region> sample=samples/note.wav\n";
    if (!zip.open(f.zip) || !zip.add_data("upstream/LICENSE", licence, true) ||
        !zip.add_data("upstream/test.sfz", program, true) || !zip.add_file("upstream/samples/note.wav", wav) ||
        !zip.close()) {
        throw std::runtime_error("could not write the fixture archive: " + zip.error());
    }
    f.library = nlohmann::json{{"id", "fixture"},
                               {"folder", "Fixture Library"},
                               {"source", "https://example.org/upstream"},
                               {"version", "v1"},
                               {"authors", {"Fixture Author"}},
                               {"licence", "CC0-1.0"},
                               {"licence_file", "LICENSE"},
                               {"archive_url", "https://example.invalid/never-fetched.zip"},
                               {"archive_root", "upstream"},
                               {"sha256", core::sha256_file_hex(f.zip)},
                               {"archive_bytes", fs::file_size(f.zip)},
                               {"unpacked_bytes", licence.size() + program.size() + fs::file_size(wav)},
                               {"members", 3},
                               {"programs", {"test.sfz"}}};
    return f;
}

} // namespace baccan::test

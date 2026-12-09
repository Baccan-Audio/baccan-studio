#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::core {

/// Minimal ZIP writer used for `.baccan` project containers (M21, D-014).
///
/// Streaming and zip64-safe: entries are written in one pass with a data descriptor, so audio files
/// of any size are copied without being loaded into memory. Files are written to `<path>.tmp` and
/// renamed on `close()` (atomic replace); `abort()` (or destruction without `close()`) removes the
/// temporary file. Standard tools (`unzip`, Python `zipfile`) read the result.
class ZipWriter {
public:
    ZipWriter() = default;
    ~ZipWriter();
    ZipWriter(const ZipWriter&) = delete;
    ZipWriter& operator=(const ZipWriter&) = delete;

    bool open(const std::filesystem::path& path);
    /// Adds an in-memory entry (`deflate` = compress it; use for text).
    bool add_data(std::string_view name, std::string_view data, bool deflate);
    /// Adds a file by streaming it, uncompressed (audio is already compressed or must stay exact).
    bool add_file(std::string_view name, const std::filesystem::path& source);
    /// Writes the central directory and moves the archive into place.
    bool close();
    void abort();
    [[nodiscard]] const std::string& error() const noexcept { return error_; }

private:
    struct Entry {
        std::string name;
        std::uint32_t crc = 0;
        std::uint64_t comp_size = 0;
        std::uint64_t size = 0;
        std::uint64_t offset = 0;
        std::uint16_t method = 0;
    };
    bool begin_entry(std::string_view name, std::uint16_t method, Entry& entry);
    bool end_entry(Entry& entry);
    bool write(const void* data, std::size_t size);
    bool fail(std::string message);

    std::filesystem::path final_path_;
    std::filesystem::path temp_path_;
    std::ofstream out_;
    std::uint64_t pos_ = 0;
    std::vector<Entry> entries_;
    std::string error_;
    bool open_ = false;
};

/// Minimal ZIP reader: stored and deflated entries, zip64, CRC verification.
class ZipReader {
public:
    struct Entry {
        std::string name;
        std::uint64_t size = 0;
        std::uint64_t comp_size = 0;
        std::uint64_t offset = 0; ///< of the local header
        std::uint32_t crc = 0;
        std::uint16_t method = 0;
    };

    bool open(const std::filesystem::path& path);
    [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return entries_; }
    [[nodiscard]] const Entry* find(std::string_view name) const;
    /// Reads a whole entry (refuses entries larger than `max_size`).
    bool read(const Entry& entry, std::string& out, std::uint64_t max_size = (1ULL << 30));
    /// SHA-256 of the stored representation and the fields that control its decoding.
    /// Does not decompress; empty if the entry cannot be read.
    [[nodiscard]] std::string asset_key(const Entry& entry);
    /// Extracts an entry to `dest` (written to a temporary name, then renamed).
    bool extract(const Entry& entry, const std::filesystem::path& dest);
    [[nodiscard]] const std::string& error() const noexcept { return error_; }

private:
    bool seek_data(const Entry& entry);
    bool stream(const Entry& entry, const std::function<bool(const char*, std::size_t)>& sink);
    bool fail(std::string message);

    std::ifstream in_;
    std::uint64_t file_size_ = 0;
    std::vector<Entry> entries_;
    std::string error_;
};

/// True when `path` starts with the ZIP local-file-header signature ("PK\3\4").
[[nodiscard]] bool is_zip_file(const std::filesystem::path& path);

} // namespace baccan::core

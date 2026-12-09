#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <string_view>

namespace baccan::core {

/// SHA-256 of `data` as 64 lowercase hex characters.
[[nodiscard]] std::string sha256_hex(std::string_view data);

/// SHA-256 of exactly `bytes` from the current position; empty on a short/error read.
[[nodiscard]] std::string sha256_stream_hex(std::istream& stream, std::uint64_t bytes);

/// SHA-256 of a file, read in 1 MiB chunks (safe for multi-GB model files, but slow: call it
/// from a worker thread, never from the UI or a request handler). Empty string when the file
/// cannot be read or `cancel` (optional) becomes true.
[[nodiscard]] std::string sha256_file_hex(const std::filesystem::path& path,
                                          const std::atomic<bool>* cancel = nullptr);

} // namespace baccan::core

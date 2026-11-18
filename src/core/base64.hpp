#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::core {

/// Encodes arbitrary binary bytes to RFC 4648 Base64 (used for plugin state blobs, SPEC PS-4).
std::string base64_encode(const std::uint8_t* data, std::size_t size);

inline std::string base64_encode(const std::vector<std::uint8_t>& bytes) {
    return base64_encode(bytes.data(), bytes.size());
}

/// Decodes an RFC 4648 Base64 string back to binary bytes.
std::vector<std::uint8_t> base64_decode(std::string_view encoded);

} // namespace baccan::core

#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace baccan::core {

/// Length of the well-formed UTF-8 sequence starting at `text[i]`, or 0 if there is none
/// (overlong forms, surrogates and values above U+10FFFF are not well formed).
inline std::size_t utf8_sequence_length(std::string_view text, std::size_t i) noexcept {
    const auto byte = [&](std::size_t k) { return static_cast<unsigned char>(text[k]); };
    const unsigned char first = byte(i);
    if (first < 0x80U) {
        return 1;
    }
    std::size_t length = 0;
    unsigned char low = 0x80U;
    unsigned char high = 0xBFU;
    if (first >= 0xC2U && first <= 0xDFU) {
        length = 2;
    } else if (first >= 0xE0U && first <= 0xEFU) {
        length = 3;
        low = first == 0xE0U ? 0xA0U : 0x80U;
        high = first == 0xEDU ? 0x9FU : 0xBFU;
    } else if (first >= 0xF0U && first <= 0xF4U) {
        length = 4;
        low = first == 0xF0U ? 0x90U : 0x80U;
        high = first == 0xF4U ? 0x8FU : 0xBFU;
    } else {
        return 0;
    }
    if (i + length > text.size() || byte(i + 1) < low || byte(i + 1) > high) {
        return 0;
    }
    for (std::size_t k = i + 2; k < i + length; ++k) {
        if (byte(k) < 0x80U || byte(k) > 0xBFU) {
            return 0;
        }
    }
    return length;
}

inline bool is_valid_utf8(std::string_view text) noexcept {
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t n = utf8_sequence_length(text, i);
        if (n == 0) {
            return false;
        }
        i += n;
    }
    return true;
}

/// Text read from a foreign file, as UTF-8: unchanged when it already is, otherwise read as
/// Latin-1 (what old MIDI files and the like usually hold). JSON cannot store anything else.
inline std::string text_to_utf8(std::string_view text) {
    if (is_valid_utf8(text)) {
        return std::string(text);
    }
    std::string out;
    out.reserve(text.size() * 2);
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x80U) {
            out.push_back(c);
        } else {
            out.push_back(static_cast<char>(0xC0U | (u >> 6U)));
            out.push_back(static_cast<char>(0x80U | (u & 0x3FU)));
        }
    }
    return out;
}

/// Shortens UTF-8 text to at most `max_bytes` without cutting a character in half.
inline void truncate_utf8(std::string& text, std::size_t max_bytes) {
    if (text.size() <= max_bytes) {
        return;
    }
    std::size_t end = max_bytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
        --end;
    }
    text.resize(end);
}

} // namespace baccan::core

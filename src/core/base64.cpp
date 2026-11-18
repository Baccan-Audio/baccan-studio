#include "core/base64.hpp"

#include <array>

namespace baccan::core {

namespace {

constexpr char kAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

constexpr std::array<std::int8_t, 256> make_decode_table() noexcept {
    std::array<std::int8_t, 256> table{};
    table.fill(-1);
    for (int i = 0; i < 64; ++i) {
        table[static_cast<std::size_t>(static_cast<unsigned char>(kAlphabet[i]))] =
            static_cast<std::int8_t>(i);
    }
    return table;
}

constexpr auto kDecodeTable = make_decode_table();

} // namespace

std::string base64_encode(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr || size == 0) {
        return {};
    }
    std::string out;
    out.reserve(((size + 2U) / 3U) * 4U);

    for (std::size_t i = 0; i < size; i += 3U) {
        const std::uint32_t b0 = data[i];
        const std::uint32_t b1 = (i + 1U < size) ? data[i + 1U] : 0U;
        const std::uint32_t b2 = (i + 2U < size) ? data[i + 2U] : 0U;
        const std::uint32_t triple = (b0 << 16U) | (b1 << 8U) | b2;

        out.push_back(kAlphabet[(triple >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(triple >> 12U) & 0x3FU]);
        out.push_back((i + 1U < size) ? kAlphabet[(triple >> 6U) & 0x3FU] : '=');
        out.push_back((i + 2U < size) ? kAlphabet[triple & 0x3FU] : '=');
    }
    return out;
}

std::vector<std::uint8_t> base64_decode(std::string_view encoded) {
    std::vector<std::uint8_t> out;
    out.reserve((encoded.size() * 3U) / 4U);

    std::uint32_t accum = 0;
    int bits = 0;
    for (const char ch : encoded) {
        if (ch == '=') {
            break;
        }
        const std::int8_t val =
            kDecodeTable[static_cast<std::size_t>(static_cast<unsigned char>(ch))];
        if (val < 0) {
            continue;
        }
        accum = (accum << 6U) | static_cast<std::uint32_t>(val);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((accum >> static_cast<unsigned>(bits)) & 0xFFU));
        }
    }
    return out;
}

} // namespace baccan::core

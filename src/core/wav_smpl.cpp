#include "core/wav_smpl.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <string_view>

namespace baccan::core {
namespace {

constexpr std::size_t kHeaderBytes = 36; ///< fixed part of the chunk
constexpr std::size_t kLoopBytes = 24;
constexpr std::size_t kMaxLoops = 64;
constexpr int kMaxChunks = 4096;

std::uint32_t u32(const unsigned char* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) | (static_cast<std::uint32_t>(p[3]) << 24U);
}

} // namespace

std::optional<WavSamplerInfo> read_wav_sampler_info(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::array<char, 12> riff{};
    if (!in.read(riff.data(), riff.size()) || std::string_view(riff.data(), 4) != "RIFF" ||
        std::string_view(riff.data() + 8, 4) != "WAVE") {
        return std::nullopt;
    }
    for (int i = 0; i < kMaxChunks; ++i) {
        std::array<char, 8> head{};
        if (!in.read(head.data(), head.size())) {
            break;
        }
        const std::uint32_t size = u32(reinterpret_cast<const unsigned char*>(head.data()) + 4);
        if (std::string_view(head.data(), 4) != "smpl") {
            // Chunks are padded to even sizes.
            in.seekg(static_cast<std::streamoff>(size) + static_cast<std::streamoff>(size & 1U), std::ios::cur);
            continue;
        }
        std::vector<unsigned char> body(std::min<std::size_t>(size, kHeaderBytes + kMaxLoops * kLoopBytes));
        in.read(reinterpret_cast<char*>(body.data()), static_cast<std::streamsize>(body.size()));
        body.resize(static_cast<std::size_t>(std::max<std::streamsize>(0, in.gcount())));
        if (body.size() < kHeaderBytes) {
            break;
        }
        WavSamplerInfo info;
        info.unity_note = u32(body.data() + 12);
        info.unity_cents = static_cast<float>(static_cast<double>(u32(body.data() + 16)) / 4294967296.0 * 100.0);
        const std::size_t declared = u32(body.data() + 28);
        const std::size_t present = (body.size() - kHeaderBytes) / kLoopBytes;
        for (std::size_t k = 0; k < std::min({declared, present, kMaxLoops}); ++k) {
            const unsigned char* loop = body.data() + kHeaderBytes + k * kLoopBytes;
            const std::uint32_t start = u32(loop + 8);
            const std::uint32_t last = u32(loop + 12);
            if (last > start) {
                info.loops.push_back({start, static_cast<std::uint64_t>(last) + 1U, u32(loop + 4)});
            }
        }
        return info;
    }
    return std::nullopt;
}

} // namespace baccan::core

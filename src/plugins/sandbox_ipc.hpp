#pragma once

#include "audio/devices/device.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace baccan::plugins {

struct SandboxShmLayout {
    static constexpr std::uint32_t kMagic         = 0x4243534DU; // "BCSM"
    static constexpr std::uint32_t kMaxFrames     = 4096U;
    static constexpr std::uint32_t kMaxMidiEvents = 128U;

    static constexpr std::uint32_t kIdle          = 0U;
    static constexpr std::uint32_t kRequestReady  = 1U;
    static constexpr std::uint32_t kResponseReady = 2U;
    static constexpr std::uint32_t kShutdown      = 3U;

    std::uint32_t                                magic{kMagic};
    std::atomic<std::uint32_t>                   state{kIdle};
    std::uint32_t                                frames{0};
    double                                       sample_rate{48000.0};
    std::uint32_t                                note_count{0};
    std::array<audio::NoteEvent, kMaxMidiEvents> note_events{};
    std::array<float, kMaxFrames>                audio_left{};
    std::array<float, kMaxFrames>                audio_right{};
};

class SandboxShmChannel {
public:
    SandboxShmChannel() noexcept = default;
    ~SandboxShmChannel() noexcept;

    SandboxShmChannel(const SandboxShmChannel&)            = delete;
    SandboxShmChannel& operator=(const SandboxShmChannel&) = delete;

    bool create_host(std::string_view shm_name) noexcept;
    bool open_worker(std::string_view shm_name) noexcept;
    void close() noexcept;

    [[nodiscard]] bool is_open() const noexcept { return layout_ != nullptr; }
    [[nodiscard]] bool bypassed_on_timeout() const noexcept { return bypassed_on_timeout_; }
    void               reset_timeout_bypass() noexcept { bypassed_on_timeout_ = false; }

    // Host side: submits audio/MIDI block to shared memory and waits up to timeout_us.
    // On timeout, leaves left/right untouched (automatic dry bypass) and sets bypassed_on_timeout().
    bool host_process_block(
        float*                  left,
        float*                  right,
        std::uint32_t           frames,
        double                  sample_rate,
        const audio::NoteEvent* note_events,
        std::uint32_t           note_count,
        std::uint32_t           timeout_us = 3000U) noexcept;

    void host_request_shutdown() noexcept;

    // Worker side: processes one pending block if kRequestReady is set.
    // Returns false if kShutdown was requested.
    bool worker_process_once(audio::AudioDevice* device) noexcept;

private:
    std::array<char, 128> shm_name_{};
    int                   shm_fd_{-1};
    SandboxShmLayout*     layout_{nullptr};
    bool                  is_owner_{false};
    bool                  bypassed_on_timeout_{false};
};

class SandboxControlSocket {
public:
    SandboxControlSocket() noexcept = default;
    ~SandboxControlSocket() noexcept;

    SandboxControlSocket(const SandboxControlSocket&)            = delete;
    SandboxControlSocket& operator=(const SandboxControlSocket&) = delete;

    bool bind_and_listen(std::string_view socket_path) noexcept;
    bool accept_client(std::uint32_t timeout_ms = 2000U) noexcept;
    bool connect_to_host(std::string_view socket_path) noexcept;
    void close() noexcept;

    bool send_line(std::string_view line) const noexcept;
    bool recv_line(char* dst, std::size_t capacity, std::uint32_t timeout_ms = 2000U) const noexcept;

private:
    std::array<char, 256> socket_path_{};
    int                   listen_fd_{-1};
    int                   conn_fd_{-1};
    bool                  is_server_{false};
};

} // namespace baccan::plugins

#include "plugins/sandbox_ipc.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <new>
#include <utility>

namespace baccan::plugins {

namespace {

void copy_cstr(char* dst, std::size_t cap, std::string_view src) noexcept {
    if (cap == 0) {
        return;
    }
    const std::size_t n = std::min(cap - 1, src.size());
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

} // namespace

SandboxShmChannel::~SandboxShmChannel() noexcept {
    close();
}

bool SandboxShmChannel::create_host(std::string_view shm_name) noexcept {
    close();
    copy_cstr(shm_name_.data(), shm_name_.size(), shm_name);
    if (shm_name_[0] == '\0') {
        return false;
    }

    (void)::shm_unlink(shm_name_.data());
    shm_fd_ = ::shm_open(shm_name_.data(), O_CREAT | O_RDWR, 0600);
    if (shm_fd_ < 0) {
        return false;
    }
    if (::ftruncate(shm_fd_, static_cast<off_t>(sizeof(SandboxShmLayout))) != 0) {
        ::close(shm_fd_);
        shm_fd_ = -1;
        (void)::shm_unlink(shm_name_.data());
        return false;
    }

    // NOLINTNEXTLINE(misc-const-correctness)
    void* ptr = ::mmap(nullptr, sizeof(SandboxShmLayout),
                       PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd_, 0);
    if (ptr == MAP_FAILED) {
        ::close(shm_fd_);
        shm_fd_ = -1;
        (void)::shm_unlink(shm_name_.data());
        return false;
    }

    layout_              = new (ptr) SandboxShmLayout{};
    is_owner_            = true;
    bypassed_on_timeout_ = false;
    return true;
}

bool SandboxShmChannel::open_worker(std::string_view shm_name) noexcept {
    close();
    copy_cstr(shm_name_.data(), shm_name_.size(), shm_name);
    if (shm_name_[0] == '\0') {
        return false;
    }

    shm_fd_ = ::shm_open(shm_name_.data(), O_RDWR, 0600);
    if (shm_fd_ < 0) {
        return false;
    }

    void* ptr = ::mmap(nullptr, sizeof(SandboxShmLayout),
                       PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd_, 0);
    if (ptr == MAP_FAILED) {
        ::close(shm_fd_);
        shm_fd_ = -1;
        return false;
    }

    layout_ = static_cast<SandboxShmLayout*>(ptr);
    if (layout_->magic != SandboxShmLayout::kMagic) {
        (void)::munmap(layout_, sizeof(SandboxShmLayout));
        layout_ = nullptr;
        ::close(shm_fd_);
        shm_fd_ = -1;
        return false;
    }
    is_owner_            = false;
    bypassed_on_timeout_ = false;
    return true;
}

void SandboxShmChannel::close() noexcept {
    if (layout_ != nullptr) {
        (void)::munmap(layout_, sizeof(SandboxShmLayout));
        layout_ = nullptr;
    }
    if (shm_fd_ >= 0) {
        ::close(shm_fd_);
        shm_fd_ = -1;
    }
    if (is_owner_ && shm_name_[0] != '\0') {
        (void)::shm_unlink(shm_name_.data());
    }
    is_owner_ = false;
    shm_name_.fill('\0');
}

bool SandboxShmChannel::host_process_block(
    float*                  left,
    float*                  right,
    std::uint32_t           frames,
    double                  sample_rate,
    const audio::NoteEvent* note_events,
    std::uint32_t           note_count,
    std::uint32_t           timeout_us) noexcept {
    if (layout_ == nullptr || left == nullptr || right == nullptr) {
        return false;
    }
    if (bypassed_on_timeout_) {
        return false;
    }

    const std::uint32_t n = std::min(frames, SandboxShmLayout::kMaxFrames);
    const std::uint32_t m = std::min(note_count, SandboxShmLayout::kMaxMidiEvents);

    layout_->frames      = n;
    layout_->sample_rate = sample_rate;
    layout_->note_count  = m;
    for (std::uint32_t i = 0; i < m && note_events != nullptr; ++i) {
        layout_->note_events[i] = note_events[i];
    }
    std::memcpy(layout_->audio_left.data(), left, n * sizeof(float));
    std::memcpy(layout_->audio_right.data(), right, n * sizeof(float));

    layout_->state.store(SandboxShmLayout::kRequestReady, std::memory_order_release);

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::microseconds(timeout_us);
    while (std::chrono::steady_clock::now() < deadline) {
        const std::uint32_t st = layout_->state.load(std::memory_order_acquire);
        if (st == SandboxShmLayout::kResponseReady) {
            std::memcpy(left, layout_->audio_left.data(), n * sizeof(float));
            std::memcpy(right, layout_->audio_right.data(), n * sizeof(float));
            layout_->state.store(SandboxShmLayout::kIdle, std::memory_order_release);
            return true;
        }
    }

    // Timeout reached: leave left/right as dry input and latch automatic bypass
    bypassed_on_timeout_ = true;
    return false;
}

void SandboxShmChannel::host_request_shutdown() noexcept {
    if (layout_ != nullptr) {
        layout_->state.store(SandboxShmLayout::kShutdown, std::memory_order_release);
    }
}

bool SandboxShmChannel::worker_process_once(audio::AudioDevice* device) noexcept {
    if (layout_ == nullptr) {
        return false;
    }
    const std::uint32_t st = layout_->state.load(std::memory_order_acquire);
    if (st == SandboxShmLayout::kShutdown) {
        return false;
    }
    if (st != SandboxShmLayout::kRequestReady) {
        return true;
    }

    const std::uint32_t n = std::min(layout_->frames, SandboxShmLayout::kMaxFrames);
    const std::uint32_t m = std::min(layout_->note_count, SandboxShmLayout::kMaxMidiEvents);

    if (device != nullptr) {
        audio::ProcessContext ctx{};
        ctx.out_l            = layout_->audio_left.data();
        ctx.out_r            = layout_->audio_right.data();
        ctx.in_l             = layout_->audio_left.data();
        ctx.in_r             = layout_->audio_right.data();
        ctx.nframes          = n;
        ctx.sample_rate      = layout_->sample_rate;
        ctx.note_events      = (m > 0) ? layout_->note_events.data() : nullptr;
        ctx.note_event_count = m;
        device->process(ctx);
    }

    layout_->state.store(SandboxShmLayout::kResponseReady, std::memory_order_release);
    return true;
}

SandboxControlSocket::~SandboxControlSocket() noexcept {
    close();
}

bool SandboxControlSocket::bind_and_listen(std::string_view socket_path) noexcept {
    close();
    copy_cstr(socket_path_.data(), socket_path_.size(), socket_path);
    if (socket_path_[0] == '\0') {
        return false;
    }

    (void)::unlink(socket_path_.data());
    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        return false;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    copy_cstr(addr.sun_path, sizeof(addr.sun_path), socket_path);

    if (::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listen_fd_, 1) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        (void)::unlink(socket_path_.data());
        return false;
    }

    is_server_ = true;
    return true;
}

bool SandboxControlSocket::accept_client(std::uint32_t timeout_ms) noexcept {
    if (listen_fd_ < 0) {
        return false;
    }
    pollfd pfd{};
    pfd.fd     = listen_fd_;
    pfd.events = POLLIN;
    if (::poll(&pfd, 1, static_cast<int>(timeout_ms)) <= 0) {
        return false;
    }
    conn_fd_ = ::accept(listen_fd_, nullptr, nullptr);
    return conn_fd_ >= 0;
}

bool SandboxControlSocket::connect_to_host(std::string_view socket_path) noexcept {
    close();
    copy_cstr(socket_path_.data(), socket_path_.size(), socket_path);
    conn_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (conn_fd_ < 0) {
        return false;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    copy_cstr(addr.sun_path, sizeof(addr.sun_path), socket_path);

    if (::connect(conn_fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(conn_fd_);
        conn_fd_ = -1;
        return false;
    }
    is_server_ = false;
    return true;
}

void SandboxControlSocket::close() noexcept {
    if (conn_fd_ >= 0) {
        ::close(conn_fd_);
        conn_fd_ = -1;
    }
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (is_server_ && socket_path_[0] != '\0') {
        (void)::unlink(socket_path_.data());
    }
    is_server_ = false;
    socket_path_.fill('\0');
}

bool SandboxControlSocket::send_line(std::string_view line) const noexcept {
    if (conn_fd_ < 0) {
        return false;
    }
    std::array<char, 512> buf{};
    const std::size_t n = std::min(line.size(), buf.size() - 2);
    std::memcpy(buf.data(), line.data(), n);
    buf[n]     = '\n';
    buf[n + 1] = '\0';
    const ssize_t sent = ::send(conn_fd_, buf.data(), n + 1, MSG_NOSIGNAL);
    return std::cmp_equal(sent, n + 1);
}

bool SandboxControlSocket::recv_line(
    char*         dst,
    std::size_t   capacity,
    std::uint32_t timeout_ms) const noexcept {
    if (conn_fd_ < 0 || dst == nullptr || capacity == 0) {
        return false;
    }
    dst[0] = '\0';
    pollfd pfd{};
    pfd.fd     = conn_fd_;
    pfd.events = POLLIN;
    if (::poll(&pfd, 1, static_cast<int>(timeout_ms)) <= 0) {
        return false;
    }

    std::size_t len = 0;
    while (len + 1 < capacity) {
        char ch = '\0';
        const ssize_t r = ::recv(conn_fd_, &ch, 1, 0);
        if (r <= 0) {
            break;
        }
        if (ch == '\n') {
            dst[len] = '\0';
            return true;
        }
        if (ch != '\r') {
            dst[len++] = ch;
        }
    }
    dst[len] = '\0';
    return len > 0;
}

} // namespace baccan::plugins

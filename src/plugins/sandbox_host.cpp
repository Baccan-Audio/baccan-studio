#include "plugins/sandbox_host.hpp"

#include <csignal>
#include <cstdio>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>

namespace baccan::plugins {

namespace {

std::atomic<std::uint32_t> g_sandbox_seq{1U};

} // namespace

SandboxedPluginHost::~SandboxedPluginHost() {
    shutdown_worker();
}

std::unique_ptr<SandboxedPluginHost> SandboxedPluginHost::create(
    const std::filesystem::path& worker_exe,
    PluginFormat                 format,
    std::string_view             binary_path,
    std::string_view             plugin_id,
    audio::DeviceKind            kind) {
    std::error_code ec;
    if (worker_exe.empty() || !std::filesystem::exists(worker_exe, ec)) {
        return nullptr;
    }

    auto host = std::unique_ptr<SandboxedPluginHost>(new SandboxedPluginHost());
    host->plugin_id_ = std::string(plugin_id);
    host->display_name_ = std::string("Sandboxed: ") + std::string(plugin_id);
    host->binary_path_ = std::string(binary_path);
    host->kind_ = kind;

    const std::uint32_t seq = g_sandbox_seq.fetch_add(1U, std::memory_order_relaxed);
    const std::string shm_name =
        "/baccan_sb_" + std::to_string(::getpid()) + "_" + std::to_string(seq);
    const std::string sock_path =
        "/tmp/baccan_sb_" + std::to_string(::getpid()) + "_" + std::to_string(seq) + ".sock";

    if (!host->shm_.create_host(shm_name) || !host->ctrl_.bind_and_listen(sock_path)) {
        return nullptr;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        return nullptr;
    }
    if (pid == 0) {
        const std::string exe_str = worker_exe.string();
        std::array<char*, 6> argv{
            const_cast<char*>(exe_str.c_str()),
            const_cast<char*>("--shm"),
            const_cast<char*>(shm_name.c_str()),
            const_cast<char*>("--socket"),
            const_cast<char*>(sock_path.c_str()),
            nullptr,
        };
        ::execv(exe_str.c_str(), argv.data());
        ::_exit(127);
    }

    host->worker_pid_ = pid;
    if (!host->ctrl_.accept_client(2000U)) {
        host->shutdown_worker();
        return nullptr;
    }

    std::string load_cmd;
    if (format == PluginFormat::Clap) {
        load_cmd = "LOAD_CLAP " + std::string(binary_path) + " " + std::string(plugin_id);
    } else if (format == PluginFormat::Vst3) {
        load_cmd = "LOAD_VST3 " + std::string(binary_path) + " " + std::string(plugin_id);
    } else {
        load_cmd = "PING";
    }

    std::array<char, 64> reply{};
    if (!host->ctrl_.send_line(load_cmd) ||
        !host->ctrl_.recv_line(reply.data(), reply.size(), 2000U)) {
        host->shutdown_worker();
        return nullptr;
    }
    if (std::string_view(reply.data()) != "OK" && std::string_view(reply.data()) != "PONG") {
        host->shutdown_worker();
        return nullptr;
    }

    return host;
}

void SandboxedPluginHost::activate(double /*sample_rate*/, std::uint32_t /*max_frames*/) noexcept {}

void SandboxedPluginHost::process(const audio::ProcessContext& ctx) noexcept {
    if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0U) {
        return;
    }

    // Prepare dry input in out buffers (or silence for instruments)
    if (ctx.in_l != nullptr && ctx.in_r != nullptr) {
        if (ctx.out_l != ctx.in_l) {
            std::copy_n(ctx.in_l, ctx.nframes, ctx.out_l);
        }
        if (ctx.out_r != ctx.in_r) {
            std::copy_n(ctx.in_r, ctx.nframes, ctx.out_r);
        }
    } else {
        std::fill_n(ctx.out_l, ctx.nframes, 0.0F);
        std::fill_n(ctx.out_r, ctx.nframes, 0.0F);
    }

    if (worker_crashed_.load(std::memory_order_acquire)) {
        return;
    }

    const bool ok = shm_.host_process_block(
        ctx.out_l, ctx.out_r, ctx.nframes, ctx.sample_rate,
        ctx.note_events, ctx.note_event_count, 4000U);
    if (!ok) {
        worker_crashed_.store(true, std::memory_order_release);
    }
}

void SandboxedPluginHost::set_param_normalized(std::uint32_t param_id,
                                               float normalized) noexcept {
    if (worker_crashed_.load(std::memory_order_acquire)) {
        return;
    }
    std::array<char, 64> cmd{};
    std::snprintf(cmd.data(), cmd.size(), "SET_PARAM %u %.6f", param_id,
                  static_cast<double>(std::clamp(normalized, 0.0F, 1.0F)));
    (void)ctrl_.send_line(cmd.data());
}

void SandboxedPluginHost::format_param(std::uint32_t /*param_id*/, float normalized, char* out_buf,
                                       std::size_t out_size) const noexcept {
    if (out_buf != nullptr && out_size > 0U) {
        std::snprintf(out_buf, out_size, "%.0f %%", static_cast<double>(normalized * 100.0F));
    }
}

bool SandboxedPluginHost::ping_worker() const noexcept {
    if (worker_crashed_.load(std::memory_order_acquire)) {
        return false;
    }
    std::array<char, 32> reply{};
    return ctrl_.send_line("PING") && ctrl_.recv_line(reply.data(), reply.size(), 500U) &&
           std::string_view(reply.data()) == "PONG";
}

void SandboxedPluginHost::trigger_worker_crash_for_test() const noexcept {
    (void)ctrl_.send_line("CRASH_TEST");
}

void SandboxedPluginHost::shutdown_worker() noexcept {
    if (!worker_crashed_.load(std::memory_order_acquire)) {
        (void)ctrl_.send_line("SHUTDOWN");
        shm_.host_request_shutdown();
    }
    if (worker_pid_ > 0) {
        int status = 0;
        bool exited = false;
        for (int i = 0; i < 40; ++i) {
            if (::waitpid(worker_pid_, &status, WNOHANG) == worker_pid_) {
                exited = true;
                break;
            }
            ::usleep(5000);
        }
        if (!exited) {
            ::kill(worker_pid_, SIGKILL);
            (void)::waitpid(worker_pid_, &status, 0);
        }
        worker_pid_ = -1;
    }
    ctrl_.close();
    shm_.close();
}

} // namespace baccan::plugins

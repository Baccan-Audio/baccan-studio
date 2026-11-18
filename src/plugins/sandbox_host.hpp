#pragma once

#include "audio/devices/device.hpp"
#include "plugins/plugin_scanner.hpp"
#include "plugins/sandbox_ipc.hpp"

#include <sys/types.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace baccan::plugins {

/// Crash-isolated out-of-process AudioDevice wrapper driving `baccan-plugin-worker`
/// over POSIX shared memory (`SandboxShmChannel`) and Unix domain socket (`SandboxControlSocket`)
/// (M10, SPEC §9 PL-5).
class SandboxedPluginHost final : public audio::AudioDevice {
public:
    ~SandboxedPluginHost() override;

    static std::unique_ptr<SandboxedPluginHost> create(
        const std::filesystem::path& worker_exe,
        PluginFormat                 format,
        std::string_view             binary_path,
        std::string_view             plugin_id,
        audio::DeviceKind            kind = audio::DeviceKind::Instrument);

    [[nodiscard]] const char* id() const noexcept override { return plugin_id_.c_str(); }
    [[nodiscard]] const char* name() const noexcept override { return display_name_.c_str(); }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override { return kind_; }
    [[nodiscard]] const char* format_name() const noexcept override { return "sandbox"; }
    [[nodiscard]] const char* binary_path() const noexcept override { return binary_path_.c_str(); }

    void activate(double sample_rate, std::uint32_t max_frames) noexcept override;
    void reset() noexcept override {}
    void process(const audio::ProcessContext& ctx) noexcept override;

    [[nodiscard]] std::uint32_t param_count() const noexcept override { return 0U; }
    [[nodiscard]] audio::ParamInfo param_info(std::uint32_t /*index*/) const noexcept override {
        return {};
    }
    [[nodiscard]] float get_param_normalized(std::uint32_t /*param_id*/) const noexcept override {
        return 0.0F;
    }
    void set_param_normalized(std::uint32_t param_id, float normalized) noexcept override;
    void format_param(std::uint32_t /*param_id*/, float /*normalized*/, char* out_buf,
                      std::size_t out_size) const noexcept override;

    [[nodiscard]] bool is_worker_crashed() const noexcept {
        return worker_crashed_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool ping_worker() const noexcept;
    void trigger_worker_crash_for_test() const noexcept;

private:
    SandboxedPluginHost() = default;
    void shutdown_worker() noexcept;

    std::string plugin_id_;
    std::string display_name_;
    std::string binary_path_;
    audio::DeviceKind kind_{audio::DeviceKind::Instrument};

    SandboxShmChannel shm_;
    SandboxControlSocket ctrl_;
    pid_t worker_pid_{-1};
    std::atomic<bool> worker_crashed_{false};
};

} // namespace baccan::plugins

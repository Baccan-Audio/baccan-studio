#pragma once

#include "audio/devices/device.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::plugins {

enum class PluginFormat : std::uint8_t {
    Builtin = 0,
    Clap    = 1,
    Vst3    = 2,
};

enum class ScanStatus : std::uint8_t {
    Ok      = 0,
    Crashed = 1,
    Failed  = 2,
};

struct PluginDescriptor {
    std::string  id;
    std::string  name;
    std::string  vendor;
    std::string  version;
    PluginFormat format{PluginFormat::Builtin};
    std::string  binary_path;
    bool         is_instrument{false};
    bool         is_effect{true};
    bool         is_yabridge{false};
    bool         has_gui{false};
    ScanStatus   status{ScanStatus::Ok};
    std::int64_t mtime{0};
};

[[nodiscard]] const char* plugin_format_label(PluginFormat fmt) noexcept;
[[nodiscard]] bool        detect_yabridge_binary(const std::filesystem::path& binary_or_bundle_path);

// In-process scan of a single .clap or .vst3 binary/bundle.
// Used directly by baccan-plugin-worker --scan <path>.
[[nodiscard]] std::vector<PluginDescriptor> scan_single_binary_in_process(
    const std::filesystem::path& binary_or_bundle_path);

[[nodiscard]] std::string serialize_descriptors_json(const std::vector<PluginDescriptor>& list);
[[nodiscard]] std::vector<PluginDescriptor> deserialize_descriptors_json(std::string_view json_text);

class PluginScanner {
public:
    PluginScanner();

    static PluginScanner& global();

    void set_worker_executable(std::filesystem::path worker_path);
    [[nodiscard]] std::filesystem::path worker_executable() const;

    [[nodiscard]] static std::vector<std::filesystem::path> default_search_paths();

    /// Default paths followed by `extra` (user folders from Settings → Plugins), de-duplicated.
    [[nodiscard]] static std::vector<std::filesystem::path> search_paths(
        const std::vector<std::filesystem::path>& extra);

    /// Progress callback: (candidates done, total, current binary). Return false to cancel.
    using ScanProgress =
        std::function<bool(std::size_t, std::size_t, const std::filesystem::path&)>;

    // Scans the given directories for .clap and .vst3 binaries.
    // When out_of_process is true and baccan-plugin-worker is available, each candidate
    // binary is probed in a separate child process so SIGSEGV/SIGABRT crashes are caught.
    std::size_t scan_directories(
        const std::vector<std::filesystem::path>& directories,
        bool                                      out_of_process = true,
        const ScanProgress&                       progress       = {});

    std::size_t scan_default_paths(bool out_of_process = true);

    bool save_cache(const std::filesystem::path& cache_path) const;
    bool load_cache(const std::filesystem::path& cache_path);

    [[nodiscard]] std::vector<PluginDescriptor> descriptors() const;
    /// What the user should be offered: `descriptors()` without the redundant entries, i.e. the
    /// legacy built-in aliases (`builtin.delay` for `baccan.delay`, ...) and the scanned `.clap`
    /// builds of the first-party devices (same name and vendor as a built-in one). Hidden entries
    /// still load by id, so old projects keep working.
    [[nodiscard]] std::vector<PluginDescriptor> listed_descriptors() const;
    /// Adds a descriptor (used by the scan results and by tests).
    void add_descriptor(PluginDescriptor descriptor);
    [[nodiscard]] std::optional<PluginDescriptor> find_descriptor(std::string_view plugin_id) const;

    void register_descriptor(PluginDescriptor desc);
    void clear_external_descriptors();

    [[nodiscard]] std::unique_ptr<audio::AudioDevice> create_device(
        std::string_view plugin_id,
        bool             is_on_aux = false) const;

private:
    void populate_builtins_locked();
    [[nodiscard]] std::vector<PluginDescriptor> scan_binary_out_of_process(
        const std::filesystem::path& candidate_path) const;

    mutable std::mutex            mutex_;
    std::filesystem::path         worker_path_;
    std::vector<PluginDescriptor> descriptors_;
};

} // namespace baccan::plugins

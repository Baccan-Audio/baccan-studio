#pragma once

#include "audio/devices/device.hpp"
#include "core/spsc_queue.hpp"
#include "plugins/vst3_abi.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>

namespace baccan::plugins {

/// Host wrapper for a single VST3 plugin instance (native Linux `.vst3` or yabridge wrapper)
/// implementing `audio::AudioDevice` (SPEC §9 ST-9..ST-10, PL-3..PL-5, §12 PS-4, Issue #45).
class Vst3Host final : public audio::AudioDevice {
public:
    static constexpr std::size_t kMaxParams = 128;
    static constexpr std::size_t kMaxBlockEvents = 128;

    /// Resolves a `.vst3` bundle directory or `.so` file to its loadable ELF `.so` path.
    static std::filesystem::path resolve_vst3_binary(const std::filesystem::path& bundle_or_so);

    /// Loads a VST3 plugin `class_id_hex` (or the first Audio Module class if empty) from
    /// `bundle_or_so_path`. Returns nullptr on failure.
    static std::unique_ptr<Vst3Host> create(std::string_view bundle_or_so_path,
                                            std::string_view class_id_hex = "");

    ~Vst3Host() override;

    [[nodiscard]] const char* id() const noexcept override { return plugin_id_.data(); }
    [[nodiscard]] const char* name() const noexcept override { return plugin_name_.data(); }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override { return kind_; }
    [[nodiscard]] const char* format_name() const noexcept override { return "vst3"; }
    [[nodiscard]] const char* binary_path() const noexcept override { return binary_path_.data(); }

    void activate(double sample_rate, std::uint32_t max_frames) noexcept override;
    void deactivate() noexcept override;
    void reset() noexcept override;
    void process(const audio::ProcessContext& ctx) noexcept override;

    [[nodiscard]] std::uint32_t param_count() const noexcept override { return param_count_; }
    [[nodiscard]] audio::ParamInfo param_info(std::uint32_t index) const noexcept override;
    [[nodiscard]] float get_param_normalized(std::uint32_t param_id) const noexcept override;
    void set_param_normalized(std::uint32_t param_id, float value) noexcept override;
    void format_param(std::uint32_t param_id, float normalized, char* buf,
                      std::size_t buf_size) const noexcept override;

    // ---- State & X11 GUI (SPEC PL-4, PL-5, PS-4) ----------------------------------------------
    [[nodiscard]] bool has_state_stream() const noexcept override { return component_ != nullptr; }
    [[nodiscard]] std::size_t save_state_to_buffer(std::uint8_t* dst,
                                                   std::size_t capacity) const noexcept override;
    bool load_state_from_buffer(const std::uint8_t* src, std::size_t size) noexcept override;

    [[nodiscard]] bool has_gui() const noexcept override;
    bool attach_gui_x11(unsigned long parent_x11_window_id, std::uint32_t& width_out,
                        std::uint32_t& height_out) noexcept override;
    void detach_gui() noexcept override;
    void resize_gui(std::uint32_t width, std::uint32_t height) noexcept override;

private:
    struct CachedParam {
        vst3::ParamID vst_id = 0;
        std::array<char, 64> name{};
        std::array<char, 16> unit{};
        float default_norm = 0.0F;
        std::atomic<float> current_norm{0.0F};
    };

    struct QueuedParamChange {
        vst3::ParamID vst_id = 0;
        double normalized_value = 0.0;
    };

    Vst3Host() noexcept;

    bool init_plugin(std::string_view bundle_or_so_path, std::string_view class_id_hex);
    void cache_parameters() noexcept;

    void* dl_handle_ = nullptr;
    vst3::ModuleExitProc module_exit_ = nullptr;
    vst3::IPluginFactory* factory_ = nullptr;
    vst3::IComponent* component_ = nullptr;
    vst3::IAudioProcessor* processor_ = nullptr;
    vst3::IEditController* controller_ = nullptr;
    bool controller_is_separate_ = false;
    vst3::IPlugView* view_ = nullptr;
    bool view_attached_ = false;

    struct HostFrameAndRunLoop;
    std::unique_ptr<HostFrameAndRunLoop> host_frame_;

    std::array<char, 256> binary_path_{};
    std::array<char, 128> plugin_id_{};
    std::array<char, 128> plugin_name_{};
    audio::DeviceKind kind_ = audio::DeviceKind::Instrument;

    bool active_ = false;
    bool processing_ = false;
    double sample_rate_ = 48000.0;
    std::uint32_t max_frames_ = 4096;

    std::uint32_t param_count_ = 0;
    std::array<CachedParam, kMaxParams> params_{};
    core::SpscQueue<QueuedParamChange, 256> param_queue_;

    std::array<float, 4096> scratch_in_l_{};
    std::array<float, 4096> scratch_in_r_{};
};

} // namespace baccan::plugins

#pragma once

#include "audio/devices/device.hpp"
#include "plugins/vst3_abi.hpp"

#include <array>
#include <vector>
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

    /// The VST3 bundle folder (`Contents/<name>`) holding binaries for the CPU this build runs on:
    /// `x86_64-linux`, `aarch64-linux`, ... (VST3 SDK "Plug-in Format Structure"). Empty when unknown.
    static constexpr const char* kBundleArchDir =
#if defined(__x86_64__)
        "x86_64-linux";
#elif defined(__aarch64__)
        "aarch64-linux";
#elif defined(__i386__)
        "i386-linux";
#elif defined(__arm__)
        "armv7l-linux";
#else
        "";
#endif

    /// Resolves a `.vst3` bundle directory or `.so` file to its loadable ELF `.so` path (from the
    /// bundle's `Contents/<kBundleArchDir>`; a bundle without binaries for this CPU gives an empty path).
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
    bool parse_param_text(std::uint32_t param_id, const char* text,
                          float& normalized_out) const noexcept override;
    void format_param(std::uint32_t param_id, float normalized, char* buf,
                      std::size_t buf_size) const noexcept override;

    // ---- State & X11 GUI (SPEC PL-4, PL-5, PS-4) ----------------------------------------------
    [[nodiscard]] bool has_state_stream() const noexcept override { return component_ != nullptr; }
    [[nodiscard]] std::uint32_t latency_samples() const noexcept override {
        return latency_.load(std::memory_order_acquire);
    }
    void refresh_latency() noexcept override;
    void refresh_parameters(bool force) noexcept override;
    /// M24: true when the plugin has an auxiliary (sidechain) audio input bus at index 1.
    [[nodiscard]] bool supports_sidechain() const noexcept override { return sidechain_bus_; }
    [[nodiscard]] std::size_t save_state_to_buffer(std::uint8_t* dst,
                                                   std::size_t capacity) const noexcept override;
    bool load_state_from_buffer(const std::uint8_t* src, std::size_t size) noexcept override;

    [[nodiscard]] bool has_gui() const noexcept override;
    /// Known from the plugin scan: skips the editor probe in has_gui().
    void set_has_gui_hint(bool has_gui) noexcept { has_gui_cached_ = has_gui ? 1 : 0; }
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
        std::atomic<bool> pending{false}; ///< `current_norm` still has to reach the processor
        mutable std::atomic<bool> controller_stale{false};
        // UI-thread display cache: getParamStringByValue() is a plugin call (an IPC round-trip
        // to Wine for yabridge plugins), so it runs only when the value changes.
        mutable float formatted_norm = -1.0F;
        mutable std::array<char, 64> formatted{};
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
    /// M22: IMidiMapping of the controller (null if the plugin has none): pitch bend, mod wheel,
    /// sustain, … become parameter changes. Resolved once at load, read-only on the RT thread.
    vst3::IMidiMapping* midi_mapping_ = nullptr;
    std::array<vst3::ParamID, vst3::kMidiCtrlCount> midi_param_{};
    std::array<bool, vst3::kMidiCtrlCount> midi_param_valid_{};
    void resolve_midi_mapping() noexcept;
    /// Notes currently sounding (one bit per channel per key, RT thread only): "all notes off"
    /// becomes one note-off per held note, since VST3 has no such event.
    std::array<std::uint16_t, 128> held_notes_{};
    vst3::IConnectionPoint* component_cp_ = nullptr;  ///< set when component ↔ controller connected
    vst3::IConnectionPoint* controller_cp_ = nullptr;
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
    /// Any thread may set parameters (UI, plugin GUI, automation on the audio thread): a flag per
    /// parameter instead of a queue, which would allow a single writer only.
    std::atomic<bool> params_pending_{false};
    /// Parameters the edit controller (main thread only) has not been told about yet.
    mutable std::atomic<bool> controller_stale_{false};
    void sync_controller() const noexcept;

    // ---- Audio buses (queried from the plugin; preallocated, RT-safe) ------------------------
    static constexpr std::size_t kMaxBuses = 32;
    static constexpr std::size_t kMaxBusChannels = 32;
    static constexpr std::size_t kBlockFrames = 4096;
    void setup_buses();

    /// has_gui() creates a plugin editor to probe it: compute once (-1 unknown, 0/1).
    mutable int has_gui_cached_ = -1;

    std::size_t num_in_buses_ = 0;
    std::atomic<std::uint32_t> latency_{0};
    std::atomic<bool> latency_dirty_{true};
    std::atomic<bool> param_values_dirty_{false}; ///< the plugin announced new values or names
    std::atomic<bool> param_titles_dirty_{false};
    bool sidechain_bus_ = false; ///< input bus 1 is a kAux bus with 1..2 channels (activated)
    std::size_t num_out_buses_ = 0;
    std::array<vst3::AudioBusBuffers, kMaxBuses> in_buses_{};
    std::array<vst3::AudioBusBuffers, kMaxBuses> out_buses_{};
    std::vector<float*> channel_ptrs_;   ///< all bus channels, inputs first
    std::vector<float> channel_scratch_; ///< kBlockFrames floats per channel
};

} // namespace baccan::plugins

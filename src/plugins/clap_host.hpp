#pragma once

#include "audio/devices/device.hpp"

#include <clap/clap.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::plugins {

/// Host wrapper for a single CLAP plugin instance implementing `audio::AudioDevice`
/// (SPEC §9 ST-9, PL-3..PL-5, §12 PS-4, Issue #44).
class ClapHost final : public audio::AudioDevice {
public:
    static constexpr std::size_t kMaxParams = 128;
    static constexpr std::size_t kMaxBlockEvents = 256;

    /// Loads a CLAP plugin `plugin_id` from shared library `binary_path`.
    /// Returns nullptr if loading or initialization fails.
    static std::unique_ptr<ClapHost> create(std::string_view binary_path,
                                            std::string_view plugin_id);

    ~ClapHost() override;

    [[nodiscard]] const char* id() const noexcept override { return plugin_id_.data(); }
    [[nodiscard]] const char* name() const noexcept override { return plugin_name_.data(); }
    [[nodiscard]] audio::DeviceKind kind() const noexcept override { return kind_; }
    [[nodiscard]] const char* format_name() const noexcept override { return "clap"; }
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
    [[nodiscard]] bool has_state_stream() const noexcept override { return ext_state_ != nullptr; }
    [[nodiscard]] std::uint32_t latency_samples() const noexcept override {
        return latency_.load(std::memory_order_acquire);
    }
    void refresh_latency() noexcept override;
    /// The first mono or stereo auxiliary input of an effect can be used as a sidechain.
    [[nodiscard]] bool supports_sidechain() const noexcept override { return sidechain_port_ != 0; }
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
        clap_id clap_param_id = 0;
        std::array<char, 64> name{};
        float min_plain = 0.0F;
        float max_plain = 1.0F;
        float default_norm = 0.0F;
        std::atomic<float> current_norm{0.0F};
        std::atomic<bool> pending{false}; ///< `current_norm` still has to reach the processor
    };

    union UnifiedEvent {
        clap_event_header_t header;
        clap_event_note_t note;
        clap_event_param_value_t param;
        clap_event_midi_t midi;
        clap_event_note_expression_t expression;
    };

    ClapHost() noexcept;

    bool init_plugin(std::string_view binary_path, std::string_view plugin_id);
    bool init_audio_ports();
    void cache_parameters() noexcept;

    // CLAP host callbacks
    static const void* host_get_extension(const clap_host_t* host, const char* ext_id) noexcept;
    static void host_request_restart(const clap_host_t* host) noexcept;
    static void host_request_process(const clap_host_t* host) noexcept;
    static void host_request_callback(const clap_host_t* host) noexcept;

    static bool host_register_timer(const clap_host_t* host, std::uint32_t period_ms,
                                    clap_id* timer_id) noexcept;
    static bool host_unregister_timer(const clap_host_t* host, clap_id timer_id) noexcept;

    static bool host_register_fd(const clap_host_t* host, int fd,
                                 clap_posix_fd_flags_t flags) noexcept;
    static bool host_modify_fd(const clap_host_t* host, int fd,
                               clap_posix_fd_flags_t flags) noexcept;
    static bool host_unregister_fd(const clap_host_t* host, int fd) noexcept;

    void* dl_handle_ = nullptr;
    const clap_plugin_entry_t* entry_ = nullptr;
    const clap_plugin_t* plugin_ = nullptr;
    clap_host_t host_{};
    clap_host_timer_support_t host_timer_ext_{};
    clap_host_latency_t host_latency_ext_{};
    const clap_plugin_latency_t* ext_latency_ = nullptr;
    std::atomic<std::uint32_t> latency_{0};
    std::atomic<bool> latency_dirty_{false};
    static void host_latency_changed(const clap_host_t* host) noexcept;
    clap_host_posix_fd_support_t host_fd_ext_{};

    const clap_plugin_params_t* ext_params_ = nullptr;
    const clap_plugin_state_t* ext_state_ = nullptr;
    const clap_plugin_gui_t* ext_gui_ = nullptr;
    const clap_plugin_timer_support_t* ext_timer_ = nullptr;
    const clap_plugin_posix_fd_support_t* ext_fd_ = nullptr;

    std::array<char, 256> binary_path_{};
    std::array<char, 128> plugin_id_{};
    std::array<char, 128> plugin_name_{};
    audio::DeviceKind kind_ = audio::DeviceKind::Instrument;

    bool activated_ = false;
    bool processing_ = false;
    bool gui_created_ = false;
    double sample_rate_ = 48000.0;
    std::uint32_t max_frames_ = 4096;
    std::int64_t steady_time_ = 0;

    std::uint32_t param_count_ = 0;
    std::array<CachedParam, kMaxParams> params_{};
    /// Any thread may set parameters (UI, plugin GUI, automation on the audio thread): a flag per
    /// parameter instead of a queue, which would allow a single writer only.
    std::atomic<bool> params_pending_{false};
    std::atomic<bool> callback_requested_{false}; ///< run `on_main_thread` from the main thread

    // Pre-allocated RT event buffer and scratch channel buffers
    /// Notes currently sounding, one bit per MIDI channel for each key (RT thread only). The host
    /// turns "all notes off" into one note-off per held note: CLAP has no such event, and a single
    /// note-off would leave the other notes ringing.
    std::array<std::uint16_t, 128> held_notes_{};
    std::array<UnifiedEvent, kMaxBlockEvents> rt_events_{};
    std::uint32_t rt_event_count_ = 0;
    static constexpr std::uint32_t kMaxFrames = 4096;
    static constexpr std::uint32_t kMaxAudioPorts = 32;
    static constexpr std::uint32_t kMaxAudioChannels = 64; // total per direction
    struct AudioPorts {
        std::array<clap_audio_buffer_t, kMaxAudioPorts> buffers{};
        std::array<float*, kMaxAudioChannels> channels{};
        std::vector<float> scratch; // slices of kMaxFrames, allocated once before activation
        std::uint32_t count = 0;
    };
    AudioPorts audio_inputs_;
    AudioPorts audio_outputs_;
    std::uint32_t sidechain_port_ = 0; // zero means none; port zero is the main input

    std::array<clap_id, 32> registered_timers_{};
    std::size_t registered_timer_count_ = 0;
    std::array<int, 32> registered_fds_{};
    std::size_t registered_fd_count_ = 0;
};

} // namespace baccan::plugins

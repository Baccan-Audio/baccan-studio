#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace baccan::audio {

/// Device category (modelled on CLAP plugin features, SPEC §7).
enum class DeviceKind : std::uint8_t {
    Instrument,
    AudioEffect,
};

/// Metadata for a single device parameter (SPEC DV-2, AI-5).
struct ParamInfo {
    std::uint32_t id = 0;
    const char* name = "";
    const char* unit = "";
    float default_normalized = 0.0F;
    const char* group = "General";
};

/// Real-time note event passed to instruments during `process()` (SPEC §7).
enum class NoteEventType : std::uint8_t {
    NoteOn,
    NoteOff,
    AllNotesOff,
    /// M22: `velocity` carries the bend in [-1, 1] (a device maps it to its bend range).
    PitchBend,
    /// M22: `key` is the controller number (1 = mod wheel, 64 = sustain pedal, …), `velocity` the
    /// value in [0, 1].
    ControlChange,
    /// M23 (glide notes): per-note tuning. `key` is the sounding note, `velocity` carries the
    /// offset in semitones (not normalized, +-48) from that note's pitch; it applies to the voices
    /// currently playing that key on `channel` and is reset by the next NoteOn of the key.
    NoteTuning,
};

struct NoteEvent {
    NoteEventType type = NoteEventType::NoteOff;
    std::uint8_t channel = 0;
    std::uint8_t key = 60;
    std::uint32_t sample_offset = 0;
    float velocity = 0.8F; ///< Normalized [0.0, 1.0]
};

/// Per-block audio and event buffers passed to `AudioDevice::process()` (SPEC §7).
struct ProcessContext {
    float* out_l = nullptr;
    float* out_r = nullptr;
    const float* in_l = nullptr;
    const float* in_r = nullptr;
    std::uint32_t nframes = 0;
    double sample_rate = 48000.0;
    double bpm = 120.0;
    const NoteEvent* note_events = nullptr;
    std::uint32_t note_event_count = 0;
    /// M24 sidechain: key signal (another track's pre-fader audio) or null. Only set for devices
    /// whose `supports_sidechain()` is true; valid for `nframes` frames, read-only.
    const float* sidechain_l = nullptr;
    const float* sidechain_r = nullptr;
};

/// One-pole low-pass parameter smoother for zipper-free RT parameter modulation (SPEC DV-3).
class OnePoleSmoother {
public:
    constexpr OnePoleSmoother() noexcept = default;
    explicit constexpr OnePoleSmoother(float initial) noexcept
        : current_(initial)
        , target_(initial) {}

    void set_sample_rate(double sample_rate, float time_ms = 8.0F) noexcept {
        if (sample_rate <= 0.0 || time_ms <= 0.0F) {
            coeff_ = 1.0F;
            return;
        }
        const float tau_samples = static_cast<float>(sample_rate) * (time_ms * 0.001F);
        coeff_ = 1.0F - std::exp(-1.0F / tau_samples);
    }

    void reset(float value) noexcept {
        current_ = value;
        target_ = value;
    }

    void set_target(float target) noexcept { target_ = target; }

    float next() noexcept {
        current_ += coeff_ * (target_ - current_);
        return current_;
    }

    [[nodiscard]] float current() const noexcept { return current_; }

private:
    float current_ = 0.0F;
    float target_ = 0.0F;
    float coeff_ = 0.05F;
};

/// Common interface for built-in instruments/effects and hosted CLAP/VST3 plugins
/// (SPEC §7 DV-1..DV-3, §9 PL-3..PL-4, §12 PS-4).
class AudioDevice {
public:
    AudioDevice() noexcept = default;
    AudioDevice(const AudioDevice&) = delete;
    AudioDevice& operator=(const AudioDevice&) = delete;
    AudioDevice(AudioDevice&&) = delete;
    AudioDevice& operator=(AudioDevice&&) = delete;
    virtual ~AudioDevice() = default;

    [[nodiscard]] virtual const char* id() const noexcept = 0;
    [[nodiscard]] virtual const char* name() const noexcept = 0;
    [[nodiscard]] virtual DeviceKind kind() const noexcept = 0;
    [[nodiscard]] virtual const char* format_name() const noexcept { return "builtin"; }
    [[nodiscard]] virtual const char* binary_path() const noexcept { return ""; }

    /// Called before entering real-time processing when sample rate or max block size changes.
    virtual void activate(double sample_rate, std::uint32_t max_frames) noexcept = 0;
    virtual void deactivate() noexcept {}

    /// Clears internal DSP state (voices, filter histories, delay lines). RT-safe.
    virtual void reset() noexcept = 0;

    /// Real-time audio processing callback (SPEC §4.1: zero allocations, locks, I/O or exceptions).
    virtual void process(const ProcessContext& ctx) noexcept = 0;

    /// M24 plugin delay compensation: samples of latency the device adds (look-ahead, FFT, ...).
    /// Must be cheap and RT-safe to call (a cached value).
    [[nodiscard]] virtual std::uint32_t latency_samples() const noexcept { return 0; }
    /// Main thread: re-reads the latency from the plugin if it announced a change.
    virtual void refresh_latency() noexcept {}

    /// M24: true if the device reads `ProcessContext::sidechain_l/r` (an external key input). The
    /// engine only passes key buffers to such devices.
    [[nodiscard]] virtual bool supports_sidechain() const noexcept { return false; }

    [[nodiscard]] virtual std::uint32_t param_count() const noexcept = 0;
    [[nodiscard]] virtual ParamInfo param_info(std::uint32_t index) const noexcept = 0;
    [[nodiscard]] virtual float get_param_normalized(std::uint32_t param_id) const noexcept = 0;
    virtual void set_param_normalized(std::uint32_t param_id, float value) noexcept = 0;

    /// Formats a parameter's value at `normalized` into `buf` without heap allocation (SPEC DV-2).
    virtual void format_param(std::uint32_t param_id, float normalized, char* buf,
                              std::size_t buf_size) const noexcept = 0;

    /// "Type value" (M23): asks the device itself to interpret text typed for a parameter (VST3
    /// `getParamValueByString`, CLAP `text_to_value`). False = not supported, the caller falls back
    /// to `core::parse_param_text` over `format_param`. Main thread only.
    virtual bool parse_param_text(std::uint32_t /*param_id*/, const char* /*text*/,
                                  float& /*normalized_out*/) const noexcept {
        return false;
    }

    // ---- Factory Presets (First-Party Plugin Contract for UI, MCP & CLI) ----------------------
    [[nodiscard]] virtual std::uint32_t preset_count() const noexcept { return 0; }
    [[nodiscard]] virtual const char* preset_name(std::uint32_t /*index*/) const noexcept {
        return "";
    }
    virtual bool load_preset(std::uint32_t /*index*/) noexcept { return false; }

    // ---- Optional External Plugin State & X11 GUI Hooks (M4, SPEC §9, §12 PS-4) ---------------
    [[nodiscard]] virtual bool has_state_stream() const noexcept { return false; }
    [[nodiscard]] virtual std::size_t save_state_to_buffer(std::uint8_t* /*dst*/,
                                                           std::size_t /*capacity*/) const noexcept {
        return 0;
    }
    virtual bool load_state_from_buffer(const std::uint8_t* /*src*/,
                                        std::size_t /*size*/) noexcept {
        return false;
    }

    [[nodiscard]] virtual bool has_gui() const noexcept { return false; }
    virtual bool attach_gui_x11(unsigned long /*parent_x11_window_id*/,
                                std::uint32_t& /*width_out*/,
                                std::uint32_t& /*height_out*/) noexcept {
        return false;
    }
    virtual void detach_gui() noexcept {}
    virtual void resize_gui(std::uint32_t /*width*/, std::uint32_t /*height*/) noexcept {}
};

/// Non-RT factory for first-party Baccan devices (`"builtin.basic_synth"`, `"baccan.synth"`,
/// `"builtin.delay"`, `"baccan.delay"`, `"builtin.reverb"`, `"baccan.reverb"`, `"baccan.chorus"`,
/// `"baccan.eq3"`, `"baccan.compressor"`). When `is_on_aux` is true, effects default to 100 % wet.
std::unique_ptr<AudioDevice> create_builtin_device(std::string_view device_id,
                                                   bool is_on_aux = false);

} // namespace baccan::audio

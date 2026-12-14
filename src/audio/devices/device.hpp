#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace baccan::core {
struct AudioClipBuffer;
struct SampleSlotModel;
} // namespace baccan::core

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
    int sample_slot = -1; ///< sample slot this parameter shapes (drum pads), -1 for the others
    /// The parameter stands for a MIDI controller (a VST3 IMidiMapping target such as "MIDI CC 0|7"):
    /// it carries what a keyboard plays, not a setting. Its reported value is not the controller's
    /// real position (reFX Nexus reports 0 for channel volume), so it is never saved in a preset nor
    /// written back after a state load: doing so silenced the plugin.
    bool midi_controller = false;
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
    /// M26: channel pressure (channel aftertouch); `velocity` carries the pressure in [0, 1].
    ChannelPressure,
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
    /// Main thread: re-reads the parameter values (and names) of a plugin that changes them itself,
    /// as a sampler does when it loads an instrument. Without `force`, only after it said so.
    virtual void refresh_parameters(bool /*force*/) noexcept {}

    /// M24: true if the device reads `ProcessContext::sidechain_l/r` (an external key input). The
    /// engine only passes key buffers to such devices.
    [[nodiscard]] virtual bool supports_sidechain() const noexcept { return false; }

    /// 0.2: true for an audio effect that also listens to notes (the Baccan Vocoder's synth
    /// carrier). The engine passes the notes its track receives (MIDI clips, a live keyboard) in
    /// `ProcessContext::note_events`, as it does to an instrument. Instruments get them anyway.
    [[nodiscard]] virtual bool accepts_notes() const noexcept { return false; }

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

    // ---- Sample slots (drum pads; docs/AUDIO_ENGINE.md) ----------------------------------------
    /// Number of slots a host can fill with audio, 0 for devices without any.
    [[nodiscard]] virtual std::uint32_t sample_slot_count() const noexcept { return 0; }
    [[nodiscard]] virtual const char* sample_slot_name(std::uint32_t /*slot*/) const noexcept {
        return "";
    }
    /// MIDI key that plays a slot.
    [[nodiscard]] virtual std::uint8_t sample_slot_key(std::uint32_t /*slot*/) const noexcept {
        return 60;
    }
    /// Non-RT: assigns (null: clears) the audio of a slot. Must be safe while `process()` runs, must
    /// never make the audio thread allocate, free or lock, and must do nothing when the slot already
    /// holds the same buffer (the host calls it on every project change).
    virtual void set_sample_slot(std::uint32_t /*slot*/,
                                 std::shared_ptr<const core::AudioClipBuffer> /*buffer*/) {}
    /// Non-RT: the audio last assigned to a slot (null when empty).
    [[nodiscard]] virtual std::shared_ptr<const core::AudioClipBuffer> sample_slot(
        std::uint32_t /*slot*/) const noexcept {
        return nullptr;
    }

    // ---- Sample zones (Baccan Sampler; docs/SAMPLER.md) ---------------------------------------
    /// True for devices that play mapped zones of samples instead of numbered pads.
    [[nodiscard]] virtual bool accepts_sample_zones() const noexcept { return false; }
    /// Non-RT: the zones to play (the whole set, with their audio). Same rules as
    /// `set_sample_slot`: safe while `process()` runs, a no-op when nothing changed.
    virtual void set_sample_zones(const std::vector<core::SampleSlotModel>& /*zones*/) {}
    /// Any thread: the zone and sample frame the newest voice is reading; false when silent.
    [[nodiscard]] virtual bool sample_playhead(std::uint32_t& /*zone_id*/, double& /*frame*/) const noexcept {
        return false;
    }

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

    /// M26: true if the application draws a dedicated Dear ImGui editor for this device (the
    /// analyzers). The drawing code lives in the UI layer; the audio module only reports it.
    [[nodiscard]] virtual bool has_imgui_editor() const noexcept { return false; }
    /// M26, main (UI) thread: consumes the analysis data the audio thread published. The
    /// application calls it every frame for devices with such an editor, open or not.
    virtual void pump_analysis() {}
    /// M26, main (UI) thread: the user closed the device's editor window (a hidden docked tab is
    /// still open). Analysis that only serves the picture can stop.
    virtual void editor_closed() {}
    /// Main thread, on every project sync: the insert is bypassed (the host skips `process()`), so
    /// a device that shows its activity can show none.
    virtual void set_bypassed(bool /*bypassed*/) noexcept {}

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
/// `"baccan.drums"`, `"baccan.sampler"`, `"builtin.delay"`, `"baccan.delay"`, `"builtin.reverb"`, `"baccan.reverb"`, `"baccan.chorus"`,
/// `"baccan.vocoder"`, `"baccan.livetune"`, `"baccan.eq3"`, `"baccan.voice"`, `"baccan.compressor"`, `"baccan.limiter"`, `"baccan.spectrum"`, `"baccan.scope"`,
/// `"baccan.vectorscope"`, `"baccan.meter"`, `"baccan.visualizer"`). When `is_on_aux` is true, effects default to 100 % wet.
std::unique_ptr<AudioDevice> create_builtin_device(std::string_view device_id,
                                                   bool is_on_aux = false);

} // namespace baccan::audio

#pragma once

#include "audio/audio_engine.hpp"
#include "audio/midi_learn.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"
#include "ui/input_picker.hpp"
#include "ui/panels/device_panel.hpp"

#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace baccan::ui {

/// `text` cut to fit `width` pixels in the current font, with "..." at the end, or in the middle
/// (keeping both ends, for device names). Unchanged when it fits. UTF-8 safe.
[[nodiscard]] std::string fit_text(std::string_view text, float width, bool middle = false);

/// `in` switched between mono and a stereo pair. Going to mono keeps the pair's first input unless
/// only the second one carries signal (`peak_first` / `peak_second`: recent peaks of the pair);
/// going to stereo takes the pair (1+2, 3+4, ...) that holds the mono input.
[[nodiscard]] core::TrackInputModel with_input_mode(core::TrackInputModel in, bool stereo, float peak_first,
                                                    float peak_second) noexcept;

/// Mixer View synced 1:1 with Source Tracks + Aux Returns + Master Bus via CommandBus
/// (SPEC UI-5, UI-8, RO-1..RO-4, CB-1).
class MixerView final : public Panel {
public:
    MixerView(audio::AudioEngine& engine, core::CommandBus& command_bus,
              DevicePanel& device_panel) noexcept;
    ~MixerView() override = default;

    [[nodiscard]] const char* id() const override { return "mixer"; }
    [[nodiscard]] const char* title() const override { return "Mixer"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {920.0F, 440.0F}; }
    void draw() override;
    void set_midi_learn(audio::MidiLearn* learn) noexcept { midi_learn_ = learn; }
    /// M26: called when the user picks a microphone / input (one port, or two for a stereo pair)
    /// for a track from the strip's input menu. The owner maps the ports to engine inputs, connects
    /// them and sets the track's input. Returns true on success.
    using InputSourceHandler = std::function<bool(std::uint32_t track_id, const std::vector<std::string>& ports)>;
    void set_input_source_handler(InputSourceHandler handler) { input_handler_ = std::move(handler); }

private:
    /// Rows every strip reserves, so that pan knobs and faders line up across the mixer.
    struct Rows {
        bool output = false;
        bool input = false;      ///< the recording block of Audio tracks
        int sends = 0;           ///< most sends configured on one strip
    };
    [[nodiscard]] Rows rows_needed() const;
    void draw_strip(audio::ChannelStrip& strip, float strip_w, float strip_h);
    void draw_input_block(std::uint32_t track_id, float width);

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    DevicePanel& device_panel_;
    audio::MidiLearn* midi_learn_ = nullptr;
    InputSourceHandler input_handler_;
    PortPickerState input_pick_;
    std::vector<audio::AudioEngine::PortInfo> capture_ports_; ///< cached (refreshed about once a second)
    double capture_ports_time_ = -10.0;
    [[nodiscard]] std::string input_label(const core::TrackInputModel& in);
    [[nodiscard]] std::string input_port(int channel); ///< capture port of engine input `channel`, or empty
    Rows rows_;
    std::unordered_map<std::uint32_t, std::array<float, 2>> recent_input_peaks_; ///< per track, decaying
    void refresh_capture_ports();
    std::vector<audio::ChannelStrip*> strip_snapshot_; ///< Per-frame copy, see draw()
};

} // namespace baccan::ui

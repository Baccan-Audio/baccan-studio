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
        int devices = 0;         ///< most device lines (instrument, inserts, "+") on one strip
    };
    /// Sizes of a strip at the current UI scale. Every section has a fixed height, so the same
    /// parts line up across the mixer and the fader takes exactly what is left.
    struct Layout {
        float strip_w = 0.0F;
        float row_h = 0.0F;
        float slot_h = 0.0F;    ///< a device line
        float knob = 0.0F;      ///< pan knob diameter
        float head_h = 0.0F;    ///< padding, colour bar, name
        float devices_h = 0.0F; ///< the device list (0 when no strip has one)
        float output_h = 0.0F;  ///< output and sends row (0 when no strip has one)
        float input_h = 0.0F;   ///< the recording block of Audio tracks (0 when there is none)
        float pan_h = 0.0F;
        float bottom_h = 0.0F;  ///< under the fader: dB value, M / S, padding
        float min_fader = 0.0F;
        float bottom_row_h = 0.0F; ///< the same on one row (M, the value, S)
        /// Sections left out to fit the height (they move to the strip's ⋯ menu), in this
        /// order: 1 the device list, 2 output and sends, 3 the pan knob, 4 the recording block;
        /// 5 puts the dB value between M and S on one row.
        int fold = 0;
    };
    [[nodiscard]] Rows rows_needed() const;
    [[nodiscard]] static int device_rows(const audio::ChannelStrip& strip);
    /// The sizes for strips `strip_h` tall, with the sections that do not fit folded away.
    [[nodiscard]] Layout layout(float strip_h) const;
    [[nodiscard]] static float strip_height(const Layout& l, int fold);
    void draw_strip(audio::ChannelStrip& strip, const Layout& layout, float strip_h);
    /// The parts of a strip that can fold away, drawn `width` wide (in the strip or its ⋯ menu).
    void draw_devices(audio::ChannelStrip& strip, float width, const Layout& l);
    void draw_output(audio::ChannelStrip& strip, float width);
    void draw_pan(audio::ChannelStrip& strip, float width, float diameter, bool label);

public:
    /// Layout check (tests): on the last frame, how far the lowest control of a strip reached
    /// past the visible bottom of the Mixer (<= 0: everything visible), and the fold level used.
    [[nodiscard]] float last_cut_px() const noexcept { return last_cut_px_; }
    [[nodiscard]] int last_fold() const noexcept { return last_fold_; }

private:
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
    float last_cut_px_ = 0.0F;
    int last_fold_ = 0;
    float visible_bottom_ = 0.0F; ///< screen y of the bottom of the visible strip area (this frame)
    std::unordered_map<std::uint32_t, std::array<float, 2>> recent_input_peaks_; ///< per track, decaying
    void refresh_capture_ports();
    std::vector<audio::ChannelStrip*> strip_snapshot_; ///< Per-frame copy, see draw()
};

} // namespace baccan::ui

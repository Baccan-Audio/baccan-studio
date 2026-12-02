#pragma once

#include "audio/audio_engine.hpp"
#include "audio/midi_learn.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"
#include "ui/panels/drum_pad_view.hpp"
#include "ui/panels/editor_frame.hpp"
#include "ui/panels/plugin_editors.hpp"
#include "ui/panels/plugin_window.hpp"

#include <functional>
#include <array>
#include <cstdint>
#include <utility>

namespace baccan::ui {

/// The Inspector (stage 2; formerly the Device Rack): what the selected track has, top to bottom -
/// its instrument, its effects, its routing and the selected clip - then the selected device with
/// its plugin chooser, presets and parameters, and the live keyboard strip (SPEC §7 DV-2..DV-3,
/// §9 PL-1..PL-5, Issues #25, #28, #43, #46). The panel id stays "device" so saved layouts keep it.
class DevicePanel final : public Panel {
public:
    DevicePanel(audio::AudioEngine& engine, core::CommandBus& command_bus) noexcept;
    ~DevicePanel() override = default;

    /// Replaces the synchronous "Scan Plugins" action (Settings → Plugins background scan).
    void set_scan_handler(std::function<void()> handler) { scan_handler_ = std::move(handler); }
    void set_midi_learn(audio::MidiLearn* learn) noexcept { midi_learn_ = learn; }
    void set_plugin_window_manager(panels::PluginWindowManager* mgr) noexcept {
        plugin_windows_ = mgr;
    }
    void set_plugin_editors(panels::PluginEditors* editors) noexcept { plugin_editors_ = editors; }
    /// Preferences of the editor frame (favourite presets, randomise amount).
    void set_editor_frame_host(panels::EditorFrameHost host) { frame_.set_host(std::move(host)); }
    /// "Open Sampler" on a Baccan Sampler instrument.
    void set_sampler_opener(std::function<void(std::uint32_t track_id)> open) { open_sampler_ = std::move(open); }
    /// "Open Player" on a preset player instrument.
    void set_player_opener(std::function<void(std::uint32_t track_id)> open) { open_player_ = std::move(open); }
    /// The clip selected on the Timeline (track id, clip id; 0 = none), shown in the Clip section.
    using ClipSelection = std::function<std::pair<std::uint32_t, std::uint32_t>()>;
    void set_clip_selection(ClipSelection selection) { clip_selection_ = std::move(selection); }

    [[nodiscard]] const char* id() const override { return "device"; }
    [[nodiscard]] const char* title() const override { return "Inspector"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {640.0F, 420.0F}; }

    void draw_toolbar() override;
    void draw() override;

    /// Selects which track and slot (-1 = instrument, 0..3 = insert) is inspected.
    void select_slot(std::uint32_t track_id, int slot_index) noexcept;
    /// Scrolls the Inspector to the selected device at the next frame (a device line was clicked).
    void reveal_device() noexcept { reveal_device_ = true; }

    [[nodiscard]] std::uint32_t selected_track_id() const noexcept { return selected_track_id_; }
    [[nodiscard]] int selected_slot_index() const noexcept { return selected_slot_index_; }

    /// Computer-keyboard base octave (default 4 -> C4 = MIDI 60).
    [[nodiscard]] int base_octave() const noexcept { return base_octave_; }
    void set_base_octave(int octave) noexcept;

    /// Tracks active notes from QWERTY / on-screen piano for visual feedback.
    void notify_key_state(std::uint8_t midi_key, bool pressed) noexcept;

private:
    /// Instrument, effects, routing and clip of the selected track (the top of the Inspector).
    void draw_track_sections(audio::ChannelStrip& strip);
    /// The selected slot: plugin chooser, presets, sidechain, editor buttons and parameters.
    void draw_device_section(audio::ChannelStrip& strip);
    [[nodiscard]] static float piano_strip_height();
    void draw_parameters(audio::ChannelStrip& strip, audio::AudioDevice& device);
    /// A first-party device's own editor (compressor, equalizer, voice, analyzers) drawn in the
    /// Inspector, or a line saying it is open in its own window.
    void draw_embedded_editor(audio::ChannelStrip& strip, audio::AudioDevice& device);
    void draw_sampler_summary(std::uint32_t track_id);
    void draw_player_summary(std::uint32_t track_id);
    /// One parameter knob with its value, MIDI learn menu and badge.
    void draw_parameter(audio::ChannelStrip& strip, audio::AudioDevice& device,
                        const audio::ParamInfo& info);
    void draw_piano_strip(std::uint32_t target_track_id);

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    panels::DrumPadView drum_pads_;
    audio::MidiLearn* midi_learn_ = nullptr;
    panels::PluginWindowManager* plugin_windows_ = nullptr;
    panels::PluginEditors* plugin_editors_ = nullptr;
    std::uint32_t selected_track_id_ = 1;
    int selected_slot_index_ = -1; // -1 = Instrument, 0..3 = FX Insert
    panels::EditorFrame frame_;
    bool reveal_device_ = false;
    [[nodiscard]] std::string current_plugin_id(const audio::ChannelStrip& strip) const;
    int base_octave_ = 4;
    bool show_keys_ = true; ///< the on-screen keys fit under the Inspector (else only its controls)
    int mouse_held_key_ = -1;
    std::array<bool, 128> key_down_{};
    std::function<void()> scan_handler_;
    std::function<void(std::uint32_t)> open_sampler_;
    std::function<void(std::uint32_t)> open_player_;
    ClipSelection clip_selection_;
};

} // namespace baccan::ui

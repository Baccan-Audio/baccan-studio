#pragma once

#include "audio/audio_engine.hpp"
#include "audio/device_editing.hpp"
#include "core/command_bus.hpp"

#include <imgui.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace baccan::ui::panels {

/// Preferences the frame reads and writes (AppSettings; settable with `settings_set`).
struct EditorFrameHost {
    std::function<bool(const std::string& key)> is_favorite;          ///< favorite_presets
    std::function<void(const std::string& key, bool on)> set_favorite; ///< favorite_presets
    std::function<float()> randomize_amount;                          ///< randomize_amount
    std::function<void(float amount)> set_randomize_amount;
};

/// The header every first-party editor shares (docs/UI_DESIGN.md, stage 3), in the Inspector and in
/// an editor's own window: identity, the preset browser (previous, name, next, favourite), A/B
/// compare, randomise, bypass and a ⋯ menu (save / delete a preset, copy A and B, the randomise
/// amount, where the editor is shown). Every project change goes through the CommandBus (one undo
/// step each) with the same functions the MCP tools use (audio/device_editing.hpp).
class EditorFrame {
public:
    EditorFrame(audio::AudioEngine& engine, core::CommandBus& bus) noexcept : engine_(engine), bus_(bus) {}

    void set_host(EditorFrameHost host) { host_ = std::move(host); }

    enum class Place : std::uint8_t { Inspector, Window };

    /// What the header asks of the panel that holds it.
    struct Request {
        bool pop_out = false; ///< show the editor in its own window
        bool dock = false;    ///< back to the Inspector (close the window)
    };

    /// Draws the header for the device in (`track_id`, `slot_index`); `editor_open` says whether the
    /// device's editor has its own window now (it offers the pop-out / dock button then).
    Request draw_header(std::uint32_t track_id, int slot_index, audio::AudioDevice& device, Place place,
                        bool editor_window_open, bool has_editor);

    /// The width the header's controls need on one row (below that they wrap onto a second one).
    [[nodiscard]] static float one_row_width();

private:
    struct PresetCache {
        std::string plugin_id;
        std::vector<audio::PresetChoice> choices;
        std::chrono::steady_clock::time_point read{};
        std::uint64_t revision = 0;
        int current = -1;
    };

    const PresetCache& presets(audio::AudioDevice& device, const std::string& plugin_id);
    void preset_menu(std::uint32_t track_id, int slot_index, audio::AudioDevice& device, const std::string& plugin_id);
    void save_preset_popup(std::uint32_t track_id, int slot_index, audio::AudioDevice& device,
                           const std::string& plugin_id);
    [[nodiscard]] std::string plugin_id_of(std::uint32_t track_id, int slot_index) const;
    [[nodiscard]] const core::DeviceInstanceModel* model_of(std::uint32_t track_id, int slot_index) const;
    [[nodiscard]] bool favorite(const std::string& key) const { return host_.is_favorite && host_.is_favorite(key); }

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    EditorFrameHost host_;
    PresetCache cache_;
    std::array<char, 64> preset_name_{};
    bool open_save_popup_ = false;
};

/// Pictures of what a group of parameters does, drawn over the top of its card in the Inspector's
/// parameter cards: an oscillator's waveform, a filter's curve, an envelope, a reverb's decay, a
/// delay's echoes, a chorus's sweep. Returns false (drawing nothing) for groups without one.
bool draw_group_picture(const audio::AudioDevice& device, const char* group, ImVec2 size);

} // namespace baccan::ui::panels

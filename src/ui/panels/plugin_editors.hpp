#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "ui/panels/editor_frame.hpp"

#include <cstdint>
#include <vector>

namespace baccan::ui::panels {

/// ImGui editor windows of first-party devices that draw their own interface (the analyzers, Baccan
/// Equalizer and Baccan Voice). An editor is identified by (track, slot) so it
/// follows the device when the graph is rebuilt and closes when the device goes away. Parameter
/// edits made in an editor go through the CommandBus (undoable, coalesced) and the engine, like the
/// Inspector knobs.
class PluginEditors {
public:
    PluginEditors(audio::AudioEngine& engine, core::CommandBus& bus) noexcept
        : engine_(engine)
        , bus_(bus)
        , frame_(engine, bus) {}

    /// Preferences of the editor frame each window shows at its top.
    void set_editor_frame_host(EditorFrameHost host) { frame_.set_host(std::move(host)); }

    /// True when `device` has an ImGui editor.
    [[nodiscard]] static bool has_editor(const audio::AudioDevice* device) noexcept;

    void open(std::uint32_t track_id, int slot_index);
    void close(std::uint32_t track_id, int slot_index);
    [[nodiscard]] bool is_open(std::uint32_t track_id, int slot_index) const noexcept;
    void close_all() { entries_.clear(); }

    /// Draws every open editor; call once per frame.
    void draw();

    /// Lets every device with an editor consume its analysis data (meter holds and a frozen scope
    /// must not depend on an editor being open); call once per frame, also while minimised.
    void pump_devices() const;

private:
    struct Entry {
        std::uint32_t track_id = 0;
        int slot_index = -1;
        bool operator==(const Entry&) const = default;
    };

    audio::AudioDevice* find_device(const Entry& e) const noexcept;

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    EditorFrame frame_;
    std::vector<Entry> entries_;
};

} // namespace baccan::ui::panels

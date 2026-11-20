#pragma once

#include "audio/devices/device.hpp"

#include <SDL3/SDL.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace baccan::ui::panels {

class PluginWindowManager {
public:
    PluginWindowManager() = default;
    ~PluginWindowManager();

    PluginWindowManager(const PluginWindowManager&)            = delete;
    PluginWindowManager& operator=(const PluginWindowManager&) = delete;

    // Opens or focuses a detachable native SDL3 window hosting the plugin's X11 GUI.
    bool open_window_for_device(audio::AudioDevice* device, const char* title = nullptr);

    void close_window_for_device(audio::AudioDevice* device);
    void close_all();

    [[nodiscard]] bool is_window_open(const audio::AudioDevice* device) const noexcept;
    [[nodiscard]] std::size_t open_window_count() const noexcept { return windows_.size(); }

    // Called from AppShell's SDL event loop to handle close/resize of plugin GUI windows.
    // Native-Wayland path: plugin editors live in X11 windows created on XWayland; their events
    // (close, resize) are pumped here once per frame. No-op when no such window is open.
    void poll_x11_events();

    /// Closes the editor windows whose device is no longer alive (`is_alive(device) == false`),
    /// without touching the device (it may already be retired). Called once per frame.
    void close_orphans(const std::function<bool(const audio::AudioDevice*)>& is_alive);
    bool handle_sdl_event(const SDL_Event& event);

private:
    struct HostedWindow {
        audio::AudioDevice* device{nullptr};
        SDL_Window*         sdl_window{nullptr};
        SDL_WindowID        window_id{0};
        unsigned long       x11_window_id{0};
        bool                x_owned{false}; ///< window created by us on XWayland (no SDL window)
        std::uint32_t       last_w{0};
        std::uint32_t       last_h{0};
    };

    std::vector<HostedWindow> windows_;
};

} // namespace baccan::ui::panels

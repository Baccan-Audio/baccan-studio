#include "ui/panels/plugin_window.hpp"

#include <algorithm>
#include <string>

namespace baccan::ui::panels {

PluginWindowManager::~PluginWindowManager() {
    close_all();
}

bool PluginWindowManager::open_window_for_device(audio::AudioDevice* device, const char* title) {
    if (device == nullptr || !device->has_gui()) {
        return false;
    }

    for (auto& hw : windows_) {
        if (hw.device == device && hw.sdl_window != nullptr) {
            SDL_RaiseWindow(hw.sdl_window);
            return true;
        }
    }

    const std::string win_title = (title != nullptr && *title != '\0')
                                      ? std::string(title)
                                      : (std::string("Baccan Plugin — ") + device->name());

    std::uint32_t width  = 640U;
    std::uint32_t height = 420U;

    SDL_Window* sdl_win = SDL_CreateWindow(
        win_title.c_str(),
        static_cast<int>(width),
        static_cast<int>(height),
        SDL_WINDOW_RESIZABLE);
    if (sdl_win == nullptr) {
        return false;
    }

    const SDL_PropertiesID props = SDL_GetWindowProperties(sdl_win);
    Sint64 xid_num = SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    if (xid_num <= 0) {
        // Fallback for dummy/headless SDL video driver during automated tests
        xid_num = static_cast<Sint64>(SDL_GetWindowID(sdl_win));
    }
    const auto x11_xid = static_cast<unsigned long>(xid_num);

    if (!device->attach_gui_x11(x11_xid, width, height)) {
        SDL_DestroyWindow(sdl_win);
        return false;
    }

    if (width > 0U && height > 0U) {
        SDL_SetWindowSize(sdl_win, static_cast<int>(width), static_cast<int>(height));
    }

    HostedWindow hw{};
    hw.device        = device;
    hw.sdl_window    = sdl_win;
    hw.window_id     = SDL_GetWindowID(sdl_win);
    hw.x11_window_id = x11_xid;
    windows_.push_back(hw);
    return true;
}

void PluginWindowManager::close_window_for_device(audio::AudioDevice* device) {
    if (device == nullptr) {
        return;
    }
    auto it = std::ranges::find_if(windows_,
                                   [device](const HostedWindow& hw) { return hw.device == device; });
    if (it == windows_.end()) {
        return;
    }
    if (it->device != nullptr) {
        it->device->detach_gui();
    }
    if (it->sdl_window != nullptr) {
        SDL_DestroyWindow(it->sdl_window);
    }
    windows_.erase(it);
}

void PluginWindowManager::close_all() {
    for (auto& hw : windows_) {
        if (hw.device != nullptr) {
            hw.device->detach_gui();
        }
        if (hw.sdl_window != nullptr) {
            SDL_DestroyWindow(hw.sdl_window);
        }
    }
    windows_.clear();
}

bool PluginWindowManager::is_window_open(const audio::AudioDevice* device) const noexcept {
    if (device == nullptr) {
        return false;
    }
    return std::ranges::any_of(windows_,
                               [device](const HostedWindow& hw) { return hw.device == device; });
}

bool PluginWindowManager::handle_sdl_event(const SDL_Event& event) {
    if (windows_.empty()) {
        return false;
    }
    if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
        const SDL_WindowID wid = event.window.windowID;
        auto it = std::ranges::find_if(windows_,
                                       [wid](const HostedWindow& hw) { return hw.window_id == wid; });
        if (it != windows_.end()) {
            close_window_for_device(it->device);
            return true;
        }
    } else if (event.type == SDL_EVENT_WINDOW_RESIZED) {
        const SDL_WindowID wid = event.window.windowID;
        auto it = std::ranges::find_if(windows_,
                                       [wid](const HostedWindow& hw) { return hw.window_id == wid; });
        if (it != windows_.end() && it->device != nullptr) {
            const auto w = static_cast<std::uint32_t>(std::max(1, event.window.data1));
            const auto h = static_cast<std::uint32_t>(std::max(1, event.window.data2));
            it->device->resize_gui(w, h);
            return true;
        }
    }
    return false;
}

} // namespace baccan::ui::panels

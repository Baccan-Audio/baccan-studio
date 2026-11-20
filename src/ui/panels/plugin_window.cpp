#include "ui/panels/plugin_window.hpp"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <dlfcn.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace baccan::ui::panels {

namespace {

// ---- XWayland path (M19) ---------------------------------------------------------------------
// Plugin editors (CLAP/VST3 X11 embed, yabridge/Wine) need an X11 parent window. Under a native
// Wayland SDL video driver the SDL window has no X11 id, so we create the host window ourselves on
// XWayland. libX11 is loaded lazily (no link-time dependency; a session without XWayland simply
// refuses to open plugin editors).
struct XApi {
    Display* (*open_display)(const char*)                                              = nullptr;
    Window (*create_simple)(Display*, Window, int, int, unsigned, unsigned, unsigned,
                            unsigned long, unsigned long)                              = nullptr;
    int (*destroy)(Display*, Window)                                                   = nullptr;
    int (*map)(Display*, Window)                                                       = nullptr;
    int (*raise_)(Display*, Window)                                                    = nullptr;
    int (*resize)(Display*, Window, unsigned, unsigned)                                = nullptr;
    int (*store_name)(Display*, Window, const char*)                                   = nullptr;
    Atom (*intern)(Display*, const char*, Bool)                                        = nullptr;
    Status (*set_protocols)(Display*, Window, Atom*, int)                              = nullptr;
    int (*select_input)(Display*, Window, long)                                        = nullptr;
    int (*pending)(Display*)                                                           = nullptr;
    int (*next_event)(Display*, XEvent*)                                               = nullptr;
    int (*change_property)(Display*, Window, Atom, Atom, int, int, const unsigned char*, int) = nullptr;
    int (*flush)(Display*)                                                             = nullptr;
    Window (*root)(Display*)                                                           = nullptr;
    Display* dpy                                                                       = nullptr;
    Atom     wm_delete                                                                 = 0;
    bool     tried                                                                     = false;
};

XApi& xapi() {
    static XApi a;
    if (a.tried) {
        return a;
    }
    a.tried = true;
    void* h = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (h == nullptr) {
        return a;
    }
#define BACCAN_XSYM(field, name) \
    a.field = reinterpret_cast<decltype(a.field)>(dlsym(h, name)) /* NOLINT */
    BACCAN_XSYM(open_display, "XOpenDisplay");
    BACCAN_XSYM(create_simple, "XCreateSimpleWindow");
    BACCAN_XSYM(destroy, "XDestroyWindow");
    BACCAN_XSYM(map, "XMapWindow");
    BACCAN_XSYM(raise_, "XRaiseWindow");
    BACCAN_XSYM(resize, "XResizeWindow");
    BACCAN_XSYM(store_name, "XStoreName");
    BACCAN_XSYM(intern, "XInternAtom");
    BACCAN_XSYM(set_protocols, "XSetWMProtocols");
    BACCAN_XSYM(select_input, "XSelectInput");
    BACCAN_XSYM(pending, "XPending");
    BACCAN_XSYM(next_event, "XNextEvent");
    BACCAN_XSYM(change_property, "XChangeProperty");
    BACCAN_XSYM(flush, "XFlush");
    BACCAN_XSYM(root, "XDefaultRootWindow");
#undef BACCAN_XSYM
    if (a.open_display && a.create_simple && a.destroy && a.map && a.raise_ && a.resize &&
        a.store_name && a.intern && a.set_protocols && a.select_input && a.pending &&
        a.next_event && a.change_property && a.flush && a.root) {
        a.dpy = a.open_display(nullptr);
        if (a.dpy != nullptr) {
            a.wm_delete = a.intern(a.dpy, "WM_DELETE_WINDOW", False);
        }
    }
    return a;
}

bool native_wayland_driver() {
    const char* d = SDL_GetCurrentVideoDriver();
    return d != nullptr && std::strcmp(d, "wayland") == 0;
}

} // namespace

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
        if (hw.device == device && hw.x_owned) {
            XApi& x = xapi();
            x.raise_(x.dpy, static_cast<Window>(hw.x11_window_id));
            x.flush(x.dpy);
            return true;
        }
    }

    const std::string win_title = (title != nullptr && *title != '\0')
                                      ? std::string(title)
                                      : (std::string("Baccan Plugin — ") + device->name());

    std::uint32_t width  = 640U;
    std::uint32_t height = 420U;

    if (native_wayland_driver()) {
        XApi& x = xapi();
        if (x.dpy == nullptr) {
            std::fprintf(stderr, "baccan: plugin editors need XWayland, but no X11 display is "
                                 "available (DISPLAY unset?)\n");
            return false;
        }
        const Window xw = x.create_simple(x.dpy, x.root(x.dpy), 0, 0, width, height, 0, 0, 0);
        if (xw == 0) {
            return false;
        }
        x.store_name(x.dpy, xw, win_title.c_str());
        x.change_property(x.dpy, xw, x.intern(x.dpy, "_NET_WM_NAME", False),
                          x.intern(x.dpy, "UTF8_STRING", False), 8, PropModeReplace,
                          reinterpret_cast<const unsigned char*>(win_title.c_str()),
                          static_cast<int>(win_title.size()));
        Atom del = x.wm_delete;
        x.set_protocols(x.dpy, xw, &del, 1);
        x.select_input(x.dpy, xw, StructureNotifyMask);
        x.map(x.dpy, xw);
        x.flush(x.dpy);
        if (!device->attach_gui_x11(static_cast<unsigned long>(xw), width, height)) {
            x.destroy(x.dpy, xw);
            x.flush(x.dpy);
            return false;
        }
        x.resize(x.dpy, xw, width, height);
        x.flush(x.dpy);
        HostedWindow hw{};
        hw.device        = device;
        hw.x11_window_id = static_cast<unsigned long>(xw);
        hw.x_owned       = true;
        hw.last_w        = width;
        hw.last_h        = height;
        windows_.push_back(hw);
        return true;
    }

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
        const char* drv = SDL_GetCurrentVideoDriver();
        if (drv == nullptr || std::strcmp(drv, "dummy") != 0) {
            // Not an X11 window (and not the headless test driver): handing the plugin a bogus
            // parent id would crash bridges such as yabridge. Refuse instead.
            std::fprintf(stderr, "baccan: SDL video driver '%s' has no X11 window for plugin "
                                 "editors\n", drv != nullptr ? drv : "?");
            SDL_DestroyWindow(sdl_win);
            return false;
        }
        // Dummy/headless SDL video driver during automated tests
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
    if (it->x_owned) {
        XApi& x = xapi();
        x.destroy(x.dpy, static_cast<Window>(it->x11_window_id));
        x.flush(x.dpy);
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
        if (hw.x_owned) {
            XApi& x = xapi();
            x.destroy(x.dpy, static_cast<Window>(hw.x11_window_id));
            x.flush(x.dpy);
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

void PluginWindowManager::close_orphans(
    const std::function<bool(const audio::AudioDevice*)>& is_alive) {
    for (std::size_t i = 0; i < windows_.size();) {
        HostedWindow& hw = windows_[i];
        if (hw.device != nullptr && is_alive(hw.device)) {
            ++i;
            continue;
        }
        if (hw.sdl_window != nullptr) {
            SDL_DestroyWindow(hw.sdl_window);
        }
        if (hw.x_owned) {
            XApi& x = xapi();
            x.destroy(x.dpy, static_cast<Window>(hw.x11_window_id));
            x.flush(x.dpy);
        }
        windows_.erase(windows_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

void PluginWindowManager::poll_x11_events() {
    if (!std::ranges::any_of(windows_, [](const HostedWindow& hw) { return hw.x_owned; })) {
        return;
    }
    XApi& x = xapi();
    if (x.dpy == nullptr) {
        return;
    }
    std::vector<audio::AudioDevice*> to_close;
    while (x.pending(x.dpy) > 0) {
        XEvent ev{};
        x.next_event(x.dpy, &ev);
        auto it = std::ranges::find_if(windows_, [&](const HostedWindow& hw) {
            return hw.x_owned && hw.x11_window_id == static_cast<unsigned long>(ev.xany.window);
        });
        if (it == windows_.end()) {
            continue;
        }
        if (ev.type == ClientMessage &&
            static_cast<Atom>(ev.xclient.data.l[0]) == x.wm_delete) {
            to_close.push_back(it->device);
        } else if (ev.type == ConfigureNotify) {
            const auto w = static_cast<std::uint32_t>(std::max(1, ev.xconfigure.width));
            const auto h = static_cast<std::uint32_t>(std::max(1, ev.xconfigure.height));
            if (w != it->last_w || h != it->last_h) {
                it->last_w = w;
                it->last_h = h;
                it->device->resize_gui(w, h);
            }
        }
    }
    for (auto* dev : to_close) {
        close_window_for_device(dev);
    }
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

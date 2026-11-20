#include "ui/window_title.hpp"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <dlfcn.h>

#include <cstring>

namespace baccan::ui {

namespace {

struct XTitleApi {
    Atom (*intern)(Display*, const char*, Bool)                                          = nullptr;
    int (*change_property)(Display*, Window, Atom, Atom, int, int, const unsigned char*, int) = nullptr;
    int (*flush)(Display*)                                                               = nullptr;
    bool ok                                                                              = false;
};

const XTitleApi& api() {
    static const XTitleApi a = [] {
        XTitleApi t;
        void* h = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (h == nullptr) {
            return t;
        }
        t.intern = reinterpret_cast<decltype(t.intern)>(dlsym(h, "XInternAtom"));                // NOLINT
        t.change_property = reinterpret_cast<decltype(t.change_property)>(dlsym(h, "XChangeProperty")); // NOLINT
        t.flush = reinterpret_cast<decltype(t.flush)>(dlsym(h, "XFlush"));                      // NOLINT
        t.ok = t.intern != nullptr && t.change_property != nullptr && t.flush != nullptr;
        return t;
    }();
    return a;
}

} // namespace

void set_window_title(SDL_Window* window, const std::string& title) {
    if (window == nullptr) {
        return;
    }
    SDL_SetWindowTitle(window, title.c_str());
    const char* driver = SDL_GetCurrentVideoDriver();
    if (driver == nullptr || std::strcmp(driver, "x11") != 0) {
        return;
    }
    const XTitleApi& x = api();
    if (!x.ok) {
        return;
    }
    const SDL_PropertiesID props = SDL_GetWindowProperties(window);
    auto* display = static_cast<Display*>(
        SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr));
    const auto xid = static_cast<Window>(
        SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    if (display == nullptr || xid == 0) {
        return;
    }
    x.change_property(display, xid, x.intern(display, "_NET_WM_NAME", False),
                      x.intern(display, "UTF8_STRING", False), 8, PropModeReplace,
                      reinterpret_cast<const unsigned char*>(title.c_str()),
                      static_cast<int>(title.size()));
    x.flush(display);
}

} // namespace baccan::ui

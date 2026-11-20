#pragma once

#include <SDL3/SDL.h>

#include <string>

namespace baccan::ui {

/// Sets the window title. On the X11 video driver SDL3 stops updating `_NET_WM_NAME` once the title
/// contains non-ASCII characters (project names such as "città"), so the property is also written
/// directly (UTF-8) through libX11, loaded at runtime on SDL's own display connection.
void set_window_title(SDL_Window* window, const std::string& title);

} // namespace baccan::ui

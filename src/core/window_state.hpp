#pragma once

#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::core {

/// The main window as it was last seen, kept in `settings.json` ("window") and restored at the next
/// start (docs/UI_WINDOWING.md). Sizes and positions are in window coordinates (what
/// `SDL_GetWindowSize` / `SDL_GetWindowPosition` report), not in pixels.
struct WindowSettings {
    /// The normal size: the one the window comes back to when it is not maximised or full screen.
    /// 0 = never saved (the first start).
    int width = 0;
    int height = 0;
    /// Where the window was (not saved where the platform does not let a program place its window:
    /// Wayland).
    bool has_position = false;
    int x = 0;
    int y = 0;
    bool maximized = false;
    bool fullscreen = false;

    [[nodiscard]] bool saved() const noexcept { return width > 0 && height > 0; }
    bool operator==(const WindowSettings&) const = default;
};

/// A rectangle on the desktop (a display's usable bounds), in window coordinates.
struct ScreenRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    [[nodiscard]] bool valid() const noexcept { return w > 0 && h > 0; }
    bool operator==(const ScreenRect&) const = default;
};

/// The smallest window a saved size is brought up to (unless the display itself is smaller).
inline constexpr int kMinWindowWidth = 640;
inline constexpr int kMinWindowHeight = 480;
/// Sizes beyond this are not taken from a file (a damaged or hand-edited settings.json).
inline constexpr int kMaxWindowSide = 32768;

/// "1280x800" (BACCAN_WINDOW_SIZE) as width and height; nothing for any other text or a size
/// below 320 x 240.
[[nodiscard]] std::optional<std::pair<int, int>> parse_window_size(std::string_view text);

/// How the main window opens.
struct WindowPlan {
    int width = 0;
    int height = 0;
    bool place = false; ///< move it to x, y (otherwise it is centred)
    int x = 0;
    int y = 0;
    bool maximized = false;
    bool fullscreen = false;
    bool restored = false; ///< the size came from the saved state

    bool operator==(const WindowPlan&) const = default;
};

/// The size a window gets when nothing is saved: 1600 x 1000 design pixels at `scale` (the
/// display's content scale), at most 90 % of the usable area when that is known.
[[nodiscard]] WindowPlan default_window_plan(const ScreenRect& usable, float scale);

/// What the window needs to open where it was. `displays` are the usable bounds of the displays,
/// the primary one first (empty when unknown). `forced` is a scripted size (BACCAN_WINDOW_SIZE),
/// `reset` the --reset-layout flag: both ignore the saved state. A saved size is brought within
/// the usable area of the display the window was on (the primary one when that display is gone or
/// the position is unknown); a position is used only when `can_position` and the window's top
/// edge is still on a display.
[[nodiscard]] WindowPlan plan_window(const WindowSettings& saved, const std::vector<ScreenRect>& displays,
                                     float scale, bool can_position,
                                     std::optional<std::pair<int, int>> forced = std::nullopt, bool reset = false);

/// Brings values read from a file back into range (sizes, a position far off any desktop).
void sanitize(WindowSettings& window);

} // namespace baccan::core

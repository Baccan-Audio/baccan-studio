#pragma once

#include <cstdint>
#include <string_view>

namespace baccan::core {

/// User preference for the SDL video driver (SPEC WN-1).
enum class VideoDriverPreference : std::uint8_t {
    PreferX11, ///< Force X11/XWayland on Wayland sessions (MVP default).
    Auto,      ///< Let SDL decide (native Wayland when available).
    Wayland,   ///< Force native Wayland.
};

/// Parses "x11" / "auto" / "wayland" (case-sensitive). Unknown values yield `fallback`.
VideoDriverPreference parse_video_driver(std::string_view text, VideoDriverPreference fallback);

/// Inverse of parse_video_driver().
std::string_view to_string(VideoDriverPreference pref);

/// Returns the value to pass to `SDL_HINT_VIDEO_DRIVER`, or an empty view to leave SDL alone.
///
/// @param setting         preference stored in the user settings
/// @param env_override    value of `BACCAN_VIDEO_DRIVER` (empty if unset); takes precedence
/// @param wayland_session true when running inside a Wayland session
std::string_view choose_video_driver(VideoDriverPreference setting, std::string_view env_override,
                                     bool wayland_session);

} // namespace baccan::core

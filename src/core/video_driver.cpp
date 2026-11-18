#include "core/video_driver.hpp"

namespace baccan::core {

VideoDriverPreference parse_video_driver(std::string_view text, VideoDriverPreference fallback) {
    if (text == "x11") {
        return VideoDriverPreference::PreferX11;
    }
    if (text == "auto") {
        return VideoDriverPreference::Auto;
    }
    if (text == "wayland") {
        return VideoDriverPreference::Wayland;
    }
    return fallback;
}

std::string_view to_string(VideoDriverPreference pref) {
    switch (pref) {
    case VideoDriverPreference::PreferX11:
        return "x11";
    case VideoDriverPreference::Auto:
        return "auto";
    case VideoDriverPreference::Wayland:
        return "wayland";
    }
    return "x11";
}

std::string_view choose_video_driver(VideoDriverPreference setting, std::string_view env_override,
                                     bool wayland_session) {
    const VideoDriverPreference effective = parse_video_driver(env_override, setting);
    switch (effective) {
    case VideoDriverPreference::PreferX11:
        // Only meaningful on Wayland: on a plain X11 session SDL already picks X11.
        return wayland_session ? std::string_view{"x11"} : std::string_view{};
    case VideoDriverPreference::Wayland:
        return "wayland";
    case VideoDriverPreference::Auto:
        return {};
    }
    return {};
}

} // namespace baccan::core

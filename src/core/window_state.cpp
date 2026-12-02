#include "core/window_state.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace baccan::core {

namespace {

std::optional<int> whole_number(std::string_view text) {
    int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || text.empty()) {
        return std::nullopt;
    }
    return value;
}

/// The display that holds most of the window's top edge (where its title bar is), if one holds
/// enough of it to grab: the window can be moved from there.
const ScreenRect* display_under_title(const WindowSettings& saved, const std::vector<ScreenRect>& displays) {
    constexpr long long kGrab = 64;
    const long long left = saved.x;
    const long long right = left + saved.width;
    const long long top_y = static_cast<long long>(saved.y) + 8; // inside the title bar, below its edge
    const ScreenRect* best = nullptr;
    long long best_overlap = kGrab - 1;
    for (const ScreenRect& d : displays) {
        if (!d.valid() || top_y < d.y || top_y >= static_cast<long long>(d.y) + d.h) {
            continue;
        }
        const long long overlap = std::min(right, static_cast<long long>(d.x) + d.w) - std::max(left, static_cast<long long>(d.x));
        if (overlap > best_overlap) {
            best = &d;
            best_overlap = overlap;
        }
    }
    return best;
}

/// `value` brought within [low, high]; when the room is smaller than `low`, the room.
int fit(int value, int low, int high) {
    if (high <= 0) {
        return std::max(value, low);
    }
    return std::clamp(value, std::min(low, high), high);
}

} // namespace

std::optional<std::pair<int, int>> parse_window_size(std::string_view text) {
    const auto x = text.find('x');
    if (x == std::string_view::npos) {
        return std::nullopt;
    }
    const auto w = whole_number(text.substr(0, x));
    const auto h = whole_number(text.substr(x + 1));
    if (!w || !h || *w < 320 || *h < 240 || *w > kMaxWindowSide || *h > kMaxWindowSide) {
        return std::nullopt;
    }
    return std::pair{*w, *h};
}

WindowPlan default_window_plan(const ScreenRect& usable, float scale) {
    const float s = std::isfinite(scale) && scale > 0.0F ? scale : 1.0F;
    WindowPlan plan;
    plan.width = static_cast<int>(1600.0F * s);
    plan.height = static_cast<int>(1000.0F * s);
    if (usable.valid()) {
        plan.width = std::min(plan.width, static_cast<int>(static_cast<float>(usable.w) * 0.9F));
        plan.height = std::min(plan.height, static_cast<int>(static_cast<float>(usable.h) * 0.9F));
    }
    return plan;
}

WindowPlan plan_window(const WindowSettings& saved_in, const std::vector<ScreenRect>& displays, float scale,
                       bool can_position, std::optional<std::pair<int, int>> forced, bool reset) {
    const ScreenRect primary = displays.empty() ? ScreenRect{} : displays.front();
    WindowPlan plan = default_window_plan(primary, scale);
    if (forced.has_value()) {
        plan.width = forced->first;
        plan.height = forced->second;
        return plan;
    }
    WindowSettings saved = saved_in;
    sanitize(saved);
    if (reset || !saved.saved()) {
        return plan;
    }
    const ScreenRect* on = saved.has_position ? display_under_title(saved, displays) : nullptr;
    const ScreenRect area = on != nullptr ? *on : primary;
    plan.width = fit(saved.width, kMinWindowWidth, area.w);
    plan.height = fit(saved.height, kMinWindowHeight, area.h);
    if (can_position && on != nullptr) {
        plan.place = true;
        plan.x = std::clamp(saved.x, on->x, on->x + on->w - plan.width);
        plan.y = std::clamp(saved.y, on->y, on->y + on->h - plan.height);
    }
    plan.maximized = saved.maximized;
    plan.fullscreen = saved.fullscreen;
    plan.restored = true;
    return plan;
}

void sanitize(WindowSettings& window) {
    if (window.width < 320 || window.height < 240 || window.width > kMaxWindowSide ||
        window.height > kMaxWindowSide) {
        window.width = 0;
        window.height = 0;
    }
    constexpr int kFar = 1 << 20; // no desktop reaches this far
    if (window.x < -kFar || window.x > kFar || window.y < -kFar || window.y > kFar) {
        window.has_position = false;
    }
    if (!window.has_position) {
        window.x = 0;
        window.y = 0;
    }
}

} // namespace baccan::core

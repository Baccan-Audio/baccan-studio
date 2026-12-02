// The main window opens as it was left (docs/UI_WINDOWING.md): the pure parts of the restore.
#include "core/app_settings.hpp"
#include "core/window_state.hpp"

#include <catch2/catch_test_macros.hpp>

#include <vector>

namespace core = baccan::core;
using core::ScreenRect;
using core::WindowPlan;
using core::WindowSettings;

namespace {

const std::vector<ScreenRect> kOneScreen{{0, 0, 1920, 1050}};

WindowSettings saved(int w, int h) {
    WindowSettings s;
    s.width = w;
    s.height = h;
    return s;
}

} // namespace

TEST_CASE("Window: a scripted size is read as WxH and nothing else", "[window]") {
    CHECK(core::parse_window_size("1280x800") == std::pair{1280, 800});
    CHECK(core::parse_window_size("320x240") == std::pair{320, 240});
    CHECK_FALSE(core::parse_window_size(""));
    CHECK_FALSE(core::parse_window_size("1280"));
    CHECK_FALSE(core::parse_window_size("1280x"));
    CHECK_FALSE(core::parse_window_size("x800"));
    CHECK_FALSE(core::parse_window_size("1280x800x2"));
    CHECK_FALSE(core::parse_window_size(" 1280x800"));
    CHECK_FALSE(core::parse_window_size("-1280x800"));
    CHECK_FALSE(core::parse_window_size("319x800"));
    CHECK_FALSE(core::parse_window_size("99999x800"));
    CHECK_FALSE(core::parse_window_size("99999999999999999999x800"));
}

TEST_CASE("Window: the first start opens at today's default size, centred", "[window]") {
    const WindowPlan plan = core::plan_window(WindowSettings{}, kOneScreen, 1.0F, true);
    CHECK(plan.width == 1600);
    CHECK(plan.height == 945); // 90 % of the usable height
    CHECK_FALSE(plan.place);
    CHECK_FALSE(plan.maximized);
    CHECK_FALSE(plan.restored);
    CHECK(plan == core::default_window_plan(kOneScreen.front(), 1.0F));
    // A scaled display: 1600 x 1000 design pixels, within the screen.
    const WindowPlan big = core::plan_window(WindowSettings{}, {{0, 0, 3840, 2100}}, 2.0F, true);
    CHECK(big.width == 3200);
    CHECK(big.height == 1890);
    // Nothing known about the displays: the design size.
    CHECK(core::plan_window(WindowSettings{}, {}, 1.0F, true).width == 1600);
    CHECK(core::plan_window(WindowSettings{}, {}, 0.0F, true).height == 1000);
}

TEST_CASE("Window: a saved size, position and state come back", "[window]") {
    WindowSettings s = saved(1300, 850);
    s.has_position = true;
    s.x = 200;
    s.y = 100;
    s.maximized = true;
    const WindowPlan plan = core::plan_window(s, kOneScreen, 1.0F, true);
    CHECK(plan.restored);
    CHECK(plan.width == 1300);
    CHECK(plan.height == 850);
    CHECK(plan.place);
    CHECK(plan.x == 200);
    CHECK(plan.y == 100);
    CHECK(plan.maximized);
    CHECK_FALSE(plan.fullscreen);
    // Where a program cannot place its window (Wayland), size and state only.
    const WindowPlan wayland = core::plan_window(s, kOneScreen, 1.0F, false);
    CHECK_FALSE(wayland.place);
    CHECK(wayland.width == 1300);
    CHECK(wayland.maximized);
    s.fullscreen = true;
    CHECK(core::plan_window(s, kOneScreen, 1.0F, true).fullscreen);
}

TEST_CASE("Window: a saved size larger than the display is brought within it", "[window]") {
    WindowSettings s = saved(3000, 2000);
    const WindowPlan plan = core::plan_window(s, {{0, 0, 1280, 770}}, 1.0F, true);
    CHECK(plan.width == 1280);
    CHECK(plan.height == 770);
    // A window partly off the right edge is moved back onto the display.
    s = saved(1000, 700);
    s.has_position = true;
    s.x = 1500;
    s.y = 300;
    const WindowPlan moved = core::plan_window(s, kOneScreen, 1.0F, true);
    CHECK(moved.place);
    CHECK(moved.x == 920);
    CHECK(moved.y == 300);
    // A tiny saved size grows to the smallest useful window, unless the display is smaller still.
    CHECK(core::plan_window(saved(400, 300), kOneScreen, 1.0F, true).width == core::kMinWindowWidth);
    CHECK(core::plan_window(saved(400, 300), kOneScreen, 1.0F, true).height == core::kMinWindowHeight);
    CHECK(core::plan_window(saved(400, 300), {{0, 0, 600, 400}}, 1.0F, true).width == 600);
}

TEST_CASE("Window: a window on a display that is gone opens on the primary one", "[window]") {
    const std::vector<ScreenRect> two{{0, 0, 1920, 1050}, {1920, 0, 2560, 1400}};
    WindowSettings s = saved(2400, 1300);
    s.has_position = true;
    s.x = 2000;
    s.y = 50;
    const WindowPlan both = core::plan_window(s, two, 1.0F, true);
    CHECK(both.place);
    CHECK(both.x == 2000);
    CHECK(both.width == 2400); // the second display has the room
    const WindowPlan one = core::plan_window(s, kOneScreen, 1.0F, true);
    CHECK_FALSE(one.place);      // centred instead
    CHECK(one.width == 1920);    // within the primary display
    CHECK(one.height == 1050);
    // Above every display (its title bar out of reach): not placed there.
    s = saved(1000, 700);
    s.has_position = true;
    s.x = 100;
    s.y = -600;
    CHECK_FALSE(core::plan_window(s, kOneScreen, 1.0F, true).place);
}

TEST_CASE("Window: a scripted size and --reset-layout ignore the saved state", "[window]") {
    WindowSettings s = saved(1300, 850);
    s.maximized = true;
    const WindowPlan forced = core::plan_window(s, kOneScreen, 1.0F, true, std::pair{1024, 700});
    CHECK(forced.width == 1024);
    CHECK(forced.height == 700);
    CHECK_FALSE(forced.maximized);
    CHECK_FALSE(forced.restored);
    const WindowPlan reset = core::plan_window(s, kOneScreen, 1.0F, true, std::nullopt, true);
    CHECK(reset == core::default_window_plan(kOneScreen.front(), 1.0F));
}

TEST_CASE("Window: the saved state survives settings.json and damaged values do not", "[window][settings]") {
    core::AppSettings settings;
    settings.window = saved(1300, 850);
    settings.window.has_position = true;
    settings.window.x = -20;
    settings.window.y = 40;
    settings.window.maximized = true;
    CHECK(core::settings_from_json(core::to_json(settings)).window == settings.window);

    // No position where none was saved (Wayland).
    settings.window.has_position = false;
    settings.window.x = 0;
    settings.window.y = 0;
    CHECK(core::settings_from_json(core::to_json(settings)).window == settings.window);

    // Files from before: no window block, the first-start default.
    CHECK_FALSE(core::settings_from_json(R"({"vsync": false})").window.saved());
    // Nonsense sizes are dropped, a position far off any desktop too.
    const auto read = [](const char* text) { return core::settings_from_json(text).window; };
    CHECK_FALSE(read(R"({"window": {"width": -5, "height": 800}})").saved());
    CHECK_FALSE(read(R"({"window": {"width": 100000, "height": 800}})").saved());
    CHECK_FALSE(read(R"({"window": {"width": "wide", "height": 800}})").saved());
    CHECK_FALSE(read(R"({"window": {"width": 1200, "height": 800, "x": 99999999, "y": 0}})").has_position);
    CHECK_FALSE(read(R"({"window": {"width": 1200, "height": 800, "x": 10}})").has_position);
    CHECK(read(R"({"window": {"width": 1200, "height": 800, "x": 10, "y": 20}})").has_position);
    CHECK_FALSE(read(R"({"window": [1, 2]})").saved());
}

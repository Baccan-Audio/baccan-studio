#include "ui/app_shell.hpp"

#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "baccan/version.hpp"
#include "core/app_settings.hpp"
#include "core/command_bus.hpp"
#include "core/paths.hpp"
#include "core/project_io.hpp"
#include "core/project_model.hpp"
#include "core/video_driver.hpp"
#include "extensions/extension_manager.hpp"
#include "plugins/plugin_event_loop.hpp"
#include "plugins/plugin_scanner.hpp"
#include "ui/panel_host.hpp"
#include "ui/panels/browser_panel.hpp"
#include "ui/panels/device_panel.hpp"
#include "ui/panels/mixer_view.hpp"
#include "ui/panels/piano_roll_view.hpp"
#include "ui/panels/plugin_window.hpp"
#include "ui/panels/timeline_view.hpp"
#include "ui/panels/transport_bar.hpp"
#include "ui/theme.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>
#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::ui {

namespace {

constexpr float kBaseFontSize = 15.0F;
constexpr const char* kGlslVersion = "#version 330 core";
constexpr std::chrono::milliseconds kSettingsSaveThrottle{1000};

/// Maps a QWERTY keycode to a semitone offset [0..24] above the current base octave, or -1.
int keycode_to_semitone(SDL_Keycode key) noexcept {
    switch (key) {
    case SDLK_Z:
        return 0;
    case SDLK_S:
        return 1;
    case SDLK_X:
        return 2;
    case SDLK_D:
        return 3;
    case SDLK_C:
        return 4;
    case SDLK_V:
        return 5;
    case SDLK_G:
        return 6;
    case SDLK_B:
        return 7;
    case SDLK_H:
        return 8;
    case SDLK_N:
        return 9;
    case SDLK_J:
        return 10;
    case SDLK_M:
        return 11;
    case SDLK_COMMA:
    case SDLK_Q:
        return 12;
    case SDLK_2:
        return 13;
    case SDLK_W:
        return 14;
    case SDLK_3:
        return 15;
    case SDLK_E:
        return 16;
    case SDLK_R:
        return 17;
    case SDLK_5:
        return 18;
    case SDLK_T:
        return 19;
    case SDLK_6:
        return 20;
    case SDLK_Y:
        return 21;
    case SDLK_7:
        return 22;
    case SDLK_U:
        return 23;
    case SDLK_I:
        return 24;
    default:
        return -1;
    }
}

bool is_wayland_session() {
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    const char* session = std::getenv("XDG_SESSION_TYPE");
    return (wayland != nullptr && *wayland != '\0') ||
           (session != nullptr && std::string_view(session) == "wayland");
}

std::string_view env_or_empty(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? std::string_view(value) : std::string_view{};
}

struct GlVersion {
    int major;
    int minor;
};

void sanitize_monitors(SDL_Window* window) {
    ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    SDL_GetWindowPosition(window, &x, &y);
    SDL_GetWindowSize(window, &w, &h);
    const ImVec2 pos(static_cast<float>(x), static_cast<float>(y));
    const ImVec2 size(static_cast<float>(std::max(w, 640)), static_cast<float>(std::max(h, 480)));

    if (pio.Monitors.empty()) {
        ImGuiPlatformMonitor monitor;
        monitor.MainPos = monitor.WorkPos = pos;
        monitor.MainSize = monitor.WorkSize = size;
        monitor.DpiScale = 1.0F;
        pio.Monitors.push_back(monitor);
        return;
    }
    for (ImGuiPlatformMonitor& monitor : pio.Monitors) {
        if (monitor.MainSize.x <= 0.0F || monitor.MainSize.y <= 0.0F) {
            monitor.MainPos = pos;
            monitor.MainSize = size;
        }
        if (monitor.WorkSize.x <= 0.0F || monitor.WorkSize.y <= 0.0F) {
            monitor.WorkPos = monitor.MainPos;
            monitor.WorkSize = monitor.MainSize;
        }
        if (monitor.DpiScale <= 0.0F) {
            monitor.DpiScale = 1.0F;
        }
    }
}

class HostedExtensionPanel final : public Panel {
public:
    HostedExtensionPanel(
        extensions::ExtensionManager& mgr,
        std::string                   panel_id,
        std::string                   panel_title)
        : mgr_(mgr)
        , id_(std::move(panel_id))
        , title_(std::move(panel_title)) {
    }

    [[nodiscard]] const char* id() const override { return id_.c_str(); }
    [[nodiscard]] const char* title() const override { return title_.c_str(); }

    void draw() override {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(palette::kAccent), "%s", title_.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("(%s)", id_.c_str());
        ImGui::Separator();
        mgr_.render_custom_panel(id_, ImGui::GetCurrentContext());
        for (const auto& act : mgr_.actions()) {
            if (ImGui::Button(act.label.c_str())) {
                (void)mgr_.trigger_action(act.id);
            }
        }
    }

private:
    extensions::ExtensionManager& mgr_;
    std::string                   id_;
    std::string                   title_;
};

} // namespace

struct AppShell::Impl {
    AppOptions options;
    std::filesystem::path config_dir;
    std::filesystem::path settings_path;
    std::filesystem::path active_project_path;
    std::filesystem::path active_wav_path;
    std::string ini_path; // must outlive the ImGui context (io.IniFilename)
    core::AppSettings settings;
    audio::AudioEngine audio_engine;
    core::CommandBus command_bus{core::make_first_playable_demo_project()};
    ai::McpServer mcp_server{command_bus, audio_engine};
    extensions::ExtensionManager extension_manager{mcp_server};
    PanelHost panels{settings};
    panels::PluginWindowManager plugin_windows;
    DevicePanel* device_panel = nullptr;
    PianoRollView* piano_roll = nullptr;

    SDL_Window* window = nullptr;
    SDL_GLContext gl_context = nullptr;
    GlVersion gl_version{0, 0};
    bool imgui_ready = false;

    bool quit_requested = false;
    bool reset_layout_requested = false;
    bool show_about = false;
    bool show_imgui_demo = false;
    bool settings_dirty = false;
    std::string status_banner;
    std::chrono::steady_clock::time_point last_settings_save;

    explicit Impl(AppOptions opts)
        : options(std::move(opts)) {}

    bool init_sdl() const;
    bool init_window();
    void init_imgui();
    void shutdown();

    void save_project_to_disk(const std::filesystem::path& path);
    void load_project_from_disk(const std::filesystem::path& path);
    void export_wav_to_disk(const std::filesystem::path& path);

    void handle_key_event(const SDL_KeyboardEvent& key_ev, bool pressed);
    void draw_frame();
    void draw_main_menu();
    void draw_about_popup();
    ImGuiID draw_dockspace();
    void build_default_layout(ImGuiID dockspace_id);
    void render();
    void maybe_save_settings(bool force);
    bool save_screenshot(const std::filesystem::path& path) const;
};

// ---------------------------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------------------------

bool AppShell::Impl::init_sdl() const {
    const std::string driver{core::choose_video_driver(
        settings.video_driver, env_or_empty("BACCAN_VIDEO_DRIVER"), is_wayland_session())};
    if (!driver.empty()) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, driver.c_str());
    }
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        return true;
    }
    if (!driver.empty()) {
        std::fprintf(stderr, "baccan: SDL_Init with driver '%s' failed (%s); retrying with auto\n",
                     driver.c_str(), SDL_GetError());
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "");
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
            return true;
        }
    }
    std::fprintf(stderr, "baccan: SDL_Init failed: %s\n", SDL_GetError());
    return false;
}

bool AppShell::Impl::init_window() {
    const float scale = [] {
        const float s = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
        return s > 0.0F ? s : 1.0F;
    }();

    int width = static_cast<int>(1600.0F * scale);
    int height = static_cast<int>(1000.0F * scale);
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable) && usable.w > 0 &&
        usable.h > 0) {
        width = std::min(width, static_cast<int>(static_cast<float>(usable.w) * 0.9F));
        height = std::min(height, static_cast<int>(static_cast<float>(usable.h) * 0.9F));
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

    const std::string title = std::string(kAppName) + " " + kVersionString;
    window = SDL_CreateWindow(title.c_str(), width, height,
                              SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN |
                                  SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (window == nullptr) {
        std::fprintf(stderr, "baccan: SDL_CreateWindow failed: %s\n", SDL_GetError());
        return false;
    }

    // D-002: request OpenGL 4.6 core, fall back to 3.3 core.
    for (const GlVersion v : {GlVersion{4, 6}, GlVersion{3, 3}}) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, v.major);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, v.minor);
        gl_context = SDL_GL_CreateContext(window);
        if (gl_context != nullptr) {
            gl_version = v;
            break;
        }
    }
    if (gl_context == nullptr) {
        std::fprintf(stderr, "baccan: OpenGL context creation failed: %s\n", SDL_GetError());
        return false;
    }
    SDL_GL_MakeCurrent(window, gl_context);
    // Smoke runs measure raw throughput and must not stall on throttled/invisible outputs.
    SDL_GL_SetSwapInterval(settings.vsync && options.max_frames == 0 ? 1 : 0);
    SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    SDL_ShowWindow(window);
    return true;
}

void AppShell::Impl::init_imgui() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    io.ConfigDpiScaleFonts = true;
    io.ConfigDpiScaleViewports = true;
    io.IniFilename = ini_path.c_str();

    const float scale = [] {
        const float s = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
        return s > 0.0F ? s : 1.0F;
    }();
    apply_theme(scale);
    load_fonts(kBaseFontSize);

    ImGui_ImplSDL3_InitForOpenGL(window, gl_context);
    ImGui_ImplOpenGL3_Init(kGlslVersion);
    imgui_ready = true;

    if (options.reset_layout) {
        ImGui::LoadIniSettingsFromMemory("");
        reset_layout_requested = true;
    }
}

void AppShell::Impl::shutdown() {
    mcp_server.stop();
    extension_manager.unload_all();
    plugin_windows.close_all();
    audio_engine.stop();
    maybe_save_settings(true);
    if (imgui_ready) {
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        imgui_ready = false;
    }
    if (gl_context != nullptr) {
        SDL_GL_DestroyContext(gl_context);
        gl_context = nullptr;
    }
    if (window != nullptr) {
        SDL_DestroyWindow(window);
        window = nullptr;
    }
    SDL_Quit();
}

void AppShell::Impl::save_project_to_disk(const std::filesystem::path& path) {
    core::ProjectModel snapshot = command_bus.model();
    audio_engine.graph().capture_plugin_states(snapshot);
    std::string err;
    if (core::save_project_file(snapshot, path, &err)) {
        status_banner = "Saved: " + path.filename().string();
    } else {
        status_banner = "Save error: " + err;
    }
}

void AppShell::Impl::load_project_from_disk(const std::filesystem::path& path) {
    std::string err;
    if (auto loaded = core::load_project_file(path, &err); loaded.has_value()) {
        command_bus.reset_model(std::move(*loaded));
        status_banner = "Loaded: " + path.filename().string();
    } else {
        status_banner = "Load error: " + err;
    }
}

void AppShell::Impl::export_wav_to_disk(const std::filesystem::path& path) {
    if (audio::AudioEngine::render_offline_to_wav(command_bus.model(), path)) {
        status_banner = "Exported WAV: " + path.filename().string();
    } else {
        status_banner = "WAV export failed";
    }
}

void AppShell::Impl::handle_key_event(const SDL_KeyboardEvent& key_ev, bool pressed) {
    if (key_ev.repeat) {
        return;
    }
    if (imgui_ready && ImGui::GetIO().WantTextInput) {
        return;
    }
    if ((key_ev.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0) {
        return;
    }

    if (pressed) {
        if (key_ev.key == SDLK_SPACE) {
            const bool playing = audio_engine.transport().is_playing();
            audio_engine.submit_command(audio::EngineCommand::make_play(!playing));
            return;
        }
        if ((key_ev.key == SDLK_LEFTBRACKET || key_ev.key == SDLK_MINUS) &&
            device_panel != nullptr) {
            device_panel->set_base_octave(device_panel->base_octave() - 1);
            return;
        }
        if ((key_ev.key == SDLK_RIGHTBRACKET || key_ev.key == SDLK_EQUALS) &&
            device_panel != nullptr) {
            device_panel->set_base_octave(device_panel->base_octave() + 1);
            return;
        }
    }

    const int semitone = keycode_to_semitone(key_ev.key);
    if (semitone < 0) {
        return;
    }
    const int base_oct = device_panel != nullptr ? device_panel->base_octave() : 4;
    const int midi_key = std::clamp((base_oct + 1) * 12 + semitone, 0, 127);
    const std::uint32_t target_track = audio_engine.active_midi_track_id();

    if (pressed) {
        audio_engine.submit_command(audio::EngineCommand::make_note_on(
            target_track, static_cast<std::uint8_t>(midi_key), 0.85F));
    } else {
        audio_engine.submit_command(
            audio::EngineCommand::make_note_off(target_track, static_cast<std::uint8_t>(midi_key)));
    }
    if (device_panel != nullptr) {
        device_panel->notify_key_state(static_cast<std::uint8_t>(midi_key), pressed);
    }
}

// ---------------------------------------------------------------------------------------------
// Frame
// ---------------------------------------------------------------------------------------------

void AppShell::Impl::build_default_layout(ImGuiID dockspace_id) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, vp->WorkSize);

    ImGuiID top = 0;
    ImGuiID rest = 0;
    ImGui::DockBuilderSplitNode(dockspace_id, ImGuiDir_Up, 0.09F, &top, &rest);
    ImGuiID left_browser = 0;
    ImGuiID main_area = 0;
    ImGui::DockBuilderSplitNode(rest, ImGuiDir_Left, 0.18F, &left_browser, &main_area);
    ImGuiID bottom = 0;
    ImGuiID center = 0;
    ImGui::DockBuilderSplitNode(main_area, ImGuiDir_Down, 0.44F, &bottom, &center);
    ImGuiID center_left = 0;
    ImGuiID center_right = 0;
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.56F, &center_left, &center_right);
    ImGuiID bottom_left = 0;
    ImGuiID bottom_right = 0;
    ImGui::DockBuilderSplitNode(bottom, ImGuiDir_Left, 0.56F, &bottom_left, &bottom_right);

    if (ImGuiDockNode* node = ImGui::DockBuilderGetNode(top); node != nullptr) {
        node->LocalFlags |= ImGuiDockNodeFlags_AutoHideTabBar;
    }

    const TransportBar dummy_tp{audio_engine, command_bus};
    const BrowserPanel dummy_br{audio_engine, command_bus};
    PianoRollView dummy_pr{audio_engine, command_bus};
    const TimelineView dummy_tl{audio_engine, command_bus, dummy_pr};
    DevicePanel dummy_dp{audio_engine, command_bus};
    const MixerView dummy_mx{audio_engine, command_bus, dummy_dp};

    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_tp).c_str(), top);
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_br).c_str(), left_browser);
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_tl).c_str(), center_left);
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_pr).c_str(), center_right);
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_mx).c_str(), bottom_left);
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_dp).c_str(), bottom_right);
    ImGui::DockBuilderFinish(dockspace_id);
}

ImGuiID AppShell::Impl::draw_dockspace() {
    const ImGuiID dockspace_id = ImGui::GetID("BaccanMainDockSpace");
    if (reset_layout_requested || ImGui::DockBuilderGetNode(dockspace_id) == nullptr) {
        if (reset_layout_requested) {
            panels.reset_states();
        }
        build_default_layout(dockspace_id);
        reset_layout_requested = false;
    }
    ImGui::DockSpaceOverViewport(dockspace_id, ImGui::GetMainViewport());
    return dockspace_id;
}

void AppShell::Impl::draw_main_menu() {
    if (!ImGui::BeginMainMenuBar()) {
        return;
    }
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New Demo Song (First Playable)")) {
            command_bus.reset_model(core::make_first_playable_demo_project());
            status_banner = "Loaded First Playable Demo Song";
        }
        if (ImGui::MenuItem("Open Project (.baccan.json)", "Ctrl+O")) {
            load_project_from_disk(active_project_path);
        }
        if (ImGui::MenuItem("Save Project (.baccan.json)", "Ctrl+S")) {
            save_project_to_disk(active_project_path);
        }
        if (ImGui::MenuItem("Export WAV...", "Ctrl+E")) {
            export_wav_to_disk(active_wav_path);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Quit", "Ctrl+Q")) {
            quit_requested = true;
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        char undo_lbl[128] = "Undo";
        if (command_bus.can_undo()) {
            std::snprintf(undo_lbl, sizeof(undo_lbl), "Undo %.*s",
                          static_cast<int>(command_bus.undo_description().size()),
                          command_bus.undo_description().data());
        }
        if (ImGui::MenuItem(undo_lbl, "Ctrl+Z", false, command_bus.can_undo())) {
            command_bus.undo();
        }

        char redo_lbl[128] = "Redo";
        if (command_bus.can_redo()) {
            std::snprintf(redo_lbl, sizeof(redo_lbl), "Redo %.*s",
                          static_cast<int>(command_bus.redo_description().size()),
                          command_bus.redo_description().data());
        }
        if (ImGui::MenuItem(redo_lbl, "Ctrl+Y", false, command_bus.can_redo())) {
            command_bus.redo();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        panels.draw_view_menu_items();
        ImGui::Separator();
        if (ImGui::MenuItem("Reset layout")) {
            reset_layout_requested = true;
        }
        if (ImGui::MenuItem("VSync", nullptr, &settings.vsync)) {
            SDL_GL_SetSwapInterval(settings.vsync ? 1 : 0);
            maybe_save_settings(true);
        }
        ImGui::Separator();
        ImGui::MenuItem("Dear ImGui demo", nullptr, &show_imgui_demo);
        ImGui::EndMenu();
    }
    if (!extension_manager.actions().empty() && ImGui::BeginMenu("Extensions")) {
        for (const auto& act : extension_manager.actions()) {
            if (ImGui::MenuItem(act.label.c_str())) {
                (void)extension_manager.trigger_action(act.id);
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("About Baccan Studio")) {
            show_about = true;
        }
        ImGui::EndMenu();
    }

    if (!status_banner.empty()) {
        ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 3.0F);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(palette::kAccent), "%s",
                           status_banner.c_str());
    }

    const char* info_fmt = "%s  |  OpenGL %d.%d  |  %s  ";
    char info[160];
    std::snprintf(info, sizeof(info), info_fmt, command_bus.model().title.c_str(), gl_version.major,
                  gl_version.minor, SDL_GetCurrentVideoDriver());
    const float w = ImGui::CalcTextSize(info).x;
    ImGui::SameLine(ImGui::GetWindowWidth() - w - ImGui::GetStyle().ItemSpacing.x);
    ImGui::TextDisabled("%s", info);
    ImGui::EndMainMenuBar();
}

void AppShell::Impl::draw_about_popup() {
    if (show_about) {
        ImGui::OpenPopup("About Baccan Studio");
        show_about = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 34.0F, 0.0F));
    if (ImGui::BeginPopupModal("About Baccan Studio", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s %s", kAppName, kVersionString);
        ImGui::TextDisabled("Open-source Linux DAW - GPL-3.0");
        ImGui::Separator();
        ImGui::TextWrapped(
            "From Genoese 'baccan': the racket and energy of sound, but above all, in the "
            "Ligurian maritime tradition, the captain who holds the helm - a nod to the Master "
            "bus and total control over your own sound.");
        ImGui::Spacing();
        if (ImGui::Button("Close", ImVec2(ImGui::GetFontSize() * 6.0F, 0.0F))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void AppShell::Impl::draw_frame() {
    command_bus.drain_async_queue();
    (void)plugins::PluginEventLoop::instance().poll_once();

    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Q, ImGuiInputFlags_RouteGlobal)) {
        quit_requested = true;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z, ImGuiInputFlags_RouteGlobal)) {
        command_bus.undo();
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Y, ImGuiInputFlags_RouteGlobal) ||
        ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z, ImGuiInputFlags_RouteGlobal)) {
        command_bus.redo();
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S, ImGuiInputFlags_RouteGlobal)) {
        save_project_to_disk(active_project_path);
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_O, ImGuiInputFlags_RouteGlobal)) {
        load_project_from_disk(active_project_path);
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_E, ImGuiInputFlags_RouteGlobal)) {
        export_wav_to_disk(active_wav_path);
    }

    draw_main_menu();
    const ImGuiID dockspace_id = draw_dockspace();
    panels.draw_all(dockspace_id);

    if (piano_roll != nullptr && piano_roll->consume_focus_request()) {
        ImGui::SetWindowFocus(PanelHost::window_name(*piano_roll).c_str());
    }

    draw_about_popup();
    if (show_imgui_demo) {
        ImGui::ShowDemoWindow(&show_imgui_demo);
    }
}

void AppShell::Impl::render() {
    ImGui::Render();
    const ImGuiIO& io = ImGui::GetIO();
    glViewport(0, 0, static_cast<int>(io.DisplaySize.x * io.DisplayFramebufferScale.x),
               static_cast<int>(io.DisplaySize.y * io.DisplayFramebufferScale.y));
    glClearColor(0.055F, 0.059F, 0.071F, 1.0F);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

    if ((io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0) {
        SDL_Window* backup_window = SDL_GL_GetCurrentWindow();
        SDL_GLContext backup_context = SDL_GL_GetCurrentContext();
        ImGui::UpdatePlatformWindows();
        ImGui::RenderPlatformWindowsDefault();
        SDL_GL_MakeCurrent(backup_window, backup_context);
    }
}

void AppShell::Impl::maybe_save_settings(bool force) {
    settings_dirty = panels.consume_dirty() || settings_dirty;
    const auto now = std::chrono::steady_clock::now();
    if (!force && (!settings_dirty || now - last_settings_save < kSettingsSaveThrottle)) {
        return;
    }
    if (!core::save_settings(settings, settings_path)) {
        std::fprintf(stderr, "baccan: could not save settings to %s\n",
                     settings_path.string().c_str());
    }
    settings_dirty = false;
    last_settings_save = now;
}

bool AppShell::Impl::save_screenshot(const std::filesystem::path& path) const {
    int w = 0;
    int h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    if (w <= 0 || h <= 0) {
        return false;
    }
    std::vector<unsigned char> pixels(static_cast<size_t>(w) * static_cast<size_t>(h) * 4U);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

    const size_t row = static_cast<size_t>(w) * 4U;
    std::vector<unsigned char> flipped(pixels.size());
    for (int y = 0; y < h; ++y) {
        std::copy_n(pixels.data() + static_cast<size_t>(h - 1 - y) * row, row,
                    flipped.data() + static_cast<size_t>(y) * row);
    }
    SDL_Surface* surface =
        SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, flipped.data(), static_cast<int>(row));
    if (surface == nullptr) {
        return false;
    }
    const bool ok = SDL_SaveBMP(surface, path.string().c_str());
    SDL_DestroySurface(surface);
    return ok;
}

// ---------------------------------------------------------------------------------------------
// AppShell
// ---------------------------------------------------------------------------------------------

AppShell::AppShell(AppOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {
}

AppShell::~AppShell() = default;

int AppShell::run() {
    Impl& s = *impl_;
    s.config_dir = s.options.config_dir.empty() ? core::config_dir() : s.options.config_dir;
    if (!core::ensure_dir(s.config_dir)) {
        std::fprintf(stderr, "baccan: cannot create config dir %s\n",
                     s.config_dir.string().c_str());
    }
    s.settings_path = s.config_dir / "settings.json";
    s.active_project_path = s.options.project_path.empty() ? (s.config_dir / "project.baccan.json")
                                                           : s.options.project_path;
    s.active_wav_path = s.options.export_wav_path.empty() ? (s.config_dir / "export.wav")
                                                          : s.options.export_wav_path;
    s.ini_path = (s.config_dir / "imgui.ini").string();
    s.settings = core::load_settings(s.settings_path);
    (void)plugins::PluginScanner::global().load_cache(s.config_dir / "plugins_cache.json");

    s.command_bus.set_change_listener(
        [&s](const core::ProjectModel& proj) { s.audio_engine.sync_from_project(proj); });

    if (!s.options.project_path.empty()) {
        std::string err;
        if (auto loaded = core::load_project_file(s.options.project_path, &err);
            loaded.has_value()) {
            s.command_bus.reset_model(std::move(*loaded));
        } else {
            std::fprintf(stderr, "baccan: failed to load project '%s': %s\n",
                         s.options.project_path.string().c_str(), err.c_str());
            return 1;
        }
    } else {
        s.audio_engine.sync_from_project(s.command_bus.model());
    }

    if (s.options.mcp_stdio) {
        s.audio_engine.start(false);
        s.audio_engine.sync_from_project(s.command_bus.model());
        s.mcp_server.run_stdio_loop(std::cin, std::cout);
        s.audio_engine.stop();
        return 0;
    }

    if (!s.options.save_project_path.empty()) {
        core::ProjectModel snapshot = s.command_bus.model();
        s.audio_engine.graph().capture_plugin_states(snapshot);
        std::string err;
        if (!core::save_project_file(snapshot, s.options.save_project_path, &err)) {
            std::fprintf(stderr, "baccan: failed to save project '%s': %s\n",
                         s.options.save_project_path.string().c_str(), err.c_str());
            return 1;
        }
    }

    if (!s.options.export_wav_path.empty()) {
        if (!audio::AudioEngine::render_offline_to_wav(s.command_bus.model(),
                                                       s.options.export_wav_path)) {
            std::fprintf(stderr, "baccan: failed to export WAV '%s'\n",
                         s.options.export_wav_path.string().c_str());
            return 1;
        }
        std::printf("Exported WAV to %s\n", s.options.export_wav_path.string().c_str());
        if (s.options.max_frames == 0) {
            return 0;
        }
    }

    s.audio_engine.start(true);
    s.audio_engine.sync_from_project(s.command_bus.model());

    const std::filesystem::path mcp_sock =
        s.options.mcp_socket_path.empty() ? (s.config_dir / "mcp.sock") : s.options.mcp_socket_path;
    (void)s.mcp_server.start_unix_socket_server(mcp_sock);

    (void)s.extension_manager.load_extensions_from_directory(s.config_dir / "extensions");
    if (!s.options.extensions_dir.empty()) {
        (void)s.extension_manager.load_extensions_from_directory(s.options.extensions_dir);
    }

    auto pr_panel = std::make_unique<PianoRollView>(s.audio_engine, s.command_bus);
    s.piano_roll = pr_panel.get();
    auto dev_panel = std::make_unique<DevicePanel>(s.audio_engine, s.command_bus);
    dev_panel->set_plugin_window_manager(&s.plugin_windows);
    s.device_panel = dev_panel.get();

    s.panels.add(std::make_unique<TransportBar>(s.audio_engine, s.command_bus));
    s.panels.add(std::make_unique<BrowserPanel>(s.audio_engine, s.command_bus));
    s.panels.add(std::make_unique<TimelineView>(s.audio_engine, s.command_bus, *s.piano_roll));
    s.panels.add(std::move(pr_panel));
    s.panels.add(std::make_unique<MixerView>(s.audio_engine, s.command_bus, *s.device_panel));
    s.panels.add(std::move(dev_panel));

    for (const auto& ext_panel : s.extension_manager.custom_panels()) {
        s.panels.add(std::make_unique<HostedExtensionPanel>(
            s.extension_manager, ext_panel.id, ext_panel.title));
    }

    if (!s.init_sdl() || !s.init_window()) {
        s.shutdown();
        return 1;
    }
    s.init_imgui();
    std::printf("%s %s - video driver: %s, OpenGL %d.%d, JACK: %s (%u Hz / %u frames)\n", kAppName,
                kVersionString, SDL_GetCurrentVideoDriver(), s.gl_version.major, s.gl_version.minor,
                s.audio_engine.telemetry().jack_connected.load() ? "connected" : "fallback",
                s.audio_engine.telemetry().sample_rate.load(),
                s.audio_engine.telemetry().buffer_size.load());

    // In smoke-test mode, start transport playback of the First Playable demo song!
    if (s.options.max_frames > 0) {
        s.audio_engine.submit_command(audio::EngineCommand::make_play(true));
    }

    const auto start = std::chrono::steady_clock::now();
    int frames = 0;
    while (!s.quit_requested) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (s.plugin_windows.handle_sdl_event(event)) {
                continue;
            }
            ImGui_ImplSDL3_ProcessEvent(&event);
            if (event.type == SDL_EVENT_QUIT) {
                s.quit_requested = true;
            }
            if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                event.window.windowID == SDL_GetWindowID(s.window)) {
                s.quit_requested = true;
            }
            if (event.type == SDL_EVENT_KEY_DOWN) {
                s.handle_key_event(event.key, true);
            } else if (event.type == SDL_EVENT_KEY_UP) {
                s.handle_key_event(event.key, false);
            }
        }
        if ((SDL_GetWindowFlags(s.window) & SDL_WINDOW_MINIMIZED) != 0) {
            SDL_Delay(10);
            continue;
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        sanitize_monitors(s.window);
        ImGui::NewFrame();
        s.draw_frame();
        s.render();

        ++frames;
        const bool last_frame = s.options.max_frames > 0 && frames >= s.options.max_frames;
        if (last_frame && !s.options.screenshot_path.empty()) {
            if (!s.save_screenshot(s.options.screenshot_path)) {
                std::fprintf(stderr, "baccan: screenshot failed: %s\n", SDL_GetError());
            }
        }
        SDL_GL_SwapWindow(s.window);
        s.maybe_save_settings(false);
        if (last_frame) {
            s.quit_requested = true;
        }
    }

    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (s.options.max_frames > 0 && seconds > 0.0) {
        std::printf("frames=%d seconds=%.2f avg_fps=%.1f\n", frames, seconds,
                    static_cast<double>(frames) / seconds);
    }
    s.shutdown();
    return 0;
}

} // namespace baccan::ui

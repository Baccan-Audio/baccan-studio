#include "ui/app_shell.hpp"

#include "ai/mcp_server.hpp"
#include "audio/audio_edit_service.hpp"
#include "audio/tune_render.hpp"
#include "audio/audio_engine.hpp"
#include "baccan/version.hpp"
#include "core/app_settings.hpp"
#include "core/command_bus.hpp"
#include "core/flp_import.hpp"
#include "core/paths.hpp"
#include "core/project_io.hpp"
#include "core/sample_library.hpp"
#include "core/sound_library.hpp"
#include "core/sound_setup.hpp"
#include "core/project_model.hpp"
#include "core/asset_cache.hpp"
#include "core/command_catalog.hpp"
#include "core/frame_profiler.hpp"
#include "core/layout_store.hpp"
#include "core/user_presets.hpp"
#include "core/video_driver.hpp"
#include "ui/project_workflow.hpp"
#include "ui/window_title.hpp"
#include "ui/activity_indicator.hpp"
#include "ui/background_work.hpp"
#include "extensions/extension_manager.hpp"
#include "plugins/plugin_event_loop.hpp"
#include "plugins/plugin_scanner.hpp"
#include "ui/panel_host.hpp"
#include "ui/command_palette.hpp"
#include "ui/panels/browser_panel.hpp"
#include "ui/panels/device_panel.hpp"
#include "ui/panels/mixer_view.hpp"
#include "ui/panels/piano_roll_view.hpp"
#include "ui/panels/audio_editor_view.hpp"
#include "ui/panels/pitch_editor_view.hpp"
#include "ui/panels/plugin_editors.hpp"
#include "ui/instrument_windows.hpp"
#include "ui/panels/player_view.hpp"
#include "ui/panels/sampler_view.hpp"
#include "ui/panels/plugin_window.hpp"
#include "audio/automation_recorder.hpp"
#include "audio/midi_learn.hpp"
#include "ui/panels/loudness_panel.hpp"
#include "ui/panels/video_view.hpp"
#include "ui/panels/lyrics_view.hpp"
#include "ui/panels/timeline_view.hpp"
#include "ui/panels/transport_bar.hpp"
#include "ui/renderer.hpp"
#include "ui/settings_window.hpp"
#include "ui/fonts.hpp"
#include "ui/layout_rules.hpp"
#include "ui/layouts.hpp"
#include "ui/theme.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

/// Slow-frame logger: times one part of a UI frame (see core::FrameProfiler).
#define BACCAN_TIMED(name) const ::baccan::core::FrameProfiler::ScopedSection baccan_timed_part_(name)

namespace baccan::ui {

namespace {

constexpr std::chrono::milliseconds kSettingsSaveThrottle{1000};
/// Longest time the audio graph may lag behind the project while a drag edits it.
constexpr std::chrono::milliseconds kDragSyncInterval{50};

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

/// Layout check (BACCAN_CHECK_OVERFLOW, scripted runs): prints every visible window whose items
/// reach past its right edge without a horizontal scrollbar, or past its bottom while it cannot
/// scroll - i.e. content cut off by its container. Call after the panels, before ImGui::Render().
void report_overflow() {
    ImGuiContext& g = *GImGui;
    int found = 0;
    for (ImGuiWindow* w : g.Windows) {
        // The dock space host spans the viewport; its nodes are checked as the panels they hold.
        if (!w->Active || w->Hidden || w->SkipItems || (w->Flags & ImGuiWindowFlags_Tooltip) != 0 ||
            w->DockNodeAsHost != nullptr) {
            continue;
        }
        const float over_x = w->DC.CursorMaxPos.x - w->WorkRect.Max.x;
        const float over_y = w->DC.CursorMaxPos.y - (w->InnerRect.Max.y - w->WindowPadding.y);
        const bool can_scroll_x = w->ScrollbarX || (w->Flags & ImGuiWindowFlags_HorizontalScrollbar) != 0 ||
                                  (w->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0;
        // The main menu bar lays its items out on its own line metrics; only its width counts.
        const bool can_scroll_y = (w->Flags & ImGuiWindowFlags_NoScrollbar) == 0 ||
                                  (w->Flags & (ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_MenuBar)) != 0;
        if ((over_x > 1.5F && !can_scroll_x) || (over_y > 1.5F && !can_scroll_y)) {
            std::fprintf(stderr, "baccan: overflow: \"%s\" by %.0f x %.0f px (window %.0f x %.0f)\n", w->Name,
                         std::max(0.0F, over_x), std::max(0.0F, over_y), w->Size.x, w->Size.y);
            ++found;
        }
    }
    std::fprintf(stderr, "baccan: overflow check: %d window(s) cut off\n", found);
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
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().accent), "%s", title_.c_str());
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
    std::filesystem::path active_wav_path; ///< headless --export-wav target
    std::unique_ptr<ProjectWorkflow> workflow; ///< M20: New/Open/Save, recents, autosave
    std::string last_window_title;
    std::string ini_path; // must outlive the ImGui context (io.IniFilename)
    core::AppSettings settings;
    audio::AudioEngine audio_engine;
    core::CommandBus command_bus{core::make_first_playable_demo_project()};
    audio::TuneService tune_service; ///< Baccan Tune background analysis (editor and MCP)
    /// Baccan Tune live renderer (declared after the analysis it uses, so destroyed before it).
    audio::TuneRenderService tune_renderer{tune_service};
    audio::TempoStretchService tempo_stretch; ///< D-022: stretches followed clips in the background
    audio::AudioEditService audio_edit{command_bus}; ///< Audio Editor jobs (panel and MCP)
    audio::sampler::Recorder sampler_recorder{audio_engine}; ///< Baccan Sampler (window and MCP)
    plugins::catalog::Service instrument_catalog; ///< installed instruments (Browser and MCP)
    ai::McpServer mcp_server{command_bus, audio_engine};
    extensions::ExtensionManager extension_manager{mcp_server};
    PanelHost panels{settings};
    std::unique_ptr<Layouts> layouts; ///< View → Layouts (named arrangements of the panels)
    /// Scripted screenshots of the layouts (BACCAN_LAYOUTS_PREVIEW): the View menu's place, to click.
    ImVec2 view_menu_center{};
    ImVec2 layouts_item_center{};
    int layouts_preview_step = 0;
    void drive_layouts_preview();
    panels::PluginWindowManager plugin_windows;
    panels::PluginEditors plugin_editors{audio_engine, command_bus}; ///< M26 ImGui editors (analyzers)
    DevicePanel* device_panel = nullptr;
    std::string show_panel_later; ///< BACCAN_SHOW_PANEL, shown after show_panel_frames frames
    int show_panel_frames = 0;
    int scripted_frames = 0; ///< frames drawn, for BACCAN_INSPECT / BACCAN_OPEN_EDITOR / BACCAN_PLAY
    std::uint64_t inspected_timeline_clicks = 0; ///< the Timeline click the Inspector last followed
    PianoRollView* piano_roll = nullptr;
    BrowserPanel* browser_panel = nullptr;
    TimelineView* timeline = nullptr;
    AudioEditorView* audio_editor = nullptr;
    SamplerView* sampler_view = nullptr;
    audio::player::PlayerService player_service{command_bus}; ///< the preset player (window and MCP)
    core::SoundSetup sound_setup; ///< Baciccia's verified library downloads (window and MCP)
    PlayerView* player_view = nullptr;
    std::unique_ptr<audio::AutomationRecorder> automation_recorder;
    std::unique_ptr<audio::MidiLearn> midi_learn;
    TransportBar* transport_bar = nullptr;
    audio::RecordingSession recording_session; ///< M17, shared by transport bar and MCP
    std::unique_ptr<SettingsWindow> settings_window;
    /// Settings changed through MCP `settings_set`: applied (diffed) on the next frame.
    std::optional<core::AppSettings> settings_before_external_change;
    std::chrono::steady_clock::time_point last_midi_hotplug;
    std::chrono::steady_clock::time_point last_activity;   ///< M15 idle throttling
    bool engine_sync_pending = false; ///< a drag changed the project; the graph is not synced yet
    std::chrono::steady_clock::time_point last_engine_sync;
    /// Syncs the audio graph with a project a drag changed, when due (or `force`).
    void flush_engine_sync(bool force);
    /// Engine-side work done on every loop iteration, drawn or not (loads, analysis, MIDI learn).
    void pump_engine();
    /// M15+: false when nothing on screen would change, so the frame is neither built nor shown.
    [[nodiscard]] bool needs_redraw(bool external_request);
    [[nodiscard]] bool signal_present() const;
    std::chrono::steady_clock::time_point last_drawn;
    std::chrono::steady_clock::time_point last_signal;
    std::uint64_t drawn_revision = 0;
    std::string drawn_banner;
    std::chrono::steady_clock::time_point last_frame_start;
    ActivityIndicator activity; ///< what runs in the background (top of the window)
    /// Milliseconds to wait before the next frame (0 = render now). See throttle_wait_ms().
    [[nodiscard]] int throttle_wait_ms();

    SDL_Window* window = nullptr;
    std::unique_ptr<Renderer> renderer;
    bool imgui_ready = false;

    bool quit_requested = false;
    bool reset_layout_requested = false;
    bool show_about = false;
    bool show_shortcuts = false;
    /// Every command, bound to what it runs (Help → Search commands, menus, global shortcuts).
    core::CommandRegistry commands;
    CommandPalette palette;
    /// Gives the catalogue's commands what they run (once, after the panels exist).
    void bind_commands();
    /// Panels and extension actions as commands (they can change while the application runs).
    void refresh_dynamic_commands();
    [[nodiscard]] PaletteHost palette_host();
    /// Opens a document of docs/ (installed, source tree, or online) at an anchor.
    void open_doc(const char* file, const std::string& anchor);
#ifndef NDEBUG
    bool show_imgui_demo = false;
#endif
    bool settings_dirty = false;
    std::string status_banner;
    std::uint64_t undo_steps_dropped = 0; ///< as last told to the user
    std::chrono::steady_clock::time_point last_settings_save;

    explicit Impl(AppOptions opts)
        : options(std::move(opts)) {}

    bool init_sdl() const;
    bool init_window();
    /// The main window's size and state, kept for the next start (settings.json "window").
    bool record_window = true; ///< false for a scripted size (BACCAN_WINDOW_SIZE): it is not kept
    bool window_change_pending = false;
    std::chrono::steady_clock::time_point window_changed_at;
    void note_window_event(const SDL_Event& event);
    void capture_window_state();
    [[nodiscard]] static bool can_position_window();
    /// The saved window state as settings.json writes it (baccan://window "saved").
    [[nodiscard]] nlohmann::json saved_window_json() const;
    /// Named layouts for MCP: the window's own (`layouts`), or the files alone in a headless session.
    void install_mcp_layout_host();
    void init_imgui();
    void shutdown();


    // ---- Settings (Edit → Settings…) -----------------------------------------------------------
    [[nodiscard]] audio::AudioEngine::BackendConfig backend_config() const;
    [[nodiscard]] std::filesystem::path effective_socket_path() const;
    void restart_audio_engine();
    /// M26: maps the ports a user picked in a strip's input menu to engine inputs, connects them
    /// and points the track at them (see MixerView::set_input_source_handler).
    bool assign_track_input(std::uint32_t track_id, const std::vector<std::string>& ports);
    void apply_midi_settings();
    void apply_mcp_settings();
    void apply_interface_settings();
    void apply_library_settings();
    void apply_settings_diff(const core::AppSettings& before);
    void install_mcp_settings_bridge();
    void create_settings_window();
    /// "Save as sample" from the timeline: writes the clip's audio to the sample save folder.
    void save_clip_sample(std::uint32_t track_id, std::uint32_t clip_id);
    void poll_engine_events();

    // ---- FL Studio import (File → Import FL Studio Project) ----------------------------------
    /// Imports `path` as a single undoable CommandBus step and opens the report popup.
    bool import_flp(const std::filesystem::path& path, bool undoable);
    void open_flp_dialog();
    void open_sample_folder_dialog();
    void poll_dialog_results();
    void draw_flp_report_popup();
    static void SDLCALL on_flp_file_chosen(void* userdata, const char* const* files, int filter);
    static void SDLCALL on_sample_folder_chosen(void* userdata, const char* const* files,
                                                int filter);

    std::mutex dialog_mutex;                   ///< SDL dialog callbacks may run on any thread
    std::string dialog_flp_path;               ///< guarded by dialog_mutex
    std::string dialog_sample_folder;          ///< guarded by dialog_mutex
    std::filesystem::path last_flp_path;
    std::string flp_report_text;
    bool show_flp_report = false;

    void handle_key_event(const SDL_KeyboardEvent& key_ev, bool pressed);
    void draw_frame();
    void handle_shortcuts();
    void draw_main_menu();
    void draw_about_popup();
    void draw_shortcuts_popup();
    void open_user_guide();
    ImGuiID draw_dockspace();
    /// Keeps the Transport's dock node as tall as its one row (old layouts, a new UI scale).
    void fit_transport_node();
    void build_default_layout(ImGuiID dockspace_id);
    void render();
    void maybe_save_settings(bool force);
    bool save_screenshot(const std::filesystem::path& path) const;
};

// ---------------------------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------------------------

bool AppShell::Impl::init_sdl() const {
    // Lets Wayland compositors / desktops match the window with the installed .desktop file.
    SDL_SetHint(SDL_HINT_APP_ID, "io.github.Baccan_Audio.BaccanStudio");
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

bool AppShell::Impl::can_position_window() {
    // Wayland does not let a program place its own window.
    const char* driver = SDL_GetCurrentVideoDriver();
    return driver == nullptr || std::string_view(driver) != "wayland";
}

bool AppShell::Impl::init_window() {
    const float scale = [] {
        const float s = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
        return s > 0.0F ? s : 1.0F;
    }();

    // The usable area of every display, the primary one first (docs/UI_WINDOWING.md).
    std::vector<core::ScreenRect> displays;
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    const auto usable_of = [](SDL_DisplayID id) {
        SDL_Rect r{};
        return SDL_GetDisplayUsableBounds(id, &r) ? core::ScreenRect{r.x, r.y, r.w, r.h} : core::ScreenRect{};
    };
    displays.push_back(usable_of(primary));
    int display_count = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&display_count); ids != nullptr) {
        for (int i = 0; i < display_count; ++i) {
            if (ids[i] != primary) {
                displays.push_back(usable_of(ids[i]));
            }
        }
        SDL_free(ids);
    }
    // Scripted runs (layout checks, screenshots) ask for an exact size: BACCAN_WINDOW_SIZE=WxH. That
    // size is not kept for the next start.
    const auto forced = core::parse_window_size(env_or_empty("BACCAN_WINDOW_SIZE"));
    record_window = !forced.has_value();
    const core::WindowPlan plan =
        core::plan_window(settings.window, displays, scale, can_position_window(), forced, options.reset_layout);
    const int width = plan.width;
    const int height = plan.height;
    SDL_WindowFlags start_state = 0;
    if (plan.maximized) {
        start_state |= SDL_WINDOW_MAXIMIZED;
    }
    if (plan.fullscreen) {
        start_state |= SDL_WINDOW_FULLSCREEN; // as the desktop is (SDL3's default full-screen mode)
    }

    // M13: Vulkan first ("auto"), OpenGL as fallback (SPEC ST-6, D-002).
    std::string pref_text = options.renderer;
    if (pref_text.empty()) {
        pref_text = std::string(env_or_empty("BACCAN_RENDERER"));
    }
    if (pref_text.empty()) {
        pref_text = settings.renderer;
    }
    const RendererPreference pref = parse_renderer_preference(pref_text);
    std::vector<std::unique_ptr<Renderer>> candidates;
    // A Vulkan driver that crashes inside swapchain creation cannot be caught: the lock file is
    // written before the attempt and removed after it, so a crash leaves it behind and "auto"
    // falls back to OpenGL on the next start. Choosing Vulkan explicitly (setting, --renderer,
    // BACCAN_RENDERER) removes the lock and tries again.
    const std::filesystem::path vk_lock = config_dir / "vulkan-init.lock";
    std::error_code lock_ec;
    if (pref == RendererPreference::Vulkan) {
        std::filesystem::remove(vk_lock, lock_ec);
    }
    const bool vulkan_crashed_before =
        pref == RendererPreference::Auto && std::filesystem::exists(vk_lock, lock_ec);
    if (vulkan_crashed_before) {
        std::fprintf(stderr,
                     "baccan: the last Vulkan start did not finish (driver crash?): using OpenGL. "
                     "Choose Vulkan in Settings > Interface to try again.\n");
    }
    if (pref != RendererPreference::OpenGL && !vulkan_crashed_before) {
        if (auto vk = create_vulkan_renderer(settings.vulkan_gpu); vk != nullptr) {
            candidates.push_back(std::move(vk));
        } else if (pref == RendererPreference::Vulkan) {
            std::fprintf(stderr, "baccan: built without Vulkan support, using OpenGL\n");
        }
    }
    candidates.push_back(create_opengl_renderer());

    // Smoke runs measure raw throughput and must not stall on throttled/invisible outputs.
    const bool vsync = settings.vsync && options.max_frames == 0;
    const std::string title = std::string(kAppName) + " " + kVersionString;
    for (auto& candidate : candidates) {
        candidate->configure_before_window();
        window = SDL_CreateWindow(title.c_str(), width, height,
                                  candidate->window_flags() | SDL_WINDOW_RESIZABLE |
                                      SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY | start_state);
        if (window == nullptr) {
            std::fprintf(stderr, "baccan: SDL_CreateWindow failed: %s\n", SDL_GetError());
            continue;
        }
        std::string err;
        const bool is_vulkan = candidate->backend() == RendererBackend::Vulkan;
        if (is_vulkan) {
            std::ofstream(vk_lock) << "vulkan init in progress\n";
        }
        const bool inited = candidate->init(window, vsync, &err);
        if (is_vulkan) {
            std::filesystem::remove(vk_lock, lock_ec); // returned (success or error): no crash
        }
        if (inited) {
            renderer = std::move(candidate);
            break;
        }
        std::fprintf(stderr, "baccan: %s renderer unavailable: %s\n",
                     candidate->backend() == RendererBackend::Vulkan ? "Vulkan" : "OpenGL",
                     err.c_str());
        candidate.reset();
        SDL_DestroyWindow(window);
        window = nullptr;
    }
    if (renderer == nullptr) {
        return false;
    }
    if (plan.restored) {
        std::printf("Window restored: %d x %d%s%s%s\n", plan.width, plan.height,
                    plan.place ? (" at " + std::to_string(plan.x) + "," + std::to_string(plan.y)).c_str() : ", centred",
                    plan.maximized ? ", maximised" : "", plan.fullscreen ? ", full screen" : "");
    }
    if (plan.place) {
        SDL_SetWindowPosition(window, plan.x, plan.y);
    } else {
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    SDL_ShowWindow(window);
    return true;
}

nlohmann::json AppShell::Impl::saved_window_json() const {
    const nlohmann::json all = nlohmann::json::parse(core::to_json(settings), nullptr, false);
    return all.is_object() ? all.value("window", nlohmann::json::object()) : nlohmann::json::object();
}

void AppShell::Impl::install_mcp_layout_host() {
    ai::LayoutHost host;
    host.saved_window = [this]() { return saved_window_json(); };
    if (layouts == nullptr) { // headless: the files can be listed, renamed and deleted
        auto store = std::make_shared<core::LayoutStore>(config_dir / "layouts");
        host.list = [store]() { return store->list(); };
        host.rename = [store](const std::string& from, const std::string& to, std::string& why, core::SavedLayout& out) {
            return store->rename(from, to, &why, &out);
        };
        host.remove = [store](const std::string& name, std::string& why) { return store->remove(name, &why); };
        mcp_server.set_layout_host(std::move(host));
        return;
    }
    host.list = [this]() { return layouts->list(); };
    host.save = [this](const std::string& name, bool replace, std::string& why, core::SavedLayout& out) {
        const bool ok = layouts->save_current(name, replace, &why, &out);
        if (ok) {
            status_banner = "Layout \u201C" + out.name + "\u201D saved";
        }
        return ok;
    };
    host.load = [this](const std::string& name, std::string& why, core::SavedLayout& out) {
        return layouts->load(name, &why, &out);
    };
    host.rename = [this](const std::string& from, const std::string& to, std::string& why, core::SavedLayout& out) {
        return layouts->rename(from, to, &why, &out);
    };
    host.remove = [this](const std::string& name, std::string& why) { return layouts->remove(name, &why); };
    host.reset = [this]() { layouts->reset(); };
    host.current = [this]() { return layouts->current_name(); };
    host.window = [this]() {
        nlohmann::json out{{"available", window != nullptr}};
        if (window == nullptr) {
            return out;
        }
        int w = 0;
        int h = 0;
        int pw = 0;
        int ph = 0;
        (void)SDL_GetWindowSize(window, &w, &h);
        (void)SDL_GetWindowSizeInPixels(window, &pw, &ph);
        const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
        out["width"] = w;
        out["height"] = h;
        out["pixel_width"] = pw;
        out["pixel_height"] = ph;
        out["maximized"] = (flags & SDL_WINDOW_MAXIMIZED) != 0;
        out["fullscreen"] = (flags & SDL_WINDOW_FULLSCREEN) != 0;
        out["minimized"] = (flags & SDL_WINDOW_MINIMIZED) != 0;
        const char* driver = SDL_GetCurrentVideoDriver();
        out["video_driver"] = driver != nullptr ? driver : "";
        out["position_kept"] = can_position_window();
        if (can_position_window()) {
            int x = 0;
            int y = 0;
            if (SDL_GetWindowPosition(window, &x, &y)) {
                out["x"] = x;
                out["y"] = y;
            }
        }
        out["ui_scale"] = imgui_ready ? ImGui::GetStyle().FontScaleDpi : 1.0F;
        out["saved_for_next_start"] = record_window;
        if (!record_window) {
            out["note"] = "this run has a scripted size (BACCAN_WINDOW_SIZE): it is not kept";
        }
        return out;
    };
    mcp_server.set_layout_host(std::move(host));
}

void AppShell::Impl::note_window_event(const SDL_Event& event) {
    // Only the main window: detached panels are SDL windows too (ImGui platform viewports).
    if (window == nullptr || event.window.windowID != SDL_GetWindowID(window)) {
        return;
    }
    switch (event.type) {
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_RESTORED:
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
        // Kept once the window has settled (a drag sends many of these; a maximise sends a resize
        // and a state change in either order).
        window_change_pending = true;
        window_changed_at = std::chrono::steady_clock::now();
        break;
    default:
        break;
    }
}

void AppShell::Impl::capture_window_state() {
    window_change_pending = false;
    if (window == nullptr || !record_window) {
        return;
    }
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
    if ((flags & SDL_WINDOW_MINIMIZED) != 0) {
        return; // keep what it was before it was minimised
    }
    core::WindowSettings next = settings.window;
    next.maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    next.fullscreen = (flags & SDL_WINDOW_FULLSCREEN) != 0;
    int w = 0;
    int h = 0;
    (void)SDL_GetWindowSize(window, &w, &h); // window coordinates, not pixels (HIGH_PIXEL_DENSITY)
    // The normal size is the one to come back to: not that of a maximised or full-screen window
    // (unless nothing else was ever seen).
    if ((!next.maximized && !next.fullscreen) || !next.saved()) {
        next.width = w;
        next.height = h;
        if (can_position_window()) {
            int x = 0;
            int y = 0;
            next.has_position = SDL_GetWindowPosition(window, &x, &y);
            next.x = x;
            next.y = y;
        } else {
            next.has_position = false;
        }
    }
    core::sanitize(next);
    if (next != settings.window) {
        settings.window = next;
        settings_dirty = true;
    }
}

void AppShell::Impl::init_imgui() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    // The UI scale (display x the UI-scale setting) is set once in style.FontScaleDpi, which the
    // panels also use for their own drawing; ImGui must not overwrite it per viewport.
    io.ConfigDpiScaleFonts = false;
    io.ConfigDpiScaleViewports = true;
    io.IniFilename = ini_path.c_str();

    const float scale = [] {
        const float s = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
        return s > 0.0F ? s : 1.0F;
    }();
    apply_theme(scale, parse_theme(settings.theme).value_or(ThemeId::Graphite));
    (void)fonts::load(fonts::kBody); // Inter + Lucide icons, bundled (assets/fonts)

    imgui_ready = renderer->init_imgui();

    if (options.reset_layout) {
        ImGui::LoadIniSettingsFromMemory("");
        reset_layout_requested = true;
    }
}

void AppShell::Impl::shutdown() {
    set_ui_events_enabled(false);
    mcp_server.set_wake_callback(nullptr);
    tune_service.set_wake_callback(nullptr);
    tune_renderer.set_wake_callback(nullptr);
    tempo_stretch.set_wake_callback(nullptr);
    audio_edit.set_wake_callback(nullptr);
    player_service.set_wake_callback(nullptr);
    sound_setup.shutdown(); // stops a running download; its temporary files are removed
    if (player_view != nullptr) {
        player_view->set_wake_callback(nullptr);
    }
    if (workflow != nullptr) {
        workflow->shutdown();
    }
    background_tasks().join_all();
    after_frame_queue().drop();
    settings_window.reset(); // joins background scan / yabridge jobs
    mcp_server.stop_http_server();
    mcp_server.stop();
    extension_manager.unload_all();
    plugin_windows.close_all();
    plugin_editors.close_all();
    audio_engine.stop();
    audio_engine.set_tune_renderer(nullptr);
    audio_engine.set_stretch_service(nullptr);
    capture_window_state(); // the window as it is at the end
    maybe_save_settings(true);
    if (imgui_ready) {
        renderer->shutdown_imgui();
        ImGui::DestroyContext();
        imgui_ready = false;
    }
    renderer.reset();
    if (window != nullptr) {
        SDL_DestroyWindow(window);
        window = nullptr;
    }
    SDL_Quit();
}

audio::AudioEngine::BackendConfig AppShell::Impl::backend_config() const {
    audio::AudioEngine::BackendConfig cfg;
    cfg.backend = settings.audio.backend == "alsa"   ? audio::AudioEngine::Backend::Alsa
                  : settings.audio.backend == "jack" ? audio::AudioEngine::Backend::Jack
                                                     : audio::AudioEngine::Backend::Auto;
    cfg.alsa_playback = settings.audio.alsa_playback;
    cfg.alsa_capture = settings.audio.alsa_capture;
    cfg.alsa_periods = settings.audio.alsa_periods;
    cfg.requested_buffer_size = settings.audio.requested_buffer_size;
    cfg.requested_sample_rate = settings.audio.requested_sample_rate;
    cfg.output_ports = settings.audio.output_ports;
    cfg.input_ports = settings.audio.input_ports;
    cfg.auto_connect_inputs = settings.audio.auto_connect_inputs;
    cfg.midi_connect_all = settings.midi.connect_all_inputs;
    cfg.midi_inputs = settings.midi.enabled_inputs;
    return cfg;
}

std::filesystem::path AppShell::Impl::effective_socket_path() const {
    if (!options.mcp_socket_path.empty()) {
        return options.mcp_socket_path; // command line wins
    }
    return settings.mcp.socket_path.empty() ? config_dir / "mcp.sock"
                                            : std::filesystem::path(settings.mcp.socket_path);
}

void AppShell::Impl::restart_audio_engine() {
    audio_engine.set_backend_config(backend_config());
    audio_engine.stop();
    audio_engine.start(true);
    audio_engine.sync_from_project(command_bus.model());
    status_banner = "Audio engine: " + audio_engine.backend_name() + " (" +
                    std::to_string(audio_engine.telemetry().sample_rate.load()) + " Hz / " +
                    std::to_string(audio_engine.telemetry().buffer_size.load()) + " frames)";
}

bool AppShell::Impl::assign_track_input(std::uint32_t track_id, const std::vector<std::string>& ports) {
    constexpr std::size_t kMax = audio::AudioEngine::kMaxInputs;
    if (ports.empty() || ports.size() > 2U) {
        return false;
    }
    const core::TrackModel* tm = command_bus.model().find_track(track_id);
    if (tm == nullptr || tm->kind != core::TrackCategory::Audio) {
        return false;
    }
    std::vector<std::string> ins = settings.audio.input_ports;
    if (ins.empty()) { // make the automatic mapping (physical ports in order) explicit first
        for (const auto& p : audio_engine.list_ports(audio::AudioEngine::PortKind::AudioCapture)) {
            if (p.physical && ins.size() < kMax) {
                ins.push_back(p.name);
            }
        }
    }
    ins.resize(kMax);
    const std::size_t need = ports.size();
    int slot = -1;
    for (std::size_t i = 0; i + need <= kMax && slot < 0; ++i) { // already mapped there?
        bool same = true;
        for (std::size_t k = 0; k < need; ++k) {
            same = same && ins[i + k] == ports[k];
        }
        if (same) {
            slot = static_cast<int>(i);
        }
    }
    for (std::size_t i = 0; i + need <= kMax && slot < 0; ++i) { // free slots
        bool free = true;
        for (std::size_t k = 0; k < need; ++k) {
            free = free && ins[i + k].empty();
        }
        if (free) {
            slot = static_cast<int>(i);
        }
    }
    if (slot < 0) { // reuse this track's own inputs when no other track records from them
        const auto first = static_cast<std::size_t>(tm->input.first_channel);
        bool usable = first + need <= kMax;
        for (std::size_t k = 0; usable && k < need; ++k) {
            const std::size_t s = first + k;
            for (const core::TrackModel& other : command_bus.model().tracks) {
                if (other.track_id == track_id || other.kind != core::TrackCategory::Audio) {
                    continue;
                }
                const auto o_first = static_cast<std::size_t>(other.input.first_channel);
                const std::size_t o_width = other.input.stereo ? 2U : 1U;
                if (s >= o_first && s < o_first + o_width) {
                    usable = false;
                }
            }
        }
        if (usable) {
            slot = static_cast<int>(first);
        }
    }
    if (slot < 0) {
        status_banner = "All 8 recording inputs are in use: free one in Settings > Audio.";
        return false;
    }
    for (std::size_t k = 0; k < need; ++k) {
        ins[static_cast<std::size_t>(slot) + k] = ports[k];
    }
    while (!ins.empty() && ins.back().empty()) {
        ins.pop_back();
    }
    settings.audio.input_ports = std::move(ins);
    settings.audio.auto_connect_inputs = true;
    settings_dirty = true;
    audio_engine.set_backend_config(backend_config());
    audio_engine.apply_connections(true, false);
    return command_bus.set_track_input(track_id, slot, need == 2U, tm->input.monitor);
}

void AppShell::Impl::apply_midi_settings() {
    audio_engine.set_backend_config(backend_config());
    audio_engine.apply_connections(false, true);
}

void AppShell::Impl::apply_mcp_settings() {
    const auto& m = settings.mcp;
    const std::filesystem::path sock = effective_socket_path();
    if (!m.enabled) {
        mcp_server.stop();
        mcp_server.stop_http_server();
        return;
    }
    if (!mcp_server.is_running() || mcp_server.socket_path() != sock) {
        if (!mcp_server.start_unix_socket_server(sock)) {
            // A Unix socket address holds 107 characters.
            const char* why = sock.string().size() > 107 ? "the path is longer than 107 characters"
                                                         : "another instance is listening, or the folder cannot be "
                                                           "written";
            std::fprintf(stderr,
                         "baccan: MCP socket '%s' unavailable (%s); use --mcp-socket=PATH or Settings → MCP to "
                         "choose a different one\n",
                         sock.string().c_str(), why);
        }
    }
    if (m.http_enabled) {
        if (!mcp_server.is_http_running() || mcp_server.http_port() != m.http_port) {
            if (!mcp_server.start_http_server(m.http_port, env_or_empty("BACCAN_MCP_HTTP_TOKEN"))) {
                std::fprintf(stderr, "baccan: MCP HTTP did not start: check BACCAN_MCP_HTTP_TOKEN "
                                     "(32–256 URL-safe characters) and verify that port %u is available\n",
                             static_cast<unsigned>(m.http_port));
            }
        }
    } else {
        mcp_server.stop_http_server();
    }
}

void AppShell::Impl::apply_interface_settings() {
    if (renderer != nullptr) {
        renderer->set_vsync(settings.vsync);
    }
    if (!imgui_ready) {
        return;
    }
    const float display = [] {
        const float s = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
        return s > 0.0F ? s : 1.0F;
    }();
    const float user = settings.ui_scale > 0.0F ? settings.ui_scale : 1.0F;
    apply_theme(display * user, parse_theme(settings.theme).value_or(ThemeId::Graphite));
    // The whole scale goes into FontScaleDpi: the panels size their custom drawing with it, so
    // splitting it (display here, the UI-scale setting in FontScaleMain) left strips, knobs and
    // canvases at 100 % while the text grew, and the text then ran out of them.
    ImGuiStyle& style = ImGui::GetStyle();
    style.FontScaleDpi = display * user;
    style.FontScaleMain = 1.0F;
}

void AppShell::Impl::save_clip_sample(std::uint32_t track_id, std::uint32_t clip_id) {
    const core::ClipModel* clip = command_bus.model().find_clip(track_id, clip_id);
    if (clip == nullptr) {
        return;
    }
    // Save what the clip plays, pitch edits included.
    const auto heard = audio::tuned_clip(*clip, command_bus.model().transport.tempo_map());
    if (!heard.has_value()) {
        status_banner = "Cannot render the pitch edits of the clip";
        return;
    }
    const auto sample = core::render_clip_sample(*heard, command_bus.model().transport);
    if (sample == nullptr) {
        status_banner = "Nothing to save: the clip has no audio";
        return;
    }
    std::string error;
    const auto file = core::save_sample(*sample, core::effective_sample_dir(settings.sample_save_dir),
                                        clip->name, &error);
    if (file.empty()) {
        status_banner = error;
        return;
    }
    status_banner = "Sample saved: " + file.string();
    if (browser_panel != nullptr) {
        browser_panel->rescan_samples();
    }
}

void AppShell::Impl::apply_library_settings() {
    if (browser_panel != nullptr) {
        std::vector<std::filesystem::path> roots;
        for (const std::string& d : settings.browser_dirs) {
            roots.emplace_back(d);
        }
        browser_panel->set_sample_roots(std::move(roots));
        browser_panel->set_save_root(core::effective_sample_dir(settings.sample_save_dir));
    }
}

void AppShell::Impl::apply_settings_diff(const core::AppSettings& before) {
    if (!(before.audio == settings.audio)) {
        restart_audio_engine();
    } else if (!(before.midi == settings.midi)) {
        apply_midi_settings();
    }
    if (!(before.mcp == settings.mcp)) {
        apply_mcp_settings();
    }
    if (before.vsync != settings.vsync || before.ui_scale != settings.ui_scale || before.theme != settings.theme) {
        apply_interface_settings();
    }
    if (before.browser_dirs != settings.browser_dirs || before.sample_save_dir != settings.sample_save_dir) {
        apply_library_settings();
    }
    if (!(before.plugins == settings.plugins) && settings_window != nullptr &&
        before.plugins.extra_paths != settings.plugins.extra_paths) {
        settings_window->start_plugin_scan();
    }
    settings_dirty = true;
}

void AppShell::Impl::install_mcp_settings_bridge() {
    mcp_server.set_project_saver(
        [this](const std::filesystem::path& requested, std::filesystem::path& saved, std::string& error) {
            return workflow->save_for_mcp(requested, saved, error); // UI thread (main-thread dispatch)
        });
    ai::ProjectHost project_host{
        [this]() { return workflow->is_modified(); },
        [this]() { return workflow->path(); },
        [this](const std::filesystem::path& file, std::string& error) { return workflow->open_for_mcp(file, error); },
        [this](const std::string& demo, std::string& error) { return workflow->new_for_mcp(demo, error); }};
    ai::AppHost app_host;
    app_host.config_dir = [this]() { return config_dir; };
    app_host.recover = [this](const core::AutosaveInfo& info, std::string& error) {
        return workflow->recover_autosave(info, error);
    };
    app_host.autosaves_changed = [this]() { workflow->refresh_recovery(); };
    if (!options.mcp_stdio) { // the window: slow work leaves the UI thread (docs/ACTIVITY.md)
        connect_background_work(mcp_server, *workflow, project_host, app_host);
    }
    mcp_server.set_project_host(std::move(project_host));
    if (!options.mcp_stdio) { // the window loads the extensions and owns the plugin scan
        app_host.extension_actions = [this]() {
            std::vector<ai::ExtensionActionInfo> actions;
            for (const auto& a : extension_manager.actions()) {
                actions.push_back({a.id, a.label});
            }
            return actions;
        };
        app_host.run_extension_action = [this](const std::string& id) {
            return extension_manager.trigger_action(id);
        };
        app_host.start_plugin_scan = [this]() {
            if (settings_window != nullptr) {
                settings_window->start_plugin_scan();
            }
        };
        app_host.plugin_scan = [this]() {
            return settings_window != nullptr
                       ? ai::PluginScanState{settings_window->is_scanning(), settings_window->scan_summary()}
                       : ai::PluginScanState{};
        };
    }
    mcp_server.set_app_host(std::move(app_host));
    mcp_server.set_settings_handlers(
        [this]() { return core::to_json(settings); },
        [this](const std::string& patch, std::string& error) {
            auto next = core::apply_settings_patch(settings, patch, &error);
            if (!next.has_value()) {
                return false;
            }
            // Runs on the UI thread (main-thread dispatch). Side effects such as restarting the
            // MCP transports must not happen while this request is being answered → next frame.
            if (!settings_before_external_change.has_value()) {
                settings_before_external_change = settings;
            }
            // PanelHost keeps references into settings.panels: keep those map nodes alive
            // (std::map::swap never relocates nodes) and only replace the other fields.
            std::map<std::string, core::PanelState> live_panels;
            live_panels.swap(settings.panels);
            settings = std::move(*next);
            settings.panels.swap(live_panels);
            settings_dirty = true;
            return true;
        });
}

void AppShell::Impl::create_settings_window() {
    SettingsHost host{settings, audio_engine, mcp_server};
    host.window = window;
    host.config_dir = config_dir;
    host.mark_dirty = [this]() { settings_dirty = true; };
    host.restart_audio = [this]() { restart_audio_engine(); };
    host.apply_midi = [this]() { apply_midi_settings(); };
    host.apply_mcp = [this]() { apply_mcp_settings(); };
    host.apply_interface = [this]() { apply_interface_settings(); };
    host.reset_layout = [this]() { reset_layout_requested = true; };
    if (layouts != nullptr) {
        host.save_layout = [this]() { layouts->open_save_dialog(); };
        host.manage_layouts = [this]() { layouts->open_manage_dialog(); };
    }
    host.library_changed = [this]() { apply_library_settings(); };
    host.effective_socket_path = [this]() { return effective_socket_path(); };
    host.renderer_description = [this]() {
        return renderer != nullptr ? renderer->description() : std::string{};
    };
    settings_window = std::make_unique<SettingsWindow>(std::move(host));
}

int AppShell::Impl::throttle_wait_ms() {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    if (options.max_frames > 0 || !settings.idle_power_saving) {
        return 0;
    }
    const bool playing = audio_engine.transport().is_playing() || audio_engine.is_capturing_audio() || audio_engine.is_capturing_midi();
    const bool busy = audio_engine.graph().loading_count() > 0 ||
                      (imgui_ready && (ImGui::IsAnyItemActive() || ImGui::IsMouseDown(0) ||
                                       ImGui::IsMouseDown(1)));
    if (busy || now - last_activity < milliseconds(750)) {
        return 0;
    }
    const bool focused = SDL_GetKeyboardFocus() != nullptr;
    // Playing: smooth playhead/meters; stopped: still responsive; background: minimal.
    int fps = focused ? (playing ? 60 : 30) : (playing ? 30 : 10);
    if (activity_needs_redraw()) {
        fps = std::max(fps, focused ? 30 : 15); // the activity indicator animates, gently
    }
    const auto frame = milliseconds(1000 / fps);
    const auto elapsed = duration_cast<milliseconds>(now - last_frame_start);
    return elapsed >= frame ? 0 : static_cast<int>((frame - elapsed).count());
}

void AppShell::Impl::poll_engine_events() {
    if (settings_before_external_change.has_value()) {
        const core::AppSettings before = std::move(*settings_before_external_change);
        settings_before_external_change.reset();
        apply_settings_diff(before);
    }
    if (audio_engine.consume_server_lost()) {
        status_banner = "Audio server lost - Edit > Settings > Audio > Restart audio engine";
    }
    // MIDI hot-plug: JACK reports port (un)registrations in bursts; debounce a little.
    const auto now = std::chrono::steady_clock::now();
    if (now - last_midi_hotplug > std::chrono::milliseconds(500) &&
        audio_engine.consume_ports_changed()) {
        last_midi_hotplug = now;
        audio_engine.apply_connections(false, true);
    }
}

bool AppShell::Impl::import_flp(const std::filesystem::path& path, bool undoable) {
    core::FlpImportOptions opts;
    for (const auto& dir : options.flp_sample_dirs) {
        opts.sample_search_dirs.push_back(dir);
    }
    for (const std::string& dir : settings.flp_sample_dirs) {
        opts.sample_search_dirs.emplace_back(dir);
    }
    core::FlpImportReport report;
    std::string err;
    auto imported = core::import_flp_file(path, opts, &report, &err);
    if (!imported.has_value()) {
        status_banner = "FLP import error: " + err;
        std::fprintf(stderr, "baccan: FLP import of '%s' failed: %s\n", path.string().c_str(),
                     err.c_str());
        return false;
    }
    if (undoable) {
        (void)command_bus.execute("Import FL Studio Project '" + path.filename().string() + "'",
                                  [&imported](core::ProjectModel& proj) {
                                      proj = std::move(*imported);
                                      return true;
                                  });
    } else {
        command_bus.reset_model(std::move(*imported));
    }
    last_flp_path = path;
    flp_report_text = core::format_flp_import_report(report);
    show_flp_report = true;
    status_banner = "Imported FL Studio project: " + path.filename().string();
    return true;
}

void SDLCALL AppShell::Impl::on_flp_file_chosen(void* userdata, const char* const* files,
                                                int /*filter*/) {
    auto* self = static_cast<Impl*>(userdata);
    if (files != nullptr && files[0] != nullptr) {
        const std::scoped_lock lock(self->dialog_mutex);
        self->dialog_flp_path = files[0];
    }
}

void SDLCALL AppShell::Impl::on_sample_folder_chosen(void* userdata, const char* const* files,
                                                     int /*filter*/) {
    auto* self = static_cast<Impl*>(userdata);
    if (files != nullptr && files[0] != nullptr) {
        const std::scoped_lock lock(self->dialog_mutex);
        self->dialog_sample_folder = files[0];
    }
}

void AppShell::Impl::open_flp_dialog() {
    static constexpr SDL_DialogFileFilter kFilters[] = {
        {"FL Studio project (*.flp)", "flp"},
    };
    const std::string start =
        last_flp_path.empty() ? std::string{} : last_flp_path.parent_path().string();
    SDL_ShowOpenFileDialog(&Impl::on_flp_file_chosen, this, window, kFilters, 1,
                           start.empty() ? nullptr : start.c_str(), false);
}

void AppShell::Impl::open_sample_folder_dialog() {
    const std::string start =
        last_flp_path.empty() ? std::string{} : last_flp_path.parent_path().string();
    SDL_ShowOpenFolderDialog(&Impl::on_sample_folder_chosen, this, window,
                             start.empty() ? nullptr : start.c_str(), false);
}

void AppShell::Impl::poll_dialog_results() {
    std::string flp_path;
    std::string folder;
    {
        const std::scoped_lock lock(dialog_mutex);
        flp_path.swap(dialog_flp_path);
        folder.swap(dialog_sample_folder);
    }
    if (!folder.empty()) {
        if (std::ranges::find(settings.flp_sample_dirs, folder) == settings.flp_sample_dirs.end()) {
            settings.flp_sample_dirs.push_back(folder);
            settings_dirty = true;
        }
        if (!last_flp_path.empty()) {
            (void)import_flp(last_flp_path, true); // re-import with the new folder
        }
    }
    if (!flp_path.empty()) {
        (void)import_flp(flp_path, true);
    }
}

void AppShell::Impl::draw_flp_report_popup() {
    if (show_flp_report) {
        ImGui::OpenPopup("FL Studio Import");
        show_flp_report = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    const float fs = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(fs * 46.0F, fs * 30.0F), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("FL Studio Import", nullptr)) {
        ImGui::TextDisabled("%s", last_flp_path.string().c_str());
        ImGui::Separator();
        const float footer = ImGui::GetFrameHeightWithSpacing() * 2.2F;
        ImGui::BeginChild("##flp_report", ImVec2(0.0F, -footer), ImGuiChildFlags_Borders);
        ImGui::TextUnformatted(flp_report_text.c_str());
        ImGui::EndChild();
        if (!settings.flp_sample_dirs.empty()) {
            ImGui::TextDisabled("Sample folders: %zu saved", settings.flp_sample_dirs.size());
        }
        if (ImGui::Button("Add sample folder && re-import...")) {
            open_sample_folder_dialog();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(fs * 6.0F, 0.0F))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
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
            if (audio_editor != nullptr && audio_editor->playing()) {
                audio_editor->stop(); // Space silences the Audio Editor's preview first
                return;
            }
            if (transport_bar != nullptr) {
                transport_bar->toggle_play_or_stop_recording();
            } else {
                audio_engine.submit_command(audio::EngineCommand::make_play(!audio_engine.transport().is_playing()));
            }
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

    // The arrangement depends on the room there is when the layout is built (docs/UI_DESIGN.md,
    // "Responsive rules"); resizing the window later keeps it.
    const LayoutClass size_class = layout_class_for(vp->WorkSize.x, ImGui::GetStyle().FontScaleDpi);

    ImGuiID top = 0;
    ImGuiID rest = 0;
    // The Transport is one row: its height at the current UI scale.
    const float transport_h = ImGui::GetStyle().WindowPadding.y * 2.0F + TransportBar::row_height() + 2.0F;
    const float top_share = std::clamp(transport_h / std::max(1.0F, vp->WorkSize.y), 0.03F, 0.3F);
    ImGui::DockBuilderSplitNode(dockspace_id, ImGuiDir_Up, top_share, &top, &rest);
    if (ImGuiDockNode* node = ImGui::DockBuilderGetNode(top); node != nullptr) {
        // No tab bar at all (a hidden one leaves a small triangle to show it again): the
        // Transport's pop-out and menu buttons float or dock it.
        node->LocalFlags |= ImGuiDockNodeFlags_NoTabBar;
    }

    ImGuiID browser_node = 0;
    ImGuiID inspector_node = 0;
    ImGuiID main_area = rest;
    if (size_class == LayoutClass::Wide) {
        ImGui::DockBuilderSplitNode(main_area, ImGuiDir_Left, 0.17F, &browser_node, &main_area);
        ImGui::DockBuilderSplitNode(main_area, ImGuiDir_Right, 0.25F, &inspector_node, &main_area);
    } else if (size_class == LayoutClass::Narrow) {
        // No Browser column: the Browser is a tab beside the Inspector.
        ImGui::DockBuilderSplitNode(main_area, ImGuiDir_Right, 0.30F, &inspector_node, &main_area);
        browser_node = inspector_node;
    }
    ImGuiID bottom = 0;
    ImGuiID center = 0;
    ImGui::DockBuilderSplitNode(main_area, ImGuiDir_Down, 0.40F,
                                &bottom, &center);
    if (size_class == LayoutClass::Compact) {
        // Only the arrangement and the Transport keep their place; the rest are tabs under it.
        inspector_node = bottom;
        browser_node = bottom;
    }

    const TransportBar dummy_tp{audio_engine, command_bus};
    const BrowserPanel dummy_br{audio_engine, command_bus};
    PianoRollView dummy_pr{audio_engine, command_bus};
    const TimelineView dummy_tl{audio_engine, command_bus, dummy_pr};
    DevicePanel dummy_dp{audio_engine, command_bus};
    const MixerView dummy_mx{audio_engine, command_bus, dummy_dp};
    const LoudnessPanel dummy_ld{audio_engine};

    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_tp).c_str(), top);
    // The order inside a node is the order of the tabs.
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_tl).c_str(), center);
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_pr).c_str(), center);
    ImGui::DockBuilderDockWindow("Pitch Editor###pitch_editor", center);
    ImGui::DockBuilderDockWindow("Audio Editor###audio_editor", center);
    ImGui::DockBuilderDockWindow("Sampler###sampler", center);
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_mx).c_str(), bottom);
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_ld).c_str(), bottom);
    ImGui::DockBuilderDockWindow("Video###video", inspector_node); // hidden until opened
    ImGui::DockBuilderDockWindow("Teleprompter###lyrics", inspector_node); // hidden until opened
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_dp).c_str(), inspector_node);
    ImGui::DockBuilderDockWindow(PanelHost::window_name(dummy_br).c_str(), browser_node);
    ImGui::DockBuilderFinish(dockspace_id);
    // The tab shown in each shared node: a new window takes the front of its node when it first
    // appears, so the wanted ones are brought forward on the next frames.
    if (size_class == LayoutClass::Narrow) {
        panels.show(dummy_dp.id());
    }
    if (size_class == LayoutClass::Compact) {
        panels.show(dummy_mx.id());
    }
    panels.show(dummy_tl.id());
    // Scripted layout checks can bring another panel to the front a few frames later (after the
    // windows' own first focus): BACCAN_SHOW_PANEL=<panel id>.
    if (const std::string_view shown = env_or_empty("BACCAN_SHOW_PANEL"); !shown.empty()) {
        show_panel_later = std::string(shown);
        show_panel_frames = 5;
    }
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
    fit_transport_node();
    return dockspace_id;
}

void AppShell::Impl::fit_transport_node() {
    // The Transport is one row: when it sits alone in the top part of a vertical split (the
    // default, and layouts saved before stage 2 with room for two rows), its node gets the height
    // of that row at the current UI scale. Arrangements the user made otherwise are left alone.
    if (transport_bar == nullptr) {
        return;
    }
    const ImGuiWindow* w = ImGui::FindWindowByName(PanelHost::window_name(*transport_bar).c_str());
    ImGuiDockNode* node = w != nullptr ? w->DockNode : nullptr;
    if (node == nullptr || node->Windows.Size != 1 || node->ParentNode == nullptr ||
        node->ParentNode->SplitAxis != ImGuiAxis_Y || node->ParentNode->ChildNodes[0] != node) {
        return;
    }
    if ((node->LocalFlags & ImGuiDockNodeFlags_NoTabBar) == 0) {
        node->LocalFlags |= ImGuiDockNodeFlags_NoTabBar; // layouts saved before: no hidden-tab triangle
        node->LocalFlags &= ~(static_cast<int>(ImGuiDockNodeFlags_HiddenTabBar) | static_cast<int>(ImGuiDockNodeFlags_AutoHideTabBar));
    }
    const float wanted = std::floor(ImGui::GetStyle().WindowPadding.y * 2.0F + TransportBar::row_height() + 2.0F);
    if (std::fabs(node->Size.y - wanted) > 1.5F && wanted < node->ParentNode->Size.y * 0.5F) {
        ImGui::DockBuilderSetNodeSize(node->ID, ImVec2(node->Size.x, wanted));
    }
}

void AppShell::Impl::draw_main_menu() {
    if (!ImGui::BeginMainMenuBar()) {
        return;
    }
    workflow->draw_file_menu(commands);
    if (ImGui::BeginMenu("Edit")) {
        std::string undo_lbl = "Undo";
        if (command_bus.can_undo()) {
            undo_lbl += " " + std::string(command_bus.undo_description());
        }
        (void)command_menu_item(commands, "edit.undo", undo_lbl.c_str());
        std::string redo_lbl = "Redo";
        if (command_bus.can_redo()) {
            redo_lbl += " " + std::string(command_bus.redo_description());
        }
        (void)command_menu_item(commands, "edit.redo", redo_lbl.c_str());
        ImGui::Separator();
        (void)command_menu_item(commands, "edit.settings");
        ImGui::EndMenu();
    }
    const bool view_open = ImGui::BeginMenu("View");
    view_menu_center = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5F,
                              (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5F);
    if (view_open) {
        panels.draw_view_menu_items();
        ImGui::Separator();
        if (layouts != nullptr) {
            const bool layouts_open = ImGui::BeginMenu("Layouts");
            layouts_item_center = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5F,
                                         (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5F);
            if (layouts_open) {
                layouts->draw_menu_items();
                ImGui::EndMenu();
            }
        }
        (void)command_menu_item(commands, "view.reset_layout");
        if (ImGui::MenuItem("VSync", nullptr, &settings.vsync)) {
            apply_interface_settings();
            maybe_save_settings(true);
        }
#ifndef NDEBUG
        ImGui::Separator();
        ImGui::MenuItem("Dear ImGui demo", nullptr, &show_imgui_demo);
#endif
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
        if (ImGui::IsWindowAppearing()) {
            refresh_dynamic_commands();
        }
        // Type here to find any command; the results run it, or show where it lives.
        (void)palette.draw_menu_search(commands, palette_host());
        (void)command_menu_item(commands, "help.search");
        (void)command_menu_item(commands, "help.user_guide");
        (void)command_menu_item(commands, "help.command_reference");
        (void)command_menu_item(commands, "help.shortcuts");
        ImGui::Separator();
        (void)command_menu_item(commands, "help.about");
        ImGui::EndMenu();
    }

    if (!status_banner.empty()) {
        ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 3.0F);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().accent), "%s",
                           status_banner.c_str());
    }

    std::string gpu = renderer != nullptr ? renderer->description() : std::string("?");
    if (const std::size_t paren = gpu.find(" ("); paren != std::string::npos) {
        gpu.resize(paren); // drop driver details: "Vulkan 1.4 · AMD Radeon 890M"
    }
    char info[256];
    std::snprintf(info, sizeof(info), "%s  |  %s  |  %s  ", command_bus.model().title.c_str(),
                  gpu.c_str(), SDL_GetCurrentVideoDriver());
    const float w = ImGui::CalcTextSize(info).x;
    activity.draw_in_menu_bar(ImGui::GetWindowWidth() - w - ImGui::GetStyle().ItemSpacing.x * 3.0F);
    ImGui::SameLine(std::max(ImGui::GetWindowWidth() - w - ImGui::GetStyle().ItemSpacing.x,
                             ImGui::GetCursorPosX() + ImGui::GetStyle().ItemSpacing.x));
    ImGui::TextDisabled("%s", info);
    ImGui::EndMainMenuBar();
}

void AppShell::Impl::open_user_guide() {
    open_doc("USER_GUIDE.md", {});
}

void AppShell::Impl::open_doc(const char* file, const std::string& anchor) {
    // Packaged builds ship the docs next to the binary; development builds fall back to the
    // source tree, then to the online copy.
    std::vector<std::filesystem::path> candidates;
    if (const char* env = std::getenv("BACCAN_DOCS_DIR"); env != nullptr && *env != '\0') {
        candidates.emplace_back(std::filesystem::path(env) / file);
    }
    if (const char* base = SDL_GetBasePath(); base != nullptr) {
        const std::filesystem::path b(base);
        candidates.push_back(b / "../share/doc/baccan-studio" / file);
        candidates.push_back(b / "docs" / file);
        candidates.push_back(b / "../../docs" / file);
        candidates.push_back(b / "../../../docs" / file);
    }
    const std::string fragment = anchor.empty() ? std::string() : "#" + anchor;
    for (const auto& c : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(c, ec)) {
            const std::string url = "file://" + std::filesystem::weakly_canonical(c, ec).string() + fragment;
            if (SDL_OpenURL(url.c_str())) {
                return;
            }
        }
    }
    const std::string online = std::string("https://github.com/Baccan-Audio/baccan-studio/blob/main/docs/") + file + fragment;
    if (!SDL_OpenURL(online.c_str())) {
        status_banner = std::string("Cannot open ") + file + ": " + SDL_GetError();
    }
}

void AppShell::Impl::draw_shortcuts_popup() {
    if (show_shortcuts) {
        ImGui::OpenPopup("Keyboard Shortcuts");
        show_shortcuts = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    if (!ImGui::BeginPopupModal("Keyboard Shortcuts", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    // Read from the command catalogue, so it always matches what the keys do (docs/COMMANDS.md).
    ImGui::TextDisabled("Help > Search commands (Ctrl+Shift+P) finds every command, with or without a shortcut.");
    const float fs = ImGui::GetFontSize();
    if (ImGui::BeginChild("##sc_list", ImVec2(fs * 44.0F, fs * 30.0F))) {
        std::string category;
        bool table_open = false;
        for (const core::CommandRegistry::Entry& e : commands.entries()) {
            if (e.info.shortcut.empty()) {
                continue;
            }
            if (e.info.category != category) {
                if (table_open) {
                    ImGui::EndTable();
                }
                category = e.info.category;
                ImGui::SeparatorText(category.c_str());
                table_open = ImGui::BeginTable(("##sc_" + category).c_str(), 2, ImGuiTableFlags_BordersInnerH);
                if (table_open) { // the same key column in every section
                    ImGui::TableSetupColumn("keys", ImGuiTableColumnFlags_WidthFixed, fs * 15.0F);
                    ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthStretch);
                }
            }
            if (!table_open) {
                continue;
            }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().accent), "%s", e.info.shortcut.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(e.info.title.c_str());
            if (e.info.scope == core::ShortcutScope::Panel) {
                ImGui::SameLine();
                ImGui::TextDisabled("(%s)", e.info.where.substr(0, e.info.where.find(':')).c_str());
            }
        }
        if (table_open) {
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();
    ImGui::Spacing();
    if (ImGui::Button("Close", ImVec2(ImGui::GetFontSize() * 6.0F, 0.0F))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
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

void AppShell::Impl::flush_engine_sync(bool force) {
    if (!engine_sync_pending) {
        return;
    }
    const bool dragging = imgui_ready && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    if (force || !dragging || std::chrono::steady_clock::now() - last_engine_sync >= kDragSyncInterval) {
        BACCAN_TIMED("sync audio graph");
        audio_engine.sync_from_project(command_bus.model());
        engine_sync_pending = false;
        last_engine_sync = std::chrono::steady_clock::now();
    }
}

void AppShell::Impl::pump_engine() {
    (void)audio_engine.graveyard().drain_owner();
    flush_engine_sync(false); // the drag ended, or its next sync is due
    command_bus.drain_async_queue();
    {
        BACCAN_TIMED("install loaded plugins");
        (void)audio_engine.poll_async_loads(command_bus.model()); // M15 async plugin loading
    }
    (void)audio_engine.graph().poll_latency_changes();        // M24 plugin delay compensation
    audio_engine.pump_master_analysis();                      // M24 loudness / spectrum
    if (automation_recorder != nullptr) {
        automation_recorder->pump();                          // M25 automation recording
    }
    if (midi_learn != nullptr) {
        midi_learn->pump();                                   // M25 MIDI learn
    }
    {
        BACCAN_TIMED("plugin event loop");
        (void)plugins::PluginEventLoop::instance().poll_once();
    }
    {
        BACCAN_TIMED("engine events");
        poll_engine_events();
    }
}

bool AppShell::Impl::signal_present() const {
    constexpr float kFloor = 1e-4F; // -80 dBFS: below this a meter shows nothing
    const auto loud = [](const audio::ChannelStrip* strip) {
        if (strip == nullptr) {
            return false;
        }
        const audio::MeterSnapshot m = strip->meter_snapshot();
        return m.peak_l > kFloor || m.peak_r > kFloor;
    };
    if (loud(audio_engine.graph().master_strip())) {
        return true;
    }
    return std::ranges::any_of(audio_engine.graph().strips(),
                               [&](const auto& strip) { return loud(strip.get()); });
}

bool AppShell::Impl::needs_redraw(bool external_request) {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    const auto drawn = [&] {
        last_drawn = now;
        drawn_revision = command_bus.revision();
        drawn_banner = status_banner;
        return true;
    };
    if (options.max_frames > 0 || !settings.idle_power_saving || external_request) {
        return drawn();
    }
    const bool playing = audio_engine.transport().is_playing() || audio_engine.is_capturing_audio() ||
                         audio_engine.is_capturing_midi();
    const bool busy = playing || audio_engine.graph().loading_count() > 0 || activity_needs_redraw() ||
                      engine_sync_pending ||
                      (imgui_ready && (ImGui::IsAnyItemActive() || ImGui::IsMouseDown(0) || ImGui::IsMouseDown(1)));
    if (signal_present()) {
        last_signal = now;
    }
    // Meters, the loudness readings and the spectrum fall for a few seconds after the sound stops.
    constexpr auto kSettle = seconds(3);
    // A slow heartbeat, in case something changes that none of the checks above sees.
    constexpr auto kHeartbeat = milliseconds(500);
    if (busy || now - last_activity < milliseconds(750) || now - last_signal < kSettle ||
        now - last_drawn >= kHeartbeat || command_bus.revision() != drawn_revision ||
        status_banner != drawn_banner) {
        return drawn();
    }
    return false; // nothing on screen would change: skip building and presenting the frame
}

void AppShell::Impl::draw_frame() {
    handle_shortcuts();

    {
        BACCAN_TIMED("menu and dialogs");
        draw_main_menu();
        workflow->draw_modals();
        if (layouts != nullptr) {
            layouts->draw_dialogs();
        }
        draw_shortcuts_popup();
    }
    const ImGuiID dockspace_id = draw_dockspace();
    if (show_panel_frames > 0 && --show_panel_frames == 0) {
        panels.show(show_panel_later);
    }
    // Scripted screenshots and measurements of the editors (docs/UI_DESIGN.md): after a few frames,
    // BACCAN_INSPECT=<track>:<slot> shows that slot in the Inspector, BACCAN_OPEN_EDITOR=<track>:<slot>
    // opens a first-party editor in its own window, BACCAN_PIANO_ROLL=<track>:<clip> opens a MIDI clip
    // in the Piano Roll (as a double-click on it in the Timeline), BACCAN_PLAY=1 starts playback.
    if (scripted_frames < 3 && ++scripted_frames == 3) {
        const auto slot_of = [](std::string_view text, std::uint32_t& track, int& slot) {
            const auto colon = text.find(':');
            if (colon == std::string_view::npos) {
                return false;
            }
            track = static_cast<std::uint32_t>(std::strtoul(std::string(text.substr(0, colon)).c_str(), nullptr, 10));
            slot = static_cast<int>(std::strtol(std::string(text.substr(colon + 1)).c_str(), nullptr, 10));
            return true;
        };
        std::uint32_t track = 0;
        int slot = -1;
        if (slot_of(env_or_empty("BACCAN_INSPECT"), track, slot) && device_panel != nullptr) {
            device_panel->select_slot(track, slot);
            device_panel->reveal_device();
            panels.show(device_panel->id());
        }
        if (slot_of(env_or_empty("BACCAN_OPEN_EDITOR"), track, slot)) {
            plugin_editors.open(track, slot);
        }
        if (slot_of(env_or_empty("BACCAN_PIANO_ROLL"), track, slot) && piano_roll != nullptr && slot > 0) {
            piano_roll->open_clip(track, static_cast<std::uint32_t>(slot));
        }
        // BACCAN_LAYOUT=<name> loads a saved layout; BACCAN_LAYOUTS_PREVIEW=menu|save[:name]|manage
        // shows View > Layouts or one of its dialogs (screenshots of docs/UI_WINDOWING.md).
        if (const std::string_view name = env_or_empty("BACCAN_LAYOUT"); !name.empty() && layouts != nullptr) {
            std::string why;
            if (!layouts->load(name, &why)) {
                std::fprintf(stderr, "baccan: BACCAN_LAYOUT: %s\n", why.c_str());
            }
        }
        if (const std::string_view preview = env_or_empty("BACCAN_LAYOUTS_PREVIEW"); !preview.empty() && layouts != nullptr) {
            if (preview == "manage") {
                layouts->open_manage_dialog();
            } else if (preview.starts_with("manage:")) { // manage:rename[:text] or manage:delete
                const std::string_view rest = preview.substr(7);
                const std::size_t colon = rest.find(':');
                layouts->preview_manage_question(rest.substr(0, colon),
                                                 colon == std::string_view::npos ? std::string_view{} : rest.substr(colon + 1));
            } else if (preview.starts_with("save")) {
                layouts->open_save_dialog();
                layouts_preview_step = preview.size() > 5 ? -1 : 0; // type a name after the dialog opens
            } else if (preview == "menu") {
                layouts_preview_step = 1;
            }
        }
        // BACCAN_RESIZE_WINDOW=WxH resizes the window as a person would (checks of the window restore).
        if (const auto size = core::parse_window_size(env_or_empty("BACCAN_RESIZE_WINDOW")); size && window != nullptr) {
            SDL_SetWindowSize(window, size->first, size->second);
        }
        // Screenshots for the user guide (tools/docs_screenshots.sh): BACCAN_COMMAND_SEARCH=<words>
        // opens Help → Search commands with them typed; BACCAN_SHORTCUTS=1 opens Keyboard Shortcuts.
        if (const char* q = std::getenv("BACCAN_COMMAND_SEARCH"); q != nullptr) {
            refresh_dynamic_commands();
            palette.open(q);
        }
        if (env_or_empty("BACCAN_SHORTCUTS") == "1") {
            show_shortcuts = true;
        }
        if (env_or_empty("BACCAN_PLAY") == "1" && !audio_engine.transport().is_playing()) {
            audio_engine.submit_command(audio::EngineCommand::make_play(true));
        }
    }
    // The Inspector follows every click on a track header or a clip of the Timeline (also one on
    // what was already selected there, after a mixer strip chose another track).
    if (timeline != nullptr && device_panel != nullptr && timeline->selection_clicks() != inspected_timeline_clicks) {
        inspected_timeline_clicks = timeline->selection_clicks();
        const std::uint32_t tid = timeline->clicked_track_id();
        if (const audio::ChannelStrip* strip = audio_engine.graph().find_strip(tid);
            strip != nullptr && tid != device_panel->selected_track_id()) {
            device_panel->select_slot(tid, strip->kind() == audio::TrackKind::Instrument ? -1 : 0);
        }
    }
    {
        BACCAN_TIMED("panels");
        panels.draw_all(dockspace_id);
        if (piano_roll != nullptr) {
            piano_roll->end_frame(); // releases a preview if the Piano Roll was not drawn
        }
    }
    {
        BACCAN_TIMED("effect editors");
        plugin_editors.draw();
    }

    if (piano_roll != nullptr && piano_roll->consume_focus_request()) {
        ImGui::SetWindowFocus(PanelHost::window_name(*piano_roll).c_str());
    }

    draw_about_popup();
    palette.draw(commands, palette_host());
    if (settings_window != nullptr) {
        BACCAN_TIMED("settings window");
        settings_window->draw();
    }
    poll_dialog_results();
    draw_flp_report_popup();
#ifndef NDEBUG
    if (show_imgui_demo) {
        ImGui::ShowDemoWindow(&show_imgui_demo);
    }
#endif
}

void AppShell::Impl::drive_layouts_preview() {
    // Moves the pointer and clicks as a person would: View, then Layouts (BACCAN_LAYOUTS_PREVIEW=menu),
    // or types a name into the Save dialog (save:<name>).
    if (layouts_preview_step == 0) {
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    if (layouts_preview_step < 0) {
        const std::string_view preview = env_or_empty("BACCAN_LAYOUTS_PREVIEW");
        if (--layouts_preview_step == -4 && preview.size() > 5) {
            const std::string text(preview.substr(5));
            io.AddInputCharactersUTF8(text.c_str());
            layouts_preview_step = 0;
        }
        return;
    }
    switch (layouts_preview_step++) {
    case 1:
        io.AddMousePosEvent(view_menu_center.x, view_menu_center.y);
        break;
    case 2:
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        break;
    case 3:
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        break;
    case 6:
        io.AddMousePosEvent(layouts_item_center.x, layouts_item_center.y);
        break;
    case 7:
        io.AddMousePosEvent(layouts_item_center.x + 4.0F, layouts_item_center.y);
        break;
    case 12:
        layouts_preview_step = 0;
        break;
    default:
        break;
    }
}

void AppShell::Impl::handle_shortcuts() {
    // Every global shortcut is in the command catalogue (src/core/command_catalog.cpp); panels
    // handle their own while they have the focus. While a project opens only Help works: no
    // shortcut may edit the project about to be replaced.
    if (palette.is_open()) {
        return; // typing in the search field
    }
    const bool opening = workflow->is_opening();
    (void)dispatch_global_shortcuts(commands, [opening](const core::CommandInfo& c) {
        return !opening || c.id.starts_with("help.");
    });
}

PaletteHost AppShell::Impl::palette_host() {
    PaletteHost host;
    host.show_panel = [this](const std::string& id) { panels.show(id); };
    host.open_guide = [this](const std::string& anchor) { open_doc("USER_GUIDE.md", anchor); };
    host.notify = [this](const std::string& message) { status_banner = message; };
    return host;
}

void AppShell::Impl::refresh_dynamic_commands() {
    commands.remove_owner("panel");
    for (const auto& [id, title] : panels.list()) {
        core::CommandInfo info;
        info.id = "panel." + id;
        info.title = "Show " + title;
        info.category = "Panels";
        info.where = "View menu > " + title + " > Visible";
        info.panel = id;
        info.description = "Shows the " + title + " panel and brings it to the front.";
        info.keywords = "panel window view open show " + title;
        info.guide = "1-first-start";
        info.owner = "panel";
        const std::string panel_id = id;
        commands.add(std::move(info), [this, panel_id] { panels.show(panel_id); });
    }
    commands.remove_owner("extension");
    for (const auto& act : extension_manager.actions()) {
        core::CommandInfo info;
        info.id = "extension." + act.id;
        info.title = act.label;
        info.category = "Extensions";
        info.where = "Extensions menu";
        info.description = "An action added by an extension.";
        info.keywords = "extension plugin action";
        info.mcp_tool = "extension_action_run";
        info.owner = "extension";
        const std::string action_id = act.id;
        commands.add(std::move(info), [this, action_id] { (void)extension_manager.trigger_action(action_id); });
    }
}

void AppShell::Impl::bind_commands() {
    commands.bind("file.new", [this] { workflow->request_new(); });
    commands.bind("file.open", [this] { workflow->request_open_dialog(); });
    commands.bind("file.save", [this] { workflow->save(); });
    commands.bind("file.save_as", [this] { workflow->save_as(); });
    commands.bind("file.import_flp", [this] { open_flp_dialog(); });
    commands.bind("file.export_audio", [this] { workflow->request_export(); });
    commands.bind("file.export_stems", [this] { workflow->request_export_stems(); });
    commands.bind("file.export_video", [this] { workflow->request_export_video(); });
    commands.bind("file.import_midi", [this] { workflow->request_import_midi(); });
    commands.bind("file.export_midi", [this] { workflow->request_export_midi(); });
    commands.bind("file.quit", [this] { workflow->request_quit(); });

    commands.bind("edit.undo", [this] { command_bus.undo(); }, [this] { return command_bus.can_undo(); });
    commands.bind("edit.redo", [this] { command_bus.redo(); }, [this] { return command_bus.can_redo(); });
    commands.bind("edit.settings", [this] { settings_window->open(); }, [this] { return settings_window != nullptr; });

    commands.bind("view.reset_layout", [this] { reset_layout_requested = true; });
    commands.bind("view.save_layout", [this] { layouts->open_save_dialog(); }, [this] { return layouts != nullptr; });
    commands.bind("view.manage_layouts", [this] { layouts->open_manage_dialog(); },
                  [this] { return layouts != nullptr; });
    commands.bind("view.vsync", [this] {
        settings.vsync = !settings.vsync;
        apply_interface_settings();
        maybe_save_settings(true);
    });

    commands.bind("help.search", [this] {
        refresh_dynamic_commands();
        palette.open();
    });
    commands.bind("help.user_guide", [this] { open_user_guide(); });
    commands.bind("help.command_reference", [this] { open_doc("COMMANDS.md", {}); });
    commands.bind("help.shortcuts", [this] { show_shortcuts = true; });
    commands.bind("help.about", [this] { show_about = true; });

    commands.bind("transport.play", [this] {
        if (audio_editor != nullptr && audio_editor->playing()) {
            audio_editor->stop();
        } else if (transport_bar != nullptr) {
            transport_bar->toggle_play_or_stop_recording();
        } else {
            audio_engine.submit_command(audio::EngineCommand::make_play(!audio_engine.transport().is_playing()));
        }
    });
    commands.bind("transport.stop", [this] { transport_bar->stop_and_commit(); },
                  [this] { return transport_bar != nullptr; });
    commands.bind("transport.record", [this] { transport_bar->toggle_record(); },
                  [this] { return transport_bar != nullptr; });
    const auto has_timeline = [this] { return timeline != nullptr; };
    commands.bind("transport.loop", [this] { timeline->toggle_loop(); }, has_timeline);
    commands.bind("transport.add_marker", [this] { timeline->add_marker_at_playhead(); }, has_timeline);
    commands.bind("transport.previous_marker", [this] { timeline->jump_to_marker(-1); }, has_timeline);
    commands.bind("transport.next_marker", [this] { timeline->jump_to_marker(+1); }, has_timeline);
    refresh_dynamic_commands();
}

void AppShell::Impl::render() {
    ImGui::Render();
    const ImGuiIO& io = ImGui::GetIO();
    renderer->render_main(ImGui::GetDrawData(), tokens().clear_color);
    if ((io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) != 0) {
        renderer->render_platform_windows();
    }
}

void AppShell::Impl::maybe_save_settings(bool force) {
    settings_dirty = panels.consume_dirty() || settings_dirty;
    const auto now = std::chrono::steady_clock::now();
    if (!force && (!settings_dirty || now - last_settings_save < kSettingsSaveThrottle)) {
        return;
    }
    if (!save_settings_in_background(settings, settings_path, force)) { // written off the UI thread
        std::fprintf(stderr, "baccan: could not save settings to %s\n",
                     settings_path.string().c_str());
    }
    settings_dirty = false;
    last_settings_save = now;
}

bool AppShell::Impl::save_screenshot(const std::filesystem::path& path) const {
    int w = 0;
    int h = 0;
    std::vector<unsigned char> flipped;
    if (renderer == nullptr || !renderer->capture_rgba(flipped, w, h)) {
        return false;
    }
    const std::size_t row = static_cast<std::size_t>(w) * 4U;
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
    if (s.options.max_frames == 0 && !s.options.mcp_stdio) {
        (void)core::collect_cache_garbage(); // extracted project audio / working dirs unused for 30 days
    }
    s.active_wav_path = s.options.export_wav_path.empty() ? (s.config_dir / "export.wav")
                                                          : s.options.export_wav_path;
    s.ini_path = (s.config_dir / "imgui.ini").string();
    s.settings = core::load_settings(s.settings_path);
    (void)plugins::PluginScanner::global().load_cache(s.config_dir / "plugins_cache.json");
    // Instrument catalogue: shipped definitions plus the person's own; scanned on first use only.
    s.instrument_catalog.configure(plugins::catalog::shipped_definition_dirs(),
                                   {plugins::catalog::user_definition_dir()}, plugins::catalog::current_environment);
    s.mcp_server.set_instrument_catalog(&s.instrument_catalog);

    // Pitch edits are rendered in the background (never while a project loads or a note drags).
    s.audio_engine.set_tune_renderer(&s.tune_renderer);
    s.audio_engine.set_stretch_service(&s.tempo_stretch); // likewise the stretch to the tempo (D-022)
    s.audio_engine.graph().set_before_device_retired([&s](audio::AudioDevice& device) {
        s.plugin_windows.close_window_for_device(&device);
    });
    s.command_bus.set_change_listener([&s, generation = s.command_bus.project_generation()](
                                          const core::ProjectModel& proj) mutable {
        if (generation != s.command_bus.project_generation()) { // another project: ids repeat
            generation = s.command_bus.project_generation();
            s.audio_engine.clear_clip_playback();
        }
        // A drag edits the project on every mouse move. Re-syncing the whole audio graph each
        // time made dragging slow on big projects, so during a drag the sync is deferred and
        // done at most every kDragSyncInterval (and once more when the drag ends: see
        // flush_engine_sync). Faders, pans and device knobs also send their value straight to
        // the engine, so what is heard does not wait for the sync.
        if (s.command_bus.coalescing() && s.imgui_ready && ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
            std::chrono::steady_clock::now() - s.last_engine_sync < kDragSyncInterval) {
            s.engine_sync_pending = true;
            return;
        }
        s.audio_engine.sync_from_project(proj);
        s.engine_sync_pending = false;
        s.last_engine_sync = std::chrono::steady_clock::now();
    });
    s.workflow = std::make_unique<ProjectWorkflow>(ProjectWorkflow::Deps{
        s.command_bus, s.audio_engine, s.settings, s.config_dir, s.status_banner,
        s.settings_dirty, nullptr,
        s.options.mcp_stdio ? nullptr : &background_tasks(),     // the window: files and renders in the
        s.options.mcp_stdio ? nullptr : &after_frame_queue()});  // background (docs/ACTIVITY.md)

    if (!s.options.project_path.empty()) {
        std::string err;
        if (auto loaded = core::load_project_file(s.options.project_path, &err);
            loaded.has_value()) {
            s.command_bus.reset_model(std::move(*loaded));
            s.workflow->adopt_loaded_project(s.options.project_path);
        } else {
            std::fprintf(stderr, "baccan: failed to load project '%s': %s\n",
                         s.options.project_path.string().c_str(), err.c_str());
            if (!s.options.project_path_from_launcher) {
                return 1;
            }
            // Double-clicked a broken file: open the application with a message, not nothing.
            s.status_banner = "Cannot open " + s.options.project_path.filename().string() + ": " + err;
            s.audio_engine.sync_from_project(s.command_bus.model());
        }
    } else if (s.options.import_flp_path.empty()) {
        // First start, or a minor / major update: open the welcome demo song (not in smoke-test mode).
        if (s.options.max_frames == 0 && !s.options.mcp_stdio && s.options.export_wav_path.empty()) {
            s.workflow->open_welcome_demo_if_due();
        }
        s.audio_engine.sync_from_project(s.command_bus.model());
    }

    if (!s.options.import_flp_path.empty()) {
        if (!s.import_flp(s.options.import_flp_path, false)) {
            return 1;
        }
        // Keep stdout clean for the JSON-RPC stream in --mcp-stdio mode.
        std::fprintf(s.options.mcp_stdio ? stderr : stdout, "%s", s.flp_report_text.c_str());
    }

    s.audio_engine.set_backend_config(s.backend_config());
    if (s.options.mcp_stdio) {
        // Audio Editor files go where the app puts them, not into a temporary folder.
        s.audio_edit.set_output_directory(
            [&s]() { return audio::recordings_directory(s.workflow->path(), s.config_dir); });
        s.audio_edit.set_sample_directory(
            [&s]() { return core::effective_sample_dir(s.settings.sample_save_dir); }, [] {});
        s.mcp_server.set_audio_edit_service(&s.audio_edit);
        s.mcp_server.set_tune_service(&s.tune_service);
        s.mcp_server.set_tune_renderer(&s.tune_renderer);
        // Everything that needs no window works as it does in the application.
        const auto recordings = [&s]() { return audio::recordings_directory(s.workflow->path(), s.config_dir); };
        s.install_mcp_settings_bridge();
        s.install_mcp_layout_host();
        s.midi_learn = std::make_unique<audio::MidiLearn>(s.audio_engine, s.command_bus);
        s.mcp_server.set_midi_learn(s.midi_learn.get());
        s.automation_recorder = std::make_unique<audio::AutomationRecorder>(s.audio_engine, s.command_bus);
        s.command_bus.set_edit_observer(
            [&s](const core::CommandBus::ParamEdit& e) { s.automation_recorder->on_edit(e); });
        s.mcp_server.set_automation_recorder(s.automation_recorder.get());
        s.mcp_server.set_recording_context(&s.recording_session, recordings);
        s.mcp_server.set_sample_dir_provider(
            [&s]() { return core::effective_sample_dir(s.settings.sample_save_dir); }, [] {});
        s.mcp_server.set_sampler_recorder(&s.sampler_recorder);
        s.mcp_server.set_player_service(&s.player_service);
        s.mcp_server.set_sound_setup(&s.sound_setup);
        s.mcp_server.set_sound_folders([&s]() {
            std::vector<std::filesystem::path> folders = core::default_sound_folders();
            for (const std::string& d : s.settings.sound_dirs) {
                folders.emplace_back(d);
            }
            return folders;
        });
        s.audio_engine.start(false);
        s.audio_engine.sync_from_project(s.command_bus.model());
        s.mcp_server.run_stdio_loop(std::cin, std::cout);
        s.audio_engine.stop();
        s.command_bus.set_edit_observer({});
        if (s.settings_before_external_change.has_value()) {
            s.maybe_save_settings(true); // a client changed settings: keep them, and only then
        }
        s.audio_engine.set_tune_renderer(nullptr);
        s.audio_engine.set_stretch_service(nullptr);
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
        // The format follows the extension (.wav .flac .ogg .opus .mp3 .m4a).
        audio::AudioEngine::ExportOptions export_opts;
        export_opts.format = core::audio_export_format_for_path(s.options.export_wav_path)
                                 .value_or(core::AudioExportFormat::Wav16);
        if (!audio::AudioEngine::render_to_wav(s.command_bus.model(), s.options.export_wav_path,
                                               export_opts)) {
            std::fprintf(stderr, "baccan: failed to export audio '%s'\n",
                         s.options.export_wav_path.string().c_str());
            return 1;
        }
        std::printf("Exported audio to %s\n", s.options.export_wav_path.string().c_str());
        if (s.options.max_frames == 0) {
            return 0;
        }
    }

    s.audio_engine.set_async_plugin_loading(true); // GUI: never block the UI on Wine/yabridge
    // Loudness, true peak and spectrum of the Master are measured off the UI thread.
    s.audio_engine.master_analysis().start_worker();
    s.audio_engine.start(true);
    s.audio_engine.sync_from_project(s.command_bus.model());

    // Socket / HTTP requests run on this (UI) thread via pump_main_thread_requests(), so MCP
    // mutations never race with ImGui panels reading the ProjectModel.
    s.mcp_server.set_main_thread_dispatch(true);
    s.mcp_server.set_wake_callback([]() { wake_ui(); });
    s.tune_service.set_wake_callback([]() { wake_ui(); });
    s.tune_renderer.set_wake_callback([]() { wake_ui(); });
    s.mcp_server.set_tune_service(&s.tune_service);
    s.mcp_server.set_tune_renderer(&s.tune_renderer);
    s.tempo_stretch.set_wake_callback([]() { wake_ui(); });
    s.install_mcp_settings_bridge();
    s.apply_mcp_settings();

    (void)s.extension_manager.load_extensions_from_directory(s.config_dir / "extensions");
    if (!s.options.extensions_dir.empty()) {
        (void)s.extension_manager.load_extensions_from_directory(s.options.extensions_dir);
    }

    auto pr_panel = std::make_unique<PianoRollView>(s.audio_engine, s.command_bus);
    PianoRollView* const piano_roll_ptr = pr_panel.get();
    s.piano_roll = pr_panel.get();
    auto dev_panel = std::make_unique<DevicePanel>(s.audio_engine, s.command_bus);
    dev_panel->set_plugin_window_manager(&s.plugin_windows);
    dev_panel->set_plugin_editors(&s.plugin_editors);
    {
        // The editor frame's preferences live in the settings (settings_set reaches them too).
        panels::EditorFrameHost frame_host;
        frame_host.is_favorite = [&s](const std::string& key) {
            return std::ranges::find(s.settings.favorite_presets, key) != s.settings.favorite_presets.end();
        };
        frame_host.set_favorite = [&s](const std::string& key, bool on) {
            auto& list = s.settings.favorite_presets;
            const auto it = std::ranges::find(list, key);
            if (on && it == list.end()) {
                list.push_back(key);
            } else if (!on && it != list.end()) {
                list.erase(it);
            }
            s.settings_dirty = true;
        };
        frame_host.randomize_amount = [&s]() { return s.settings.randomize_amount; };
        frame_host.set_randomize_amount = [&s](float amount) {
            s.settings.randomize_amount = std::clamp(amount, 0.05F, 1.0F);
            s.settings_dirty = true;
        };
        dev_panel->set_editor_frame_host(frame_host);
        s.plugin_editors.set_editor_frame_host(frame_host);
    }
    s.device_panel = dev_panel.get();

    auto transport = std::make_unique<TransportBar>(s.audio_engine, s.command_bus);
    s.transport_bar = transport.get();
    const auto recordings_dir = [&s]() {
        return audio::recordings_directory(s.workflow->path(), s.config_dir);
    };
    s.transport_bar->set_recording_context(&s.recording_session, recordings_dir);
    s.midi_learn = std::make_unique<audio::MidiLearn>(s.audio_engine, s.command_bus);
    s.mcp_server.set_midi_learn(s.midi_learn.get());
    s.automation_recorder = std::make_unique<audio::AutomationRecorder>(s.audio_engine, s.command_bus);
    s.command_bus.set_edit_observer([&s](const core::CommandBus::ParamEdit& e) { s.automation_recorder->on_edit(e); });
    s.transport_bar->set_automation_recorder(s.automation_recorder.get());
    s.mcp_server.set_automation_recorder(s.automation_recorder.get());
    s.mcp_server.set_recording_context(&s.recording_session, recordings_dir);
    s.panels.add(std::move(transport));
    auto browser = std::make_unique<BrowserPanel>(s.audio_engine, s.command_bus);
    s.browser_panel = browser.get();
    s.panels.add(std::move(browser));
    s.apply_library_settings();
    auto timeline_panel =
        std::make_unique<TimelineView>(s.audio_engine, s.command_bus, *piano_roll_ptr);
    s.timeline = timeline_panel.get();
    s.timeline->set_render_directory(recordings_dir);
    piano_roll_ptr->set_seek_listener([timeline = s.timeline](double beat) { timeline->reveal_beat(beat); });
    s.timeline->set_notifier([&s](const std::string& message) { s.status_banner = message; });
    s.timeline->set_empty_song_actions({[&s]() { s.workflow->request_open_dialog(); },
                                        [&s]() { s.workflow->request_demo(core::welcome_demo()); }});
    // The Inspector shows the clip selected on the Timeline.
    s.device_panel->set_clip_selection([timeline = s.timeline]() {
        return std::pair<std::uint32_t, std::uint32_t>{timeline->selected_track_id(), timeline->selected_clip_id()};
    });
    s.timeline->set_tune_renderer(&s.tune_renderer);
    s.timeline->set_save_sample_handler(
        [&s](std::uint32_t track_id, std::uint32_t clip_id) { s.save_clip_sample(track_id, clip_id); });
    s.timeline->set_stretch_service(&s.tempo_stretch);
    s.mcp_server.set_sample_dir_provider(
        [&s]() { return core::effective_sample_dir(s.settings.sample_save_dir); },
        [&s]() {
            if (s.browser_panel != nullptr) {
                s.browser_panel->rescan_samples();
            }
        });
    s.browser_panel->set_open_libraries_handler([&s]() {
        if (s.settings_window != nullptr) {
            s.settings_window->open_section("library");
        }
    });
    // "My Presets" and "Instruments" run the MCP tools in-process: one code path for people and clients.
    s.browser_panel->set_tool_runner([&s](const std::string& tool, const nlohmann::json& args) {
        const nlohmann::json request{{"jsonrpc", "2.0"}, {"id", 0}, {"method", "tools/call"},
                                     {"params", {{"name", tool}, {"arguments", args}}}};
        const nlohmann::json reply =
            nlohmann::json::parse(s.mcp_server.handle_jsonrpc_message(request.dump()), nullptr, false);
        if (reply.is_object() && reply.contains("result")) {
            return reply["result"].value("structuredContent", nlohmann::json::object());
        }
        const std::string why = reply.is_object() && reply.contains("error")
                                    ? reply["error"].value("message", std::string("failed"))
                                    : std::string("no reply");
        return nlohmann::json{{"ok", false}, {"error", why}};
    });
    auto pitch_panel = std::make_unique<PitchEditorView>(s.audio_engine, s.command_bus, s.tune_service,
                                                         &s.tune_renderer);
    pitch_panel->set_preview_mode(s.settings.pitch_preview == "off"    ? PitchEditorView::PreviewMode::Off
                                  : s.settings.pitch_preview == "tone" ? PitchEditorView::PreviewMode::Tone
                                                                       : PitchEditorView::PreviewMode::Voice);
    pitch_panel->set_preview_changed_handler([&s](PitchEditorView::PreviewMode mode) {
        s.settings.pitch_preview = mode == PitchEditorView::PreviewMode::Off    ? "off"
                                   : mode == PitchEditorView::PreviewMode::Tone ? "tone"
                                                                                : "voice";
        s.settings_dirty = true;
    });
    const auto open_pitch_editor = [&s, editor = pitch_panel.get()](
                                       std::uint32_t track, std::uint32_t clip,
                                       const std::vector<std::uint32_t>& notes = {}) {
        editor->open_clip(track, clip);
        editor->select_notes(notes);
        s.panels.show(editor->id(), "timeline");
    };
    s.timeline->set_pitch_editor_opener(
        [open_pitch_editor](std::uint32_t track, std::uint32_t clip) { open_pitch_editor(track, clip, {}); });
    s.mcp_server.set_tune_editor_opener(open_pitch_editor);
    s.audio_edit.set_output_directory(recordings_dir);
    s.audio_edit.set_sample_directory(
        [&s]() { return core::effective_sample_dir(s.settings.sample_save_dir); },
        [&s]() {
            if (s.browser_panel != nullptr) {
                s.browser_panel->rescan_samples();
            }
        });
    s.audio_edit.set_wake_callback([]() { wake_ui(); });
    auto audio_panel = std::make_unique<AudioEditorView>(s.audio_engine, s.command_bus, s.audio_edit,
                                                         &s.tune_renderer);
    s.audio_editor = audio_panel.get();
    const auto open_audio_editor = [&s](std::uint32_t track, std::uint32_t clip,
                                        std::optional<core::FrameRange> selection, bool zoom) {
        s.audio_editor->open_clip(track, clip, selection);
        if (zoom) {
            s.audio_editor->zoom_to_selection_soon();
        }
        s.panels.show(s.audio_editor->id(), "timeline");
    };
    s.timeline->set_audio_editor_opener([open_audio_editor](std::uint32_t track, std::uint32_t clip) {
        open_audio_editor(track, clip, std::nullopt, false);
    });
    s.mcp_server.set_audio_edit_service(&s.audio_edit);
    s.mcp_server.set_audio_editor_opener(open_audio_editor);
    const auto open_zone_editor = [&s](std::uint32_t track, std::uint32_t zone,
                                       std::optional<core::FrameRange> selection, bool zoom) {
        s.audio_editor->open_zone(track, zone, selection);
        if (zoom) {
            s.audio_editor->zoom_to_selection_soon();
        }
        s.panels.show(s.audio_editor->id(), "timeline");
    };
    s.mcp_server.set_audio_zone_editor_opener(open_zone_editor);
    const auto sampler_dir = [recordings_dir]() { return recordings_dir() / "Sampler"; };
    auto sampler_panel = std::make_unique<SamplerView>(s.audio_engine, s.command_bus, s.sampler_recorder);
    s.sampler_view = sampler_panel.get();
    s.sampler_view->set_directory(sampler_dir);
    s.sampler_view->set_audio_editor_opener([open_zone_editor](std::uint32_t track, std::uint32_t zone) {
        open_zone_editor(track, zone, std::nullopt, false);
    });
    const auto open_sampler = [&s](std::uint32_t track) {
        s.sampler_view->open_track(track);
        s.panels.show(s.sampler_view->id(), "timeline");
    };
    s.mcp_server.set_sampler_recorder(&s.sampler_recorder);
    s.mcp_server.set_sampler_editor_opener([&s, open_sampler](std::uint32_t track, const std::string& view) {
        open_sampler(track);
        s.sampler_view->show(view);
    });
    s.device_panel->set_sampler_opener(open_sampler);
    s.player_service.set_wake_callback([]() { wake_ui(); });
    s.sound_setup.set_wake_callback([]() { wake_ui(); });
    auto player_panel = std::make_unique<PlayerView>(s.audio_engine, s.command_bus, s.player_service);
    s.player_view = player_panel.get();
    s.player_view->set_wake_callback([]() { wake_ui(); });
    s.player_view->set_sound_setup(&s.sound_setup);
    const auto sound_folders = [&s]() {
        std::vector<std::filesystem::path> folders = core::default_sound_folders();
        for (const std::string& d : s.settings.sound_dirs) {
            folders.emplace_back(d);
        }
        return folders;
    };
    s.player_view->set_folders(sound_folders, [&s](const std::filesystem::path& folder) {
        if (std::ranges::find(s.settings.sound_dirs, folder.string()) == s.settings.sound_dirs.end()) {
            s.settings.sound_dirs.push_back(folder.string());
            s.settings_dirty = true;
        }
    });
    const auto open_player = [&s](std::uint32_t track) {
        s.player_view->open_track(track);
        s.panels.show(s.player_view->id(), "timeline");
    };
    s.device_panel->set_player_opener(open_player);
    s.mcp_server.set_player_service(&s.player_service);
    s.mcp_server.set_sound_setup(&s.sound_setup);
    s.mcp_server.set_sound_folders(sound_folders);
    s.mcp_server.set_player_editor_opener([&s, open_player](std::uint32_t track, const std::string& view) {
        open_player(track);
        s.player_view->show(view);
    });
    s.timeline->set_send_to_sampler_handler(
        [&s, sampler_dir, open_sampler](std::uint32_t track, std::uint32_t clip, std::uint32_t target) {
            const audio::sampler::Result result =
                audio::sampler::send_clip(s.command_bus, track, clip, target, sampler_dir());
            if (!result.ok) {
                s.status_banner = "Send to Sampler: " + result.error;
                return;
            }
            open_sampler(result.track_id);
        });
    s.mcp_server.set_plugin_editor_opener([&s](std::uint32_t track, int slot, bool open) {
        if (!open) {
            s.plugin_editors.close(track, slot);
            return true;
        }
        s.plugin_editors.open(track, slot);
        return s.plugin_editors.is_open(track, slot);
    });
    s.mcp_server.set_native_editor_opener([&s](std::uint32_t track, int slot, bool open) {
        const audio::ChannelStrip* strip =
            track == 0 ? s.audio_engine.graph().master_strip() : s.audio_engine.graph().find_strip(track);
        audio::AudioDevice* dev = strip != nullptr ? strip->device_at_slot(slot) : nullptr;
        if (dev == nullptr) {
            return false;
        }
        if (!open) {
            s.plugin_windows.close_window_for_device(dev);
            return true;
        }
        return s.plugin_windows.open_window_for_device(dev);
    });
    s.panels.add(std::move(timeline_panel));
    s.panels.add(std::move(pr_panel));
    s.panels.add(std::move(pitch_panel));
    s.panels.add(std::move(audio_panel));
    s.panels.add(std::move(sampler_panel));
    s.panels.add(std::move(player_panel));
    auto mixer_panel = std::make_unique<MixerView>(s.audio_engine, s.command_bus, *s.device_panel);
    mixer_panel->set_input_source_handler([&s](std::uint32_t track_id, const std::vector<std::string>& ports) {
        return s.assign_track_input(track_id, ports);
    });
    mixer_panel->set_midi_learn(s.midi_learn.get());
    s.device_panel->set_midi_learn(s.midi_learn.get());
    s.panels.add(std::move(mixer_panel));
    s.panels.add(std::make_unique<LoudnessPanel>(s.audio_engine));
    s.panels.add(std::make_unique<VideoView>(s.audio_engine, s.command_bus));
    auto lyrics_panel = std::make_unique<LyricsView>(s.audio_engine, s.command_bus);
    s.timeline->set_lyrics_opener([&s, lyrics = lyrics_panel.get()](bool edit) {
        if (edit) {
            lyrics->show_editor();
        }
        s.panels.show(lyrics->id());
    });
    s.panels.add(std::move(lyrics_panel));
    s.panels.add(std::move(dev_panel));

    for (const auto& ext_panel : s.extension_manager.custom_panels()) {
        s.panels.add(std::make_unique<HostedExtensionPanel>(
            s.extension_manager, ext_panel.id, ext_panel.title));
    }

    s.layouts = std::make_unique<Layouts>(s.config_dir / "layouts", s.settings, s.panels);
    s.bind_commands(); // Help → Search commands, the menus and the global shortcuts (command_catalog.cpp)
    s.mcp_server.set_command_source([&s]() { return s.commands.infos(); }); // help_search_commands
    s.layouts->set_reset_handler([&s]() { s.reset_layout_requested = true; });
    s.layouts->set_notifier([&s](const std::string& message) { s.status_banner = message; });
    s.layouts->set_window_size_provider([&s]() {
        int w = 0;
        int h = 0;
        if (s.window != nullptr) {
            (void)SDL_GetWindowSize(s.window, &w, &h);
        }
        return std::pair{w, h};
    });

    if (!s.init_sdl() || !s.init_window()) {
        s.shutdown();
        return 1;
    }
    s.workflow->set_window(s.window);
    if (s.options.project_path.empty() && s.options.import_flp_path.empty() &&
        s.options.max_frames == 0) {
        s.workflow->check_recovery();
    }
    s.init_imgui();
    s.install_mcp_layout_host();
    s.apply_interface_settings();
    s.create_settings_window();
    start_activity_preview_from_env(s.activity); // BACCAN_ACTIVITY_PREVIEW (screenshots only)
    s.device_panel->set_scan_handler([&s]() {
        s.settings_window->start_plugin_scan();
        s.settings_window->open_section("plugins");
    });
    if (s.options.open_settings) {
        s.settings_window->open_section(s.options.open_settings_section);
    }
    std::printf("%s %s - video driver: %s, renderer: %s, JACK: %s (%u Hz / %u frames)\n",
                kAppName, kVersionString, SDL_GetCurrentVideoDriver(),
                s.renderer->description().c_str(),
                s.audio_engine.telemetry().jack_connected.load() ? "connected" : "fallback",
                s.audio_engine.telemetry().sample_rate.load(),
                s.audio_engine.telemetry().buffer_size.load());

    // In smoke-test mode, start transport playback of the First Playable demo song!
    if (s.options.max_frames > 0) {
        s.audio_engine.submit_command(audio::EngineCommand::make_play(true));
    }

    const auto start = std::chrono::steady_clock::now();
    int frames = 0;
    core::FrameProfiler frame_profiler; // slow-frame logger (stderr and baccan://activity)
    s.last_activity = std::chrono::steady_clock::now();
    while (!s.quit_requested) {
        // M15: sleep until the next throttled frame, waking up immediately on any event
        // (input, window, MCP request via SDL_EVENT_USER).
        if (const int wait_ms = s.throttle_wait_ms(); wait_ms > 0) {
            if (SDL_WaitEventTimeout(nullptr, wait_ms)) {
                s.last_activity = std::chrono::steady_clock::now();
            }
        }
        s.last_frame_start = std::chrono::steady_clock::now();
        frame_profiler.begin_frame();
        if (s.plugin_windows.open_window_count() > 0) {
            BACCAN_TIMED("close retired plugin windows");
            // Editors of devices that a project change (New/Open/Recover, track removal, plugin
            // swap) has retired must not outlive them.
            s.plugin_windows.close_orphans([&s](const audio::AudioDevice* dev) {
                const auto owns = [dev](const audio::ChannelStrip* strip) {
                    if (strip == nullptr) {
                        return false;
                    }
                    if (strip->instrument() == dev) {
                        return true;
                    }
                    for (std::size_t i = 0; i < audio::ChannelStrip::kMaxInserts; ++i) {
                        if (strip->insert(i) == dev) {
                            return true;
                        }
                    }
                    return false;
                };
                if (owns(s.audio_engine.graph().master_strip())) {
                    return true;
                }
                return std::ranges::any_of(s.audio_engine.graph().strips(),
                                           [&](const auto& strip) { return owns(strip.get()); });
            });
        }
        s.plugin_windows.poll_x11_events();
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            BACCAN_TIMED("events");
            if (event.type != SDL_EVENT_USER) {
                s.last_activity = s.last_frame_start;
            }
            if (s.plugin_windows.handle_sdl_event(event)) {
                continue;
            }
            ImGui_ImplSDL3_ProcessEvent(&event);
            if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST) {
                s.note_window_event(event);
            }
            if (event.type == SDL_EVENT_QUIT ||
                (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                 event.window.windowID == SDL_GetWindowID(s.window))) {
                if (s.options.max_frames > 0) {
                    s.quit_requested = true; // headless/scripted runs never prompt
                } else {
                    s.workflow->request_quit(); // may open the unsaved-changes prompt
                }
            }
            if (event.type == SDL_EVENT_KEY_DOWN) {
                s.handle_key_event(event.key, true);
            } else if (event.type == SDL_EVENT_KEY_UP) {
                s.handle_key_event(event.key, false);
            }
        }
        if (s.window_change_pending &&
            std::chrono::steady_clock::now() - s.window_changed_at > std::chrono::milliseconds(400)) {
            s.capture_window_state(); // saved with the settings (debounced)
        }
        const bool mcp_handled = s.mcp_server.pump_main_thread_requests() > 0; // each request is timed inside
        {
            BACCAN_TIMED("apply audio edit");
            s.audio_edit.poll(); // apply a finished Audio Editor job
        }
        if (s.sampler_view != nullptr) {
            BACCAN_TIMED("sampler update");
            s.sampler_view->update(); // file dialog answers, the recording's time limit
        }
        {
            BACCAN_TIMED("install loaded instrument");
            s.player_service.poll(); // apply a loaded instrument
        }
        if (s.player_view != nullptr) {
            BACCAN_TIMED("player update");
            s.player_view->update();
        }
        if (s.sampler_view != nullptr && s.player_view != nullptr) {
            follow_instrument_swaps(s.panels, *s.sampler_view, *s.player_view);
        }
        if (const std::uint64_t dropped = s.command_bus.undo_steps_dropped_for_memory();
            dropped != s.undo_steps_dropped) { // AUDIT_2 M2: say when the history was shortened
            s.undo_steps_dropped = dropped;
            s.status_banner = "Undo history shortened: its oldest steps held more than " +
                              std::to_string(core::CommandBus::kMaxUndoAudioBytes >> 30U) +
                              " GiB of replaced audio";
        }
        if (s.audio_editor != nullptr) {
            BACCAN_TIMED("audio editor playback");
            const auto state = s.settings.panels.find(s.audio_editor->id());
            if (state != s.settings.panels.end() && !state->second.visible) {
                s.audio_editor->stop(); // a closed editor plays nothing
            }
            s.audio_editor->update_playback();
        }
        {
            BACCAN_TIMED("project workflow");
            s.workflow->poll(s.audio_engine.transport().is_playing() ||
                             s.audio_engine.is_capturing_audio() || s.audio_engine.is_capturing_midi());
        }
        if (const std::string title = s.workflow->window_title(kAppName);
            title != s.last_window_title) {
            s.last_window_title = title;
            set_window_title(s.window, title);
        }
        if (s.workflow->quit_confirmed()) {
            s.quit_requested = true;
        }
        {
            BACCAN_TIMED("analyzer devices");
            s.plugin_editors.pump_devices(); // M26: meters see every sample, minimised or not
        }
        s.pump_engine();
        if ((SDL_GetWindowFlags(s.window) & SDL_WINDOW_MINIMIZED) != 0) {
            (void)after_frame_queue().run(); // nothing to show: no reason to wait
            background_tasks().reap();
            (void)frame_profiler.end_frame();
            SDL_Delay(10);
            continue;
        }
        if (!s.needs_redraw(mcp_handled || (s.layouts != nullptr && s.layouts->pending()))) {
            // Stopped, silent and untouched: the screen would not change, so the frame is
            // skipped (the loop still runs for plugin windows, MCP and background work).
            s.maybe_save_settings(false);
            (void)after_frame_queue().run();
            background_tasks().reap();
            (void)frame_profiler.end_frame();
            continue;
        }

        if (s.layouts != nullptr && s.layouts->pending()) {
            BACCAN_TIMED("load layout");
            s.layouts->apply_pending(); // between frames: the dock tree is replaced before the next one
        }
        {
            BACCAN_TIMED("new frame");
            s.renderer->new_frame();
            ImGui_ImplSDL3_NewFrame();
            sanitize_monitors(s.window);
            s.drive_layouts_preview();
            ImGui::NewFrame();
        }
        s.draw_frame();
        if (s.options.max_frames > 0 && frames + 1 >= s.options.max_frames &&
            std::getenv("BACCAN_CHECK_OVERFLOW") != nullptr) {
            report_overflow(); // layout check for scripted runs (docs/UI_DESIGN.md)
            (void)s.panels.report_toolbar_overflow();
        }
        {
            BACCAN_TIMED("render");
            s.render();
        }

        ++frames;
        const bool last_frame = s.options.max_frames > 0 && frames >= s.options.max_frames;
        if (last_frame && !s.options.screenshot_path.empty()) {
            if (!s.save_screenshot(s.options.screenshot_path)) {
                std::fprintf(stderr, "baccan: screenshot failed: %s\n", SDL_GetError());
            }
        }
        {
            BACCAN_TIMED("present");
            s.renderer->present();
        }
        {
            BACCAN_TIMED("save settings");
            s.maybe_save_settings(false);
        }
        {
            // Work that must hold this thread runs now that the window shows it is coming.
            BACCAN_TIMED("work after the frame");
            (void)after_frame_queue().run();
            background_tasks().reap();
        }
        (void)frame_profiler.end_frame();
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
    finish_background_work(*s.workflow); // and a clean exit: no crash-recovery autosave next time
    s.shutdown();
    return 0;
}

} // namespace baccan::ui

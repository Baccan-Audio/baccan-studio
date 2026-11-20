#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace baccan::ui {

struct AppOptions {
    /// Render this many frames and exit (0 = run until the user quits). Used for smoke tests.
    int max_frames = 0;
    /// If set, save a BMP screenshot of the main window after the last frame (with max_frames).
    std::filesystem::path screenshot_path;
    /// Override the per-user configuration directory.
    std::filesystem::path config_dir;
    /// Optional `.baccan.json` project file to load at startup.
    std::filesystem::path project_path;
    /// `project_path` came from a positional argument (file manager / .desktop `%f`): a file that
    /// cannot be loaded then starts the application with an error banner instead of exiting.
    bool project_path_from_launcher = false;
    /// Optional `.baccan.json` path to save the project to on startup/exit.
    std::filesystem::path save_project_path;
    /// Optional `.wav` path for offline song bounce/export (SPEC PS-6, D-008).
    std::filesystem::path export_wav_path;
    /// Optional FL Studio `.flp` project to import at startup (replaces the demo song).
    std::filesystem::path import_flp_path;
    /// Extra sample folders for the FLP import (in addition to the saved settings).
    std::vector<std::filesystem::path> flp_sample_dirs;
    /// Renderer override: "auto", "vulkan" or "opengl" (empty = settings / $BACCAN_RENDERER).
    std::string renderer;
    /// Optional Unix socket path for the embedded MCP JSON-RPC 2.0 server.
    std::filesystem::path mcp_socket_path;
    /// Optional additional directory from which to load `.so` extensions.
    std::filesystem::path extensions_dir;
    /// Run the embedded MCP server over stdin/stdout (headless AI agent mode).
    bool mcp_stdio = false;
    /// Open the Settings window at startup.
    bool open_settings = false;
    std::string open_settings_section; ///< --settings=SECTION
    /// Discard the saved layout and rebuild the default one.
    bool reset_layout = false;
};

/// SDL3 + OpenGL + Dear ImGui application shell (SPEC ST-5..ST-7, UI-1, UI-2, WN-1).
class AppShell {
public:
    explicit AppShell(AppOptions options);
    AppShell(const AppShell&) = delete;
    AppShell& operator=(const AppShell&) = delete;
    AppShell(AppShell&&) = delete;
    AppShell& operator=(AppShell&&) = delete;
    ~AppShell();

    /// Runs the main loop. Returns a process exit code.
    int run();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace baccan::ui

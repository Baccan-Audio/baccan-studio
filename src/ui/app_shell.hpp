#pragma once

#include <filesystem>
#include <memory>
#include <string>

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
    /// Optional `.baccan.json` path to save the project to on startup/exit.
    std::filesystem::path save_project_path;
    /// Optional `.wav` path for offline song bounce/export (SPEC PS-6, D-008).
    std::filesystem::path export_wav_path;
    /// Optional Unix socket path for the embedded MCP JSON-RPC 2.0 server.
    std::filesystem::path mcp_socket_path;
    /// Optional additional directory from which to load `.so` extensions.
    std::filesystem::path extensions_dir;
    /// Run the embedded MCP server over stdin/stdout (headless AI agent mode).
    bool mcp_stdio = false;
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

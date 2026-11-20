#include "baccan/version.hpp"
#include "ui/app_shell.hpp"

#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {

void print_help() {
    std::printf("Usage: baccan-studio [options]\n"
                "\n"
                "Options:\n"
                "  --project=FILE       load a .baccan project on startup\n"
                "  --save-project=FILE  save the active project to FILE (.baccan)\n"
                "  --export-wav=FILE    offline-render the project to an audio file (.wav .flac .ogg .opus .mp3 .m4a)\n"
                "  --renderer=NAME      auto | vulkan | opengl (overrides settings)\n"
                "  --import-flp=FILE    import an FL Studio project (.flp) on startup\n"
                "  --flp-samples=DIR    extra sample folder for --import-flp (repeatable)\n"
                "  --mcp-stdio          run the embedded MCP JSON-RPC 2.0 server over stdio\n"
                "  --mcp-socket=PATH    listen for MCP JSON-RPC 2.0 connections on Unix socket PATH\n"
                "  --extensions-dir=DIR load .so extensions from DIR\n"
                "  --frames=N           render N frames and exit (smoke test)\n"
                "  --screenshot=FILE    with --frames, save a BMP of the main window\n"
                "  --config-dir=DIR     use DIR instead of ~/.config/baccan-studio\n"
                "  --reset-layout       discard the saved layout\n"
                "  [FILE]               open a project (.baccan) at startup\n"
                "  --settings[=SECTION] open Settings (audio|midi|plugins|mcp|interface|library)\n"
                "  --version            print the version and exit\n"
                "  --help               show this help\n"
                "\n"
                "Environment:\n"
                "  BACCAN_VIDEO_DRIVER  x11 | auto | wayland (overrides the setting)\n"
                "  BACCAN_RENDERER      auto | vulkan | opengl (overrides the setting)\n");
}

bool starts_with(std::string_view s, std::string_view prefix) {
    return s.starts_with(prefix);
}

} // namespace

int main(int argc, char** argv) {
    baccan::ui::AppOptions options;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            print_help();
            return 0;
        }
        if (arg == "--version" || arg == "-v") {
            std::printf("%s %s\n", baccan::kAppName, baccan::kVersionString);
            return 0;
        }
        if (arg == "--settings" || starts_with(arg, "--settings=")) {
            options.open_settings = true;
            if (arg.size() > 11) {
                options.open_settings_section = arg.substr(11);
            }
        } else if (arg == "--reset-layout") {
            options.reset_layout = true;
        } else if (arg == "--mcp-stdio") {
            options.mcp_stdio = true;
        } else if (starts_with(arg, "--mcp-socket=")) {
            options.mcp_socket_path = arg.substr(13);
        } else if (starts_with(arg, "--extensions-dir=")) {
            options.extensions_dir = arg.substr(17);
        } else if (starts_with(arg, "--frames=")) {
            options.max_frames = std::atoi(argv[i] + 9);
        } else if (starts_with(arg, "--screenshot=")) {
            options.screenshot_path = arg.substr(13);
        } else if (starts_with(arg, "--config-dir=")) {
            options.config_dir = arg.substr(13);
        } else if (starts_with(arg, "--project=")) {
            options.project_path = arg.substr(10);
        } else if (starts_with(arg, "--save-project=")) {
            options.save_project_path = arg.substr(15);
        } else if (starts_with(arg, "--renderer=")) {
            options.renderer = arg.substr(11);
        } else if (starts_with(arg, "--import-flp=")) {
            options.import_flp_path = arg.substr(13);
        } else if (starts_with(arg, "--flp-samples=")) {
            options.flp_sample_dirs.emplace_back(arg.substr(14));
        } else if (starts_with(arg, "--export-wav=")) {
            options.export_wav_path = arg.substr(13);
        } else if (!arg.empty() && arg.front() != '-' && options.project_path.empty()) {
            // `baccan-studio song.baccan` (also what the .desktop file's %f passes).
            options.project_path = std::string(arg);
            options.project_path_from_launcher = true;
        } else {
            std::fprintf(stderr, "baccan: unknown option '%s'\n", argv[i]);
            print_help();
            return 2;
        }
    }

    baccan::ui::AppShell app(std::move(options));
    return app.run();
}

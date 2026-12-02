#pragma once

#include "audio/port_labels.hpp"
#include "ui/input_picker.hpp"

#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/app_settings.hpp"
#include "plugins/wine_plugins.hpp"

#include <SDL3/SDL.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace baccan::ui {

/// Callbacks into the application shell (the window never applies side effects directly).
struct SettingsHost {
    core::AppSettings& settings;
    audio::AudioEngine& engine;
    ai::McpServer& mcp;
    SDL_Window* window = nullptr;
    std::filesystem::path config_dir{};
    std::function<void()> mark_dirty{};          ///< Persist settings.json
    std::function<void()> restart_audio{};       ///< Apply settings.audio/midi + restart engine
    std::function<void()> apply_midi{};          ///< Re-apply MIDI connections (no restart)
    std::function<void()> apply_mcp{};           ///< Start/stop socket + HTTP per settings.mcp
    std::function<void()> apply_interface{};     ///< VSync + UI scale
    std::function<void()> reset_layout{};
    std::function<void()> save_layout{};         ///< View → Layouts → Save current layout as...
    std::function<void()> manage_layouts{};      ///< View → Layouts → Manage layouts...
    std::function<void()> library_changed{};     ///< Browser folders changed → rescan
    std::function<std::filesystem::path()> effective_socket_path{};
    std::function<std::string()> renderer_description{}; ///< Active renderer, e.g. "Vulkan 1.4 · …"
};

/// Settings window (Edit → Settings…, Ctrl+,): Audio, MIDI, Plugins (+ Wine/yabridge),
/// MCP, Interface, Library. See docs/SETTINGS.md.
class SettingsWindow {
public:
    explicit SettingsWindow(SettingsHost host);
    SettingsWindow(const SettingsWindow&) = delete;
    SettingsWindow& operator=(const SettingsWindow&) = delete;
    SettingsWindow(SettingsWindow&&) = delete;
    SettingsWindow& operator=(SettingsWindow&&) = delete;
    ~SettingsWindow();

    void open() noexcept { open_ = true; }
    /// Opens a section by name: audio, midi, plugins, mcp, interface, library.
    void open_section(std::string_view name);
    [[nodiscard]] bool is_open() const noexcept { return open_; }
    void draw();

    /// Starts a background plugin rescan (Settings button, after yabridge sync, MCP).
    void start_plugin_scan();
    [[nodiscard]] bool is_scanning() const noexcept { return scan_running_.load(); }
    /// What the last scan that ended found; empty before the first one.
    [[nodiscard]] std::string scan_summary() {
        const std::scoped_lock lock(scan_mutex_);
        return scan_summary_;
    }

private:
    enum class Section : int { Audio, Midi, Plugins, Mcp, Interface, Library, Count };
    enum class FolderTarget : int {
        None, PluginPath, WinePrefix, BrowserDir, FlpSampleDir, SampleSave
    };

    void draw_audio();
    void draw_midi();
    void draw_plugins();
    /// One folder setting: label, effective path with free space, Choose... / Use default.
    void draw_folder_row(const char* label, const std::string& value,
                         const std::filesystem::path& effective, const char* default_text,
                         FolderTarget target);
    void set_folder(FolderTarget target, const std::string& path);
    void draw_wine();
    /// Shell command that runs packaging/yabridge/install_yabridge.sh (D-011).
    static std::string yabridge_installer_command();
    void draw_mcp();
    void draw_interface();
    void draw_library();

    bool draw_path_list(const char* id, std::vector<std::string>& paths, FolderTarget target,
                        const char* add_label);
    void request_folder(FolderTarget target);
    void poll_folder_result();
    static void SDLCALL on_folder_chosen(void* userdata, const char* const* files, int filter);

    void refresh_ports();
    /// Looks for Wine prefixes and their plugins on a background thread (it walks folders that can
    /// be large); the result replaces what is shown once it is ready.
    void refresh_wine();
    void join_finished_jobs();

    SettingsHost host_;
    bool open_ = false;
    Section section_ = Section::Audio;

    // Pending (unapplied) audio settings edited in the UI.
    core::AudioSettings audio_edit_;
    bool audio_edit_init_ = false;

    std::vector<audio::AudioEngine::PortInfo> playback_ports_;
    std::vector<audio::AudioEngine::PortInfo> capture_ports_;
    std::vector<audio::AudioEngine::PortInfo> midi_ports_;
    std::vector<audio::AlsaChoice> alsa_play_;
    std::vector<audio::AlsaChoice> alsa_cap_;
    bool ports_loaded_ = false;
    PortPickerState capture_pick_;  ///< M26 grouped pickers
    PortPickerState playback_pick_;
    bool alsa_show_advanced_ = false;

    // Folder dialog (SDL callbacks may run on another thread)
    std::mutex folder_mutex_;
    FolderTarget folder_target_ = FolderTarget::None;
    std::string folder_result_;

    // Background plugin scan
    std::thread scan_thread_;
    std::atomic<bool> scan_running_{false};
    std::atomic<bool> scan_cancel_{false};
    std::atomic<std::size_t> scan_done_{0};
    std::atomic<std::size_t> scan_total_{0};
    std::mutex scan_mutex_;
    std::string scan_current_;
    std::string scan_summary_;

    // Wine / yabridge
    bool wine_loaded_ = false;
    struct WineFindings {
        plugins::wine::YabridgeInfo yabridge;
        std::vector<std::filesystem::path> prefixes;
        std::vector<plugins::wine::WinePluginDir> dirs;
    };
    std::thread wine_thread_;
    std::atomic<bool> wine_running_{false};
    std::atomic<bool> wine_ready_{false};
    bool wine_again_ = false;     ///< asked again while a search ran
    WineFindings wine_found_;     ///< guarded by wine_mutex_
    std::mutex wine_mutex_;
    std::vector<std::filesystem::path> wine_prefixes_;
    std::vector<plugins::wine::WinePluginDir> wine_dirs_;
    plugins::wine::YabridgeInfo yabridge_;
    std::thread yabridge_thread_;
    std::atomic<bool> yabridge_running_{false};
    std::atomic<bool> yabridge_finished_{false};
    std::mutex yabridge_mutex_;
    std::string yabridge_log_;

    // Vulkan GPUs (enumerated once, on demand)
    std::vector<std::pair<std::string, std::string>> gpus_; ///< (name, type)
    bool gpus_loaded_ = false;

    // MCP edit buffers
    std::string socket_edit_;
    int http_port_edit_ = 0;
    bool mcp_edit_init_ = false;
};

} // namespace baccan::ui

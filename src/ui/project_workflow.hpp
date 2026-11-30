#pragma once

#include "audio/audio_engine.hpp"
#include "audio/track_render.hpp"
#include "core/app_settings.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <SDL3/SDL.h>

#include <chrono>
#include <cstdint>
#include "core/demo_projects.hpp"

#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace baccan::ui {

/// M20 project workflow: New / Open / Save / Save As, recent projects, the unsaved-changes
/// prompt, the modified flag and window title, the Export WAV dialog and crash-recovery autosave.
/// Lives on the UI thread; native file dialogs (SDL3, xdg-desktop-portal / zenity) deliver their
/// result through a mutex-protected slot that `poll()` drains once per frame.
class ProjectWorkflow {
public:
    struct Deps {
        core::CommandBus&      bus;
        audio::AudioEngine&    engine;
        core::AppSettings&     settings;
        std::filesystem::path  config_dir;
        std::string&           status;         ///< status banner text
        bool&                  settings_dirty; ///< set when recents / last dirs change
        SDL_Window*            window = nullptr;
    };

    explicit ProjectWorkflow(Deps deps);

    /// The window is created after the workflow; dialogs are parented to it.
    void set_window(SDL_Window* window) noexcept { d_.window = window; }

    // ---- State -----------------------------------------------------------------------------
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    [[nodiscard]] bool is_modified() const noexcept;
    /// "Name* — Baccan Studio" (the asterisk marks unsaved changes).
    [[nodiscard]] std::string window_title(const char* app_name) const;
    /// True once the user confirmed quitting (saved, discarded or nothing to lose).
    [[nodiscard]] bool quit_confirmed() const noexcept { return quit_confirmed_; }

    // ---- Actions (menu / shortcuts) --------------------------------------------------------
    void request_new();
    void request_new_demo();
    /// File → Demo Songs: opens `song` (bundled file or the built-in loop) as an untitled project.
    void request_demo(const core::DemoSong& song);
    /// First start / minor update: replaces the startup project with the welcome demo song and
    /// records the version stamp. No-op (and no stamp) if the demo file cannot be found.
    bool open_welcome_demo_if_due();
    void request_open_dialog();
    void request_open(const std::filesystem::path& file);
    void request_quit();
    void save();
    void save_as();
    /// MCP `project_save`: saves to `requested` (made absolute, `.baccan` appended) or, when it is
    /// empty, to the current file. No dialog; fails for an untitled or legacy project without a
    /// path. On success `saved` is the file written and it becomes the current project.
    bool save_for_mcp(const std::filesystem::path& requested, std::filesystem::path& saved,
                      std::string& error);
    /// MCP `project_open`: opens `file` at once (the server has checked for unsaved changes).
    bool open_for_mcp(const std::filesystem::path& file, std::string& error);
    /// MCP `project_new`: a blank project, or the demo song with id `demo`.
    bool new_for_mcp(const std::string& demo, std::string& error);
    /// Opens an autosave as recovered work: unsaved, under the name it had. The file stays.
    bool recover_autosave(const core::AutosaveInfo& info, std::string& error);
    /// Reads the list of left-over autosaves again (a client recovered or discarded one).
    void refresh_recovery();
    void request_export();
    void request_export_stems();
    void request_import_midi();
    void request_export_midi();

    /// Called at startup after `--project` was loaded: tracks `file` as the current project.
    void adopt_loaded_project(const std::filesystem::path& file);
    /// Looks for autosaves left by crashed instances and opens the recovery prompt.
    void check_recovery();

    // ---- Per-frame -------------------------------------------------------------------------
    /// Drains dialog results and runs the autosave timer. `busy` = playing/recording (skip).
    void poll(bool busy);
    /// Draws the whole File menu (`on_import_flp` is invoked by "Import FL Studio Project…").
    void draw_file_menu(const std::function<void()>& on_import_flp);
    void draw_modals();
    /// Removes this instance's autosave (clean shutdown).
    void shutdown();

    /// Test hook: forces the autosave to run now.
    bool autosave_now();

private:
    enum class Kind { None, New, NewDemo, Open, Quit };
    struct Pending {
        Kind kind = Kind::None;
        std::filesystem::path file;
        std::string demo_id; ///< NewDemo: catalog id (empty = built-in First Playable)
    };

    void perform(const Pending& action);
    void ask_or_perform(Pending action);
    bool save_to(const std::filesystem::path& file, std::string* error_out = nullptr);
    bool load_from(const std::filesystem::path& file);
    bool load_demo(const core::DemoSong& song);
    void mark_saved();
    void note_recent(const std::filesystem::path& file);
    void show_save_dialog(bool for_export);
    void show_open_dialog();
    void do_export(const std::filesystem::path& file);
    [[nodiscard]] std::string dialog_start_dir(bool for_export) const;
    void draw_unsaved_modal();
    void draw_export_modal();
    void draw_stems_modal();
    void do_export_stems(const std::filesystem::path& directory);
    static void SDLCALL on_stems_chosen(void* userdata, const char* const* files, int filter);
    static void SDLCALL on_midi_import_chosen(void* userdata, const char* const* files, int filter);
    static void SDLCALL on_midi_export_chosen(void* userdata, const char* const* files, int filter);
    void do_import_midi(const std::filesystem::path& file);
    void do_export_midi(const std::filesystem::path& file);
    void draw_recovery_modal();

    static void SDLCALL on_open_chosen(void* userdata, const char* const* files, int filter);
    static void SDLCALL on_save_chosen(void* userdata, const char* const* files, int filter);
    static void SDLCALL on_export_chosen(void* userdata, const char* const* files, int filter);

    Deps d_;
    std::filesystem::path path_;
    std::uint64_t saved_revision_ = 0;
    std::uint64_t autosaved_revision_ = 0;
    std::chrono::steady_clock::time_point last_autosave_ = std::chrono::steady_clock::now();
    long pid_ = 0;
    bool quit_confirmed_ = false;

    Pending pending_;               ///< waiting behind the unsaved-changes prompt
    bool open_unsaved_popup_ = false;
    bool open_export_popup_ = false;
    bool open_stems_popup_ = false;
    audio::StemOptions stem_options_;
    std::optional<std::filesystem::path> dialog_stems_;
    std::optional<std::filesystem::path> dialog_midi_import_;
    std::optional<std::filesystem::path> dialog_midi_export_;
    SDL_DialogFileFilter midi_filter_{"MIDI files", "mid;midi"};
    bool open_recovery_popup_ = false;
    bool save_then_perform_ = false; ///< "Save" chosen in the prompt: continue after the save

    audio::AudioEngine::ExportOptions export_options_;
    SDL_DialogFileFilter export_filter_{};   ///< storage for the asynchronous save dialog
    std::string export_filter_name_;
    std::string export_filter_pattern_;
    std::vector<core::AutosaveInfo> recoverable_;

    std::mutex dialog_mutex_;
    std::optional<std::filesystem::path> dialog_open_;
    std::optional<std::filesystem::path> dialog_save_;
    std::optional<std::filesystem::path> dialog_export_;
    bool dialog_save_cancelled_ = false;
};

} // namespace baccan::ui

#pragma once

#include "core/command_catalog.hpp"

#include "audio/audio_engine.hpp"
#include "audio/track_render.hpp"
#include "audio/visualizer_export.hpp"
#include "core/app_settings.hpp"
#include "core/background_tasks.hpp"
#include "core/command_bus.hpp"
#include "core/job_registry.hpp"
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
///
/// With `Deps::background` set (the window), project files are written and read on one background
/// thread, in order (docs/ACTIVITY.md): a save captures the project on the UI thread and the worker
/// writes it; an opened project replaces the current one in a single step on the UI thread. The
/// results are applied by `poll()`. Without it (stdio, scripted runs) everything happens at once.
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
        /// Renders and exports off the UI thread; also turns on background project I/O (null: at once).
        core::BackgroundTasks* background = nullptr;
        /// UI-thread work run once the window has shown the activity indicator (null: at once).
        core::AfterFrameQueue* after_frame = nullptr;
    };
    using Done = std::function<void(bool ok, const std::string& error)>;
    using SaveDone = std::function<void(bool ok, const std::filesystem::path& saved, const std::string& error)>;

    explicit ProjectWorkflow(Deps deps);
    ~ProjectWorkflow();
    ProjectWorkflow(const ProjectWorkflow&) = delete;
    ProjectWorkflow& operator=(const ProjectWorkflow&) = delete;

    /// The window is created after the workflow; dialogs are parented to it.
    void set_window(SDL_Window* window) noexcept { d_.window = window; }

    // ---- State -----------------------------------------------------------------------------
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    [[nodiscard]] bool is_modified() const noexcept;
    /// "Name* — Baccan Studio" (the asterisk marks unsaved changes).
    [[nodiscard]] std::string window_title(const char* app_name) const;
    /// True once the user confirmed quitting (saved, discarded or nothing to lose).
    [[nodiscard]] bool quit_confirmed() const noexcept { return quit_confirmed_; }
    /// A project is being read: the window and MCP tool calls wait until it is in place.
    [[nodiscard]] bool is_opening() const noexcept { return opening_ > 0; }
    /// A save, autosave or opening is queued or running.
    [[nodiscard]] bool io_busy() const { return io_.pending() > 0 || captures_pending_ > 0; }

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

    // ---- The same in the background (the window): `done` runs on the UI thread ---------------
    void save_for_mcp_async(const std::filesystem::path& requested, SaveDone done);
    void open_for_mcp_async(const std::filesystem::path& file, Done done);
    void new_for_mcp_async(const std::string& demo, Done done);
    void recover_autosave_async(const core::AutosaveInfo& info, Done done);

    /// Reads the list of left-over autosaves again (a client recovered or discarded one).
    void refresh_recovery();
    void request_export();
    void request_export_stems();
    /// File > Export Video: the options popup, then the save dialog (0.2, Baccan Visualizer).
    void request_export_video();
    void request_import_midi();
    void request_export_midi();

    /// Called at startup after `--project` was loaded: tracks `file` as the current project.
    void adopt_loaded_project(const std::filesystem::path& file);
    /// Looks for autosaves left by crashed instances and opens the recovery prompt.
    void check_recovery();

    // ---- Per-frame -------------------------------------------------------------------------
    /// Drains dialog results, applies finished background I/O and runs the autosave timer.
    /// `busy` = playing/recording (skip the autosave).
    void poll(bool busy);
    /// Draws the whole File menu (`on_import_flp` is invoked by "Import FL Studio Project…").
    /// The File menu; its plain items come from the command catalogue (bound by the AppShell).
    void draw_file_menu(const core::CommandRegistry& commands);
    void draw_modals();
    /// Waits for the file being written, applies what finished and removes this instance's
    /// autosave (clean shutdown).
    void shutdown();

    /// Test hook: forces the autosave to run now (written before it returns).
    bool autosave_now();

private:
    enum class Kind { None, New, NewDemo, Open, Quit };
    struct Pending {
        Kind kind = Kind::None;
        std::filesystem::path file;
        std::string demo_id; ///< NewDemo: catalog id (empty = built-in First Playable)
    };

    /// `done` (optional) learns whether a New / Open / demo succeeded, once it is in place.
    void perform(const Pending& action, Done done = {});
    void ask_or_perform(Pending action);
    bool save_to(const std::filesystem::path& file, std::string* error_out = nullptr);
    bool load_from(const std::filesystem::path& file);
    bool load_demo(const core::DemoSong& song);
    void mark_saved();
    void note_recent(const std::filesystem::path& file);

    /// What a save writes, taken on the UI thread.
    struct SaveTicket {
        std::filesystem::path file;
        core::ProjectModel snapshot;
        std::uint64_t revision = 0;
        std::uint64_t generation = 0;
    };
    [[nodiscard]] SaveTicket capture_save(const std::filesystem::path& file);
    /// Writes it (any thread); on success the instance's autosave is stale and is removed.
    [[nodiscard]] bool write_save(const SaveTicket& ticket, std::string& error) const;
    /// UI thread: the result of a save.
    void apply_save(const SaveTicket& ticket, bool ok, const std::string& error);
    /// Saves `file` in the background; `done` runs on the UI thread once it is written.
    void save_async(const std::filesystem::path& file, Done done = {});

    enum class LoadKind { Open, Demo, Recover };
    struct LoadRequest {
        LoadKind kind = LoadKind::Open;
        std::filesystem::path file;  ///< what is read
        std::string title;           ///< Demo: the song's title
        core::AutosaveInfo autosave; ///< Recover
    };
    /// UI thread: replaces the project with what was read, or reports the error.
    bool apply_load(const LoadRequest& request, std::optional<core::ProjectModel> loaded, const std::string& error);
    /// Reads in the background and applies on the UI thread (at once without a worker).
    void load_async(LoadRequest request, Done done);
    [[nodiscard]] std::optional<std::filesystem::path> demo_file(const core::DemoSong& song);
    /// Replaces the project with one held in memory (New, the built-in loop).
    void replace_project(core::ProjectModel project);
    /// Removes this instance's autosave after the I/O already queued (so no older autosave lands
    /// after it).
    void remove_own_autosave();
    void post_done(std::function<void()> work);
    /// Captures the project now and writes the autosave on the I/O worker.
    void write_autosave_async(std::shared_ptr<core::JobRegistry::Job> job);
    void run_done();
    [[nodiscard]] bool background() const noexcept { return d_.background != nullptr; }
    /// Runs a render of the project as it is now: on a worker when it holds only Baccan's own
    /// devices, else on the UI thread once the window has shown the job. `work` returns the text
    /// for the status line and whether it succeeded.
    void run_render(const char* kind, std::string label, std::string detail,
                    std::function<std::pair<bool, std::string>(const core::ProjectModel&)> work);

    void show_save_dialog(bool for_export);
    void show_open_dialog();
    void do_export(const std::filesystem::path& file);
    [[nodiscard]] std::string dialog_start_dir(bool for_export) const;
    void draw_unsaved_modal();
    void draw_opening_modal();
    void draw_export_modal();
    void draw_stems_modal();
    void draw_video_modal();
    void do_export_video(const std::filesystem::path& file);
    static void SDLCALL on_video_chosen(void* userdata, const char* const* files, int filter);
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
    bool open_video_popup_ = false;
    int video_size_ = 1;     ///< index into the video sizes of the popup (1920 x 1080)
    int video_fps_ = 1;      ///< index into 24 / 30 / 60
    bool video_loop_ = false; ///< the loop region instead of the whole song
    std::optional<std::filesystem::path> dialog_video_;
    SDL_DialogFileFilter video_filter_{"MP4 video", "mp4"};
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

    // ---- Background I/O (docs/ACTIVITY.md) ----------------------------------------------------
    core::SerialWorker io_;             ///< saves, autosaves, opening: in order, never two at once
    std::mutex done_mutex_;
    std::vector<std::function<void()>> done_; ///< results waiting for the UI thread
    std::uint64_t generation_ = 0;      ///< bumped whenever the project is replaced
    int opening_ = 0;                   ///< projects being read
    int captures_pending_ = 0;          ///< saves waiting for a frame to read plugin states
    std::string opening_name_;          ///< shown by the "Opening" dialog
    bool quit_waiting_for_io_ = false;  ///< Quit asked while a file was being written
};

} // namespace baccan::ui

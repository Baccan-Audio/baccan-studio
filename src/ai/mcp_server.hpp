#pragma once

#include "core/command_catalog.hpp"

#include "audio/audio_engine.hpp"
#include "audio/automation_recorder.hpp"
#include "audio/midi_learn.hpp"
#include "audio/recording_session.hpp"
#include "audio/sampler_service.hpp"
#include "audio/tune_render.hpp"
#include "audio/tune_service.hpp"
#include "ai/mcp_audio_edit.hpp"
#include "ai/mcp_activity.hpp"
#include "ai/mcp_app.hpp"
#include "ai/mcp_layouts.hpp"
#include "ai/mcp_help.hpp"
#include "ai/mcp_compose.hpp"
#include "ai/mcp_player.hpp"
#include "ai/mcp_presets.hpp"
#include "ai/mcp_sampler.hpp"
#include "core/command_bus.hpp"

#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <istream>
#include <mutex>
#include <ostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace baccan::ai {

/// Embedded Model Context Protocol (MCP) JSON-RPC 2.0 server (SPEC §10.1 AI-1..AI-5,
/// Issues #51..#54).
///
/// Exposes read-only DAW Resources (`baccan://project/summary`, `baccan://tracks/{track_id}`,
/// `baccan://plugins/{instance_id}/parameters`, `baccan://mixer/routing`) and mutating Tools
/// (`transport_set_state`, `track_create`, `clip_create_midi`, `plugin_load`, `plugin_set_param`,
/// `mixer_set_strip`, `send_set_routing`, `command_undo`, `command_redo`).
/// Every mutation routes through `core::CommandBus` so every AI action is undoable.
class McpServer {
public:
    McpServer(core::CommandBus& command_bus, audio::AudioEngine& audio_engine);
    McpServer(const McpServer&)            = delete;
    McpServer& operator=(const McpServer&) = delete;
    McpServer(McpServer&&)                 = delete;
    McpServer& operator=(McpServer&&)      = delete;
    ~McpServer();

    /// Processes a single JSON-RPC 2.0 request and returns the serialized JSON-RPC 2.0 response.
    /// Used by the Unix socket service thread, stdio transport, and `BaccanHostApi`.
    /// A request that makes a tool throw (wrong JSON types and the like) gets an error response.
    /// `over_http`: it came through the network transport, which has no way to tell who is calling,
    /// so it may not change application settings.
    [[nodiscard]] std::string handle_jsonrpc_message(std::string_view request_json,
                                                     bool over_http = false);

    /// Starts the background service thread listening on a local Unix domain socket (`AI-1`, `AI-2`).
    /// Fails (returns false) without touching the path when another live instance already
    /// listens on it; stale socket files left by crashed instances are replaced.
    bool start_unix_socket_server(const std::filesystem::path& socket_path);

    /// Stops the background service thread and unlinks the Unix domain socket (only if the
    /// socket file on disk is still the one created by this server).
    void stop();

    /// When enabled, requests received on the Unix socket are not executed on the service
    /// thread; they are queued and executed by `pump_main_thread_requests()`, which the owner
    /// must call from the thread that owns `ProjectModel` (the UI thread). This prevents data
    /// races between MCP mutations and UI rendering.
    void set_main_thread_dispatch(bool enabled) noexcept {
        main_thread_dispatch_.store(enabled, std::memory_order_release);
    }

    /// Called (from transport threads) whenever a request is queued for the main thread, so an
    /// idle UI loop can wake up immediately (e.g. push an SDL event). Must be thread-safe.
    void set_wake_callback(std::function<void()> wake) { wake_ = std::move(wake); }

    /// Executes up to `max_requests` queued socket requests on the calling thread.
    /// Returns the number of requests processed. A slow request may answer later (see
    /// `set_task_runners`): its client keeps waiting, the UI thread does not.
    std::size_t pump_main_thread_requests(std::size_t max_requests = 64);

    /// Where slow work goes (docs/ACTIVITY.md). `background` runs work off the UI thread; `after_frame`
    /// runs it on the UI thread once the window has drawn the activity indicator (for work plugins
    /// need on that thread). Empty runners (the default: stdio, tests) run the work at once.
    void set_task_runners(BackgroundRunner background, BackgroundRunner after_frame) {
        background_ = std::move(background);
        after_frame_ = std::move(after_frame);
    }
    /// While `hold()` returns true, queued tool calls wait their turn (resources stay readable): the
    /// application uses it while a project is being opened.
    void set_tool_call_hold(std::function<bool()> hold) { hold_tool_calls_ = std::move(hold); }
    /// Lets the tool being run answer later: empty when its reply cannot wait (stdio, tests, the
    /// extension API, a nested call), and then the tool works at once. Calling it commits to
    /// answering through the finisher.
    [[nodiscard]] ToolFinisher defer_reply(const nlohmann::json& id);

    /// Runs a blocking line-delimited JSON-RPC 2.0 loop over `in`/`out` (`--mcp-stdio`).
    void run_stdio_loop(std::istream& in, std::ostream& out);

    /// Starts the local HTTP transport on 127.0.0.1:`port` (SPEC AI-2):
    ///  - Streamable HTTP: `POST /mcp` with a JSON-RPC body → JSON response (202 for notifications)
    ///  - Legacy SSE: `GET /sse` event stream + `POST /messages?session_id=…`
    /// Requests whose Host/Origin is not loopback are rejected (DNS-rebinding protection).
    /// `port` 0 binds an ephemeral port (see http_port()). A non-empty bearer token of
    /// 32–256 URL-safe characters is required; the HTTP listener never starts without it.
    bool start_http_server(std::uint16_t port, std::string_view token);
    void stop_http_server();
    [[nodiscard]] bool is_http_running() const noexcept {
        return http_running_.load(std::memory_order_acquire);
    }
    [[nodiscard]] std::uint16_t http_port() const noexcept { return http_port_; }

    /// Settings bridge used by the `baccan://settings` resource and the `settings_set` tool.
    /// `getter` returns the settings JSON; `setter` validates and schedules a JSON merge-patch
    /// (it must not stop the MCP server synchronously), returning false with an error message.
    /// M17: recording session shared with the transport bar and where takes are written
    /// (defaults: an internal session and `<config>/recordings`).
    /// M25: lets `automation_record_mode` switch automation recording (the app owns the recorder).
    void set_automation_recorder(audio::AutomationRecorder* recorder) { automation_recorder_ = recorder; }
    /// M25: lets the `midi_learn_*` / `midi_inject_cc` tools drive MIDI learn (the app owns it).
    void set_midi_learn(audio::MidiLearn* learn) { midi_learn_ = learn; }
    /// `clip_save_sample`: the folder samples are saved to (default: `core::default_sample_dir()`)
    /// and a hook called after one was written (the app rescans the Browser).
    void set_sample_dir_provider(std::function<std::filesystem::path()> dir,
                                 std::function<void()> on_saved = {}) {
        sample_dir_ = std::move(dir);
        sample_saved_ = std::move(on_saved);
    }
    void set_recording_context(audio::RecordingSession* session,
                               std::function<std::filesystem::path()> recordings_dir) {
        recording_session_ = session;
        recordings_dir_ = std::move(recordings_dir);
    }

    /// Baccan Tune: the analysis service shared with the pitch editor (default: one created on first
    /// use) and, in the app, what `tune_open_editor` calls.
    void set_tune_service(audio::TuneService* service) { tune_service_ = service; }
    /// The engine's live pitch-edit renderer, whose state the tune tools report (default: none,
    /// edits are rendered while the engine synchronises).
    void set_tune_renderer(const audio::TuneRenderService* renderer) { tune_renderer_ = renderer; }
    void set_tune_editor_opener(
        std::function<void(std::uint32_t, std::uint32_t, const std::vector<std::uint32_t>&)> open) {
        tune_editor_opener_ = std::move(open);
    }

    /// Audio Editor: the job service shared with the panel (default: one created on first use) and,
    /// in the app, what `audio_editor_open` calls.
    void set_audio_edit_service(audio::AudioEditService* service) { audio_edit_service_ = service; }
    void set_audio_editor_opener(AudioEditorOpener open) { audio_editor_opener_ = std::move(open); }
    void set_audio_zone_editor_opener(AudioZoneEditorOpener open) { audio_zone_editor_opener_ = std::move(open); }

    /// Baccan Sampler: the recorder shared with the sampler editor (default: one created on first
    /// use) and, in the app, what `sampler_open_editor` calls.
    void set_sampler_recorder(audio::sampler::Recorder* recorder) { sampler_recorder_ = recorder; }
    void set_sampler_editor_opener(SamplerEditorOpener open) { sampler_editor_opener_ = std::move(open); }
    /// The preset player: the service shared with its window (default: one created on first use),
    /// the sound folders, and what `player_open_editor` calls.
    void set_player_service(audio::player::PlayerService* service) { player_service_ = service; }
    void set_sound_folders(SoundFolders folders) { sound_folders_ = std::move(folders); }
    void set_player_editor_opener(PlayerEditorOpener open) { player_editor_opener_ = std::move(open); }
    /// The verified sound library setup shared with the player window (default: one created on
    /// first use, installing into `data_dir()/packs`).
    void set_sound_setup(core::SoundSetup* setup) { sound_setup_ = setup; }

    /// `plugin_open_editor`: shows or hides the editor window of a first-party device that draws
    /// one (M26 analyzers). Set by the application; without it (stdio, tests) the tool reports
    /// that there is no window to open.
    using PluginEditorOpener = std::function<bool(std::uint32_t track_id, int slot_index, bool open)>;
    void set_plugin_editor_opener(PluginEditorOpener open) { plugin_editor_opener_ = std::move(open); }
    /// The same for the plugin's own window (CLAP / VST3 editors, Windows plugins through yabridge).
    void set_native_editor_opener(PluginEditorOpener open) { native_editor_opener_ = std::move(open); }
    /// The instrument catalogue shared with the window (default: an own one, left empty).
    void set_instrument_catalog(plugins::catalog::Service* catalog) {
        catalog_ = catalog != nullptr ? catalog : &own_catalog_;
    }

    using SettingsGetter = std::function<std::string()>;
    using SettingsSetter = std::function<bool(const std::string& patch_json, std::string& error)>;
    void set_settings_handlers(SettingsGetter getter, SettingsSetter setter);

    /// `project_save` bridge. `requested` is the file the client asked for (empty = the project's
    /// current file); on success `saved` is the file written. The app routes this through its
    /// project workflow (current path, modified flag, recent projects). Without a saver (stdio,
    /// tests) the server writes `requested` itself and a path is required.
    using ProjectSaver = std::function<bool(const std::filesystem::path& requested,
                                            std::filesystem::path& saved, std::string& error)>;
    void set_project_saver(ProjectSaver saver);
    /// The same, writing the file in the background: `done` is called on the UI thread.
    using ProjectSaveDone = std::function<void(bool ok, const std::filesystem::path& saved, const std::string& error)>;
    using AsyncProjectSaver = std::function<void(const std::filesystem::path& requested, ProjectSaveDone done)>;
    void set_async_project_saver(AsyncProjectSaver saver) { async_project_saver_ = std::move(saver); }
    /// `project_open` / `project_new` through the application's own project workflow.
    void set_project_host(ProjectHost host) { project_host_ = std::move(host); }
    /// What the application offers beside the project: extensions, crash recovery, the plugin scan.
    void set_app_host(AppHost host) { app_host_ = std::move(host); }
    /// Named layouts and the main window (mcp_layouts.cpp): what the application offers of them.
    void set_layout_host(LayoutHost host) { layout_host_ = std::move(host); }
    /// The commands `help_search_commands` searches: the application's registry (panels and
    /// extensions included). Unset: the built-in catalogue.
    void set_command_source(std::function<std::vector<core::CommandInfo>()> source) {
        command_source_ = std::move(source);
    }

    [[nodiscard]] bool is_running() const noexcept {
        return running_.load(std::memory_order_acquire);
    }
    [[nodiscard]] const std::filesystem::path& socket_path() const noexcept {
        return socket_path_;
    }

private:
    void service_thread_loop();
    void http_thread_loop(std::string token);
    std::string dispatch_socket_request(std::string request_json,
                                        const std::atomic<bool>& transport_alive,
                                        bool over_http = false);
    std::string process_message(std::string_view request_json, bool over_http);
    std::string dispatch_message(std::string_view request_json, bool over_http);
    /// Why `args` hold an argument the tool's schema does not name; empty when they do not.
    [[nodiscard]] std::string unknown_argument(const std::string& tool, const nlohmann::json& args);
    std::map<std::string, std::vector<std::string>> argument_names_; ///< from the tools' schemas
    /// A failed tool reply that gives no reason gets one (`explain_refusal`).
    [[nodiscard]] std::string with_reason(std::string_view request_json, std::string reply) const;

    struct PendingRequest {
        std::string                request;
        std::string                method; ///< read when queued (holding tool calls)
        bool                       over_http = false;
        bool                       deferred = false; ///< answered later through a ToolFinisher
        std::promise<std::string>  response;
    };
    void run_pending_request(const std::shared_ptr<PendingRequest>& req);

    core::CommandBus&     bus_;
    audio::AudioEngine&   engine_;
    /// Recursive: an extension action run by a tool may send commands back (host_dispatch_json_command).
    mutable std::recursive_mutex dispatch_mutex_;

    std::filesystem::path socket_path_;
    int                   listen_fd_{-1};
    std::atomic<bool>     running_{false};
    std::thread           service_thread_;
    std::uint64_t         socket_dev_{0};
    std::uint64_t         socket_ino_{0};

    int                   http_fd_{-1};
    std::uint16_t         http_port_{0};
    std::atomic<bool>     http_running_{false};
    std::thread           http_thread_;

    std::function<void()> wake_;
    audio::RecordingSession own_recording_session_;
    audio::RecordingSession* recording_session_ = &own_recording_session_;
    std::function<std::filesystem::path()> recordings_dir_;
    audio::AutomationRecorder* automation_recorder_ = nullptr;
    audio::MidiLearn* midi_learn_ = nullptr;
    std::function<std::filesystem::path()> sample_dir_;
    std::function<void()> sample_saved_;
    std::unique_ptr<audio::TuneService> own_tune_service_;
    audio::TuneService* tune_service_ = nullptr;
    const audio::TuneRenderService* tune_renderer_ = nullptr;
    std::function<void(std::uint32_t, std::uint32_t, const std::vector<std::uint32_t>&)> tune_editor_opener_;
    [[nodiscard]] audio::TuneService& tune_service();
    std::unique_ptr<audio::sampler::Recorder> own_sampler_recorder_;
    audio::sampler::Recorder* sampler_recorder_ = nullptr;
    SamplerEditorOpener sampler_editor_opener_;
    [[nodiscard]] audio::sampler::Recorder& sampler_recorder();
    std::unique_ptr<audio::player::PlayerService> own_player_service_;
    audio::player::PlayerService* player_service_ = nullptr;
    SoundFolders sound_folders_;
    PlayerEditorOpener player_editor_opener_;
    [[nodiscard]] audio::player::PlayerService& player_service();
    std::unique_ptr<core::SoundSetup> own_sound_setup_;
    core::SoundSetup* sound_setup_ = nullptr;
    [[nodiscard]] core::SoundSetup& sound_setup();
    std::unique_ptr<audio::AudioEditService> own_audio_edit_service_;
    audio::AudioEditService* audio_edit_service_ = nullptr;
    AudioEditorOpener audio_editor_opener_;
    AudioZoneEditorOpener audio_zone_editor_opener_;
    [[nodiscard]] audio::AudioEditService& audio_edit_service();
    PluginEditorOpener plugin_editor_opener_;
    PluginEditorOpener native_editor_opener_;
    plugins::catalog::Service own_catalog_;
    plugins::catalog::Service* catalog_ = &own_catalog_;
    std::map<std::pair<std::uint32_t, int>, std::size_t> pending_captures_;
    std::uint64_t captures_generation_ = 0; ///< the project `pending_captures_` speaks of
    /// What `instrument_load` left for a person to fill, in the project held now: another project
    /// reuses the track ids, so nothing is kept across them.
    [[nodiscard]] std::map<std::pair<std::uint32_t, int>, std::size_t>& pending_captures() {
        if (captures_generation_ != bus_.project_generation()) {
            captures_generation_ = bus_.project_generation();
            pending_captures_.clear();
        }
        return pending_captures_;
    }
    SettingsGetter settings_getter_;
    SettingsSetter settings_setter_;
    ProjectSaver project_saver_;
    ProjectHost project_host_;
    AppHost app_host_;
    LayoutHost layout_host_;
    std::function<std::vector<core::CommandInfo>()> command_source_;
    std::uint64_t saved_revision_ = 0; ///< without a host: the revision last saved or opened
    std::filesystem::path saved_file_;  ///< without a host: the project's file

    BackgroundRunner background_;
    BackgroundRunner after_frame_;
    std::function<bool()> hold_tool_calls_;
    AsyncProjectSaver async_project_saver_;
    std::shared_ptr<PendingRequest> current_request_; ///< UI thread: the request being run
    int dispatch_depth_ = 0; ///< nested calls (extensions) cannot answer later

    std::atomic<bool>                            main_thread_dispatch_{false};
    std::mutex                                   pending_mutex_;
    std::deque<std::shared_ptr<PendingRequest>>  pending_;
};

} // namespace baccan::ai

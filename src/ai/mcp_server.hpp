#pragma once

#include "audio/audio_engine.hpp"
#include "audio/automation_recorder.hpp"
#include "audio/midi_learn.hpp"
#include "audio/recording_session.hpp"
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
    [[nodiscard]] std::string handle_jsonrpc_message(std::string_view request_json);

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
    /// Returns the number of requests processed.
    std::size_t pump_main_thread_requests(std::size_t max_requests = 64);

    /// Runs a blocking line-delimited JSON-RPC 2.0 loop over `in`/`out` (`--mcp-stdio`).
    void run_stdio_loop(std::istream& in, std::ostream& out);

    /// Starts the local HTTP transport on 127.0.0.1:`port` (SPEC AI-2):
    ///  - Streamable HTTP: `POST /mcp` with a JSON-RPC body → JSON response (202 for notifications)
    ///  - Legacy SSE: `GET /sse` event stream + `POST /messages?session_id=…`
    /// Requests whose Host/Origin is not loopback are rejected (DNS-rebinding protection).
    /// `port` 0 binds an ephemeral port (see http_port()).
    bool start_http_server(std::uint16_t port);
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
    void set_recording_context(audio::RecordingSession* session,
                               std::function<std::filesystem::path()> recordings_dir) {
        recording_session_ = session;
        recordings_dir_ = std::move(recordings_dir);
    }

    using SettingsGetter = std::function<std::string()>;
    using SettingsSetter = std::function<bool(const std::string& patch_json, std::string& error)>;
    void set_settings_handlers(SettingsGetter getter, SettingsSetter setter);

    [[nodiscard]] bool is_running() const noexcept {
        return running_.load(std::memory_order_acquire);
    }
    [[nodiscard]] const std::filesystem::path& socket_path() const noexcept {
        return socket_path_;
    }

private:
    void service_thread_loop();
    void http_thread_loop();
    std::string dispatch_socket_request(std::string request_json,
                                        const std::atomic<bool>& transport_alive);

    struct PendingRequest {
        std::string                request;
        std::promise<std::string>  response;
    };

    core::CommandBus&     bus_;
    audio::AudioEngine&   engine_;
    mutable std::mutex    dispatch_mutex_;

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
    SettingsGetter settings_getter_;
    SettingsSetter settings_setter_;

    std::atomic<bool>                            main_thread_dispatch_{false};
    std::mutex                                   pending_mutex_;
    std::deque<std::shared_ptr<PendingRequest>>  pending_;
};

} // namespace baccan::ai

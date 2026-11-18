#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"

#include <atomic>
#include <filesystem>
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
    bool start_unix_socket_server(const std::filesystem::path& socket_path);

    /// Stops the background service thread and unlinks the Unix domain socket.
    void stop();

    /// Runs a blocking line-delimited JSON-RPC 2.0 loop over `in`/`out` (`--mcp-stdio`).
    void run_stdio_loop(std::istream& in, std::ostream& out);

    [[nodiscard]] bool is_running() const noexcept {
        return running_.load(std::memory_order_acquire);
    }
    [[nodiscard]] const std::filesystem::path& socket_path() const noexcept {
        return socket_path_;
    }

private:
    void service_thread_loop();

    core::CommandBus&     bus_;
    audio::AudioEngine&   engine_;
    mutable std::mutex    dispatch_mutex_;

    std::filesystem::path socket_path_;
    int                   listen_fd_{-1};
    std::atomic<bool>     running_{false};
    std::thread           service_thread_;
};

} // namespace baccan::ai

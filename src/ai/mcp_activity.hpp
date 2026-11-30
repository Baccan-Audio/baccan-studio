// What the application is doing in the background, over MCP: the `baccan://activity` resource and
// the `activity_cancel` tool (docs/ACTIVITY.md). Also the pieces that let a slow tool answer later
// without holding the UI thread.
#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace baccan::ai {

/// "mcp tools/call export_mix" for the slow-frame logger.
[[nodiscard]] std::string describe_mcp_request(std::string_view request_json);
/// The method of a JSON-RPC request ("" when it cannot be read).
[[nodiscard]] std::string mcp_request_method(std::string_view request_json);

/// `baccan://activity`: running jobs, the ones that just ended, and the latest slow UI frames.
[[nodiscard]] nlohmann::json build_resource_activity();

void append_activity_tools(nlohmann::json& tools);
[[nodiscard]] bool is_activity_tool(std::string_view name) noexcept;
struct ActivityReply {
    nlohmann::json content;
    bool is_error = false;
};
[[nodiscard]] ActivityReply call_activity_tool(const std::string& name, const nlohmann::json& args);

/// Finishes a tool call later, from any thread: `finish(content, is_error)` sends the reply the
/// client is waiting for. If it is never called, the client gets an error when the last copy goes
/// away (so no client ever waits forever). Empty when the reply cannot wait (stdio, tests, the
/// extension API): the tool must then do its work at once.
using ToolFinisher = std::function<void(nlohmann::json content, bool is_error)>;
using ToolDeferrer = std::function<ToolFinisher()>;

/// Runs `work` where it does not hold the UI thread. Set by the application; empty means "run it
/// here and now".
using BackgroundRunner = std::function<void(std::function<void()> work)>;

/// A finisher that wraps `content` into the JSON-RPC reply to request `id` and hands it to `send`
/// (once). Destroyed unused, it sends an error instead.
[[nodiscard]] ToolFinisher make_tool_finisher(nlohmann::json id, std::function<void(std::string reply)> send);

/// Requests that must run on the UI thread and take long (they create plugins or render with them):
/// what the activity indicator says while the window waits for them. Empty for any other request.
struct SlowRequest {
    std::string kind;
    std::string label;
    std::string detail;
};
[[nodiscard]] SlowRequest slow_ui_request(std::string_view request_json);

/// Hands `work` (which builds the tool's reply: content and is_error) to `background` when `off_ui`
/// (it may then run on any thread), else to `after_frame`, registering `what` as a job; the reply
/// is sent when it ends. False when it cannot be handed off (no runner, or the reply cannot wait):
/// the caller then does the work at once.
bool hand_off_tool_work(const ToolDeferrer& defer, const BackgroundRunner& background,
                        const BackgroundRunner& after_frame, bool off_ui, SlowRequest what,
                        std::function<std::pair<nlohmann::json, bool>()> work);

} // namespace baccan::ai

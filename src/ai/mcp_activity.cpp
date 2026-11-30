#include "ai/mcp_activity.hpp"

#include "core/job_registry.hpp"
#include "plugins/plugin_scanner.hpp"

#include <atomic>
#include <cmath>

namespace baccan::ai {

using nlohmann::json;

namespace {

double rounded(double value, double step) {
    return std::round(value / step) * step;
}

std::string summary_of(const std::vector<core::JobRegistry::Info>& jobs) {
    const core::ActivitySummary summary = core::summarize_activity(jobs);
    return summary.running == 0 ? std::string("idle") : summary.text;
}

/// The reply of one deferred request: sent once; sent as an error if nobody sends it.
class FinisherState {
public:
    FinisherState(json id, std::function<void(std::string)> send)
        : id_(std::move(id)), send_(std::move(send)) {}
    FinisherState(const FinisherState&) = delete;
    FinisherState& operator=(const FinisherState&) = delete;
    ~FinisherState() {
        finish(json{{"ok", false},
                    {"error", "the work was abandoned before it finished (the application is closing or the "
                              "project was replaced)"}},
               true);
    }
    void finish(const json& content, bool is_error) {
        if (sent_.exchange(true)) {
            return;
        }
        const json reply{{"jsonrpc", "2.0"},
                         {"id", id_},
                         {"result",
                          {{"content", json::array({{{"type", "text"}, {"text", content.dump()}}})},
                           {"structuredContent", content},
                           {"isError", is_error}}}};
        send_(reply.dump(-1, ' ', false, json::error_handler_t::replace));
    }

private:
    json id_;
    std::function<void(std::string)> send_;
    std::atomic<bool> sent_{false};
};

} // namespace

ToolFinisher make_tool_finisher(json id, std::function<void(std::string reply)> send) {
    auto state = std::make_shared<FinisherState>(std::move(id), std::move(send));
    return [state](json content, bool is_error) { state->finish(content, is_error); };
}

bool hand_off_tool_work(const ToolDeferrer& defer, const BackgroundRunner& background,
                        const BackgroundRunner& after_frame, bool off_ui, SlowRequest what,
                        std::function<std::pair<json, bool>()> work) {
    const BackgroundRunner& runner = off_ui ? background : after_frame;
    if (!runner || !defer) {
        return false;
    }
    ToolFinisher finish = defer();
    if (!finish) {
        return false;
    }
    auto job = std::make_shared<core::JobRegistry::Job>(
        core::JobRegistry::global().start(what.kind, what.label, what.detail));
    job->set_on_ui_thread(!off_ui);
    runner([finish, job, work = std::move(work)]() {
        auto [content, is_error] = work();
        if (is_error) {
            job->fail(content.is_object() ? content.value("error", std::string("failed")) : std::string("failed"));
        } else {
            job->finish();
        }
        finish(std::move(content), is_error);
    });
    return true;
}

SlowRequest slow_ui_request(std::string_view request_json) {
    const json req = json::parse(request_json, nullptr, false);
    if (!req.is_object()) {
        return {};
    }
    const std::string method = req.value("method", std::string{});
    const json params = req.value("params", json::object());
    if (!params.is_object()) {
        return {};
    }
    if (method == "resources/read" && params.value("uri", std::string{}) == "baccan://plugins/catalog") {
        // Lists the parameters of every installed plugin by creating each one (CLAP: main thread).
        return {"plugin_catalog", "Reading the parameters of every plugin", "baccan://plugins/catalog"};
    }
    if (method != "tools/call") {
        return {};
    }
    const std::string tool = params.value("name", std::string{});
    const json args = params.value("arguments", json::object());
    if (tool == "track_freeze") {
        return {"track_freeze", "Freezing a track", {}};
    }
    if (tool == "track_bounce") {
        return {"track_bounce", "Rendering a track in place", {}};
    }
    if (tool == "plugin_load" && args.is_object()) {
        const std::string id = args.value("plugin_id", std::string{});
        const auto desc = plugins::PluginScanner::global().find_descriptor(id);
        if (desc.has_value() && desc->format != plugins::PluginFormat::Builtin) {
            return {"plugin_load", "Loading " + desc->name, id};
        }
    }
    return {};
}

std::string mcp_request_method(std::string_view request_json) {
    const json req = json::parse(request_json, nullptr, false);
    if (!req.is_object()) {
        return {};
    }
    const auto m = req.find("method");
    return m != req.end() && m->is_string() ? m->get<std::string>() : std::string{};
}

std::string describe_mcp_request(std::string_view request_json) {
    const json req = json::parse(request_json, nullptr, false);
    std::string text = "mcp";
    if (!req.is_object()) {
        return text;
    }
    const auto m = req.find("method");
    if (m != req.end() && m->is_string()) {
        text += " " + m->get<std::string>();
    }
    const auto params = req.find("params");
    if (params != req.end() && params->is_object()) {
        for (const char* key : {"name", "uri"}) {
            const auto v = params->find(key);
            if (v != params->end() && v->is_string()) {
                text += " " + v->get<std::string>();
            }
        }
    }
    return text;
}

json build_resource_activity() {
    const auto jobs = core::JobRegistry::global().snapshot(true); // quiet ones too
    json list = json::array();
    std::size_t running = 0;
    for (const auto& j : jobs) {
        const bool is_running = j.state == core::JobRegistry::State::Running;
        running += is_running ? 1U : 0U;
        json item{{"id", j.id},
                  {"kind", j.kind},
                  {"label", j.label},
                  {"detail", j.detail},
                  {"state", core::job_state_name(j.state)},
                  {"progress", j.progress < 0.0F ? json(nullptr) : json(rounded(j.progress, 0.001))},
                  {"cancellable", j.cancellable},
                  {"cancel_requested", j.cancel_requested},
                  {"on_ui_thread", j.on_ui_thread},
                  {"elapsed_s", rounded(j.elapsed_s, 0.01)}};
        if (!is_running) {
            item["message"] = j.message;
            item["finished_ago_s"] = rounded(j.finished_ago_s, 0.01);
        }
        list.push_back(std::move(item));
    }
    json slow = json::array();
    for (const auto& f : core::JobRegistry::global().slow_frames()) {
        slow.push_back({{"total_ms", rounded(f.total_ms, 0.1)}, {"parts", f.parts}, {"ago_s", rounded(f.ago_s, 0.1)}});
    }
    return json{{"busy", running > 0},
                {"running", running},
                {"summary", summary_of(jobs)},
                {"jobs", std::move(list)},
                {"slow_frames", std::move(slow)},
                {"notes", "jobs that ended stay listed for a few seconds (failed ones longer); slow_frames are the "
                          "latest UI frames over 50 ms and what took their time"}};
}

void append_activity_tools(json& tools) {
    tools.push_back(json{
        {"name", "activity_cancel"},
        {"description",
         "Asks a running background job to stop (what the Cancel button of the activity indicator does). id is one "
         "listed by baccan://activity with cancellable true. The job ends shortly after, as cancelled; the reply "
         "comes at once."},
        {"inputSchema",
         {{"type", "object"},
          {"required", json::array({"id"})},
          {"properties", {{"id", {{"type", "integer"}, {"description", "the job's id in baccan://activity"}}}}}}},
    });
}

bool is_activity_tool(std::string_view name) noexcept {
    return name == "activity_cancel";
}

ActivityReply call_activity_tool(const std::string& /*name*/, const json& args) {
    const auto id = args.is_object() ? args.find("id") : args.end();
    if (!args.is_object() || id == args.end() || !id->is_number_unsigned()) {
        return {json{{"ok", false}, {"error", "id is required: a job id from baccan://activity"}}, true};
    }
    std::string why;
    if (!core::JobRegistry::global().cancel(id->get<std::uint64_t>(), &why)) {
        return {json{{"ok", false}, {"error", why}}, true};
    }
    return {json{{"ok", true}, {"id", id->get<std::uint64_t>()}, {"next", "baccan://activity shows it as cancelled once it stops"}},
            false};
}

} // namespace baccan::ai

#include "ui/background_work.hpp"

#include "core/atomic_file.hpp"
#include "core/job_registry.hpp"
#include "ui/activity_indicator.hpp"

#include <cstdio>

namespace baccan::ui {

void connect_background_work(ai::McpServer& mcp, ProjectWorkflow& workflow, ai::ProjectHost& project_host,
                             ai::AppHost& app_host) {
    core::JobRegistry::global().set_wake_callback([]() { wake_ui(); });
    mcp.set_task_runners([](std::function<void()> work) { background_tasks().run(std::move(work)); },
                         [](std::function<void()> work) { after_frame_queue().post(std::move(work)); });
    mcp.set_tool_call_hold([&workflow]() { return workflow.is_opening(); });
    mcp.set_async_project_saver([&workflow](const std::filesystem::path& requested, ai::McpServer::ProjectSaveDone done) {
        workflow.save_for_mcp_async(requested, std::move(done));
    });
    project_host.open_async = [&workflow](const std::filesystem::path& file, ai::ProjectHost::Done done) {
        workflow.open_for_mcp_async(file, std::move(done));
    };
    project_host.create_async = [&workflow](const std::string& demo, ai::ProjectHost::Done done) {
        workflow.new_for_mcp_async(demo, std::move(done));
    };
    app_host.recover_async = [&workflow](const core::AutosaveInfo& info,
                                         std::function<void(bool ok, const std::string& error)> done) {
        workflow.recover_autosave_async(info, std::move(done));
    };
}

bool save_settings_in_background(const core::AppSettings& settings, const std::filesystem::path& file, bool wait) {
    static core::SerialWorker writer;
    std::string text = core::to_json(settings) + "\n";
    if (wait) {
        writer.wait_idle();
        return core::write_file_atomically(file, text);
    }
    writer.post([file, text = std::move(text)]() {
        if (!core::write_file_atomically(file, text)) {
            std::fprintf(stderr, "baccan: could not save settings to %s\n", file.string().c_str());
        }
    });
    return true;
}

void finish_background_work(ProjectWorkflow& workflow) {
    background_tasks().join_all(); // renders and exports end on their own
    after_frame_queue().drop();
    workflow.shutdown();           // the file being written is finished, never cut short
    after_frame_queue().drop();    // what applying the results queued
    background_tasks().join_all();
}

} // namespace baccan::ui

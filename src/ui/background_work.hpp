#pragma once

#include "ai/mcp_server.hpp"
#include "ui/project_workflow.hpp"

namespace baccan::ui {

/// The window's wiring for slow work (docs/ACTIVITY.md): MCP renders and project files go to the
/// background queues, tool calls wait while a project is opened, and the activity indicator is
/// woken when a job starts or ends. Not used by `--mcp-stdio`, where everything stays synchronous.
void connect_background_work(ai::McpServer& mcp, ProjectWorkflow& workflow, ai::ProjectHost& project_host,
                             ai::AppHost& app_host);

/// Writes `settings` to `file`: serialised here, written on a background thread (in order, the last
/// one wins). `wait`: write now and return once it is on disk (quitting). False only when a write
/// done now fails.
bool save_settings_in_background(const core::AppSettings& settings, const std::filesystem::path& file, bool wait);

/// Quitting: finishes the background work (renders, the file being written), drops the UI-thread
/// work that never ran (its MCP clients get an error), and applies what finished.
void finish_background_work(ProjectWorkflow& workflow);

} // namespace baccan::ui

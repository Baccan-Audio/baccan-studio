#include "ai/mcp_help.hpp"

#include <algorithm>

namespace baccan::ai {

using nlohmann::json;

namespace {

constexpr std::size_t kDefaultLimit = 10;
constexpr std::size_t kMaxLimit = 200;

const char* scope_name(core::ShortcutScope scope) {
    switch (scope) {
    case core::ShortcutScope::Global: return "global";
    case core::ShortcutScope::Panel: return "panel";
    case core::ShortcutScope::None: break;
    }
    return "none";
}

json describe(const core::CommandInfo& c) {
    json out{{"id", c.id},          {"title", c.title},           {"category", c.category},
             {"where", c.where},    {"description", c.description}};
    if (!c.shortcut.empty()) {
        out["shortcut"] = c.shortcut;
        out["shortcut_works"] = scope_name(c.scope);
    }
    if (!c.panel.empty()) {
        out["panel"] = c.panel;
    }
    if (!c.guide.empty()) {
        out["guide"] = "docs/USER_GUIDE.md#" + c.guide;
    }
    if (!c.mcp_tool.empty()) {
        out["mcp_tool"] = c.mcp_tool;
    }
    return out;
}

} // namespace

void append_help_tools(json& tools) {
    tools.push_back(json{
        {"name", "help_search_commands"},
        {"description",
         "Finds commands of the application as Help > Search commands does: by name, by what they do or by "
         "shortcut (\"export mp3\", \"split\", \"Ctrl+B\"). Each result says where it lives in the window, its "
         "shortcut and where that works (global, or only in a panel), what it does, the user guide section and, when "
         "one exists, the MCP tool that does the same. An empty query lists every command. Changes nothing."},
        {"inputSchema",
         {{"type", "object"},
          {"required", json::array()},
          {"properties",
           {{"query", {{"type", "string"}, {"description", "Words to look for; empty or omitted: every command"}}},
            {"category",
             {{"type", "string"}, {"description", "Only this category (\"File\", \"Timeline\", \"Piano Roll\"...)"}}},
            {"limit",
             {{"type", "integer"},
              {"description", "Most results to return, 1 to 200 (default 10; every command when the query is empty)"}}}}}}},
    });
}

bool is_help_tool(std::string_view name) noexcept {
    return name == "help_search_commands";
}

HelpReply call_help_tool(const std::string& name, const json& args, const std::vector<core::CommandInfo>& commands) {
    if (name != "help_search_commands") {
        return {json{{"error", "unknown help tool " + name}}, true};
    }
    std::string query;
    if (args.contains("query")) {
        if (!args.at("query").is_string()) {
            return {json{{"error", "query must be text"}}, true};
        }
        query = args.at("query").get<std::string>();
    }
    std::string category;
    if (args.contains("category")) {
        if (!args.at("category").is_string()) {
            return {json{{"error", "category must be text"}}, true};
        }
        category = args.at("category").get<std::string>();
    }
    std::size_t limit = query.empty() ? kMaxLimit : kDefaultLimit;
    if (args.contains("limit")) {
        if (!args.at("limit").is_number_integer() || args.at("limit").get<long long>() < 1 ||
            args.at("limit").get<long long>() > static_cast<long long>(kMaxLimit)) {
            return {json{{"error", "limit must be a whole number from 1 to 200"}}, true};
        }
        limit = static_cast<std::size_t>(args.at("limit").get<long long>());
    }

    std::vector<core::CommandInfo> pool;
    std::vector<std::string> categories;
    for (const core::CommandInfo& c : commands) {
        if (std::ranges::find(categories, c.category) == categories.end()) {
            categories.push_back(c.category);
        }
        if (category.empty() || c.category == category) {
            pool.push_back(c);
        }
    }
    if (!category.empty() && pool.empty()) {
        std::string known;
        for (const std::string& c : categories) {
            known += (known.empty() ? "" : ", ") + c;
        }
        return {json{{"error", "there is no category \"" + category + "\"; the categories are: " + known}}, true};
    }
    const std::vector<core::CommandMatch> found = core::search_commands(pool, query, 0);
    json results = json::array();
    for (std::size_t i = 0; i < found.size() && i < limit; ++i) {
        results.push_back(describe(pool[found[i].index]));
    }
    json out{{"query", query}, {"count", results.size()}, {"total_matches", found.size()}, {"commands", results}};
    if (found.empty()) {
        out["hint"] = "Nothing matches; try other words or an empty query to list every command.";
    }
    return {out, false};
}

} // namespace baccan::ai

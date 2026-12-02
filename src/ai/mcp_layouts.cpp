#include "ai/mcp_layouts.hpp"

#include <algorithm>
#include <array>
#include <optional>

namespace baccan::ai {

namespace {

using nlohmann::json;

constexpr std::array<std::string_view, 6> kTools{"layout_list",   "layout_save",   "layout_load",
                                                 "layout_rename", "layout_delete", "layout_reset"};

LayoutReply fail(std::string why) {
    return {json{{"ok", false}, {"error", std::move(why)}}, true};
}

json describe(const core::SavedLayout& l) {
    json shown = json::array();
    json own_window = json::array();
    json hidden = json::array();
    for (const auto& [id, state] : l.panels) {
        (state.visible ? shown : hidden).push_back(id);
        if (state.visible && state.detached) {
            own_window.push_back(id);
        }
    }
    return json{{"name", l.name},
                {"file", l.file},
                {"saved_at_unix", l.saved_at},
                {"window_width", l.window_width},
                {"window_height", l.window_height},
                {"panels_shown", std::move(shown)},
                {"panels_hidden", std::move(hidden)},
                {"panels_in_own_window", std::move(own_window)}};
}

json listing_json(const LayoutHost& host) {
    const core::LayoutListing listing = host.list();
    json layouts = json::array();
    for (const core::SavedLayout& l : listing.layouts) {
        layouts.push_back(describe(l));
    }
    json unreadable = json::array();
    for (const core::UnreadableLayout& u : listing.unreadable) {
        unreadable.push_back({{"file", u.file}, {"reason", u.reason}});
    }
    return json{{"ok", true},
                {"layouts", std::move(layouts)},
                {"count", listing.layouts.size()},
                {"max", core::kMaxLayouts},
                {"current", host.current ? host.current() : std::string{}},
                {"unreadable", std::move(unreadable)}};
}

/// The `key` argument as text, or nothing.
std::optional<std::string> text_arg(const json& args, const char* key) {
    const auto it = args.find(key);
    if (it == args.end() || !it->is_string()) {
        return std::nullopt;
    }
    return it->get<std::string>();
}

/// The names there are, for a refusal: "saved: "A", "B"" or "none is saved yet".
std::string names_of(const LayoutHost& host) {
    std::string names;
    for (const core::SavedLayout& l : host.list().layouts) {
        names += (names.empty() ? "\"" : ", \"") + l.name + "\"";
    }
    return names.empty() ? std::string("none is saved yet") : "saved: " + names;
}

} // namespace

void append_layout_tools(json& tools) {
    const json name{{"type", "string"},
                    {"description", "The layout's name, as listed by layout_list (case does not matter)"}};
    const auto tool = [&](const char* tool_name, const char* description, json properties, json required) {
        tools.push_back(json{
            {"name", tool_name},
            {"description", description},
            {"inputSchema", {{"type", "object"}, {"required", std::move(required)}, {"properties", std::move(properties)}}},
        });
    };
    tool("layout_list",
         "The named layouts of the panels (View > Layouts): name, when saved, the window size then, which panels "
         "are shown or in their own windows; files of the layouts folder that could not be read, with the reason; the "
         "most that are kept (50). A layout is an application preference, not part of the project.",
         json::object(), json::array());
    tool("layout_save",
         "Saves the current arrangement of the panels under a name, as View > Layouts > Save current layout as...: "
         "the dock tree and its sizes, which panels are shown, the ones in their own windows and where. Names are "
         "free text up to 64 characters without / \\ or control characters, unique ignoring case. Needs the "
         "application window.",
         {{"name", {{"type", "string"}, {"description", "Name for the layout (trimmed; up to 64 characters)"}}},
          {"replace",
           {{"type", "boolean"},
            {"description", "true: overwrite a layout of that name with the current arrangement (refused otherwise)"}}}},
         json::array({"name"}));
    tool("layout_load",
         "Arranges the panels as a saved layout, as a click on it in View > Layouts. It applies before the next "
         "frame is drawn; the dock sizes are scaled to the window as it is now and the window itself is not resized. "
         "Needs the application window.",
         {{"name", name}}, json::array({"name"}));
    tool("layout_rename", "Gives a saved layout another name (also one that differs only in case).",
         {{"name", name},
          {"new_name", {{"type", "string"}, {"description", "The new name (up to 64 characters, no / \\ or control characters)"}}}},
         json::array({"name", "new_name"}));
    tool("layout_delete", "Deletes a saved layout's file. It cannot be brought back; the current arrangement stays.",
         {{"name", name}}, json::array({"name"}));
    tool("layout_reset",
         "Arranges the panels as the default layout for the window's size, as View > Reset layout. Saved layouts are "
         "kept. Needs the application window.",
         json::object(), json::array());
}

bool is_layout_tool(std::string_view name) noexcept {
    return std::ranges::find(kTools, name) != kTools.end();
}

LayoutReply call_layout_tool(const std::string& tool, const json& arguments, const LayoutHost& host, bool over_http) {
    const json args = arguments.is_object() ? arguments : json::object();
    if (!host.list) {
        return fail("layouts are not available here: there is no settings folder to keep them in");
    }
    if (tool == "layout_list") {
        return {listing_json(host), false};
    }
    if (over_http) { // as settings_set: preferences are changed from the app, the local socket or stdio
        return fail("layouts are application settings and cannot be changed over HTTP: use the app, the local socket "
                    "or stdio");
    }
    if (tool == "layout_reset") {
        if (!host.reset) {
            return fail("resetting the layout: " + host.unavailable);
        }
        host.reset();
        return {json{{"ok", true}, {"reset", true}, {"applies", "on the next frame, for the window's size"}}, false};
    }
    const std::optional<std::string> name = text_arg(args, "name");
    if (!name) {
        return fail("give name, the layout's name (" + names_of(host) + ")");
    }
    std::string why;
    if (tool == "layout_save") {
        const auto replace = args.find("replace");
        if (replace != args.end() && !replace->is_boolean()) {
            return fail("replace is true or false");
        }
        if (!host.save) {
            return fail("saving a layout: " + host.unavailable);
        }
        const bool replacing = replace != args.end() && replace->get<bool>();
        core::SavedLayout saved;
        if (!host.save(*name, replacing, why, saved)) {
            if (why.find("exists") != std::string::npos) {
                why += " (pass replace: true to overwrite it)";
            }
            return fail(why);
        }
        json out = describe(saved);
        out["ok"] = true;
        return {std::move(out), false};
    }
    if (tool == "layout_load") {
        if (!host.load) {
            return fail("loading a layout: " + host.unavailable);
        }
        core::SavedLayout loaded;
        if (!host.load(*name, why, loaded)) {
            return fail(why);
        }
        json out = describe(loaded);
        out["ok"] = true;
        out["applies"] = "before the next frame is drawn";
        return {std::move(out), false};
    }
    if (tool == "layout_rename") {
        const std::optional<std::string> to = text_arg(args, "new_name");
        if (!to) {
            return fail("give new_name, the name the layout gets");
        }
        if (!host.rename) {
            return fail("renaming a layout: " + host.unavailable);
        }
        core::SavedLayout renamed;
        if (!host.rename(*name, *to, why, renamed)) {
            return fail(why);
        }
        json out = describe(renamed);
        out["ok"] = true;
        out["previous_name"] = *name;
        return {std::move(out), false};
    }
    // layout_delete
    if (!host.remove) {
        return fail("deleting a layout: " + host.unavailable);
    }
    std::string stored = *name; // the name as saved, for the reply
    for (const core::SavedLayout& l : host.list().layouts) {
        if (core::same_layout_name(l.name, *name)) {
            stored = l.name;
        }
    }
    if (!host.remove(*name, why)) {
        return fail(why);
    }
    return {json{{"ok", true}, {"deleted", stored}}, false};
}

json build_resource_layouts(const LayoutHost& host) {
    if (!host.list) {
        return json{{"available", false}, {"reason", "there is no settings folder to keep layouts in"}};
    }
    json out = listing_json(host);
    out.erase("ok");
    out["available"] = true;
    return out;
}

json build_resource_window(const LayoutHost& host) {
    json out = host.window ? host.window() : json{{"available", false}, {"reason", host.unavailable}};
    if (host.saved_window) {
        out["saved"] = host.saved_window();
    }
    return out;
}

} // namespace baccan::ai

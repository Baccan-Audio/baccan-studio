#include "ai/mcp_presets.hpp"

#include "audio/device_presets.hpp"
#include "core/user_presets.hpp"
#include "plugins/plugin_scanner.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <set>
#include <system_error>

namespace baccan::ai {

using nlohmann::json;
namespace catalog = plugins::catalog;
namespace fs = std::filesystem;

namespace {

PresetsToolResult fail(std::string why) {
    return {json{{"ok", false}, {"error", std::move(why)}}, true};
}

std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::vector<plugins::PluginDescriptor> installed_plugins() {
    return plugins::PluginScanner::global().descriptors();
}

std::optional<plugins::PluginDescriptor> descriptor_of(const std::vector<plugins::PluginDescriptor>& all,
                                                       const std::string& id) {
    const auto it = std::ranges::find_if(all, [&](const plugins::PluginDescriptor& d) { return d.id == id; });
    return it == all.end() ? std::nullopt : std::optional(*it);
}

/// A text argument; nullopt when absent, `bad` set when present but not text.
std::optional<std::string> text_arg(const json& args, const char* key, std::string& bad) {
    const auto it = args.find(key);
    if (it == args.end() || it->is_null()) {
        return std::nullopt;
    }
    if (!it->is_string()) {
        bad = std::string(key) + " must be text";
        return std::nullopt;
    }
    return it->get<std::string>();
}

std::optional<std::int64_t> int_arg(const json& args, const char* key, std::int64_t lo, std::int64_t hi,
                                    std::string& bad) {
    const auto it = args.find(key);
    if (it == args.end() || it->is_null()) {
        return std::nullopt;
    }
    if (!it->is_number_integer() || it->get<std::int64_t>() < lo || it->get<std::int64_t>() > hi) {
        bad = std::string(key) + " must be a whole number from " + std::to_string(lo) + " to " + std::to_string(hi);
        return std::nullopt;
    }
    return it->get<std::int64_t>();
}

std::optional<bool> bool_arg(const json& args, const char* key, std::string& bad) {
    const auto it = args.find(key);
    if (it == args.end() || it->is_null()) {
        return std::nullopt;
    }
    if (!it->is_boolean()) {
        bad = std::string(key) + " must be true or false";
        return std::nullopt;
    }
    return it->get<bool>();
}

std::string plugin_name_of(const core::PresetLibraryEntry& p, const std::vector<plugins::PluginDescriptor>& all) {
    if (const auto d = descriptor_of(all, p.plugin_id)) {
        return d->name;
    }
    return p.meta.plugin_name.empty() ? p.plugin_id : p.meta.plugin_name;
}

json preset_json(const core::PresetLibraryEntry& p, const std::vector<plugins::PluginDescriptor>& all) {
    const std::string why = catalog::preset_unavailable_reason(p, all);
    json out{{"preset_id", p.id},
             {"name", p.name},
             {"plugin_id", p.plugin_id},
             {"plugin_name", plugin_name_of(p, all)},
             {"available", why.empty()},
             {"info", core::preset_meta_to_json(p.meta)},
             {"parameters", p.param_count},
             {"size_bytes", p.file_bytes},
             {"path", p.path.string()}};
    if (const auto d = descriptor_of(all, p.plugin_id)) {
        out["plugin_kind"] = d->is_instrument ? "instrument" : "effect";
    }
    if (!why.empty()) {
        out["reason"] = why;
    }
    return out;
}

std::string haystack(const core::PresetLibraryEntry& p, const std::string& plugin_name) {
    std::string h = p.name + " " + plugin_name + " " + p.plugin_id;
    const core::PresetMeta& m = p.meta;
    for (const std::string* s : {&m.description, &m.category, &m.instrument, &m.articulation, &m.family, &m.library}) {
        h += " " + *s;
    }
    for (const std::string& t : m.tags) {
        h += " " + t;
    }
    return h;
}

/// The preset a call names: `preset_id`, or `plugin_id` + `name`.
std::optional<core::PresetLibraryEntry> find_preset(const json& args, std::string& why) {
    std::string bad;
    const auto id = text_arg(args, "preset_id", bad);
    const auto plugin = text_arg(args, "plugin_id", bad);
    const auto name = text_arg(args, "name", bad);
    if (!bad.empty()) {
        why = bad;
        return std::nullopt;
    }
    fs::path file;
    if (id) {
        file = core::preset_file_for_id(*id);
        if (file.empty()) {
            why = "there is no preset " + *id + " (preset_library lists them as preset_id)";
            return std::nullopt;
        }
    } else if (plugin && name) {
        file = core::find_user_preset(*plugin, *name);
        if (file.empty()) {
            why = "plugin " + *plugin + " has no saved preset named " + *name + " (preset_library lists them)";
            return std::nullopt;
        }
    } else {
        why = "name the preset: preset_id (from preset_library), or plugin_id and name";
        return std::nullopt;
    }
    core::PresetLibraryEntry e = core::read_preset_header(file);
    if (!e.error.empty()) {
        why = "preset " + e.id + " cannot be read: " + e.error;
        return std::nullopt;
    }
    return e;
}

const core::TrackModel* track_of(const core::ProjectModel& p, std::uint32_t id) {
    return p.find_track(id);
}

const std::optional<core::DeviceInstanceModel>* slot_model(const core::ProjectModel& p, std::uint32_t track, int slot) {
    if (track == 0) {
        return slot >= 0 && std::cmp_less(slot, core::MasterModel::kMaxInserts)
                   ? &p.master.inserts[static_cast<std::size_t>(slot)]
                   : nullptr;
    }
    const core::TrackModel* t = track_of(p, track);
    if (t == nullptr) {
        return nullptr;
    }
    if (slot == -1) {
        return &t->instrument;
    }
    return slot >= 0 && std::cmp_less(slot, core::TrackModel::kMaxInserts)
               ? &t->inserts[static_cast<std::size_t>(slot)]
               : nullptr;
}

audio::AudioDevice* live_device(audio::AudioEngine& engine, std::uint32_t track, int slot) {
    const audio::ChannelStrip* strip = track == 0 ? engine.graph().master_strip() : engine.graph().find_strip(track);
    return strip != nullptr ? strip->device_at_slot(slot) : nullptr;
}

struct Applied {
    std::uint32_t track_id = 0;
    int slot_index = -1;
    bool created_track = false;
    bool new_device = false;
};

/// Puts `preset` on a track: a new device carrying its parameters and state (one undo step), or, when
/// the slot already holds that plugin, the preset loaded into it (its parameters one undo step; the
/// plugin's own state is not undone, as with any change made in the plugin's window).
std::optional<Applied> apply_preset(const core::PresetLibraryEntry& preset, const json& args, PresetsContext& ctx,
                                    std::string& why) {
    std::string bad;
    const auto track_arg = int_arg(args, "track_id", 0, 0xFFFFFFFFLL, bad);
    const auto slot_arg = int_arg(args, "slot_index", -1, 3, bad);
    const auto replace = bool_arg(args, "replace", bad).value_or(false);
    const auto track_name = text_arg(args, "track_name", bad);
    if (!bad.empty()) {
        why = bad;
        return std::nullopt;
    }
    const auto all = installed_plugins();
    if (const std::string reason = catalog::preset_unavailable_reason(preset, all); !reason.empty()) {
        why = "preset " + preset.id + " cannot be used here: " + reason;
        return std::nullopt;
    }
    const auto desc = descriptor_of(all, preset.plugin_id);
    const bool instrument = desc.has_value() && desc->is_instrument;
    core::UserPresetData data;
    std::string load_error;
    if (!core::load_user_preset(preset.path, data, &load_error)) {
        why = load_error;
        return std::nullopt;
    }
    const core::ProjectModel& project = ctx.bus.model();
    Applied a;
    if (!track_arg.has_value() && !instrument) {
        why = preset.name + " is an effect preset: give the track_id whose insert slot receives it (0: the Master)";
        return std::nullopt;
    }
    if (track_arg.has_value() && *track_arg == 0 && instrument) {
        why = "the Master has no instrument slot: omit track_id for a new instrument track";
        return std::nullopt;
    }
    a.created_track = !track_arg.has_value();
    if (!a.created_track) {
        a.track_id = static_cast<std::uint32_t>(*track_arg);
        const core::TrackModel* t = a.track_id == 0 ? nullptr : track_of(project, a.track_id);
        if (a.track_id != 0 && t == nullptr) {
            why = "there is no track " + std::to_string(a.track_id);
            return std::nullopt;
        }
        if (t != nullptr && t->frozen) {
            why = "track " + std::to_string(a.track_id) + " is frozen: unfreeze it first";
            return std::nullopt;
        }
        if (instrument) {
            if (slot_arg.has_value() && *slot_arg != -1) {
                why = preset.name + " is an instrument preset: it goes into the instrument slot (slot_index -1)";
                return std::nullopt;
            }
            if (t == nullptr || t->kind != core::TrackCategory::Instrument) {
                why = "track " + std::to_string(a.track_id) + " is not an instrument track";
                return std::nullopt;
            }
            a.slot_index = -1;
        } else if (slot_arg.has_value()) {
            if (*slot_arg < 0) {
                why = preset.name + " is an effect preset: slot_index must be an insert slot 0..3";
                return std::nullopt;
            }
            a.slot_index = static_cast<int>(*slot_arg);
            const auto* m = slot_model(project, a.track_id, a.slot_index);
            if (m != nullptr && m->has_value() && (*m)->plugin_id != preset.plugin_id && !replace) {
                why = "insert slot " + std::to_string(a.slot_index) + " holds " + (*m)->plugin_id +
                      "; pass replace: true to swap it";
                return std::nullopt;
            }
        } else {
            a.slot_index = -2;
            for (int s = 0; s < 4; ++s) {
                const auto* m = slot_model(project, a.track_id, s);
                if (m != nullptr && m->has_value() && (*m)->plugin_id == preset.plugin_id) {
                    a.slot_index = s; // the same effect is there: the preset goes into it
                    break;
                }
                if (m != nullptr && !m->has_value() && a.slot_index == -2) {
                    a.slot_index = s;
                }
            }
            if (a.slot_index == -2) {
                why = "every insert slot of track " + std::to_string(a.track_id) +
                      " is in use: give slot_index and replace: true";
                return std::nullopt;
            }
        }
    }

    const std::string description = "Load Preset: " + preset.name;
    if (!a.created_track) {
        const auto* m = slot_model(project, a.track_id, a.slot_index);
        if (m != nullptr && m->has_value() && (*m)->plugin_id == preset.plugin_id) {
            if (ctx.engine.graph().is_slot_loading(a.track_id, a.slot_index)) {
                why = "the plugin in that slot is still loading; ask again in a moment";
                return std::nullopt;
            }
            if (audio::AudioDevice* dev = live_device(ctx.engine, a.track_id, a.slot_index); dev != nullptr) {
                if (!audio::apply_user_preset(*dev, a.track_id, a.slot_index, data, ctx.bus, ctx.engine)) {
                    why = "the plugin refused the preset's state";
                    return std::nullopt;
                }
                return a;
            }
        }
    }
    // A new device: older presets with a plugin state list every parameter, which may not be what the
    // state holds, so only their state is used (see capture_user_preset).
    std::vector<std::pair<std::uint32_t, float>> params = data.params;
    if (!data.state_decides_params() && !data.state_b64.empty()) {
        params.clear();
    }
    const std::string name = track_name.value_or(preset.meta.instrument.empty() ? preset.name : preset.meta.instrument);
    const auto installed = ctx.bus.install_device(a.created_track ? 0U : a.track_id, a.slot_index, preset.plugin_id,
                                                  std::move(params), data.state_b64, description,
                                                  a.created_track ? (name.empty() ? preset.name : name) : std::string{});
    if (!installed.has_value()) {
        why = "the preset could not be put in that slot";
        return std::nullopt;
    }
    a.track_id = *installed;
    a.new_device = true;
    return a;
}

json applied_json(const Applied& a, const core::PresetLibraryEntry& p, PresetsContext& ctx) {
    json out{{"ok", true},
             {"preset_id", p.id},
             {"preset_name", p.name},
             {"plugin_id", p.plugin_id},
             {"track_id", a.track_id},
             {"slot_index", a.slot_index},
             {"created_track", a.created_track},
             {"undo", a.new_device ? "one step removes the plugin with its preset"
                                   : "one step restores the parameters set from Baccan; the plugin's own state is not undone"}};
    const auto* m = slot_model(ctx.bus.model(), a.track_id, a.slot_index);
    if (m != nullptr && m->has_value()) {
        out["instance_id"] = (*m)->instance_id;
    }
    out["loading"] = ctx.engine.graph().is_slot_loading(a.track_id, a.slot_index);
    return out;
}

// ---- catalogue ---------------------------------------------------------------------------------

json entry_json(const catalog::EntryState& s) {
    const catalog::Entry& e = *s.entry;
    json out{{"entry_id", e.id},
             {"name", e.name},
             {"kind", e.kind},
             {"library", e.library},
             {"file", e.file.string()},
             {"status", s.status}};
    for (const auto& [k, v] : e.fields) {
        out[k] = v;
    }
    if (!e.library_version.empty()) {
        out["library_version"] = e.library_version;
    }
    if (!e.windows_file.empty()) {
        out["windows_file"] = e.windows_file;
    }
    if (!e.tags.empty()) {
        out["tags"] = e.tags;
    }
    out["plugin_id"] = s.plugin_id.empty() ? json(nullptr) : json(s.plugin_id);
    if (!s.plugin_name.empty()) {
        out["plugin_name"] = s.plugin_name;
    }
    if (!s.reason.empty()) {
        out["reason"] = s.reason;
    }
    if (!s.preset_id.empty()) {
        out["preset_id"] = s.preset_id;
    }
    return out;
}

std::string entry_haystack(const catalog::Entry& e) {
    std::string h = e.name + " " + e.library + " " + e.kind + " " + e.file.filename().string();
    for (const auto& [k, v] : e.fields) {
        h += " " + v;
    }
    for (const std::string& t : e.tags) {
        h += " " + t;
    }
    return h;
}

const catalog::Definition* definition_of(const catalog::Snapshot& snap, const std::string& id) {
    const auto& defs = snap.definitions.definitions;
    const auto it = std::ranges::find_if(defs, [&](const catalog::Definition& d) { return d.id == id; });
    return it == defs.end() ? nullptr : &*it;
}

std::vector<std::string> load_steps(const catalog::Definition* def, const catalog::Entry& e,
                                    const std::string& plugin_name) {
    std::vector<std::string> steps;
    if (def != nullptr) {
        for (std::string step : def->load.steps) {
            for (const auto& [key, value] : {std::pair<std::string, std::string>{"{file}", e.file.string()},
                                             {"{windows_file}", e.windows_file.empty() ? e.file.string() : e.windows_file},
                                             {"{plugin}", plugin_name},
                                             {"{name}", e.name},
                                             {"{library}", e.library}}) {
                for (std::size_t at = step.find(key); at != std::string::npos; at = step.find(key, at + value.size())) {
                    step.replace(at, key.size(), value);
                }
            }
            steps.push_back(std::move(step));
        }
    }
    if (steps.empty()) {
        steps = {"Open " + plugin_name + "'s window (Inspector, or plugin_open_editor).",
                 "Load this file in " + plugin_name + ": " + (e.windows_file.empty() ? e.file.string() : e.windows_file),
                 "Then capture it (instrument_capture, or Capture in the Instruments browser)."};
    }
    return steps;
}

struct FoundEntry {
    std::shared_ptr<const catalog::Snapshot> snapshot;
    catalog::EntryState state;
};

std::optional<FoundEntry> find_entry(const json& args, PresetsContext& ctx, std::string& why) {
    std::string bad;
    const auto id = text_arg(args, "entry_id", bad);
    if (!bad.empty() || !id) {
        why = bad.empty() ? "entry_id is required (instrument_catalog lists them)" : bad;
        return std::nullopt;
    }
    auto snap = ctx.catalog.get(false);
    const auto states = catalog::entry_states(*snap, installed_plugins(), core::scan_preset_library());
    for (const catalog::EntryState& s : states) {
        if (s.entry->id == *id) {
            return FoundEntry{snap, s};
        }
    }
    why = "there is no catalogue entry " + *id + " (instrument_catalog lists them; rescan: true after installing "
          "a library or changing a definition)";
    return std::nullopt;
}

// ---- tools -------------------------------------------------------------------------------------

PresetsToolResult preset_library(const json& args) {
    std::string bad;
    const auto query = text_arg(args, "query", bad);
    const auto plugin = text_arg(args, "plugin_id", bad);
    const auto category = text_arg(args, "category", bad);
    const auto tag = text_arg(args, "tag", bad);
    const auto library = text_arg(args, "library", bad);
    const auto available_only = bool_arg(args, "available_only", bad).value_or(false);
    const auto limit = int_arg(args, "limit", 1, 5000, bad).value_or(200);
    const auto offset = int_arg(args, "offset", 0, 1000000, bad).value_or(0);
    if (!bad.empty()) {
        return fail(bad);
    }
    const auto all = installed_plugins();
    json items = json::array();
    json unreadable = json::array();
    std::map<std::string, json> per_plugin;
    std::int64_t matched = 0;
    std::size_t total = 0;
    for (const core::PresetLibraryEntry& p : core::scan_preset_library()) {
        if (!p.error.empty() && p.plugin_id.empty()) {
            unreadable.push_back({{"path", p.path.string()}, {"reason", p.error}});
            continue;
        }
        ++total;
        const std::string pname = plugin_name_of(p, all);
        json& summary = per_plugin[p.plugin_id];
        if (summary.is_null()) {
            const auto d = descriptor_of(all, p.plugin_id);
            summary = {{"plugin_id", p.plugin_id}, {"name", pname}, {"installed", d.has_value()}, {"presets", 0}};
        }
        summary["presets"] = summary["presets"].get<int>() + 1;
        const std::string why = catalog::preset_unavailable_reason(p, all);
        if ((plugin && p.plugin_id != *plugin) || (available_only && !why.empty()) ||
            (category && lower(p.meta.category) != lower(*category)) ||
            (library && lower(p.meta.library) != lower(*library)) ||
            (tag && std::ranges::none_of(p.meta.tags, [&](const std::string& t) { return lower(t) == lower(*tag); })) ||
            (query && !catalog::matches_words(haystack(p, pname), *query))) {
            continue;
        }
        if (matched++ >= offset && std::cmp_less(items.size(), limit)) {
            items.push_back(preset_json(p, all));
        }
    }
    json plugins_out = json::array();
    for (auto& [id, s] : per_plugin) {
        plugins_out.push_back(std::move(s));
    }
    return {json{{"ok", true},
                 {"count", matched},
                 {"returned", items.size()},
                 {"total", total},
                 {"presets", std::move(items)},
                 {"plugins", std::move(plugins_out)},
                 {"unreadable", std::move(unreadable)},
                 {"folder", core::user_presets_root().string()}},
            false};
}

PresetsToolResult preset_apply(const json& args, PresetsContext& ctx) {
    std::string why;
    const auto preset = find_preset(args, why);
    if (!preset) {
        return fail(why);
    }
    const auto applied = apply_preset(*preset, args, ctx, why);
    if (!applied) {
        return fail(why);
    }
    return {applied_json(*applied, *preset, ctx), false};
}

PresetsToolResult preset_set_info(const json& args) {
    std::string why;
    const auto preset = find_preset(args, why);
    if (!preset) {
        return fail(why);
    }
    std::string bad;
    const bool merge = bool_arg(args, "merge", bad).value_or(true);
    if (!bad.empty()) {
        return fail(bad);
    }
    const auto info = args.find("info");
    if (info == args.end() || !info->is_object()) {
        return fail("info is required: an object with the fields to set (description, category, tags, instrument, "
                    "articulation, family, library, range_low, range_high, keyswitches, controllers)");
    }
    json combined = merge ? core::preset_meta_to_json(preset->meta) : json::object();
    for (const auto& [k, v] : info->items()) {
        if (v.is_null()) {
            combined.erase(k);
        } else {
            combined[k] = v;
        }
    }
    core::PresetMeta meta;
    if (!core::preset_meta_from_json(combined, meta, &why, true)) {
        return fail(why);
    }
    if (meta == preset->meta) {
        return {json{{"ok", true}, {"changed", false}, {"preset_id", preset->id}, {"info", core::preset_meta_to_json(meta)}},
                false};
    }
    if (!core::update_user_preset_meta(preset->path, meta, &why)) {
        return fail(why.empty() ? "the preset file could not be written" : why);
    }
    return {json{{"ok", true}, {"changed", true}, {"preset_id", preset->id}, {"info", core::preset_meta_to_json(meta)}},
            false};
}

PresetsToolResult preset_delete(const json& args) {
    std::string why;
    const auto preset = find_preset(args, why);
    if (!preset) {
        return fail(why);
    }
    if (!core::delete_user_preset(preset->path)) {
        return fail("the preset file could not be deleted: " + preset->path.string());
    }
    return {json{{"ok", true}, {"preset_id", preset->id}, {"name", preset->name}, {"deleted", preset->path.string()}},
            false};
}

PresetsToolResult instrument_catalog(const json& args, PresetsContext& ctx) {
    std::string bad;
    const auto query = text_arg(args, "query", bad);
    const auto library = text_arg(args, "library", bad);
    const auto kind = text_arg(args, "kind", bad);
    const auto status = text_arg(args, "status", bad);
    const auto rescan = bool_arg(args, "rescan", bad).value_or(false);
    const auto limit = int_arg(args, "limit", 1, 5000, bad).value_or(100);
    const auto offset = int_arg(args, "offset", 0, 1000000, bad).value_or(0);
    if (!bad.empty()) {
        return fail(bad);
    }
    if (status && *status != "ready" && *status != "needs_capture" && *status != "unavailable") {
        return fail("status must be ready, needs_capture or unavailable");
    }
    const auto snap = ctx.catalog.get(rescan);
    const auto states = catalog::entry_states(*snap, installed_plugins(), core::scan_preset_library());
    json items = json::array();
    std::int64_t matched = 0;
    std::map<std::string, int> per_status;
    std::map<std::string, int> per_library;
    for (const catalog::EntryState& s : states) {
        per_status[s.status] += 1;
        per_library[s.entry->definition_id + "/" + s.entry->library] += 1;
        if ((library && lower(s.entry->library) != lower(*library)) || (kind && lower(s.entry->kind) != lower(*kind)) ||
            (status && s.status != *status) || (query && !catalog::matches_words(entry_haystack(*s.entry), *query))) {
            continue;
        }
        if (matched++ >= offset && std::cmp_less(items.size(), limit)) {
            items.push_back(entry_json(s));
        }
    }
    json libraries = json::array();
    for (const catalog::Library& l : snap->scan.libraries) {
        const int count = per_library[l.definition_id + "/" + l.name];
        if (count > 0) {
            libraries.push_back({{"definition_id", l.definition_id}, {"name", l.name}, {"version", l.version},
                                 {"folder", l.root.string()}, {"entries", count}});
        }
    }
    json definitions = json::array();
    for (const catalog::Definition& d : snap->definitions.definitions) {
        std::string reason;
        const auto plugin = catalog::resolve_plugin(d, installed_plugins(), reason);
        json item{{"id", d.id}, {"name", d.name}, {"file", d.file.string()}, {"user", d.user},
                  {"plugin", plugin ? json(plugin->name) : json(nullptr)}};
        if (!plugin) {
            item["plugin_missing"] = reason;
        }
        definitions.push_back(std::move(item));
    }
    json errors = json::array();
    for (const catalog::DefinitionError& e : snap->definitions.errors) {
        errors.push_back({{"file", e.file.string()}, {"error", e.error}});
    }
    json out{{"ok", true},
             {"count", matched},
             {"returned", items.size()},
             {"total", states.size()},
             {"by_status", per_status},
             {"entries", std::move(items)},
             {"libraries", std::move(libraries)},
             {"definitions", std::move(definitions)},
             {"definition_errors", std::move(errors)},
             {"notes", snap->scan.notes}};
    if (snap->definitions.definitions.empty()) {
        out["note"] = "No instrument definitions are installed. Shipped ones live in assets/instrument-definitions; "
                      "your own go in " + plugins::catalog::user_definition_dir().string() + ".";
    }
    return {std::move(out), false};
}

PresetsToolResult instrument_load(const json& args, PresetsContext& ctx) {
    std::string why;
    const auto found = find_entry(args, ctx, why);
    if (!found) {
        return fail(why);
    }
    std::string bad;
    const auto track_arg = int_arg(args, "track_id", 0, 0xFFFFFFFFLL, bad);
    const bool open = bool_arg(args, "open_editor", bad).value_or(true);
    const auto track_name = text_arg(args, "track_name", bad);
    if (!bad.empty()) {
        return fail(bad);
    }
    const catalog::EntryState& s = found->state;
    const catalog::Entry& e = *s.entry;
    if (s.status == "unavailable") {
        return fail(e.name + " cannot be loaded here: " + s.reason);
    }
    if (s.status == "ready") {
        json apply_args = json::object();
        if (track_arg) {
            apply_args["track_id"] = *track_arg;
        }
        if (track_name) {
            apply_args["track_name"] = *track_name;
        }
        const auto preset_file = core::preset_file_for_id(s.preset_id);
        const core::PresetLibraryEntry preset = core::read_preset_header(preset_file);
        const auto applied = apply_preset(preset, apply_args, ctx, why);
        if (!applied) {
            return fail(why);
        }
        json out = applied_json(*applied, preset, ctx);
        out["entry_id"] = e.id;
        out["status"] = "ready";
        out["loaded"] = true;
        return {std::move(out), false};
    }
    // needs_capture: the plugin goes on a track, the person loads the file in it once.
    const core::ProjectModel& project = ctx.bus.model();
    std::uint32_t track = 0;
    if (track_arg && *track_arg != 0) {
        track = static_cast<std::uint32_t>(*track_arg);
        const core::TrackModel* t = project.find_track(track);
        if (t == nullptr || t->kind != core::TrackCategory::Instrument) {
            return fail(t == nullptr ? "there is no track " + std::to_string(track)
                                     : "track " + std::to_string(track) + " is not an instrument track");
        }
        if (t->frozen) {
            return fail("track " + std::to_string(track) + " is frozen: unfreeze it first");
        }
        if (!t->instrument.has_value() || t->instrument->plugin_id != s.plugin_id) {
            if (!ctx.bus.install_device(track, -1, s.plugin_id, {}, "", "Load Plugin: " + s.plugin_name)) {
                return fail("the plugin could not be put on track " + std::to_string(track));
            }
        }
    } else {
        const std::string name = track_name.value_or(e.fields.contains("instrument") ? e.fields.at("instrument") : e.name);
        const auto created = ctx.bus.install_device(0, -1, s.plugin_id, {}, "", "Load Plugin: " + s.plugin_name, name);
        if (!created) {
            return fail("a track for the plugin could not be created");
        }
        track = *created;
    }
    // The state the plugin starts with, to tell later whether the person loaded something.
    if (audio::AudioDevice* dev = live_device(ctx.engine, track, -1); dev != nullptr && dev->has_state_stream()) {
        ctx.pending_captures[{track, -1}] = audio::save_device_state(*dev).size();
    } else {
        ctx.pending_captures[{track, -1}] = 0;
    }
    std::string editor = "not opened: no application window in this session";
    if (open && ctx.open_editor) {
        editor = ctx.open_editor(track, -1, true)
                     ? "opened"
                     : "not opened yet: the plugin is still loading (plugin_open_editor opens it once it has)";
    } else if (!open) {
        editor = "not opened (open_editor: false)";
    }
    const catalog::Definition* def = definition_of(*found->snapshot, e.definition_id);
    const auto* m = slot_model(ctx.bus.model(), track, -1);
    return {json{{"ok", true},
                 {"loaded", false},
                 {"status", "needs_capture"},
                 {"entry_id", e.id},
                 {"name", e.name},
                 {"track_id", track},
                 {"slot_index", -1},
                 {"instance_id", m != nullptr && m->has_value() ? json((*m)->instance_id) : json(nullptr)},
                 {"plugin_id", s.plugin_id},
                 {"plugin_name", s.plugin_name},
                 {"file", e.file.string()},
                 {"windows_file", e.windows_file},
                 {"editor", editor},
                 {"steps", load_steps(def, e, s.plugin_name)},
                 {"why", "Baccan cannot load a file inside " + s.plugin_name +
                         ": a person loads it once, then the capture saves it as a preset that loads in one step."},
                 {"next", {{"tool", "instrument_capture"}, {"arguments", {{"entry_id", e.id}, {"track_id", track}}}}}},
            false};
}

PresetsToolResult instrument_capture(const json& args, PresetsContext& ctx) {
    std::string why;
    const auto found = find_entry(args, ctx, why);
    if (!found) {
        return fail(why);
    }
    std::string bad;
    const auto track_arg = int_arg(args, "track_id", 1, 0xFFFFFFFFLL, bad);
    const auto name_arg = text_arg(args, "name", bad);
    const bool force = bool_arg(args, "force", bad).value_or(false);
    if (!bad.empty()) {
        return fail(bad);
    }
    if (!track_arg) {
        return fail("track_id is required: the track where the instrument was loaded (instrument_load says it)");
    }
    const auto track = static_cast<std::uint32_t>(*track_arg);
    const catalog::EntryState& s = found->state;
    const catalog::Entry& e = *s.entry;
    if (s.plugin_id.empty()) {
        return fail(e.name + " cannot be captured here: " + s.reason);
    }
    const auto* m = slot_model(ctx.bus.model(), track, -1);
    if (m == nullptr) {
        return fail("there is no track " + std::to_string(track));
    }
    if (!m->has_value() || (*m)->plugin_id != s.plugin_id) {
        return fail("track " + std::to_string(track) + "'s instrument is not " + s.plugin_name +
                    ": instrument_load puts it there");
    }
    if (ctx.engine.graph().is_slot_loading(track, -1)) {
        return fail(s.plugin_name + " is still loading; ask again in a moment");
    }
    audio::AudioDevice* dev = live_device(ctx.engine, track, -1);
    if (dev == nullptr) {
        return fail(s.plugin_name + " is not running on track " + std::to_string(track));
    }
    core::PresetMeta meta;
    if (!parse_preset_info(args, meta, why)) {
        return fail(why);
    }
    core::UserPresetData data = audio::capture_user_preset(*dev, s.plugin_id, "", ctx.bus.device_params(track, -1));
    const auto pending = ctx.pending_captures.find({track, -1});
    const bool unchecked = pending == ctx.pending_captures.end() || pending->second == 0;
    const std::size_t state_bytes = data.state_b64.size() / 4 * 3;
    if (!force && pending != ctx.pending_captures.end() && pending->second > 0 &&
        audio::save_device_state(*dev).size() == pending->second) {
        return fail(s.plugin_name + "'s state is the same size as when instrument_load put it there: it looks like "
                    "nothing was loaded yet. Load " + e.file.filename().string() + " in the plugin, then capture again "
                    "(force: true captures anyway)");
    }
    // What the catalogue knows, unless the caller said otherwise.
    const auto field = [&e](const char* key) { return e.fields.contains(key) ? e.fields.at(key) : std::string{}; };
    const auto fill = [](std::string& dst, const std::string& value) {
        if (dst.empty()) {
            dst = value;
        }
    };
    fill(meta.library, e.library);
    fill(meta.instrument, field("instrument").empty() ? e.name : field("instrument"));
    fill(meta.articulation, field("articulation"));
    fill(meta.family, field("family"));
    fill(meta.category, field("category"));
    fill(meta.plugin_name, s.plugin_name);
    meta.catalogue_entry = e.id;
    meta.source_file = e.file.string();
    if (meta.tags.empty()) {
        meta.tags = e.tags;
        meta.tags.push_back(e.kind);
    }
    data.name = name_arg.value_or(e.library + " - " + e.name);
    data.meta = std::move(meta);
    std::string error;
    const fs::path file = core::save_user_preset(data, &error);
    if (file.empty()) {
        return fail(error.empty() ? "the preset could not be written" : error);
    }
    ctx.pending_captures.erase({track, -1});
    const core::PresetLibraryEntry saved = core::read_preset_header(file);
    json warning = nullptr;
    if (unchecked && dev->has_state_stream() && !force) {
        warning = "Baccan could not tell whether anything was loaded: it has nothing to compare with "
                  "(instrument_load did not run on this track of this project, or the plugin was still "
                  "starting then and its window was not opened with plugin_open_editor). Check by playing "
                  "the preset; capture again after loading the file if it is empty.";
    }
    return {json{{"ok", true},
                 {"warning", warning},
                 {"preset_id", saved.id},
                 {"name", saved.name},
                 {"entry_id", e.id},
                 {"path", file.string()},
                 {"state_bytes", state_bytes},
                 {"info", core::preset_meta_to_json(saved.meta)},
                 {"note", "Baccan cannot see inside the plugin: this preset holds whatever it had loaded now."}},
            false};
}

} // namespace

bool parse_preset_info(const json& args, core::PresetMeta& meta, std::string& error) {
    const auto it = args.find("info");
    if (it == args.end() || it->is_null()) {
        meta = {};
        return true;
    }
    return core::preset_meta_from_json(*it, meta, &error, true);
}

void append_presets_tools(json& tools) {
    const json text{{"type", "string"}};
    const auto tool = [&tools](const char* name, const char* description, json properties, json required) {
        tools.push_back(json{
            {"name", name},
            {"description", description},
            {"inputSchema",
             {{"type", "object"}, {"required", std::move(required)}, {"properties", std::move(properties)}}},
        });
    };
    const auto described = [](const char* type, const char* what) { return json{{"type", type}, {"description", what}}; };
    const json info = described("object",
        "What helps composing: description, category, tags (list), instrument, articulation, family, library, "
        "range_low / range_high (MIDI notes), keyswitches ([{note, name}]), controllers ([{cc, name}])");
    const json preset_id = described("string", "A saved preset, as preset_library lists it (\"<plugin>/<name>\")");
    const json plugin_id = described("string", "With name: the plugin whose preset is meant");
    const json name = described("string", "With plugin_id: the preset's name");
    tool("preset_library",
         "Lists the presets saved for every plugin (built-in, CLAP, VST3, Windows plugins through yabridge) without "
         "loading any: name, plugin, what it is for (info), and whether it can be used here (available, else "
         "reason: plugin not installed, its scan failed, or the file it was made from is gone). Filters: query (words "
         "in name, plugin, description, category, instrument, articulation, tags), plugin_id, category, tag, "
         "library, available_only.",
         json{{"query", described("string", "Words that must all appear (any case), e.g. \"violins spiccato\"")},
              {"plugin_id", described("string", "Only presets of this plugin")},
              {"category", described("string", "Only this category")},
              {"tag", described("string", "Only presets with this tag")},
              {"library", described("string", "Only presets made from this library")},
              {"available_only", described("boolean", "Leave out presets that cannot be used here")},
              {"limit", described("integer", "At most this many (default 200)")},
              {"offset", described("integer", "Skip this many matches first")}},
         json::array());
    tool("preset_apply",
         "Puts a saved preset on a track in one step, loading its plugin if the slot does not hold it: one undo step "
         "removes the plugin with the preset again. Instrument presets: omit track_id for a new instrument track, or "
         "give an instrument track. Effect presets: track_id (0: the Master) and optionally slot_index 0..3 (default: "
         "the slot holding the same effect, else the first free one); a slot holding another plugin needs replace. "
         "A slot already holding the plugin gets the preset loaded into it (its parameters undo; the plugin's own "
         "state does not). A preset that cannot be used here is refused with the reason. In the application a "
         "Windows plugin loads in the background: `loading` says so.",
         json{{"preset_id", preset_id},
              {"plugin_id", plugin_id},
              {"name", name},
              {"track_id", described("integer", "Target track; omitted: a new instrument track (instrument presets)")},
              {"slot_index", described("integer", "-1 the instrument slot, 0..3 an insert slot")},
              {"replace", described("boolean", "Swap out another plugin in that insert slot")},
              {"track_name", described("string", "Name of the new track (default: the preset's instrument or name)")}},
         json::array());
    tool("preset_set_info",
         "Changes what a saved preset says about itself (info), keeping its sound. merge (default true) keeps the "
         "fields not given; a field given as null is removed. Unknown fields and wrong types are refused.",
         json{{"preset_id", preset_id}, {"plugin_id", plugin_id}, {"name", name}, {"info", info},
              {"merge", described("boolean", "Keep the fields not given (default true)")}},
         json::array({"info"}));
    tool("preset_delete", "Deletes a saved preset file (from preset_library). Cannot be undone.",
         json{{"preset_id", preset_id}, {"plugin_id", plugin_id}, {"name", name}}, json::array());
    tool("instrument_catalog",
         "Lists the instruments installed for third-party plugins, found by the instrument definitions (shipped and "
         "your own; see definitions): sample-library files with names, library, instrument, articulation, family "
         "and category taken from their paths. status: ready (a saved preset holds it: instrument_load puts it on a "
         "track in one step), needs_capture (instrument_load puts the plugin on a track and says which file to load "
         "in it once; instrument_capture then saves it), unavailable (with the reason). Scans the libraries on first "
         "use; rescan: true looks again.",
         json{{"query", described("string", "Words that must all appear, e.g. \"violins nucleus\"")},
              {"library", described("string", "Only this library")},
              {"kind", described("string", "Only this kind (instrument, snapshot, ...)")},
              {"status", described("string", "ready, needs_capture or unavailable")},
              {"rescan", described("boolean", "Read the definitions and look through the libraries again")},
              {"limit", described("integer", "At most this many (default 100)")},
              {"offset", described("integer", "Skip this many matches first")}},
         json::array());
    tool("instrument_load",
         "Puts a catalogue instrument on a track. Ready: its saved preset is applied in one step (as preset_apply). "
         "Needs capture: the plugin goes on the track (a new one without track_id), its window opens when there is "
         "one, and the reply gives the file to load in it and the steps for the person; call instrument_capture "
         "after. Unavailable: refused with the reason.",
         json{{"entry_id", described("string", "From instrument_catalog")},
              {"track_id", described("integer", "An instrument track; omitted: a new one")},
              {"track_name", described("string", "Name of the new track")},
              {"open_editor", described("boolean", "Open the plugin's window when it needs capture (default true)")}},
         json::array({"entry_id"}));
    tool("instrument_capture",
         "Saves what the plugin on a track holds now as the preset of a catalogue entry, with the entry's library, "
         "instrument, articulation, family, category and file filled in (info adds or overrides). From then on the "
         "entry is ready. Refused while the plugin loads, when the track's instrument is not the entry's plugin, and "
         "when the plugin's state still has the size it had at instrument_load, or, if the plugin was still "
         "starting then, when plugin_open_editor first opened it (nothing loaded yet; force: true captures "
         "anyway). When nothing could be compared the reply carries a warning.",
         json{{"entry_id", described("string", "From instrument_catalog")},
              {"track_id", described("integer", "The track instrument_load used")},
              {"name", described("string", "Preset name (default \"<library> - <entry name>\")")},
              {"info", info},
              {"force", described("boolean", "Capture even if nothing seems to have been loaded")}},
         json::array({"entry_id", "track_id"}));
}

bool is_presets_tool(std::string_view name) noexcept {
    return name == "preset_library" || name == "preset_apply" || name == "preset_set_info" ||
           name == "preset_delete" || name == "instrument_catalog" || name == "instrument_load" ||
           name == "instrument_capture";
}

PresetsToolResult call_presets_tool(const std::string& name, const json& args, PresetsContext& ctx) {
    if (name == "preset_library") {
        return preset_library(args);
    }
    if (name == "preset_apply") {
        return preset_apply(args, ctx);
    }
    if (name == "preset_set_info") {
        return preset_set_info(args);
    }
    if (name == "preset_delete") {
        return preset_delete(args);
    }
    if (name == "instrument_catalog") {
        return instrument_catalog(args, ctx);
    }
    if (name == "instrument_load") {
        return instrument_load(args, ctx);
    }
    if (name == "instrument_capture") {
        return instrument_capture(args, ctx);
    }
    return fail("unknown tool " + name);
}

json build_resource_preset_library() {
    return preset_library(json{{"limit", 5000}}).content;
}

json build_resource_instrument_catalog(plugins::catalog::Service& catalog) {
    const auto snap = catalog.get(false);
    const auto states = catalog::entry_states(*snap, installed_plugins(), core::scan_preset_library());
    std::map<std::string, int> per_status;
    std::map<std::string, std::map<std::string, int>> per_library;
    for (const catalog::EntryState& s : states) {
        per_status[s.status] += 1;
        per_library[s.entry->definition_id + "/" + s.entry->library][s.status] += 1;
    }
    json libraries = json::array();
    for (const catalog::Library& l : snap->scan.libraries) {
        const auto it = per_library.find(l.definition_id + "/" + l.name);
        if (it != per_library.end()) {
            libraries.push_back({{"definition_id", l.definition_id}, {"name", l.name}, {"version", l.version},
                                 {"by_status", it->second}});
        }
    }
    json definitions = json::array();
    for (const catalog::Definition& d : snap->definitions.definitions) {
        definitions.push_back({{"id", d.id}, {"name", d.name}, {"description", d.description},
                               {"plugin_names", d.plugin_names}, {"file", d.file.string()}, {"user", d.user}});
    }
    json errors = json::array();
    for (const catalog::DefinitionError& e : snap->definitions.errors) {
        errors.push_back({{"file", e.file.string()}, {"error", e.error}});
    }
    return json{{"entries", states.size()},
                {"by_status", per_status},
                {"libraries", std::move(libraries)},
                {"definitions", std::move(definitions)},
                {"definition_errors", std::move(errors)},
                {"user_folder", plugins::catalog::user_definition_dir().string()},
                {"note", "instrument_catalog lists and searches the entries"}};
}

} // namespace baccan::ai

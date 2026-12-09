#include "ai/mcp_player.hpp"

#include "core/device_gesture.hpp"
#include "core/sound_library.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <optional>
#include <set>
#include <system_error>
#include <tuple>

#include <limits>
#include <map>

namespace baccan::ai {

using nlohmann::json;
namespace player = audio::player;

namespace {

constexpr int kDefaultWaitMs = 30000;
constexpr int kMaxWaitMs = 600000;

PlayerToolResult fail(std::string why) {
    return {json{{"ok", false}, {"error", std::move(why)}}, true};
}

std::string lower(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

/// A text argument; nullopt when absent. `bad` is set when it is there but not a string.
std::optional<std::string> text(const json& args, const char* key, std::string& bad) {
    const auto it = args.find(key);
    if (it == args.end() || it->is_null()) {
        return std::nullopt;
    }
    if (!it->is_string()) {
        bad = std::string(key) + " must be a string";
        return std::nullopt;
    }
    return it->get<std::string>();
}

/// A whole number from 0 to `most`; nullopt when absent.
std::optional<std::int64_t> whole(const json& args, const char* key, std::int64_t most, std::string& bad) {
    const auto it = args.find(key);
    if (it == args.end() || it->is_null()) {
        return std::nullopt;
    }
    if (it->is_number_integer() && it->get<std::int64_t>() >= 0 && it->get<std::int64_t>() <= most) {
        return it->get<std::int64_t>();
    }
    bad = std::string(key) + " must be a whole number from 0 to " + std::to_string(most);
    return std::nullopt;
}

std::filesystem::path absolute(const std::string& given) {
    std::error_code ec;
    const std::filesystem::path file = std::filesystem::absolute(given, ec);
    return ec ? std::filesystem::path(given) : file;
}

const char* setup_state_name(core::SoundSetup::State state) {
    switch (state) {
    case core::SoundSetup::State::Idle: return "idle";
    case core::SoundSetup::State::Running: return "running";
    case core::SoundSetup::State::Done: return "done";
    case core::SoundSetup::State::Failed: return "failed";
    case core::SoundSetup::State::Cancelled: return "cancelled";
    }
    return "idle";
}

json setup_status_json(const core::SoundSetup::Status& s) {
    json out{{"state", setup_state_name(s.state)}, {"job", s.job}};
    if (s.state == core::SoundSetup::State::Idle) {
        return out;
    }
    out["library_id"] = s.id;
    out["name"] = s.folder;
    out["destination"] = s.destination.string();
    out["seconds"] = s.seconds;
    if (s.state == core::SoundSetup::State::Running) {
        out["phase"] = s.phase;
        out["bytes"] = s.bytes;
        out["total_bytes"] = s.total;
    } else {
        out["message"] = s.message;
        out["already_installed"] = s.already_installed;
    }
    return out;
}

PlayerToolResult sound_tool(const std::string& name, const json& args, PlayerContext& ctx) {
    core::SoundSetup& setup = ctx.setup;
    if (name == "player_sound_downloads") {
        const core::SoundDownloadList listing = setup.list();
        if (!listing.error.empty()) {
            return fail(listing.error);
        }
        json libraries = json::array();
        for (const core::SoundDownload& lib : listing.libraries) {
            libraries.push_back(json{{"id", lib.id},
                                     {"name", lib.folder},
                                     {"state", core::sound_download_state_name(lib.state)},
                                     {"authors", lib.authors},
                                     {"licence", lib.licence},
                                     {"source", lib.source},
                                     {"version", lib.version},
                                     {"download_bytes", lib.archive_bytes},
                                     {"unpacked_bytes", lib.unpacked_bytes},
                                     {"disk_space_needed_bytes", lib.archive_bytes + lib.unpacked_bytes},
                                     {"programs", lib.programs}});
        }
        return {json{{"ok", true},
                     {"packs_folder", listing.packs.string()},
                     {"libraries", std::move(libraries)},
                     {"install", setup_status_json(setup.status())}},
                false};
    }
    if (name == "player_sound_install") {
        std::string bad;
        const auto id = text(args, "library_id", bad);
        const auto archive = text(args, "archive", bad);
        if (!bad.empty()) {
            return fail(bad);
        }
        if (!id.has_value() || id->empty()) {
            return fail("library_id is required (see player_sound_downloads)");
        }
        const auto consent = args.find("consent");
        if (consent == args.end() || !consent->is_boolean() || !consent->get<bool>()) {
            return fail("consent must be true: the person has agreed to download and install this library "
                        "(its size, licence and folder are listed by player_sound_downloads)");
        }
        std::optional<std::filesystem::path> file;
        if (archive.has_value() && !archive->empty()) {
            file = absolute(*archive);
        }
        if (std::string why = setup.start(*id, file); !why.empty()) {
            return fail(std::move(why));
        }
        json reply = setup_status_json(setup.status());
        reply["ok"] = true;
        if (reply["state"] == "running") {
            reply["message"] = "Installing in the background: follow it with player_sound_status; the library "
                               "appears in player_library once it is done";
        }
        return {std::move(reply), false};
    }
    if (name == "player_sound_status") {
        json reply = setup_status_json(setup.status());
        reply["ok"] = true;
        return {std::move(reply), false};
    }
    if (name != "player_sound_cancel") {
        return fail("Unknown tool " + name);
    }
    if (!setup.cancel()) {
        return fail("No sound library is being installed");
    }
    json reply = setup_status_json(setup.status());
    reply["ok"] = true;
    reply["message"] = "Stopping; the temporary files are removed and nothing is installed";
    return {std::move(reply), false};
}

core::LibraryScan scan(const PlayerContext& ctx, const std::optional<std::string>& folder) {
    if (folder.has_value()) {
        return core::scan_sound_folders({absolute(*folder)});
    }
    return core::scan_sound_folders(ctx.folders ? ctx.folders() : core::default_sound_folders());
}

json item_json(const core::LibraryItem& item) {
    return json{{"name", item.name},
                {"file", item.file_name},
                {"catalogued", item.catalogued},
                {"library", item.library},
                {"category", item.category},
                {"format", item.sfz ? "sfz" : "pack"},
                {"path", item.path.string()},
                {"instrument_id", item.instrument_id}};
}

json sound_json(const core::SoundReference& s) {
    json presets = json::array();
    for (const core::InstrumentPreset& p : s.presets) {
        presets.push_back(p.name);
    }
    return json{{"name", s.instrument_name},   {"format", s.origin},        {"pack_id", s.pack_id},
                {"pack_name", s.pack_name},    {"pack_version", s.pack_version},
                {"instrument_id", s.instrument_id}, {"category", s.category}, {"path", s.path},
                {"authors", s.authors},        {"source", s.source},        {"source_version", s.source_version},
                {"licence", s.licence},        {"requests", s.requests},    {"not_reproduced", s.notes},
                {"presets", std::move(presets)}};
}

PlayerToolResult status_result(const PlayerContext& ctx, const player::Status& s) {
    constexpr const char* kStates[] = {"idle", "loading", "done", "failed"};
    json out{{"ok", s.state != player::State::Failed},
             {"state", kStates[static_cast<int>(s.state)]},
             {"job", s.job},
             {"track_id", s.track_id},
             {"message", s.message}};
    if (s.state == player::State::Loading) {
        out["progress"] = ctx.service.progress();
    }
    if (s.state == player::State::Failed) {
        out["error"] = s.message;
    }
    if (s.state == player::State::Done) {
        out["zones"] = s.zones;
        out["memory_mb"] = static_cast<double>(s.memory_bytes) / 1.0e6;
        out["seconds"] = s.seconds;
        const core::TrackModel* t = ctx.bus.model().find_track(s.track_id);
        if (t != nullptr && t->instrument.has_value() && t->instrument->sound.has_value()) {
            out["instance_id"] = t->instrument->instance_id;
            out["sound"] = sound_json(*t->instrument->sound);
        }
    }
    return {std::move(out), s.state == player::State::Failed};
}

PlayerToolResult load(const json& args, PlayerContext& ctx) {
    std::string bad;
    const auto path = text(args, "path", bad);
    const auto instrument = text(args, "instrument_id", bad);
    const auto name = text(args, "name", bad);
    const auto folder = text(args, "folder", bad);
    const auto track = whole(args, "track_id", 0xFFFFFFFELL, bad);
    const auto wait = whole(args, "wait_ms", kMaxWaitMs, bad);
    if (!bad.empty()) {
        return fail(bad);
    }
    if (path.has_value() == name.has_value()) {
        return fail("Give either path (a pack folder or an .sfz file) or name (an instrument of the sound folders)");
    }
    player::Source source;
    if (path.has_value()) {
        source = {absolute(*path), instrument.value_or("")};
        std::error_code ec;
        if (std::filesystem::is_directory(source.path, ec) && source.instrument_id.empty()) {
            return fail("A pack needs instrument_id (player_library lists them)");
        }
    } else {
        const core::LibraryScan library = scan(ctx, folder);
        const std::string wanted = lower(*name);
        std::vector<const core::LibraryItem*> exact;
        std::vector<const core::LibraryItem*> partial;
        for (const core::LibraryItem& item : library.items) {
            // The shown name or the SFZ file's own.
            const std::string have = lower(item.name);
            const std::string file = lower(item.file_name);
            if (have == wanted || file == wanted) {
                exact.push_back(&item);
            } else if (have.find(wanted) != std::string::npos || file.find(wanted) != std::string::npos) {
                partial.push_back(&item);
            }
        }
        const auto& found = exact.empty() ? partial : exact;
        if (found.size() != 1) {
            json candidates = json::array();
            for (std::size_t i = 0; i < found.size() && i < 20; ++i) {
                candidates.push_back(item_json(*found[i]));
            }
            return {json{{"ok", false},
                         {"error", found.empty() ? "No instrument has that name" : "Several instruments match: give path"},
                         {"candidates", std::move(candidates)}},
                    true};
        }
        source = {found.front()->path, found.front()->instrument_id};
    }
    const player::Status started = ctx.service.start(static_cast<std::uint32_t>(track.value_or(0)), source);
    if (started.state == player::State::Loading) {
        (void)ctx.service.wait(std::chrono::milliseconds(wait.value_or(kDefaultWaitMs)));
    }
    return status_result(ctx, ctx.service.status());
}

} // namespace

void append_player_tools(json& tools) {
    const json text_type{{"type", "string"}};
    const json integer{{"type", "integer"}};
    const json track{{"type", "integer"}, {"description", "A track whose instrument is baccan.player"}};
    const auto tool = [&](const char* name, const char* description, json properties, json required) {
        tools.push_back(json{
            {"name", name},
            {"description", description},
            {"inputSchema",
             {{"type", "object"}, {"required", std::move(required)}, {"properties", std::move(properties)}}},
        });
    };
    tool("player_library",
         "Lists the instruments of the sound folders (sound packs and SFZ programs) the preset player (shown as Baciccia) can load, their "
         "categories with how many each holds, and the packs that were refused with the reason. category: only that "
         "category (e.g. Piano). query: words to match in the name, file name, category or library. folder: look in "
         "this folder instead. Broken and redundant programs the sound catalogue leaves out are counted in hidden.",
         json{{"query", text_type}, {"category", text_type}, {"folder", text_type}, {"limit", integer},
              {"offset", integer}},
         json::array());
    tool("player_load",
         "Loads an instrument into the preset player (shown as Baciccia) as one undo step: path (a pack folder with instrument_id, or an "
         ".sfz file) or name (from player_library). Without track_id a new player track is created. Returns the "
         "sound's authors, source, licence, the authors' requests and what could not be reproduced.",
         json{{"path", text_type},
              {"instrument_id", text_type},
              {"name", text_type},
              {"folder", text_type},
              {"track_id", {{"type", "integer"}, {"description", "A baccan.player track; omitted or 0: new"}}},
              {"wait_ms", integer}},
         json::array());
    tool("player_cancel", "Gives up the instrument load that is running.", json::object(), json::array());
    tool("player_status", "The state of a player_load (loading, done, failed): the one numbered job, or the latest.",
         json{{"job", integer}}, json::array());
    tool("player_load_preset",
         "Applies one of the loaded instrument's own presets (listed by player_load and baccan://player/credits). The "
         "player's factory presets use plugin_load_preset.",
         json{{"track_id", track}, {"name", text_type}}, json::array({"track_id", "name"}));
    tool("player_sound_downloads",
         "Lists the verified, freely licensed sound libraries Baciccia can download and install (nothing is "
         "downloaded): id, name, authors, licence, source, download size, disk space needed, and state "
         "(available, installed, or conflict when a folder of that name holds something else). Also the "
         "install that is running or ended last.",
         json::object(), json::array());
    tool("player_sound_install",
         "Downloads one library from player_sound_downloads over HTTPS (or reads a local ZIP), checks its size and "
         "SHA-256, unpacks it with its credits into the sound packs folder, and returns at once; follow it with "
         "player_sound_status. It writes files to the user's data folder, not the project, so it is not an undo "
         "step: delete the library's folder to remove it. Needs Python 3.",
         json{{"library_id", {{"type", "string"}, {"description", "The id from player_sound_downloads"}}},
              {"consent",
               {{"type", "boolean"},
                {"description", "Must be true: the person agreed to this download, its size and its licence"}}},
              {"archive",
               {{"type", "string"},
                {"description", "Optional local ZIP of the same library (checked against the same SHA-256) "
                                "instead of downloading it"}}}},
         json::array({"library_id", "consent"}));
    tool("player_sound_status",
         "The sound library install that is running (phase, bytes so far) or ended last (done, failed with the "
         "reason, or cancelled).",
         json::object(), json::array());
    tool("player_sound_cancel",
         "Stops the sound library install that is running; its temporary files are removed and nothing is installed.",
         json::object(), json::array());
    tool("player_open_editor",
         "Shows the player window (Baciccia) of a track (needs the app window). view: sound, map, about, downloads "
         "(the Get sounds window, see player_sound_downloads), or a category (e.g. Piano) for the browser to list.",
         json{{"track_id", track}, {"view", text_type}}, json::array({"track_id"}));
}

bool is_player_tool(std::string_view name) noexcept {
    return name.starts_with("player_");
}

PlayerToolResult call_player_tool(const std::string& name, const json& arguments, PlayerContext& ctx) {
    const json args = arguments.is_object() ? arguments : json::object();
    std::string bad;
    if (name == "player_library") {
        const auto query = text(args, "query", bad);
        const auto folder = text(args, "folder", bad);
        const auto category = text(args, "category", bad);
        const auto limit = whole(args, "limit", static_cast<std::int64_t>(core::kLibraryMaxItems), bad);
        const auto offset = whole(args, "offset", static_cast<std::int64_t>(core::kLibraryMaxItems), bad);
        if (!bad.empty()) {
            return fail(bad);
        }
        const core::LibraryScan library = scan(ctx, folder);
        const std::string needle = lower(query.value_or(""));
        json items = json::array();
        std::size_t matching = 0;
        std::map<std::string, std::size_t> counts;
        for (const core::LibraryItem& item : library.items) {
            if (!item.category.empty()) {
                ++counts[item.category];
            }
            if (category.has_value() && lower(item.category) != lower(*category)) {
                continue;
            }
            if (lower(item.name + " " + item.file_name + " " + item.category + " " + item.library).find(needle) !=
                std::string::npos) {
                const auto first = static_cast<std::size_t>(offset.value_or(0));
                const std::size_t at = matching++;
                if (at >= first && at - first < static_cast<std::size_t>(limit.value_or(200))) {
                    items.push_back(item_json(item));
                }
            }
        }
        json refused = json::array();
        for (const auto& [path, why] : library.refused) {
            refused.push_back(json{{"path", path.string()}, {"reason", why}});
        }
        // The catalogue's kinds first, in the order the player shows them, then the others.
        json categories = json::array();
        for (const core::CatalogCategory& c : core::SoundCatalog::builtin().categories()) {
            if (const auto it = counts.find(c.name); it != counts.end()) {
                categories.push_back(json{{"name", it->first}, {"count", it->second}});
                counts.erase(it);
            }
        }
        for (const auto& [name_of, count] : counts) {
            categories.push_back(json{{"name", name_of}, {"count", count}});
        }
        const bool cut = static_cast<std::size_t>(offset.value_or(0)) + items.size() < matching;
        return {json{{"ok", true},
                     {"count", matching},
                     {"categories", std::move(categories)},
                     {"hidden", library.hidden},
                     {"items", std::move(items)},
                     {"refused", std::move(refused)},
                     {"truncated", cut || library.truncated}},
                false};
    }
    if (name == "player_load") {
        return load(args, ctx);
    }
    if (name.starts_with("player_sound_")) {
        return sound_tool(name, args, ctx);
    }
    if (name == "player_cancel") {
        if (!ctx.service.busy()) {
            return fail("No load is running");
        }
        ctx.service.cancel();
        const player::Status& stopped = ctx.service.status();
        return {json{{"ok", true},
                     {"state", "cancelled"},
                     {"job", stopped.job},
                     {"track_id", stopped.track_id},
                     {"message", "The load was given up; the track keeps what it had"}},
                false};
    }
    if (name == "player_status") {
        ctx.service.poll();
        const auto job = whole(args, "job", std::numeric_limits<std::int64_t>::max(), bad);
        if (!bad.empty()) {
            return fail(bad);
        }
        if (!job.has_value()) {
            return status_result(ctx, ctx.service.status());
        }
        const auto found = ctx.service.status_of(static_cast<std::uint64_t>(*job));
        if (!found.has_value()) {
            return fail("No load with job " + std::to_string(*job) + " (the latest is " +
                        std::to_string(ctx.service.status().job) + ")");
        }
        return status_result(ctx, *found);
    }
    const auto track = whole(args, "track_id", 0xFFFFFFFELL, bad);
    if (!bad.empty() || !track.has_value()) {
        return fail(bad.empty() ? "track_id is required" : bad);
    }
    const auto id = static_cast<std::uint32_t>(*track);
    const core::TrackModel* t = ctx.bus.model().find_track(id);
    if (t == nullptr || !t->instrument.has_value() || !core::is_player(*t->instrument)) {
        return fail("track_id must name a track with the preset player (Baciccia, baccan.player)");
    }
    if (name == "player_load_preset") {
        const auto wanted = text(args, "name", bad);
        if (!bad.empty() || !wanted.has_value()) {
            return fail(bad.empty() ? "name is required" : bad);
        }
        if (t->instrument->sound.has_value()) {
            for (const core::InstrumentPreset& p : t->instrument->sound->presets) {
                if (lower(p.name) == lower(*wanted)) {
                    const std::string label = p.name;
                    const auto params = p.params;
                    if (!core::set_device_params_gesture(ctx.bus, id, -1, params, "Load Preset", false)) {
                        return fail("The preset could not be applied (is the track frozen?)");
                    }
                    return {json{{"ok", true}, {"track_id", id}, {"preset", label}}, false};
                }
            }
        }
        return fail("The loaded instrument has no preset with that name");
    }
    if (name == "player_open_editor") {
        const std::string view = text(args, "view", bad).value_or("");
        const bool category = view == "Other sounds" || core::SoundCatalog::builtin().category(view) != nullptr;
        if (!bad.empty() || (!view.empty() && view != "sound" && view != "map" && view != "about" &&
                             view != "downloads" && !category)) {
            return fail("view must be sound, map, about, downloads or a category listed by player_library");
        }
        if (!ctx.open_editor) {
            return fail("The player window needs the application window");
        }
        ctx.open_editor(id, view);
        return {json{{"ok", true}, {"track_id", id}}, false};
    }
    return fail("Unknown player tool");
}

json build_resource_player_map(const core::ProjectModel& project) {
    json players = json::array();
    for (const core::TrackModel& track : project.tracks) {
        if (!track.instrument.has_value() || !core::is_player(*track.instrument)) {
            continue;
        }
        json zones = json::array();
        for (const core::SampleSlotModel& s : track.instrument->slots()) {
            zones.push_back(json{{"zone_id", s.slot},
                                 {"name", s.name},
                                 {"key_low", s.zone.key_low},
                                 {"key_high", s.zone.key_high},
                                 {"root_key", s.zone.root_key},
                                 {"velocity_low", s.zone.velocity_low},
                                 {"velocity_high", s.zone.velocity_high},
                                 {"frames", s.buffer != nullptr ? s.buffer->frame_count() : 0}});
        }
        const auto& sound = track.instrument->sound;
        players.push_back(json{{"track_id", track.track_id},
                               {"instrument", sound.has_value() ? sound->instrument_name : std::string{}},
                               {"zones", std::move(zones)}});
    }
    return json{{"players", std::move(players)}};
}

json build_resource_player_credits(const core::ProjectModel& project) {
    json players = json::array();
    for (const core::TrackModel& track : project.tracks) {
        if (!track.instrument.has_value() || !core::is_player(*track.instrument)) {
            continue;
        }
        json samples = json::array();
        std::set<std::string> listed;
        for (const core::SampleSlotModel& s : track.instrument->slots()) {
            if (listed.insert(s.audio_path).second) {
                samples.push_back(json{{"name", s.name},
                                       {"file", s.audio_path},
                                       {"author", s.credit.author},
                                       {"source", s.credit.source},
                                       {"licence", s.credit.licence},
                                       {"missing", s.missing()}});
            }
        }
        json entry{{"track_id", track.track_id},
                   {"track_name", track.name},
                   {"instance_id", track.instrument->instance_id},
                   {"zones", track.instrument->slots().size()},
                   {"samples", std::move(samples)}};
        entry["sound"] = track.instrument->sound.has_value() ? sound_json(*track.instrument->sound) : json(nullptr);
        players.push_back(std::move(entry));
    }
    return json{{"players", std::move(players)}};
}

} // namespace baccan::ai

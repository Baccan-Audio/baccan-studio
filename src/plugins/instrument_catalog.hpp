#pragma once

#include "core/user_presets.hpp"
#include "plugins/plugin_scanner.hpp"

#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

/// The catalogue of installed instruments (docs/INSTRUMENT_DEFINITIONS.md): which sample libraries
/// and instrument files a third-party plugin can load, read from declarative definition files. No
/// vendor, plugin or folder is known to this code: each definition says where its libraries are listed
/// or kept, which files are instruments, how their names come from their paths, and how the plugin
/// loads one. Shipped definitions live in `assets/instrument-definitions`, a person's own in
/// `<data>/instrument-definitions`; a user file with the id of a shipped one replaces it.
namespace baccan::plugins::catalog {

/// Where a definition finds its libraries.
struct LibrarySource {
    /// "folders": each path (after expansion, `*` allowed in any part) is a library root, named after
    /// its folder. "json_field": each file matching `files` is read only for the text fields
    /// `path_field` (the library root, a Windows path inside a Wine prefix or a Linux one) and
    /// `version_field`; the library is named after the file. Nothing else in those files is read,
    /// kept or shown (they may hold licence data).
    std::string kind;
    std::vector<std::string> paths; ///< folders
    std::string files;              ///< json_field
    std::string path_field;
    std::string version_field;
};

/// Which files of a library are instruments, and how their names derive from their paths.
struct FileRule {
    std::string kind = "instrument"; ///< "instrument", "snapshot", "preset", ...: shown, never interpreted
    std::vector<std::string> include; ///< globs relative to the library root (`**`, `*`, `?`), any case
    std::vector<std::string> exclude;
    std::string base;                 ///< folders below it give `folder_fields` (default: none)
    std::vector<std::string> strip;   ///< regexes removed from the file name in turn; `{library}` = its name
    std::string separator;            ///< splits the stripped name into `name_fields`
    std::vector<std::string> name_fields;   ///< e.g. instrument, articulation
    std::vector<std::string> folder_strip;  ///< regexes removed from each folder name
    std::vector<std::string> folder_fields; ///< e.g. category, family (first folder below `base` first)
    std::vector<std::string> tags;
};

struct LoadMethod {
    std::string method = "manual"; ///< "manual": a person loads the file in the plugin once
    std::vector<std::string> steps;  ///< shown to the person; `{file}` and `{windows_file}` are filled in
};

struct Definition {
    std::string id;
    std::string name;
    std::string description;
    std::vector<std::string> plugin_names; ///< the plugin that loads the files, first installed one wins
    std::string plugin_vendor;             ///< optional: only plugins of this vendor match
    std::vector<LibrarySource> libraries;
    std::vector<FileRule> files;
    LoadMethod load;
    std::filesystem::path file; ///< where the definition was read
    bool user = false;          ///< from the person's own folder
};

struct DefinitionError {
    std::filesystem::path file;
    std::string error;
};

struct Definitions {
    std::vector<Definition> definitions;
    std::vector<DefinitionError> errors;
};

/// Reads every `*.json` of `dirs`, in order: a later file with the id of an earlier one replaces it.
/// `user_dirs` are marked as the person's own. A broken file is reported in `errors`, never fatal.
[[nodiscard]] Definitions load_definitions(const std::vector<std::filesystem::path>& shipped_dirs,
                                           const std::vector<std::filesystem::path>& user_dirs);
/// Parses one definition; nullopt with the reason in `error`.
[[nodiscard]] std::optional<Definition> parse_definition(const nlohmann::json& doc, std::string& error);

/// Shipped definitions next to the executable (installed or in the source tree).
[[nodiscard]] std::vector<std::filesystem::path> shipped_definition_dirs();
/// `<data>/instrument-definitions`.
[[nodiscard]] std::filesystem::path user_definition_dir();

/// What `${...}` expands to.
struct Environment {
    std::filesystem::path home;
    std::vector<std::filesystem::path> wine_prefixes; ///< `${wine_prefix}`: each in turn
    std::filesystem::path data_dir;
};
/// The current user's home, Wine prefixes (as Settings → Plugins finds them) and data folder.
[[nodiscard]] Environment current_environment();

struct Library {
    std::string definition_id;
    std::string name;
    std::string version;
    std::filesystem::path root;
    bool exists = false;
    std::filesystem::path wine_prefix; ///< the prefix whose list named it, or that holds it (else empty)
};

struct Entry {
    std::string id; ///< "<definition id>/<library>/<path in the library>"
    std::string definition_id;
    std::string library;
    std::string library_version;
    std::string kind;
    std::string name; ///< the file name after `strip`
    std::map<std::string, std::string> fields; ///< instrument, articulation, category, family, ...
    std::vector<std::string> tags;
    std::filesystem::path file;
    std::string windows_file; ///< the same file as a Windows plugin in Wine sees it (empty if not in a prefix)
};

struct Scan {
    std::vector<Library> libraries;
    std::vector<Entry> entries;
    std::vector<std::string> notes; ///< e.g. a library that holds more files than are listed
};

/// Finds the libraries and instrument files of every definition. Missing folders give nothing.
[[nodiscard]] Scan scan(const std::vector<Definition>& definitions, const Environment& env);

/// The plugin of a definition among `plugins` (an installed one that scanned fine); nullopt with the
/// reason otherwise.
[[nodiscard]] std::optional<PluginDescriptor> resolve_plugin(const Definition& definition,
                                                             const std::vector<PluginDescriptor>& plugins,
                                                             std::string& reason);

/// `path` as a program in that Wine prefix sees it ("Z:\\mnt\\..."), from the prefix's drive links;
/// empty when no drive reaches it.
[[nodiscard]] std::string windows_path(const std::filesystem::path& path, const std::filesystem::path& prefix);
/// The Linux path of a Windows path inside a prefix; empty when its drive is not linked.
[[nodiscard]] std::filesystem::path linux_path(const std::string& windows, const std::filesystem::path& prefix);

/// True when every word of `query` (any case) is in `haystack`.
[[nodiscard]] bool matches_words(const std::string& haystack, const std::string& query);

/// Why a saved preset cannot be used here (its plugin is missing or failed its scan, or the file it
/// was made from is gone); empty when it can.
[[nodiscard]] std::string preset_unavailable_reason(const core::PresetLibraryEntry& preset,
                                                    const std::vector<PluginDescriptor>& plugins);

/// An entry as a person or a client sees it: whether it is one step away ("ready": a saved preset
/// exists), needs loading once in the plugin and capturing ("needs_capture"), or cannot be used here
/// ("unavailable", with the reason).
struct EntryState {
    const Entry* entry = nullptr;
    std::string status;
    std::string reason;
    std::string plugin_id;
    std::string plugin_name;
    std::string preset_id; ///< the saved preset that holds this instrument ("ready")
};

/// The definitions read, the scan made from them, and when.
struct Snapshot {
    Definitions definitions;
    Scan scan;
    bool scanned = false;
};

[[nodiscard]] std::vector<EntryState> entry_states(const Snapshot& snapshot,
                                                   const std::vector<PluginDescriptor>& plugins,
                                                   const std::vector<core::PresetLibraryEntry>& presets);

/// The catalogue shared by the window and the MCP server. Scans on first use (never at start-up) and
/// when asked to; reading is cheap afterwards. Thread-safe.
class Service {
public:
    using EnvironmentProvider = std::function<Environment()>;
    /// Without a call to this, the catalogue is empty (tests, sessions that did not set it up).
    void configure(std::vector<std::filesystem::path> shipped_dirs, std::vector<std::filesystem::path> user_dirs,
                   EnvironmentProvider environment);
    /// The current snapshot; scanned now when it never was or `rescan` is true.
    [[nodiscard]] std::shared_ptr<const Snapshot> get(bool rescan = false);
    [[nodiscard]] std::vector<std::filesystem::path> user_dirs() const;

private:
    mutable std::mutex mutex_;
    std::vector<std::filesystem::path> shipped_;
    std::vector<std::filesystem::path> user_;
    EnvironmentProvider environment_;
    std::shared_ptr<const Snapshot> snapshot_;
};

} // namespace baccan::plugins::catalog

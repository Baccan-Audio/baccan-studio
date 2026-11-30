#include "plugins/instrument_catalog.hpp"

#include "core/user_presets.hpp"
#include "plugins/wine_plugins.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <set>
#include <system_error>

namespace baccan::plugins::catalog {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::size_t kMaxEntriesPerLibrary = 20000;
constexpr std::size_t kMaxFilesVisited = 400000;
constexpr std::uintmax_t kMaxListFileBytes = 4U << 20;

std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.pop_back();
    }
    std::size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])) != 0) {
        ++i;
    }
    return s.substr(i);
}

std::string regex_escape(const std::string& text) {
    static const std::string kSpecial = R"(\^$.|?*+()[]{})";
    std::string out;
    for (const char c : text) {
        if (kSpecial.find(c) != std::string::npos) {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

/// A glob over '/'-separated relative paths: `**` any folders, `*` and `?` within one name.
std::regex glob_regex(const std::string& glob) {
    std::string re = "^";
    for (std::size_t i = 0; i < glob.size(); ++i) {
        const char c = glob[i];
        if (c == '*' && i + 1 < glob.size() && glob[i + 1] == '*') {
            const bool slash = i + 2 < glob.size() && glob[i + 2] == '/';
            re += slash ? "(?:.*/)?" : ".*";
            i += slash ? 2 : 1;
        } else if (c == '*') {
            re += "[^/]*";
        } else if (c == '?') {
            re += "[^/]";
        } else {
            re += regex_escape(std::string(1, c));
        }
    }
    re += "$";
    return std::regex(re, std::regex::ECMAScript | std::regex::icase);
}

/// The folders of a glob before its first wildcard ("Instruments/**/*.nki" -> "Instruments").
std::string literal_prefix(const std::string& glob) {
    const std::size_t wild = glob.find_first_of("*?[");
    const std::string head = glob.substr(0, wild);
    const std::size_t slash = head.rfind('/');
    return slash == std::string::npos ? std::string{} : head.substr(0, slash);
}

std::vector<std::string> strings(const json& doc, const char* key, std::string& error) {
    std::vector<std::string> out;
    const auto it = doc.find(key);
    if (it == doc.end() || it->is_null()) {
        return out;
    }
    if (it->is_string()) {
        out.push_back(it->get<std::string>());
        return out;
    }
    if (!it->is_array()) {
        error = std::string(key) + " must be text or a list of texts";
        return out;
    }
    for (const json& v : *it) {
        if (!v.is_string()) {
            error = std::string(key) + " must be a list of texts";
            return {};
        }
        out.push_back(v.get<std::string>());
    }
    return out;
}

std::string text(const json& doc, const char* key, std::string& error) {
    const auto it = doc.find(key);
    if (it == doc.end() || it->is_null()) {
        return {};
    }
    if (!it->is_string()) {
        error = std::string(key) + " must be text";
        return {};
    }
    return it->get<std::string>();
}

bool valid_regexes(const std::vector<std::string>& list, std::string& error) {
    for (const std::string& r : list) {
        try {
            std::string probe = r;
            for (std::size_t at = probe.find("{library}"); at != std::string::npos; at = probe.find("{library}")) {
                probe.replace(at, 9, "x");
            }
            (void)std::regex(probe);
        } catch (const std::regex_error&) {
            error = "not a valid regular expression: " + r;
            return false;
        }
    }
    return true;
}

/// Expands `${HOME}`, `${data}` and `${wine_prefix}` (one result per prefix).
std::vector<std::string> expand(const std::string& pattern, const Environment& env) {
    std::string base = pattern;
    const auto replace_all = [](std::string& s, const std::string& from, const std::string& to) {
        for (std::size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) {
            s.replace(at, from.size(), to);
        }
    };
    replace_all(base, "${HOME}", env.home.string());
    replace_all(base, "${data}", env.data_dir.string());
    if (base.find("${") == std::string::npos) {
        return {base};
    }
    std::vector<std::string> out;
    if (base.find("${wine_prefix}") != std::string::npos) {
        for (const fs::path& prefix : env.wine_prefixes) {
            std::string one = base;
            replace_all(one, "${wine_prefix}", prefix.string());
            if (one.find("${") == std::string::npos) {
                out.push_back(one);
            }
        }
    }
    return out; // an unknown variable expands to nothing
}

/// Every existing path matching `pattern`, where any part may hold `*` / `?` (no `**`).
std::vector<fs::path> glob_paths(const std::string& pattern) {
    const fs::path p(pattern);
    if (!p.is_absolute()) {
        return {};
    }
    std::vector<fs::path> current{p.root_path()};
    std::error_code ec;
    for (const fs::path& part : p.relative_path()) {
        const std::string name = part.string();
        std::vector<fs::path> next;
        if (name.find_first_of("*?") == std::string::npos) {
            for (const fs::path& c : current) {
                if (fs::exists(c / part, ec)) {
                    next.push_back(c / part);
                }
            }
        } else {
            const std::regex re = glob_regex(name);
            for (const fs::path& c : current) {
                if (!fs::is_directory(c, ec)) {
                    continue;
                }
                for (const auto& e : fs::directory_iterator(c, fs::directory_options::skip_permission_denied, ec)) {
                    if (std::regex_match(e.path().filename().string(), re)) {
                        next.push_back(e.path());
                    }
                }
            }
        }
        current = std::move(next);
        if (current.empty()) {
            break;
        }
    }
    std::ranges::sort(current);
    return current;
}

std::map<char, fs::path> drive_links(const fs::path& prefix) {
    std::map<char, fs::path> drives;
    std::error_code ec;
    const fs::path dosdevices = prefix / "dosdevices";
    for (const auto& e : fs::directory_iterator(dosdevices, ec)) {
        const std::string n = e.path().filename().string();
        if (n.size() != 2 || n[1] != ':' || std::isalpha(static_cast<unsigned char>(n[0])) == 0) {
            continue;
        }
        const fs::path target = fs::weakly_canonical(e.path(), ec);
        if (!ec && fs::is_directory(target, ec)) {
            drives[static_cast<char>(std::toupper(static_cast<unsigned char>(n[0])))] = target;
        }
    }
    return drives;
}

/// The Wine prefix (among `prefixes`) that holds `file`, else empty.
fs::path prefix_holding(const fs::path& file, const std::vector<fs::path>& prefixes) {
    const std::string f = file.string();
    for (const fs::path& prefix : prefixes) {
        const std::string p = prefix.string();
        if (f.size() > p.size() && f.compare(0, p.size(), p) == 0 && f[p.size()] == '/') {
            return prefix;
        }
    }
    return {};
}

} // namespace

// ---- definitions -------------------------------------------------------------------------------

std::optional<Definition> parse_definition(const json& doc, std::string& error) {
    if (!doc.is_object() || doc.value("format", json("")) != "baccan-instrument-definition") {
        error = "not an instrument definition (format must be \"baccan-instrument-definition\")";
        return std::nullopt;
    }
    if (!doc.contains("format_version") || !doc["format_version"].is_number_integer() ||
        doc["format_version"].get<int>() != 1) {
        error = "format_version must be 1";
        return std::nullopt;
    }
    Definition d;
    d.id = text(doc, "id", error);
    d.name = text(doc, "name", error);
    d.description = text(doc, "description", error);
    if (!error.empty()) {
        return std::nullopt;
    }
    if (d.id.empty() || d.id.find_first_of("/\\ ") != std::string::npos) {
        error = "id must be a word without spaces or slashes";
        return std::nullopt;
    }
    if (d.name.empty()) {
        d.name = d.id;
    }
    const json plugin = doc.value("plugin", json::object());
    if (!plugin.is_object()) {
        error = "plugin must be an object with names (and optionally vendor)";
        return std::nullopt;
    }
    d.plugin_names = strings(plugin, "names", error);
    d.plugin_vendor = text(plugin, "vendor", error);
    if (!error.empty() || d.plugin_names.empty()) {
        error = error.empty() ? "plugin.names must name the plugin that loads the files" : "plugin." + error;
        return std::nullopt;
    }
    const json libraries = doc.value("libraries", json::array());
    if (!libraries.is_array() || libraries.empty()) {
        error = "libraries must be a list of sources (kind folders or json_field)";
        return std::nullopt;
    }
    for (const json& l : libraries) {
        LibrarySource s;
        if (!l.is_object()) {
            error = "each library source must be an object";
            return std::nullopt;
        }
        s.kind = text(l, "kind", error);
        s.paths = strings(l, "paths", error);
        s.files = text(l, "files", error);
        s.path_field = text(l, "path_field", error);
        s.version_field = text(l, "version_field", error);
        if (!error.empty()) {
            error = "libraries: " + error;
            return std::nullopt;
        }
        if (s.kind == "folders" ? s.paths.empty()
                                : (s.kind != "json_field" || s.files.empty() || s.path_field.empty())) {
            error = "libraries: kind folders needs paths; kind json_field needs files and path_field";
            return std::nullopt;
        }
        d.libraries.push_back(std::move(s));
    }
    const json files = doc.value("files", json::array());
    if (!files.is_array() || files.empty()) {
        error = "files must be a list of rules with include globs";
        return std::nullopt;
    }
    for (const json& f : files) {
        FileRule r;
        if (!f.is_object()) {
            error = "each files rule must be an object";
            return std::nullopt;
        }
        if (const std::string kind = text(f, "kind", error); !kind.empty()) {
            r.kind = kind;
        }
        r.include = strings(f, "include", error);
        r.exclude = strings(f, "exclude", error);
        r.base = text(f, "base", error);
        r.strip = strings(f, "strip", error);
        r.tags = strings(f, "tags", error);
        if (const auto split = f.find("split"); split != f.end() && split->is_object()) {
            r.separator = text(*split, "separator", error);
            r.name_fields = strings(*split, "fields", error);
        }
        if (const auto folders = f.find("folders"); folders != f.end() && folders->is_object()) {
            r.folder_strip = strings(*folders, "strip", error);
            r.folder_fields = strings(*folders, "fields", error);
        }
        if (!error.empty()) {
            error = "files: " + error;
            return std::nullopt;
        }
        if (r.include.empty()) {
            error = "files: each rule needs include globs";
            return std::nullopt;
        }
        if (!valid_regexes(r.strip, error) || !valid_regexes(r.folder_strip, error)) {
            error = "files: " + error;
            return std::nullopt;
        }
        d.files.push_back(std::move(r));
    }
    if (const auto load = doc.find("load"); load != doc.end() && load->is_object()) {
        if (const std::string m = text(*load, "method", error); !m.empty()) {
            d.load.method = m;
        }
        d.load.steps = strings(*load, "steps", error);
        if (!error.empty()) {
            error = "load: " + error;
            return std::nullopt;
        }
        if (d.load.method != "manual") {
            error = "load.method must be \"manual\" (the only method Baccan knows)";
            return std::nullopt;
        }
    }
    return d;
}

Definitions load_definitions(const std::vector<fs::path>& shipped_dirs, const std::vector<fs::path>& user_dirs) {
    Definitions out;
    const auto read_dir = [&out](const fs::path& dir, bool user) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) {
            return;
        }
        std::vector<fs::path> files;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (e.path().extension() == ".json" && e.is_regular_file(ec)) {
                files.push_back(e.path());
            }
        }
        std::ranges::sort(files);
        for (const fs::path& file : files) {
            std::ifstream in(file, std::ios::binary);
            const json doc = json::parse(in, nullptr, false);
            std::string error;
            std::optional<Definition> d;
            if (doc.is_discarded()) {
                error = "not valid JSON";
            } else {
                d = parse_definition(doc, error);
            }
            if (!d) {
                out.errors.push_back({file, error});
                continue;
            }
            d->file = file;
            d->user = user;
            std::erase_if(out.definitions, [&d](const Definition& old) { return old.id == d->id; });
            out.definitions.push_back(std::move(*d));
        }
    };
    for (const fs::path& dir : shipped_dirs) {
        read_dir(dir, false);
    }
    for (const fs::path& dir : user_dirs) {
        read_dir(dir, true);
    }
    return out;
}

std::vector<fs::path> shipped_definition_dirs() {
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    if (ec) {
        return {};
    }
    const fs::path dir = exe.parent_path();
    for (const fs::path& candidate : {dir / "../share/baccan-studio/instrument-definitions",
                                      dir / "../../assets/instrument-definitions",
                                      dir / "../../../assets/instrument-definitions",
                                      dir / "assets/instrument-definitions"}) {
        if (fs::is_directory(candidate, ec)) {
            return {fs::weakly_canonical(candidate, ec)};
        }
    }
    return {};
}

fs::path user_definition_dir() {
    return core::data_dir() / "instrument-definitions";
}

Environment current_environment() {
    Environment env;
    if (const char* h = std::getenv("HOME"); h != nullptr && *h != '\0') {
        env.home = h;
    }
    env.wine_prefixes = wine::detect_wine_prefixes(env.home, {});
    env.data_dir = core::data_dir();
    return env;
}

// ---- Wine paths --------------------------------------------------------------------------------

std::string windows_path(const fs::path& path, const fs::path& prefix) {
    std::string best;
    std::size_t best_len = 0;
    const std::string p = path.lexically_normal().string();
    for (const auto& [letter, target] : drive_links(prefix)) {
        std::string t = target.string();
        if (!t.empty() && t.back() != '/') {
            t.push_back('/');
        }
        if ((p.size() >= t.size() && p.compare(0, t.size(), t) == 0) || p + "/" == t) {
            if (t.size() > best_len) {
                best_len = t.size();
                std::string rest = p.size() > t.size() ? p.substr(t.size()) : std::string{};
                std::ranges::replace(rest, '/', '\\');
                best = std::string(1, letter) + ":\\" + rest;
            }
        }
    }
    return best;
}

fs::path linux_path(const std::string& windows, const fs::path& prefix) {
    if (windows.size() < 2 || windows[1] != ':') {
        return {};
    }
    const auto drives = drive_links(prefix);
    const auto it = drives.find(static_cast<char>(std::toupper(static_cast<unsigned char>(windows[0]))));
    if (it == drives.end()) {
        return {};
    }
    std::string rest = windows.substr(2);
    std::ranges::replace(rest, '\\', '/');
    while (!rest.empty() && rest.front() == '/') {
        rest.erase(rest.begin());
    }
    return (it->second / rest).lexically_normal();
}

// ---- scan ---------------------------------------------------------------------------------------

namespace {

std::string apply_strips(std::string name, const std::vector<std::string>& strips, const std::string& library) {
    for (const std::string& pattern : strips) {
        std::string p = pattern;
        for (std::size_t at = p.find("{library}"); at != std::string::npos; at = p.find("{library}", at + 1)) {
            p.replace(at, 9, regex_escape(library));
        }
        try {
            name = std::regex_replace(name, std::regex(p, std::regex::ECMAScript | std::regex::icase), "",
                                      std::regex_constants::format_first_only);
        } catch (const std::regex_error&) {
            // checked when the definition was read
        }
    }
    return trim(name);
}

std::vector<std::string> split(const std::string& text, const std::string& sep) {
    std::vector<std::string> parts;
    if (sep.empty()) {
        parts.push_back(text);
        return parts;
    }
    std::size_t from = 0;
    for (std::size_t at = text.find(sep); at != std::string::npos; at = text.find(sep, from)) {
        parts.push_back(trim(text.substr(from, at - from)));
        from = at + sep.size();
    }
    parts.push_back(trim(text.substr(from)));
    return parts;
}

void scan_library(const Definition& def, const Library& lib, const Environment& env, Scan& out) {
    std::size_t listed = 0;
    std::size_t visited = 0;
    std::error_code ec;
    for (const FileRule& rule : def.files) {
        std::vector<std::regex> include;
        std::vector<std::regex> exclude;
        std::set<std::string> walk_roots;
        for (const std::string& g : rule.include) {
            include.push_back(glob_regex(g));
            walk_roots.insert(literal_prefix(g));
        }
        for (const std::string& g : rule.exclude) {
            exclude.push_back(glob_regex(g));
        }
        // A root inside another is walked once, through the outer one.
        std::vector<std::string> roots;
        for (const std::string& r : walk_roots) {
            if (std::ranges::none_of(roots, [&r](const std::string& o) { return o.empty() || r.starts_with(o + "/"); })) {
                roots.push_back(r);
            }
        }
        const fs::path wine_prefix =
            lib.wine_prefix.empty() ? prefix_holding(lib.root, env.wine_prefixes) : lib.wine_prefix;
        for (const std::string& sub : roots) {
            const fs::path start = sub.empty() ? lib.root : lib.root / sub;
            if (!fs::is_directory(start, ec)) {
                continue;
            }
            for (auto it = fs::recursive_directory_iterator(start, fs::directory_options::skip_permission_denied, ec);
                 it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (ec || ++visited > kMaxFilesVisited) {
                    break;
                }
                if (!it->is_regular_file(ec)) {
                    continue;
                }
                const fs::path rel = it->path().lexically_relative(lib.root);
                const std::string rel_s = rel.generic_string();
                if (std::ranges::none_of(include, [&](const std::regex& r) { return std::regex_match(rel_s, r); }) ||
                    std::ranges::any_of(exclude, [&](const std::regex& r) { return std::regex_match(rel_s, r); })) {
                    continue;
                }
                if (listed >= kMaxEntriesPerLibrary) {
                    out.notes.push_back(lib.name + ": more than " + std::to_string(kMaxEntriesPerLibrary) +
                                        " files; the rest are not listed");
                    return;
                }
                Entry e;
                e.id = def.id + "/" + lib.name + "/" + rel_s;
                e.definition_id = def.id;
                e.library = lib.name;
                e.library_version = lib.version;
                e.kind = rule.kind;
                e.file = it->path();
                e.name = apply_strips(it->path().stem().string(), rule.strip, lib.name);
                if (e.name.empty()) {
                    e.name = it->path().stem().string();
                }
                const std::vector<std::string> parts = split(e.name, rule.separator);
                for (std::size_t i = 0; i < rule.name_fields.size() && i < parts.size(); ++i) {
                    if (!parts[i].empty()) {
                        e.fields[rule.name_fields[i]] = parts[i];
                    }
                }
                if (!rule.folder_fields.empty()) {
                    fs::path dirs = rel.parent_path();
                    if (!rule.base.empty()) {
                        dirs = dirs.lexically_relative(rule.base);
                    }
                    std::size_t i = 0;
                    for (const fs::path& part : dirs) {
                        const std::string folder = apply_strips(part.string(), rule.folder_strip, lib.name);
                        if (i >= rule.folder_fields.size() || part == "." || part == "..") {
                            break;
                        }
                        if (!folder.empty() && !e.fields.contains(rule.folder_fields[i])) {
                            e.fields[rule.folder_fields[i]] = folder;
                        }
                        ++i;
                    }
                }
                e.tags = rule.tags;
                if (!wine_prefix.empty()) {
                    e.windows_file = windows_path(e.file, wine_prefix);
                }
                out.entries.push_back(std::move(e));
                ++listed;
            }
        }
    }
}

} // namespace

Scan scan(const std::vector<Definition>& definitions, const Environment& env) {
    Scan out;
    std::error_code ec;
    for (const Definition& def : definitions) {
        std::vector<Library> libs;
        const auto add = [&libs, &def](std::string name, std::string version, const fs::path& root,
                                       const fs::path& prefix) {
            std::error_code e2;
            Library l{def.id, std::move(name), std::move(version), root, fs::is_directory(root, e2), prefix};
            if (std::ranges::none_of(libs, [&l](const Library& o) { return o.root == l.root || o.name == l.name; })) {
                libs.push_back(std::move(l));
            }
        };
        for (const LibrarySource& src : def.libraries) {
            if (src.kind == "folders") {
                for (const std::string& pattern : src.paths) {
                    for (const std::string& expanded : expand(pattern, env)) {
                        for (const fs::path& dir : glob_paths(expanded)) {
                            if (fs::is_directory(dir, ec)) {
                                add(dir.filename().string(), "", dir, prefix_holding(dir, env.wine_prefixes));
                            }
                        }
                    }
                }
                continue;
            }
            for (const std::string& expanded : expand(src.files, env)) {
                for (const fs::path& file : glob_paths(expanded)) {
                    if (!fs::is_regular_file(file, ec) || fs::file_size(file, ec) > kMaxListFileBytes) {
                        continue;
                    }
                    // Only the two named fields are taken; the rest of the file is dropped unread by
                    // anything else and never shown or logged.
                    std::string root_text;
                    std::string version;
                    {
                        std::ifstream in(file, std::ios::binary);
                        const json doc = json::parse(in, nullptr, false);
                        if (doc.is_discarded() || !doc.is_object()) {
                            continue;
                        }
                        if (const auto it = doc.find(src.path_field); it != doc.end() && it->is_string()) {
                            root_text = it->get<std::string>();
                        }
                        if (!src.version_field.empty()) {
                            if (const auto it = doc.find(src.version_field); it != doc.end() && it->is_string()) {
                                version = it->get<std::string>();
                            }
                        }
                    }
                    if (root_text.empty()) {
                        continue;
                    }
                    fs::path root;
                    const fs::path prefix = prefix_holding(file, env.wine_prefixes);
                    if (root_text.size() > 1 && root_text[1] == ':') {
                        root = prefix.empty() ? fs::path{} : linux_path(root_text, prefix);
                    } else if (root_text.front() == '/') {
                        root = root_text;
                    }
                    if (!root.empty() && fs::is_directory(root, ec)) {
                        add(file.stem().string(), version, root, prefix);
                    }
                }
            }
        }
        for (Library& lib : libs) {
            scan_library(def, lib, env, out);
            out.libraries.push_back(std::move(lib));
        }
    }
    return out;
}

std::optional<PluginDescriptor> resolve_plugin(const Definition& definition,
                                               const std::vector<PluginDescriptor>& plugins,
                                               std::string& reason) {
    bool seen_broken = false;
    for (const std::string& wanted : definition.plugin_names) {
        for (const PluginDescriptor& d : plugins) {
            if (lower(d.name) != lower(wanted) ||
                (!definition.plugin_vendor.empty() && lower(d.vendor) != lower(definition.plugin_vendor))) {
                continue;
            }
            if (d.status == ScanStatus::Ok) {
                return d;
            }
            seen_broken = true;
        }
    }
    std::string names;
    for (const std::string& n : definition.plugin_names) {
        names += (names.empty() ? "" : " or ") + n;
    }
    reason = seen_broken ? names + " was found but its scan failed (Settings > Plugins shows why; scan again)"
                         : names + " is not installed, or the plugin scan has not found it (Settings > Plugins)";
    return std::nullopt;
}

bool matches_words(const std::string& haystack, const std::string& query) {
    const std::string h = lower(haystack);
    std::size_t from = 0;
    const std::string q = lower(query);
    while (from < q.size()) {
        const std::size_t start = q.find_first_not_of(" \t,", from);
        if (start == std::string::npos) {
            break;
        }
        const std::size_t end = q.find_first_of(" \t,", start);
        std::string word = q.substr(start, end == std::string::npos ? std::string::npos : end - start);
        static const std::set<std::string> kSmallWords{"a", "an", "the", "of", "from", "in", "with", "for", "and", "by"};
        // "violins" also finds "Violin" (a plural by 's'); "the violins of Nucleus" needs no "of".
        if (!kSmallWords.contains(word) && h.find(word) == std::string::npos &&
            !(word.size() > 3 && word.back() == 's' && h.find(word.substr(0, word.size() - 1)) != std::string::npos)) {
            return false;
        }
        from = end == std::string::npos ? q.size() : end;
    }
    return true;
}

std::string preset_unavailable_reason(const core::PresetLibraryEntry& preset,
                                      const std::vector<PluginDescriptor>& plugins) {
    if (!preset.error.empty()) {
        return preset.error;
    }
    const auto it = std::ranges::find_if(plugins, [&](const PluginDescriptor& d) { return d.id == preset.plugin_id; });
    const std::string plugin = !preset.meta.plugin_name.empty() ? preset.meta.plugin_name : preset.plugin_id;
    if (it == plugins.end()) {
        return "its plugin (" + plugin + ") is not installed, or the plugin scan has not found it";
    }
    if (it->status != ScanStatus::Ok) {
        return "its plugin (" + it->name + ") failed its scan (Settings > Plugins shows why)";
    }
    std::error_code ec;
    if (!preset.meta.source_file.empty() && !fs::exists(preset.meta.source_file, ec)) {
        return "the file it was made from is missing: " + preset.meta.source_file;
    }
    return {};
}

std::vector<EntryState> entry_states(const Snapshot& snapshot, const std::vector<PluginDescriptor>& plugins,
                                     const std::vector<core::PresetLibraryEntry>& presets) {
    std::map<std::string, std::pair<std::optional<PluginDescriptor>, std::string>> by_definition;
    for (const Definition& d : snapshot.definitions.definitions) {
        std::string reason;
        auto plugin = resolve_plugin(d, plugins, reason);
        by_definition[d.id] = {std::move(plugin), std::move(reason)};
    }
    std::map<std::string, const core::PresetLibraryEntry*> preset_of;
    for (const core::PresetLibraryEntry& p : presets) {
        if (!p.meta.catalogue_entry.empty() && p.error.empty() && !preset_of.contains(p.meta.catalogue_entry)) {
            preset_of[p.meta.catalogue_entry] = &p;
        }
    }
    std::vector<EntryState> out;
    out.reserve(snapshot.scan.entries.size());
    for (const Entry& e : snapshot.scan.entries) {
        EntryState s;
        s.entry = &e;
        const auto& [plugin, why] = by_definition[e.definition_id];
        if (plugin) {
            s.plugin_id = plugin->id;
            s.plugin_name = plugin->name;
        }
        const auto preset = preset_of.find(e.id);
        if (!plugin) {
            s.status = "unavailable";
            s.reason = why;
        } else if (preset != preset_of.end() && preset_unavailable_reason(*preset->second, plugins).empty()) {
            s.status = "ready";
            s.preset_id = preset->second->id;
        } else {
            s.status = "needs_capture";
        }
        out.push_back(std::move(s));
    }
    return out;
}

void Service::configure(std::vector<fs::path> shipped_dirs, std::vector<fs::path> user_dirs,
                        EnvironmentProvider environment) {
    const std::scoped_lock lock(mutex_);
    shipped_ = std::move(shipped_dirs);
    user_ = std::move(user_dirs);
    environment_ = std::move(environment);
    snapshot_.reset();
}

std::shared_ptr<const Snapshot> Service::get(bool rescan) {
    const std::scoped_lock lock(mutex_);
    if (snapshot_ != nullptr && !rescan) {
        return snapshot_;
    }
    auto snap = std::make_shared<Snapshot>();
    snap->definitions = load_definitions(shipped_, user_);
    if (!snap->definitions.definitions.empty()) {
        snap->scan = scan(snap->definitions.definitions, environment_ ? environment_() : Environment{});
    }
    snap->scanned = true;
    snapshot_ = std::move(snap);
    return snapshot_;
}

std::vector<fs::path> Service::user_dirs() const {
    const std::scoped_lock lock(mutex_);
    return user_;
}

} // namespace baccan::plugins::catalog

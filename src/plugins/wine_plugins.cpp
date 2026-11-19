#include "plugins/wine_plugins.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

namespace baccan::plugins::wine {

namespace {

namespace fs = std::filesystem;

bool is_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

void add_unique(std::vector<fs::path>& v, const fs::path& p) {
    const fs::path norm = p.lexically_normal();
    if (std::ranges::find(v, norm) == v.end()) {
        v.push_back(norm);
    }
}

void add_children_with_drive_c(std::vector<fs::path>& out, const fs::path& parent) {
    std::error_code ec;
    if (!is_dir(parent)) {
        return;
    }
    for (const auto& e : fs::directory_iterator(parent, fs::directory_options::skip_permission_denied, ec)) {
        if (is_dir(e.path() / "drive_c")) {
            add_unique(out, e.path());
        }
    }
}

/// True if `dir` equals or lies inside `root` (lexical comparison).
bool is_within(const fs::path& dir, const fs::path& root) {
    const fs::path d = dir.lexically_normal();
    const fs::path r = root.lexically_normal();
    auto di = d.begin();
    for (auto ri = r.begin(); ri != r.end(); ++ri, ++di) {
        if (ri->empty()) {
            continue; // trailing separator
        }
        if (di == d.end() || *di != *ri) {
            return false;
        }
    }
    return true;
}

std::string lower_ext(const fs::path& p) {
    std::string e = p.extension().string();
    std::ranges::transform(e, e.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return e;
}

void count_plugins(WinePluginDir& d) {
    const char* want = d.format == WineFormat::Vst3   ? ".vst3"
                       : d.format == WineFormat::Clap ? ".clap"
                                                      : ".dll";
    std::error_code ec;
    fs::recursive_directory_iterator it(d.dir, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it.depth() > 4) {
            it.disable_recursion_pending();
            continue;
        }
        if (lower_ext(it->path()) == want) {
            ++d.plugin_count;
            if (d.plugin_names.size() < 12U) {
                d.plugin_names.push_back(it->path().stem().string());
            }
            if (it->is_directory(ec)) {
                it.disable_recursion_pending(); // .vst3 bundle
            }
        }
    }
}

fs::path find_in_path(const std::string& exe) {
    const char* path_env = std::getenv("PATH");
    if (path_env == nullptr) {
        return {};
    }
    std::stringstream ss(path_env);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        if (dir.empty()) {
            continue;
        }
        const fs::path candidate = fs::path(dir) / exe;
        if (::access(candidate.c_str(), X_OK) == 0) {
            return candidate;
        }
    }
    return {};
}

} // namespace

const char* wine_format_label(WineFormat f) noexcept {
    switch (f) {
    case WineFormat::Vst3:
        return "VST3";
    case WineFormat::Clap:
        return "CLAP";
    case WineFormat::Vst2:
        return "VST2";
    }
    return "?";
}

std::vector<fs::path> detect_wine_prefixes(const fs::path& home,
                                           const std::vector<fs::path>& extra_prefixes) {
    std::vector<fs::path> out;
    if (const char* wp = std::getenv("WINEPREFIX"); wp != nullptr && *wp != '\0') {
        if (is_dir(fs::path(wp) / "drive_c")) {
            add_unique(out, wp);
        }
    }
    if (!home.empty()) {
        if (is_dir(home / ".wine" / "drive_c")) {
            add_unique(out, home / ".wine");
        }
        // Custom prefixes next to ~/.wine, e.g. ~/.wine-refx, ~/.wine_music
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(home, fs::directory_options::skip_permission_denied, ec)) {
            const std::string name = e.path().filename().string();
            if ((name.starts_with(".wine-") || name.starts_with(".wine_")) &&
                is_dir(e.path() / "drive_c")) {
                add_unique(out, e.path());
            }
        }
        add_children_with_drive_c(out, home / ".local/share/wineprefixes");
        add_children_with_drive_c(out, home / ".local/share/bottles/bottles");
        add_children_with_drive_c(out, home / ".var/app/com.usebottles.bottles/data/bottles/bottles");
        add_children_with_drive_c(out, home / "Games");
        add_children_with_drive_c(out, home / ".PlayOnLinux/wineprefix");
    }
    for (const fs::path& p : extra_prefixes) {
        if (is_dir(p / "drive_c")) {
            add_unique(out, p);
        }
    }
    return out;
}

fs::path prefix_of(const fs::path& path) {
    for (fs::path p = path.lexically_normal(); p.has_relative_path(); p = p.parent_path()) {
        if (p.filename() == "drive_c") {
            return p.parent_path();
        }
        if (p == p.parent_path()) {
            break;
        }
    }
    return {};
}

std::vector<WinePluginDir> find_wine_plugin_dirs(const std::vector<fs::path>& prefixes,
                                                 const YabridgeInfo& yabridge) {
    struct Rel {
        const char* path;
        WineFormat format;
    };
    static constexpr std::array<Rel, 14> kRelDirs{{
        {"Program Files/Common Files/VST3", WineFormat::Vst3},
        {"Program Files (x86)/Common Files/VST3", WineFormat::Vst3},
        {"Program Files/Common Files/CLAP", WineFormat::Clap},
        {"Program Files (x86)/Common Files/CLAP", WineFormat::Clap},
        {"Program Files/VstPlugins", WineFormat::Vst2},
        {"Program Files/Steinberg/VstPlugins", WineFormat::Vst2},
        {"Program Files/Common Files/VST2", WineFormat::Vst2},
        {"Program Files/Common Files/Steinberg/VST2", WineFormat::Vst2},
        {"Program Files/VSTPlugins", WineFormat::Vst2},
        {"Program Files/Vstplugins", WineFormat::Vst2},
        {"Program Files (x86)/VstPlugins", WineFormat::Vst2},
        {"Program Files (x86)/Steinberg/VstPlugins", WineFormat::Vst2},
        {"Program Files (x86)/Common Files/VST2", WineFormat::Vst2},
        {"Program Files (x86)/VSTPlugins", WineFormat::Vst2},
    }};
    std::vector<WinePluginDir> out;
    for (const fs::path& prefix : prefixes) {
        for (const Rel& rel : kRelDirs) {
            const fs::path dir = prefix / "drive_c" / rel.path;
            if (!is_dir(dir)) {
                continue;
            }
            // Case-insensitive file systems in Wine can produce duplicates (VstPlugins/VSTPlugins).
            std::error_code ec;
            const bool dup = std::ranges::any_of(out, [&](const WinePluginDir& d) {
                return fs::equivalent(d.dir, dir, ec);
            });
            if (dup) {
                continue;
            }
            WinePluginDir d;
            d.prefix = prefix;
            d.dir = dir;
            d.format = rel.format;
            d.supported = rel.format != WineFormat::Vst2;
            count_plugins(d);
            if (d.plugin_count == 0U) {
                continue;
            }
            d.bridged = std::ranges::any_of(yabridge.plugin_dirs, [&dir](const fs::path& reg) {
                return is_within(dir, reg);
            });
            out.push_back(std::move(d));
        }
    }
    return out;
}

std::vector<fs::path> parse_yabridge_plugin_dirs(const std::string& toml) {
    std::vector<fs::path> out;
    const std::size_t key = toml.find("plugin_dirs");
    if (key == std::string::npos) {
        return out;
    }
    std::size_t pos = toml.find('[', key);
    const std::size_t end = pos == std::string::npos ? pos : toml.find(']', pos);
    if (pos == std::string::npos || end == std::string::npos) {
        return out;
    }
    while (pos < end) {
        const std::size_t q = toml.find_first_of("\"'", pos);
        if (q == std::string::npos || q >= end) {
            break;
        }
        const char quote = toml[q];
        std::string value;
        std::size_t i = q + 1;
        for (; i < toml.size() && toml[i] != quote; ++i) {
            if (quote == '"' && toml[i] == '\\' && i + 1 < toml.size()) {
                ++i; // basic escapes: \" and \\ (paths rarely need more)
            }
            value.push_back(toml[i]);
        }
        if (!value.empty()) {
            out.emplace_back(value);
        }
        pos = i + 1;
    }
    return out;
}

YabridgeInfo detect_yabridge(const fs::path& home) {
    YabridgeInfo info;
    info.yabridgectl = find_in_path("yabridgectl");
    if (info.yabridgectl.empty() && !home.empty()) {
        const fs::path local = home / ".local/share/yabridge/yabridgectl";
        if (::access(local.c_str(), X_OK) == 0) {
            info.yabridgectl = local;
        }
    }
    fs::path cfg_dir;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
        cfg_dir = xdg;
    } else if (!home.empty()) {
        cfg_dir = home / ".config";
    }
    if (!cfg_dir.empty()) {
        info.config_path = cfg_dir / "yabridgectl" / "config.toml";
        std::ifstream in(info.config_path);
        if (in) {
            std::stringstream ss;
            ss << in.rdbuf();
            info.plugin_dirs = parse_yabridge_plugin_dirs(ss.str());
        }
    }
    return info;
}

std::vector<fs::path> yabridge_output_dirs(const fs::path& home) {
    if (home.empty()) {
        return {};
    }
    return {home / ".vst3" / "yabridge", home / ".clap" / "yabridge"};
}

CommandResult run_command(const std::vector<std::string>& argv) {
    CommandResult res;
    if (argv.empty()) {
        return res;
    }
    std::array<int, 2> pipe_fds{-1, -1};
    if (::pipe(pipe_fds.data()) != 0) {
        res.output = "pipe() failed";
        return res;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipe_fds[0]);
        ::close(pipe_fds[1]);
        res.output = "fork() failed";
        return res;
    }
    if (pid == 0) {
        ::dup2(pipe_fds[1], STDOUT_FILENO);
        ::dup2(pipe_fds[1], STDERR_FILENO);
        ::close(pipe_fds[0]);
        ::close(pipe_fds[1]);
        std::vector<char*> args;
        args.reserve(argv.size() + 1);
        for (const std::string& a : argv) {
            args.push_back(const_cast<char*>(a.c_str()));
        }
        args.push_back(nullptr);
        ::execvp(args[0], args.data());
        _exit(127);
    }
    ::close(pipe_fds[1]);
    std::array<char, 4096> buf{};
    for (;;) {
        const ssize_t n = ::read(pipe_fds[0], buf.data(), buf.size());
        if (n <= 0) {
            break;
        }
        res.output.append(buf.data(), static_cast<std::size_t>(n));
    }
    ::close(pipe_fds[0]);
    int status = 0;
    (void)::waitpid(pid, &status, 0);
    res.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return res;
}

CommandResult yabridge_add_and_sync(const YabridgeInfo& yabridge,
                                    const std::vector<fs::path>& dirs) {
    CommandResult total;
    if (!yabridge.installed()) {
        total.output = "yabridgectl not found";
        return total;
    }
    const std::string exe = yabridge.yabridgectl.string();
    for (const fs::path& dir : dirs) {
        const bool known = std::ranges::any_of(yabridge.plugin_dirs, [&dir](const fs::path& reg) {
            return is_within(dir, reg);
        });
        if (known) {
            continue;
        }
        const CommandResult add = run_command({exe, "add", dir.string()});
        total.output += "$ yabridgectl add " + dir.string() + "\n" + add.output;
        if (add.exit_code != 0) {
            total.exit_code = add.exit_code;
            return total;
        }
    }
    const CommandResult sync = run_command({exe, "sync"});
    total.output += "$ yabridgectl sync\n" + sync.output;
    total.exit_code = sync.exit_code;
    return total;
}

} // namespace baccan::plugins::wine

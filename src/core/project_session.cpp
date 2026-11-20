#include "core/project_session.hpp"

#include "core/command_bus.hpp"
#include "core/project_io.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cerrno>
#include <fstream>
#include <system_error>

#include <sys/types.h>

namespace baccan::core {

namespace {

std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

bool ends_with_ci(const std::string& text, const std::string& suffix) {
    return text.size() >= suffix.size() &&
           lower(text.substr(text.size() - suffix.size())) == lower(suffix);
}

std::string autosave_stem(long pid) {
    return "autosave-" + std::to_string(pid);
}

} // namespace

ProjectModel make_empty_project() {
    CommandBus bus{ProjectModel{}};
    bus.create_track(TrackCategory::Instrument, "Instrument 1");
    ProjectModel project = bus.model();
    project.title = "Untitled";
    return project;
}

bool is_legacy_project_file(const std::filesystem::path& path) {
    return ends_with_ci(path.string(), kLegacyProjectExtension);
}

std::filesystem::path with_project_extension(const std::filesystem::path& path) {
    if (path.empty()) {
        return path;
    }
    const std::string text = path.string();
    const auto strip = [&](const std::string& suffix) {
        return std::filesystem::path(text.substr(0, text.size() - suffix.size()) + kProjectExtension);
    };
    if (ends_with_ci(text, kLegacyProjectExtension)) {
        return strip(kLegacyProjectExtension);
    }
    if (ends_with_ci(text, kProjectExtension)) {
        return path;
    }
    if (ends_with_ci(text, ".json")) {
        return strip(".json");
    }
    return std::filesystem::path(text + kProjectExtension);
}

std::string project_display_name(const std::filesystem::path& path) {
    if (path.empty()) {
        return "Untitled";
    }
    std::string name = path.filename().string();
    for (const char* suffix : {kLegacyProjectExtension, kProjectExtension, ".json"}) {
        if (ends_with_ci(name, suffix)) {
            name.resize(name.size() - std::string(suffix).size());
            break;
        }
    }
    return name.empty() ? "Untitled" : name;
}

void push_recent_project(std::vector<std::string>& recent, const std::filesystem::path& path,
                         std::size_t max_entries) {
    if (path.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::path abs = std::filesystem::absolute(path, ec);
    if (ec) {
        abs = path;
    }
    const std::string text = abs.lexically_normal().string();
    std::erase(recent, text);
    recent.insert(recent.begin(), text);
    if (recent.size() > max_entries) {
        recent.resize(max_entries);
    }
}

bool prune_missing_recent_projects(std::vector<std::string>& recent) {
    const std::size_t before = recent.size();
    std::erase_if(recent, [](const std::string& p) {
        std::error_code ec;
        return !std::filesystem::exists(p, ec);
    });
    return recent.size() != before;
}

std::filesystem::path autosave_dir(const std::filesystem::path& config_dir) {
    return config_dir / "autosave";
}

bool write_autosave(const std::filesystem::path& config_dir, long pid, const ProjectModel& project,
                    const std::filesystem::path& original_path, std::string* error_out) {
    const std::filesystem::path dir = autosave_dir(config_dir);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        if (error_out != nullptr) {
            *error_out = "cannot create " + dir.string() + ": " + ec.message();
        }
        return false;
    }
    const std::string stem = autosave_stem(pid);
    // Text form: autosave runs on the UI thread and must stay cheap (no audio is copied); the clips
    // keep pointing at the cache / working files, which recovery finds again.
    if (!save_project_text_file(project, dir / (stem + kProjectExtension), error_out)) {
        return false;
    }
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const nlohmann::json meta = {
        {"pid", pid},
        {"original_path", original_path.string()},
        {"saved_at_unix", std::chrono::duration_cast<std::chrono::seconds>(now).count()},
    };
    const std::filesystem::path meta_path = dir / (stem + ".meta.json");
    const std::filesystem::path tmp = dir / (stem + ".meta.json.tmp");
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << meta.dump(2);
        if (!out) {
            if (error_out != nullptr) {
                *error_out = "cannot write " + tmp.string();
            }
            return false;
        }
    }
    std::filesystem::rename(tmp, meta_path, ec);
    if (ec) {
        if (error_out != nullptr) {
            *error_out = "cannot rename autosave metadata: " + ec.message();
        }
        return false;
    }
    return true;
}

void remove_autosave(const std::filesystem::path& config_dir, long pid) {
    const std::filesystem::path dir = autosave_dir(config_dir);
    const std::string stem = autosave_stem(pid);
    std::error_code ec;
    std::filesystem::remove(dir / (stem + kProjectExtension), ec);
    std::filesystem::remove(dir / (stem + ".meta.json"), ec);
}

std::vector<AutosaveInfo> find_recoverable_autosaves(const std::filesystem::path& config_dir,
                                                     const std::function<bool(long)>& pid_alive) {
    std::vector<AutosaveInfo> found;
    const std::filesystem::path dir = autosave_dir(config_dir);
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        return found;
    }
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        const std::string name = entry.path().filename().string();
        if (!name.starts_with("autosave-") || !name.ends_with(".meta.json")) {
            continue;
        }
        std::ifstream in(entry.path());
        const nlohmann::json meta = nlohmann::json::parse(in, nullptr, false);
        if (meta.is_discarded() || !meta.is_object() || !meta.contains("pid")) {
            continue;
        }
        AutosaveInfo info;
        info.pid = meta.value("pid", 0L);
        if (info.pid <= 0 || (pid_alive && pid_alive(info.pid))) {
            continue;
        }
        info.meta_file = entry.path();
        info.project_file = dir / (autosave_stem(info.pid) + kProjectExtension);
        if (!std::filesystem::exists(info.project_file, ec)) {
            continue;
        }
        info.original_path = meta.value("original_path", std::string{});
        info.saved_at_unix = meta.value("saved_at_unix", std::int64_t{0});
        found.push_back(std::move(info));
    }
    std::ranges::sort(found, [](const AutosaveInfo& a, const AutosaveInfo& b) {
        return a.saved_at_unix > b.saved_at_unix;
    });
    return found;
}

bool process_is_alive(long pid) {
    if (pid <= 0) {
        return false;
    }
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
}

} // namespace baccan::core

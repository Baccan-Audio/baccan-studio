#include "core/sound_setup.hpp"

#include "core/job_registry.hpp"
#include "core/user_presets.hpp"

#include <nlohmann/json.hpp>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

namespace baccan::core {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr const char* kMarker = ".baccan-install.json";
/// How long a cancelled install has to clean up its temporary files before it is killed.
constexpr auto kCancelGrace = std::chrono::seconds(20);
constexpr std::size_t kOutputTail = 8192;

bool inside(const fs::path& file, const fs::path& folder) {
    const auto [end, unused] = std::mismatch(folder.begin(), folder.end(), file.begin(), file.end());
    (void)unused;
    return !folder.empty() && end == folder.end();
}

/// `setup_baciccia.py` and `downloads.json`: installed with the program (`<prefix>/bin` →
/// `<prefix>/share/baccan-studio/baciccia`), or the source tree when the program runs from the build
/// tree it was built in. Folders are never searched upwards: from an AppImage that would reach `/tmp`.
std::pair<fs::path, fs::path> find_setup_files() {
    std::error_code ec;
    const fs::path exe = fs::weakly_canonical(fs::read_symlink("/proc/self/exe", ec), ec);
    std::vector<std::pair<fs::path, fs::path>> candidates;
    if (!exe.empty()) {
        const fs::path installed = exe.parent_path().parent_path() / "share" / "baccan-studio" / "baciccia";
        candidates.emplace_back(installed / "setup_baciccia.py", installed / "downloads.json");
#if defined(BACCAN_SOURCE_DIR) && defined(BACCAN_BINARY_DIR)
        if (inside(exe, fs::weakly_canonical(BACCAN_BINARY_DIR, ec))) {
            const fs::path source(BACCAN_SOURCE_DIR);
            candidates.emplace_back(source / "tools" / "setup_baciccia.py",
                                    source / "assets" / "sound-catalog" / "downloads.json");
        }
#endif
    }
    for (const auto& [script, manifest] : candidates) {
        if (fs::is_regular_file(script, ec) && fs::is_regular_file(manifest, ec)) {
            return {fs::weakly_canonical(script, ec), fs::weakly_canonical(manifest, ec)};
        }
    }
    return {};
}

std::string file_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool safe_folder_name(const std::string& folder) {
    return !folder.empty() && folder.front() != '.' && folder.find('/') == std::string::npos &&
           folder.find('\\') == std::string::npos && folder.find('\0') == std::string::npos && folder != "..";
}

SoundDownload::State state_of(const fs::path& destination, const SoundDownload& lib) {
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(destination, ec))) {
        return SoundDownload::State::Available;
    }
    if (fs::is_symlink(fs::symlink_status(destination, ec))) {
        return SoundDownload::State::Conflict;
    }
    try {
        const json marker = json::parse(file_text(destination / kMarker));
        if (marker == json{{"id", lib.id}, {"version", lib.version}, {"sha256", lib.sha256}}) {
            return SoundDownload::State::Installed;
        }
    } catch (const json::exception&) {
    }
    return SoundDownload::State::Conflict;
}

/// `name` found as an executable in `PATH` (or itself, when it holds a slash).
bool on_path(const std::string& name) {
    if (name.find('/') != std::string::npos) {
        return ::access(name.c_str(), X_OK) == 0;
    }
    const char* path = std::getenv("PATH");
    std::stringstream dirs(path != nullptr ? path : "/usr/local/bin:/usr/bin:/bin");
    std::string dir;
    while (std::getline(dirs, dir, ':')) {
        if (!dir.empty() && ::access((fs::path(dir) / name).c_str(), X_OK) == 0) {
            return true;
        }
    }
    return false;
}

/// The child's environment: only what Python needs to download, without the library and Python
/// paths an AppImage puts in the program's own environment.
std::vector<std::string> child_environment(const fs::path& packs) {
    std::vector<std::string> env;
    for (const char* keep : {"PATH", "HOME", "TMPDIR", "SSL_CERT_FILE", "SSL_CERT_DIR", "http_proxy", "https_proxy",
                             "HTTP_PROXY", "HTTPS_PROXY", "no_proxy", "NO_PROXY"}) {
        if (const char* value = std::getenv(keep); value != nullptr) {
            env.push_back(std::string(keep) + "=" + value);
        }
    }
    if (std::getenv("PATH") == nullptr) {
        env.emplace_back("PATH=/usr/local/bin:/usr/bin:/bin");
    }
    env.emplace_back("LANG=C.UTF-8");
    env.emplace_back("PYTHONIOENCODING=utf-8");
    env.push_back("BACCAN_DATA_DIR=" + packs.parent_path().string()); // the script installs into <it>/packs
    return env;
}

std::vector<char*> c_strings(std::vector<std::string>& strings) {
    std::vector<char*> out;
    out.reserve(strings.size() + 1);
    for (std::string& s : strings) {
        out.push_back(s.data());
    }
    out.push_back(nullptr);
    return out;
}

std::string last_line(const std::string& text) {
    std::size_t end = text.find_last_not_of("\r\n ");
    if (end == std::string::npos) {
        return {};
    }
    const std::size_t start = text.rfind('\n', end);
    return text.substr(start == std::string::npos ? 0 : start + 1, end - (start == std::string::npos ? 0 : start + 1) + 1);
}

} // namespace

const char* sound_download_state_name(SoundDownload::State state) noexcept {
    switch (state) {
    case SoundDownload::State::Available: return "available";
    case SoundDownload::State::Installed: return "installed";
    case SoundDownload::State::Conflict: return "conflict";
    }
    return "available";
}

SoundDownloadList read_sound_downloads(const fs::path& manifest, const fs::path& packs) {
    SoundDownloadList list;
    list.packs = packs;
    if (manifest.empty()) {
        list.error = "The sound download list (downloads.json) was not found next to the program";
        return list;
    }
    try {
        const json data = json::parse(file_text(manifest));
        if (data.value("format", 0) != 1) {
            list.error = "Unsupported sound download list format";
            return list;
        }
        for (const json& row : data.at("libraries")) {
            SoundDownload lib;
            lib.id = row.at("id").get<std::string>();
            lib.folder = row.at("folder").get<std::string>();
            lib.source = row.at("source").get<std::string>();
            lib.version = row.at("version").get<std::string>();
            lib.authors = row.at("authors").get<std::vector<std::string>>();
            lib.licence = row.at("licence").get<std::string>();
            lib.archive_url = row.at("archive_url").get<std::string>();
            lib.sha256 = row.at("sha256").get<std::string>();
            lib.archive_bytes = row.at("archive_bytes").get<std::uint64_t>();
            lib.unpacked_bytes = row.at("unpacked_bytes").get<std::uint64_t>();
            lib.programs = row.at("programs").get<std::vector<std::string>>();
            if (!safe_folder_name(lib.folder)) {
                continue; // the script refuses it too
            }
            lib.state = state_of(packs / lib.folder, lib);
            list.libraries.push_back(std::move(lib));
        }
    } catch (const json::exception& e) {
        list.libraries.clear();
        list.error = std::string("The sound download list could not be read: ") + e.what();
    }
    return list;
}

struct SoundSetup::Shared {
    mutable std::mutex mutex;
    Status status;
    std::function<void()> wake;
    pid_t pid = 0;
    bool cancel = false;
    bool running = false;
    Clock::time_point started;

    /// Under `mutex`.
    void signal_cancel() {
        cancel = true;
        if (pid > 0) {
            (void)::kill(-pid, SIGINT); // the script removes its temporary folder on KeyboardInterrupt
        }
    }
};

SoundSetup::SoundSetup() : shared_(std::make_shared<Shared>()) {
    auto [script, manifest] = find_setup_files();
    script_ = std::move(script);
    manifest_ = std::move(manifest);
    packs_ = data_dir() / "packs";
}

SoundSetup::~SoundSetup() { shutdown(); }

void SoundSetup::set_files(fs::path script, fs::path manifest) {
    script_ = std::move(script);
    manifest_ = std::move(manifest);
}

void SoundSetup::set_packs_dir(fs::path packs) { packs_ = std::move(packs); }

void SoundSetup::set_python(std::string python) { python_ = std::move(python); }

void SoundSetup::set_wake_callback(std::function<void()> wake) {
    const std::scoped_lock lock(shared_->mutex);
    shared_->wake = std::move(wake);
}

SoundDownloadList SoundSetup::list() const { return read_sound_downloads(manifest_, packs_); }

bool SoundSetup::busy() const {
    const std::scoped_lock lock(shared_->mutex);
    return shared_->running;
}

SoundSetup::Status SoundSetup::status() const {
    const std::scoped_lock lock(shared_->mutex);
    Status s = shared_->status;
    if (shared_->running) {
        s.seconds = std::chrono::duration<double>(Clock::now() - shared_->started).count();
    }
    return s;
}

std::string SoundSetup::start(const std::string& id, const std::optional<fs::path>& archive) {
    if (busy()) {
        return "Another sound library is being installed; wait for it or cancel it";
    }
    const SoundDownloadList listing = list();
    if (!listing.error.empty()) {
        return listing.error;
    }
    const auto it = std::ranges::find(listing.libraries, id, &SoundDownload::id);
    if (it == listing.libraries.end()) {
        std::string known;
        for (const SoundDownload& lib : listing.libraries) {
            known += (known.empty() ? "" : ", ") + lib.id;
        }
        return "There is no sound library \"" + id + "\" to install (available: " + known + ")";
    }
    if (it->state == SoundDownload::State::Conflict) {
        return "The folder " + (packs_ / it->folder).string() +
               " already exists and was not made by this setup; it is left untouched";
    }
    std::error_code ec;
    if (archive.has_value() && !fs::is_regular_file(*archive, ec)) {
        return "The archive " + archive->string() + " is not a file that can be read";
    }
    if (script_.empty() || !fs::is_regular_file(script_, ec)) {
        return "The sound setup script (setup_baciccia.py) was not found next to the program";
    }
    join();
    std::uint64_t job = 0;
    {
        const std::scoped_lock lock(shared_->mutex);
        job = shared_->status.job + 1;
    }
    if (it->state == SoundDownload::State::Installed) {
        const std::scoped_lock lock(shared_->mutex);
        shared_->status = Status{};
        shared_->status.state = State::Done;
        shared_->status.job = job;
        shared_->status.id = it->id;
        shared_->status.folder = it->folder;
        shared_->status.destination = packs_ / it->folder;
        shared_->status.already_installed = true;
        shared_->status.message = "Already installed";
        return {};
    }
    if (!on_path(python_)) {
        return "Python 3 (" + python_ + ") was not found; it is needed to download sound libraries";
    }
    std::vector<std::string> argv{python_, "-I", script_.string(), "--manifest", manifest_.string(),
                                  "install", it->id, "--yes", "--progress"};
    if (archive.has_value()) {
        argv.emplace_back("--archive");
        argv.push_back(fs::absolute(*archive, ec).string());
    }
    {
        const std::scoped_lock lock(shared_->mutex);
        shared_->status = Status{};
        shared_->status.state = State::Running;
        shared_->status.job = job;
        shared_->status.id = it->id;
        shared_->status.folder = it->folder;
        shared_->status.destination = packs_ / it->folder;
        shared_->status.phase = "starting";
        shared_->status.total = it->archive_bytes;
        shared_->cancel = false;
        shared_->running = true;
        shared_->started = Clock::now();
    }
    worker_ = std::thread([this, argv = std::move(argv)]() mutable { run(std::move(argv)); });
    return {};
}

bool SoundSetup::cancel() {
    const std::scoped_lock lock(shared_->mutex);
    if (!shared_->running) {
        return false;
    }
    shared_->signal_cancel();
    return true;
}

void SoundSetup::join() {
    if (worker_.joinable()) {
        worker_.join();
    }
}

void SoundSetup::shutdown() {
    (void)cancel();
    join();
    const std::scoped_lock lock(shared_->mutex);
    shared_->wake = nullptr;
}

void SoundSetup::run(std::vector<std::string> argv) {
    const std::shared_ptr<Shared> shared = shared_;
    std::string label;
    {
        const std::scoped_lock lock(shared->mutex);
        label = shared->status.folder;
    }
    const std::weak_ptr<Shared> weak = shared;
    JobRegistry::Job activity = JobRegistry::global().start(
        "sound_install", "Installing a sound library", label, [weak] {
            if (const auto s = weak.lock()) {
                const std::scoped_lock lock(s->mutex);
                if (s->running) {
                    s->signal_cancel();
                }
            }
        });

    std::vector<std::string> env = child_environment(packs_);
    std::vector<char*> args = c_strings(argv);
    std::vector<char*> envp = c_strings(env);

    std::array<int, 2> out{-1, -1};
    std::string output;
    int exit_code = -1;
    bool spawned = false;
    if (::pipe2(out.data(), O_CLOEXEC) == 0) {
        posix_spawn_file_actions_t actions;
        posix_spawnattr_t attr;
        (void)posix_spawn_file_actions_init(&actions);
        (void)posix_spawnattr_init(&attr);
        (void)posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        (void)posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
        (void)posix_spawn_file_actions_adddup2(&actions, out[1], STDERR_FILENO);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
        (void)posix_spawn_file_actions_addclosefrom_np(&actions, STDERR_FILENO + 1);
#endif
        sigset_t defaults;
        sigemptyset(&defaults);
        sigaddset(&defaults, SIGINT);
        sigaddset(&defaults, SIGTERM);
        sigaddset(&defaults, SIGPIPE);
        sigset_t none;
        sigemptyset(&none);
        (void)posix_spawnattr_setsigdefault(&attr, &defaults);
        (void)posix_spawnattr_setsigmask(&attr, &none);
        (void)posix_spawnattr_setpgroup(&attr, 0); // its own group: cancelling reaches only it
        (void)posix_spawnattr_setflags(
            &attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETPGROUP);
        pid_t pid = 0;
        const int err = ::posix_spawnp(&pid, args[0], &actions, &attr, args.data(), envp.data());
        (void)posix_spawn_file_actions_destroy(&actions);
        (void)posix_spawnattr_destroy(&attr);
        ::close(out[1]);
        if (err != 0) {
            output = std::string("Could not start ") + argv[0] + ": " + std::strerror(err);
        } else {
            spawned = true;
            {
                const std::scoped_lock lock(shared->mutex);
                shared->pid = pid;
                if (shared->cancel) {
                    shared->signal_cancel();
                }
            }
            std::string pending;
            std::optional<Clock::time_point> asked;
            bool killed = false;
            std::array<char, 4096> buf{};
            for (;;) {
                pollfd fd{out[0], POLLIN, 0};
                const int ready = ::poll(&fd, 1, 200);
                if (ready < 0 && errno != EINTR) {
                    break;
                }
                if (ready > 0) {
                    const ssize_t n = ::read(out[0], buf.data(), buf.size());
                    if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
                        break;
                    }
                    if (n > 0) {
                        pending.append(buf.data(), static_cast<std::size_t>(n));
                    }
                    std::size_t nl = 0;
                    while ((nl = pending.find('\n')) != std::string::npos) {
                        const std::string line = pending.substr(0, nl);
                        pending.erase(0, nl + 1);
                        std::istringstream words(line);
                        std::string word;
                        std::string phase;
                        words >> word >> phase;
                        if (word == "progress") {
                            std::uint64_t done = 0;
                            std::uint64_t total = 0;
                            words >> done >> total;
                            std::uint64_t all = 1;
                            {
                                const std::scoped_lock lock(shared->mutex);
                                shared->status.phase = phase;
                                if (phase == "download") {
                                    shared->status.bytes = done;
                                    shared->status.total = total;
                                }
                                all = std::max<std::uint64_t>(shared->status.total, 1);
                            }
                            activity.set_progress(phase == "extract"
                                                      ? -1.0F
                                                      : static_cast<float>(static_cast<double>(done) /
                                                                           static_cast<double>(all)));
                            continue;
                        }
                        output += line + "\n";
                        if (output.size() > kOutputTail) {
                            output.erase(0, output.size() - kOutputTail);
                        }
                    }
                }
                bool cancel = false;
                {
                    const std::scoped_lock lock(shared->mutex);
                    cancel = shared->cancel;
                }
                if (cancel && !asked.has_value()) {
                    asked = Clock::now();
                } else if (cancel && !killed && Clock::now() - *asked > kCancelGrace) {
                    (void)::kill(-pid, SIGKILL);
                    killed = true;
                }
            }
            output += pending;
            int wstatus = 0;
            while (::waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {
            }
            exit_code = WIFEXITED(wstatus) ? WEXITSTATUS(wstatus) : -1;
        }
        ::close(out[0]);
    } else {
        output = std::string("pipe() failed: ") + std::strerror(errno);
    }

    std::function<void()> wake;
    bool installed = false;
    State outcome = State::Failed;
    std::string message;
    {
        const std::scoped_lock lock(shared->mutex);
        shared->pid = 0;
        Status& s = shared->status;
        s.seconds = std::chrono::duration<double>(Clock::now() - shared->started).count();
        s.phase.clear();
        const std::string last = last_line(output);
        const auto said = [&output](std::string_view start) {
            return output.starts_with(start) || output.find("\n" + std::string(start)) != std::string::npos;
        };
        if (spawned && exit_code == 0 && said("Installed: ")) {
            s.state = State::Done;
            s.message = "Installed in " + s.destination.string();
            installed = true;
        } else if (spawned && exit_code == 0 && said("Already installed: ")) {
            s.state = State::Done;
            s.already_installed = true;
            s.message = "Already installed";
        } else if (shared->cancel) {
            s.state = State::Cancelled;
            s.message = "Cancelled; nothing was installed";
        } else {
            s.state = State::Failed;
            std::string why = last;
            constexpr std::string_view prefix = "Baciccia setup: ";
            if (why.starts_with(prefix)) {
                why.erase(0, prefix.size());
            }
            s.message = why.empty() ? "The setup stopped (exit " + std::to_string(exit_code) + ")" : why;
        }
        if (installed) {
            installed_.fetch_add(1, std::memory_order_acq_rel); // before anyone sees it done
        }
        shared->running = false;
        wake = shared->wake;
        outcome = s.state;
        message = s.message;
    }
    switch (outcome) { // outside the lock: the registry calls back into `shared` when cancelling
    case State::Done: activity.finish(message); break;
    case State::Cancelled: activity.cancelled(message); break;
    default: activity.fail(message); break;
    }
    if (wake) {
        wake();
    }
}

} // namespace baccan::core

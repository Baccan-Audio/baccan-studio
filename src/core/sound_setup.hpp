// Optional, verified Baciccia sound libraries (docs/PLAYER.md#add-sounds-on-a-fresh-install): what the
// player window, MCP and the CLI share. The pinned manifest (`downloads.json`) is read here; the
// files are fetched, checked and unpacked by `setup_baciccia.py`, run as a separate process, so that
// there is a single implementation of the download and the archive checks. Not real-time safe.
#pragma once

#include <sys/types.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace baccan::core {

/// One library of the manifest and whether it is in the packs folder.
struct SoundDownload {
    enum class State : std::uint8_t {
        Available, ///< not installed
        Installed, ///< installed by the setup, at this version
        Conflict,  ///< a folder of that name holds something else; the setup leaves it untouched
    };
    std::string id;
    std::string folder;
    std::string source;
    std::string version;
    std::vector<std::string> authors;
    std::string licence;
    std::string archive_url;
    std::string sha256;
    std::uint64_t archive_bytes = 0;
    std::uint64_t unpacked_bytes = 0;
    std::vector<std::string> programs;
    State state = State::Available;
};

[[nodiscard]] const char* sound_download_state_name(SoundDownload::State state) noexcept;

struct SoundDownloadList {
    std::vector<SoundDownload> libraries;
    std::filesystem::path packs; ///< where they are installed
    std::string error;           ///< the manifest could not be read
};

/// Reads `manifest` and checks each library's folder under `packs`.
[[nodiscard]] SoundDownloadList read_sound_downloads(const std::filesystem::path& manifest,
                                                     const std::filesystem::path& packs);

class SoundSetup {
public:
    enum class State : std::uint8_t { Idle, Running, Done, Failed, Cancelled };

    struct Status {
        State state = State::Idle;
        std::uint64_t job = 0;
        std::string id;
        std::string folder;
        std::filesystem::path destination;
        std::string phase;         ///< "starting", "download", "extract" while running
        std::uint64_t bytes = 0;   ///< downloaded or copied so far
        std::uint64_t total = 0;   ///< the archive's size
        bool already_installed = false;
        std::string message;       ///< outcome, or the reason it failed
        double seconds = 0.0;
    };

    /// Finds the installed (or source tree) manifest and script; the packs folder is `data_dir()/packs`.
    SoundSetup();
    SoundSetup(const SoundSetup&) = delete;
    SoundSetup& operator=(const SoundSetup&) = delete;
    SoundSetup(SoundSetup&&) = delete;
    SoundSetup& operator=(SoundSetup&&) = delete;
    /// Stops a running install (its temporary files are removed) and waits for it.
    ~SoundSetup();

    /// Other files and folders (tests). Call while nothing runs.
    void set_files(std::filesystem::path script, std::filesystem::path manifest);
    void set_packs_dir(std::filesystem::path packs);
    void set_python(std::string python);
    /// Called from the worker thread when an install ends (wakes an idle UI). May be empty.
    void set_wake_callback(std::function<void()> wake);

    [[nodiscard]] SoundDownloadList list() const;
    [[nodiscard]] const std::filesystem::path& packs_dir() const noexcept { return packs_; }

    /// Starts installing library `id` (the person has agreed to the download), from `archive` when
    /// given (a local ZIP, verified against the same SHA-256) or else from the manifest's HTTPS URL.
    /// Empty when it started, or a reason it did not.
    std::string start(const std::string& id, const std::optional<std::filesystem::path>& archive = std::nullopt);
    /// Asks the running install to stop. False when nothing runs.
    bool cancel();
    [[nodiscard]] bool busy() const;
    [[nodiscard]] Status status() const;
    /// Increases each time an install puts a new library in place (the browser rescans).
    [[nodiscard]] std::uint64_t installed_count() const noexcept {
        return installed_.load(std::memory_order_acquire);
    }
    /// Cancels and joins, then stops calling the wake callback.
    void shutdown();

private:
    struct Shared;
    void run(std::vector<std::string> argv);
    void join();

    std::filesystem::path script_;
    std::filesystem::path manifest_;
    std::filesystem::path packs_;
    std::string python_ = "python3";
    std::shared_ptr<Shared> shared_;
    std::thread worker_;
    std::atomic<std::uint64_t> installed_{0};
};

} // namespace baccan::core

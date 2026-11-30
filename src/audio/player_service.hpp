// Loading instruments of sound packs and SFZ files into the preset player (docs/PLAYER.md): what the
// window, MCP and the CLI share. Audio is decoded away from the main thread; the project changes on
// the main thread, through the CommandBus, as one undo step.
#pragma once

#include "core/command_bus.hpp"
#include "core/instrument_source.hpp"
#include "core/sound_catalog.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace baccan::audio::player {

/// An instrument to load: a pack folder (with the instrument's id) or an `.sfz` file.
struct Source {
    std::filesystem::path path;
    std::string instrument_id; ///< packs only
};

/// An instrument with its audio decoded.
struct Prepared {
    std::vector<core::SampleSlotModel> zones;
    core::SoundReference sound;
    std::vector<std::pair<std::uint32_t, float>> params; ///< every parameter of the player
    std::size_t files = 0;
    std::size_t memory_bytes = 0; ///< decoded audio held in memory
    std::size_t zones_without_audio = 0;
    double seconds = 0.0; ///< reading and decoding
};

/// How far a load has got; safe to read while it runs.
struct Progress {
    std::atomic<std::size_t> done{0};
    std::atomic<std::size_t> total{0};
    std::atomic<bool> cancel{false};
};

/// Reads and decodes an instrument; an SFZ program takes its name, settings and presets from
/// `catalog` when it is listed there. Any thread. False, with `error` set, when the pack or the file
/// is refused, none of its audio can be read or the load was cancelled.
bool prepare(const Source& source, Prepared& out, std::string& error, Progress* progress = nullptr,
             const core::SoundCatalog& catalog = core::SoundCatalog::builtin());

enum class State : std::uint8_t { Idle, Loading, Done, Failed };

struct Status {
    State state = State::Idle;
    std::uint64_t job = 0;
    std::uint32_t track_id = 0; ///< of the player (0 while a new track is still to be made)
    Source source;
    std::string name; ///< the instrument, once read
    std::string message;
    std::size_t zones = 0;
    std::size_t memory_bytes = 0;
    double seconds = 0.0;
};

class PlayerService {
public:
    explicit PlayerService(core::CommandBus& bus);
    PlayerService(const PlayerService&) = delete;
    PlayerService& operator=(const PlayerService&) = delete;
    PlayerService(PlayerService&&) = delete;
    PlayerService& operator=(PlayerService&&) = delete;
    ~PlayerService();

    /// Called from a worker thread when a load finished (wakes an idle UI).
    void set_wake_callback(std::function<void()> wake);
    /// The sound catalogue loads take names and presets from (default: the application's). It must
    /// outlive the service.
    void set_catalog(const core::SoundCatalog& catalog) noexcept { catalog_ = &catalog; }

    /// Starts loading into the player of `track_id` (0: a new track). A load still running is given
    /// up. Returns `Failed` at once when the track cannot take it.
    Status start(std::uint32_t track_id, Source source);
    /// Applies a finished load. Call every frame.
    void poll();
    [[nodiscard]] bool busy() const noexcept { return status_.state == State::Loading; }
    /// Loads still reading at this moment: the current one and at most one given up.
    [[nodiscard]] std::size_t loads_running() const noexcept { return abandoned_.size() + (job_ ? 1U : 0U); }
    [[nodiscard]] const Status& status() const noexcept { return status_; }
    /// The load with that job number, the latest or an earlier one (the last 64 are kept).
    [[nodiscard]] std::optional<Status> status_of(std::uint64_t job) const {
        if (status_.job == job) {
            return status_;
        }
        for (const Status& s : past_) {
            if (s.job == job) {
                return s;
            }
        }
        return std::nullopt;
    }
    /// Fraction of the files decoded, 0 .. 1.
    [[nodiscard]] float progress() const noexcept;
    /// Waits for the running load and applies it (MCP, tests). False if it is still running.
    bool wait(std::chrono::milliseconds timeout);
    void cancel();

private:
    struct Job;
    void launch(); ///< starts reading `status_.source`
    void prune_abandoned();

    core::CommandBus& bus_;
    const core::SoundCatalog* catalog_ = &core::SoundCatalog::builtin();
    Status status_;
    std::deque<Status> past_;
    std::uint64_t next_job_ = 1;
    std::uint64_t generation_ = 0; ///< the project the load belongs to
    std::function<void()> wake_;
    std::shared_ptr<Job> job_;
    std::vector<std::shared_ptr<Job>> abandoned_; ///< cancelled, still finishing
    bool waiting_ = false; ///< `status_` waits for the abandoned loads to finish
};

/// Why a load cannot go to `track_id` (0, a new track, is fine); empty when it can.
[[nodiscard]] std::string refusal(const core::ProjectModel& project, std::uint32_t track_id);
/// Puts a prepared instrument on the player of `track_id` (0: a new track). One undo step.
Status apply(core::CommandBus& bus, std::uint32_t track_id, Prepared prepared);

} // namespace baccan::audio::player

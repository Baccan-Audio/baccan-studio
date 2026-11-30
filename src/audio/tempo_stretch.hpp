// Audio clips that follow the project tempo with their pitch kept (D-022): the time-stretched
// renderings they play, made on a worker thread (or offline, for export and friends) from the same
// function, and how they reach the audio thread.
//
// A clip that follows the tempo always knows which second of its source belongs to a moment of the
// timeline (`core::ClipTimeline`). A rendering says where that source second lies in it
// (`core::ClipWarp`). So any rendering, also one made for an earlier tempo, plays exactly in time;
// only its pitch is off until the one for the current tempo arrives. Without a rendering the clip
// reads its source at the speed the tempo asks for (the pitch follows the speed). A change swaps the
// rendering inside the clip's `StretchSlot` with a short crossfade: no locks, no allocation and no
// reference counting on the audio thread.
#pragma once

#include "audio/graveyard.hpp"
#include "core/clip_tempo.hpp"
#include "core/project_model.hpp"
#include "core/tempo_map.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace baccan::audio {

/// A pitch-preserving rendering of a followed clip's source. Immutable.
struct StretchedAudio {
    std::shared_ptr<const core::AudioClipBuffer> buffer; ///< its time axis is the output of `warp`
    core::ClipWarp warp;
};

/// The rendering one followed clip plays.
///
/// Threads: `publish` from non-real-time threads; `begin_block_rt` and the `_rt` queries from the
/// audio thread only. Destroy only when the audio thread no longer uses it (its plan is retired).
class StretchSlot {
public:
    /// `audio` null: the source.
    struct Version {
        std::shared_ptr<const StretchedAudio> audio;
    };
    static_assert(std::atomic<const Version*>::is_always_lock_free);

    explicit StretchSlot(std::shared_ptr<const core::AudioClipBuffer> source) noexcept : source_(std::move(source)) {}
    StretchSlot(const StretchSlot&) = delete;
    StretchSlot& operator=(const StretchSlot&) = delete;
    StretchSlot(StretchSlot&&) = delete;
    StretchSlot& operator=(StretchSlot&&) = delete;
    ~StretchSlot() {
        delete pending_.exchange(nullptr, std::memory_order_acq_rel);
        delete current_;
        delete previous_;
    }

    [[nodiscard]] const std::shared_ptr<const core::AudioClipBuffer>& source() const noexcept { return source_; }

    /// Non-RT, only before the audio thread can reach the slot: what it plays from its first block.
    void preset(std::shared_ptr<const StretchedAudio> audio) {
        delete current_;
        current_ = new Version{std::move(audio)};
    }
    /// Non-RT: offers the newest rendering (null: the source). One never taken is dropped.
    void publish(std::shared_ptr<const StretchedAudio> audio) {
        delete pending_.exchange(new Version{std::move(audio)}, std::memory_order_acq_rel);
    }

    /// RT, once per block before reading (more calls with the same `clock` do nothing). `clock`
    /// counts the engine's output frames; a swap crossfades over `fade_frames` of them.
    void begin_block_rt(std::uint64_t clock, std::uint32_t fade_frames, Graveyard& graveyard) noexcept {
        if (started_ && clock == clock_) {
            return;
        }
        started_ = true;
        clock_ = clock;
        if (fading_ && clock >= fade_start_ + fade_) {
            // A full graveyard queue keeps the old version for the next block: never freed here.
            if (previous_ == nullptr || graveyard.retire(const_cast<Version*>(previous_))) {
                previous_ = nullptr;
                fading_ = false;
            }
        }
        if (!fading_) { // a swap waits for the running crossfade, so nothing ever jumps
            if (const Version* next = pending_.exchange(nullptr, std::memory_order_acquire); next != nullptr) {
                previous_ = current_;
                current_ = next;
                fade_start_ = clock;
                fade_ = std::max<std::uint32_t>(fade_frames, 1U);
                fading_ = true;
            }
        }
    }

    /// RT: the rendering in use (null: the source).
    [[nodiscard]] const StretchedAudio* current_rt() const noexcept {
        return current_ != nullptr ? current_->audio.get() : nullptr;
    }
    /// RT: while a swap crossfades, the rendering it leaves (null: the source).
    [[nodiscard]] const StretchedAudio* previous_rt() const noexcept {
        return previous_ != nullptr ? previous_->audio.get() : nullptr;
    }
    /// RT: the weight of `current_rt` at block offset `offset` (1 outside a crossfade).
    [[nodiscard]] float weight_rt(std::uint32_t offset) const noexcept {
        const std::uint64_t at = clock_ + offset;
        if (!fading_ || at >= fade_start_ + fade_) {
            return 1.0F;
        }
        return static_cast<float>(at - fade_start_ + 1) / static_cast<float>(fade_ + 1);
    }

private:
    std::shared_ptr<const core::AudioClipBuffer> source_;
    std::atomic<const Version*> pending_{nullptr};
    // Owned by the audio thread:
    const Version* current_ = nullptr;
    const Version* previous_ = nullptr;
    std::uint64_t clock_ = 0;
    std::uint64_t fade_start_ = 0;
    std::uint32_t fade_ = 1;
    bool fading_ = false;
    bool started_ = false;
};

/// True when the clip plays a time-stretched rendering under `tempo`: it follows the tempo, keeps
/// its pitch, has audio and does not play it at its own speed throughout.
[[nodiscard]] bool clip_needs_stretch(const core::ClipModel& clip, const core::TempoMap& tempo);

/// Offline (blocking, never on the audio thread): the rendering the clip plays under `tempo`, pitch
/// edits included. Renderings are cached and shared with the live service. Null when the clip needs
/// none, or the render failed.
[[nodiscard]] std::shared_ptr<const StretchedAudio> render_stretched_audio(const core::ClipModel& clip,
                                                                           const core::TempoMap& tempo);

/// Offline: a clip that follows the tempo as a clip at its own speed that sounds the same under
/// `tempo` (the stretch and any pitch edit rendered into its audio). Nullopt when a render failed.
[[nodiscard]] std::optional<core::ClipModel> followed_clip_as_heard(const core::ClipModel& clip,
                                                                    const core::TempoMap& tempo);

enum class StretchState : std::uint8_t {
    NotStretched = 0, ///< plays its source at its own speed
    Rendering,        ///< the rendering for the current tempo or edit is being made
    Ready,
    Failed,
};
[[nodiscard]] const char* stretch_state_name(StretchState state) noexcept; ///< "ready", ...

struct StretchStatus {
    StretchState state = StretchState::NotStretched;
    float progress = 0.0F;   ///< 0..1 of the render
    double ready_ms = 0.0;   ///< from the change to the finished rendering (0 until then)
    double pending_ms = 0.0; ///< while rendering: how long the clip has not been up to date
    std::string error;       ///< when Failed
};

/// The live renderer: one worker thread. A change waits a moment to settle (a tempo drag makes many),
/// clips at the playhead go first, and a render nothing wants any more is abandoned.
///
/// `bind` and `retain` are called by the engine while it compiles the project (main thread); every
/// method is thread-safe and returns without waiting for a render.
class TempoStretchService {
public:
    struct Options {
        std::chrono::milliseconds settle{60};
    };
    using Key = std::pair<std::uint32_t, std::uint32_t>; ///< track id, clip id

    TempoStretchService() : TempoStretchService(Options{}) {}
    explicit TempoStretchService(const Options& options) : options_(options) {}
    TempoStretchService(const TempoStretchService&) = delete;
    TempoStretchService& operator=(const TempoStretchService&) = delete;
    TempoStretchService(TempoStretchService&&) = delete;
    TempoStretchService& operator=(TempoStretchService&&) = delete;
    ~TempoStretchService();

    /// The slot a followed, pitch-keeping clip plays through, queuing a render when the tempo or the
    /// clip changed; null for any other clip. `playhead_s`: timeline seconds, while playing.
    std::shared_ptr<StretchSlot> bind(std::uint32_t track_id, const core::ClipModel& clip, const core::TempoMap& tempo,
                                      std::optional<double> playhead_s = std::nullopt);
    /// Forgets the clips not listed.
    void retain(const std::vector<Key>& alive);

    [[nodiscard]] StretchStatus status(std::uint32_t track_id, std::uint32_t clip_id) const;
    /// How many clips are not rendered up to date.
    [[nodiscard]] std::size_t pending() const;
    /// The finished, up-to-date rendering of some clip that plays `source`, else null (auditions).
    [[nodiscard]] std::shared_ptr<const StretchedAudio> current_rendering(const core::AudioClipBuffer* source) const;
    /// True when some clip bound here (followed, pitch kept) plays `source`.
    [[nodiscard]] bool keeps_pitch_of(const core::AudioClipBuffer* source) const;
    /// Waits until nothing is pending (tests, headless tools). False on timeout.
    bool wait_idle(std::chrono::milliseconds timeout);
    /// Called from the worker thread when a status changes (to wake an idle UI). Thread-safe.
    void set_wake_callback(std::function<void()> wake);
    /// Called on the worker thread while a render runs (tests of slow renders).
    void set_progress_hook_for_tests(std::function<void()> hook);

private:
    struct Target {
        core::ClipModel clip; ///< what to render (audio, pitch edit); immutable parts are shared
        core::TempoMap tempo{120.0};
        core::ClipWarp warp;
        std::shared_ptr<const tune::PitchEdit> edit; ///< null: nothing to apply
        double start_s = 0.0;
        double end_s = 0.0;
    };
    struct Clip {
        Target target;
        std::uint64_t serial = 0;      ///< of the target
        std::uint64_t done_serial = 0; ///< last target fully dealt with
        std::uint64_t order = 0;       ///< the most recently changed clip goes first
        double distance_s = 0.0;       ///< from the playhead
        std::chrono::steady_clock::time_point changed;
        std::chrono::steady_clock::time_point busy_since;
        StretchStatus status;
        std::shared_ptr<StretchSlot> slot;
        std::shared_ptr<const StretchedAudio> rendering; ///< of the finished target (null: the source)
    };

    [[nodiscard]] static bool same_target(const Target& a, const Target& b) noexcept;
    void finish_locked(Clip& clip, std::shared_ptr<const StretchedAudio> audio);
    void worker();
    void wake();

    Options options_;
    mutable std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable idle_cv_;
    std::map<Key, std::shared_ptr<Clip>> clips_;
    std::function<void()> wake_;
    std::function<void()> hook_;
    std::uint64_t order_ = 0;
    bool stop_ = false;
    std::thread thread_;
};

} // namespace baccan::audio

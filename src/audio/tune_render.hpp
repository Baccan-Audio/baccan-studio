// Baccan Tune: rendering the pitch edits of clips, live (a worker thread feeding `TuneSlot`s) and
// offline (export, freeze, bounce, Save as sample). Both use `tune::RenderPlan`, so what is exported
// is what is heard.
#pragma once

#include "audio/tune_service.hpp"
#include "audio/tune_slot.hpp"
#include "core/project_model.hpp"
#include "core/tempo_map.hpp"
#include "tune/render.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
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

/// True when what the clip plays differs from its buffer: an audio clip with a pitch edit that
/// changes something.
[[nodiscard]] bool clip_needs_tune_render(const core::ClipModel& clip) noexcept;

/// Offline (blocking, never on the audio thread): the buffer the clip plays with its pitch edit
/// rendered, same rate and length as `clip.audio_buffer`. Analyses the recording first if no cached
/// analysis exists. Null when the clip needs no render, or the render failed.
[[nodiscard]] std::shared_ptr<const core::AudioClipBuffer> render_tuned_audio(const core::ClipModel& clip,
                                                                              const core::TempoMap& tempo);

/// `clip` as it sounds: its edit rendered into the buffer and removed, and a clip that follows the
/// tempo (D-022) stretched and turned into a clip at its own speed. Unchanged when it needs neither;
/// nullopt when a render failed.
[[nodiscard]] std::optional<core::ClipModel> tuned_clip(const core::ClipModel& clip, const core::TempoMap& tempo);

/// Where offline renders look for (and keep) analyses; the defaults match `TuneService`'s.
void set_offline_tune_options(const TuneService::Options& options);

enum class TuneRenderState : std::uint8_t {
    NotEdited = 0, ///< plays its own audio
    Analysing,     ///< waiting for the pitch analysis; plays what it played before
    Rendering,     ///< a newer edit is being rendered
    Ready,         ///< what plays is the current edit
    Failed,
};
[[nodiscard]] const char* tune_render_state_name(TuneRenderState state) noexcept; ///< "ready", ...

struct TuneRenderStatus {
    TuneRenderState state = TuneRenderState::NotEdited;
    float progress = 0.0F;       ///< 0..1 of the analysis or the render
    std::string error;           ///< when Failed
    std::uint64_t publications = 0; ///< versions handed to the audio thread so far
    /// Milliseconds from the newest change to the first version that contains it, and to the
    /// finished render (0 until then).
    double first_ms = 0.0;
    double ready_ms = 0.0;
    /// While analysing or rendering: how long the clip has not been up to date (ms), across
    /// changes that follow each other (for a "rendering" indicator that does not flicker).
    double pending_ms = 0.0;

    [[nodiscard]] bool pending() const noexcept {
        return state == TuneRenderState::Analysing || state == TuneRenderState::Rendering;
    }
};

/// The live renderer. One worker thread; the newest change wins (a long render is abandoned for a
/// newer one, short ones and previews are finished, so continuous dragging always keeps sounding).
///
/// `bind` and `retain` are called by the engine while it compiles the project (main thread); every
/// method is thread-safe and returns without waiting for a render.
class TuneRenderService {
public:
    struct Options {
        /// Changes up to this much audio are rendered in one go; longer ones get a preview first.
        double direct_seconds = 1.5;
        double preview_seconds = 1.0;       ///< length of the preview window
        double preview_lead_seconds = 0.15; ///< how much of it lies before the focus point
        double patch_fade_seconds = 0.012;
    };
    using Key = std::pair<std::uint32_t, std::uint32_t>; ///< track id, clip id

    explicit TuneRenderService(TuneService& analysis);
    TuneRenderService(TuneService& analysis, const Options& options);
    TuneRenderService(const TuneRenderService&) = delete;
    TuneRenderService& operator=(const TuneRenderService&) = delete;
    TuneRenderService(TuneRenderService&&) = delete;
    TuneRenderService& operator=(TuneRenderService&&) = delete;
    ~TuneRenderService();

    /// The slot the clip plays through, creating it and queuing a render when needed; null while the
    /// clip has never needed one (unless `always`, e.g. a preview that should hear the first edit).
    /// A slot stays for as long as its clip and buffer do, so removing the edits (or undo)
    /// crossfades back. `playhead_s` (timeline seconds, while playing) says where a preview matters
    /// most.
    std::shared_ptr<TuneSlot> bind(std::uint32_t track_id, const core::ClipModel& clip, const core::TempoMap& tempo,
                                   std::optional<double> playhead_s = std::nullopt, bool always = false);
    /// Forgets the clips not listed.
    void retain(const std::vector<Key>& alive);

    [[nodiscard]] std::shared_ptr<TuneSlot> slot(std::uint32_t track_id, std::uint32_t clip_id) const;
    [[nodiscard]] TuneRenderStatus status(std::uint32_t track_id, std::uint32_t clip_id) const;
    /// How many clips are not rendered up to date (waiting or rendering).
    [[nodiscard]] std::size_t pending() const;
    /// Called from the worker thread when a status changes (e.g. to wake an idle UI). Thread-safe.
    void set_wake_callback(std::function<void()> wake);
    /// Waits until nothing is pending (tests, headless tools). False on timeout.
    bool wait_idle(std::chrono::milliseconds timeout);
    /// Pauses before every chunk of a long render (tests of cancellation).
    void set_chunk_hook_for_tests(std::function<void()> hook);

private:
    struct Target {
        std::shared_ptr<const core::AudioClipBuffer> buffer;
        std::shared_ptr<const tune::PitchEdit> edit;
        double transpose = 0.0;
        double scale = 1.0;
        double playhead_frame = -1.0; ///< buffer frame, -1 when not playing
    };
    /// A finished render, kept so that a clip that plays the same audio with the same edit (the
    /// other half of a split, a duplicate, a clip back from undo or unfreeze) has it at once.
    struct Rendered {
        std::shared_ptr<const core::AudioClipBuffer> buffer;
        std::shared_ptr<const tune::PitchEdit> edit;
        double transpose = 0.0;
        double scale = 1.0;
        std::vector<std::shared_ptr<const TunePiece>> pieces;
        std::shared_ptr<const tune::Recording> recording;
        std::shared_ptr<const PitchAnalysis> analysis;
    };
    struct Clip {
        // Guarded by the service mutex:
        Target target;
        std::uint64_t serial = 0;      ///< of the target
        std::uint64_t done_serial = 0; ///< last target fully dealt with
        std::uint64_t order = 0;       ///< the most recently changed clip goes first
        std::chrono::steady_clock::time_point changed;
        std::chrono::steady_clock::time_point busy_since;
        std::chrono::steady_clock::time_point retry_at;
        TuneRenderStatus status;
        std::atomic<bool> cancel{false};
        std::shared_ptr<TuneSlot> slot;
        std::shared_ptr<const Rendered> complete; ///< the last finished render
        // Worker only (set before the clip is visible to it):
        std::shared_ptr<const tune::Recording> recording;
        std::shared_ptr<const PitchAnalysis> analysis;
        std::vector<std::shared_ptr<const TunePiece>> base;  ///< pieces of the last finished render
        std::vector<std::shared_ptr<const TunePiece>> spare; ///< finished pieces of an abandoned one
        std::shared_ptr<const tune::PitchEdit> previous_edit;
        std::uint64_t requested_serial = 0; ///< target the analysis was last (re)started for
    };

    /// A finished render of exactly `target`, from a live clip or a recently removed one.
    [[nodiscard]] std::shared_ptr<const Rendered> find_rendered_locked(const Target& target) const;
    void worker();
    /// One attempt at the newest target of `clip`.
    void process(Clip& clip, const Target& target, std::uint64_t serial);
    void publish(Clip& clip, std::uint64_t serial, std::unique_ptr<TuneVersion> version);
    void finish(Clip& clip, std::uint64_t serial, TuneRenderState state, const std::string& error = {});
    void report(Clip& clip, std::uint64_t serial, TuneRenderState state, float progress);
    [[nodiscard]] std::shared_ptr<const tune::Recording> recording_for(Clip& clip, const Target& target,
                                                                      const std::shared_ptr<const PitchAnalysis>& analysis);
    void wake();

    TuneService& analysis_;
    Options options_;
    mutable std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable idle_cv_;
    std::map<Key, std::shared_ptr<Clip>> clips_;
    std::deque<std::shared_ptr<const Rendered>> recent_; ///< of clips that went away, newest first
    std::vector<std::pair<std::weak_ptr<const PitchAnalysis>, std::weak_ptr<const tune::Recording>>> recordings_;
    std::function<void()> wake_;
    std::function<void()> chunk_hook_;
    std::uint64_t order_ = 0;
    bool stop_ = false;
    std::thread thread_;
};

} // namespace baccan::audio

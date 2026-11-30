// Baccan Tune - the renderer: pitch shift, time stretch and formant control of an edited recording.
//
// Time domain only (monophonic material):
//  - voiced audio: TD-PSOLA on pitch marks taken from the pitch contour; the formant shift resamples
//    each grain, so pitch and formants are independent;
//  - unvoiced audio that is moved or stretched: overlap-add with a waveform-similarity search, with
//    the speed locked to 1 around transients;
//  - notes pulled apart: silence; level-only edits: a gain curve on the untouched samples.
//
// The result has the same length and alignment as the source. Only the edited parts are computed:
// a `RenderPlan` lists them as segments, and everything outside a segment **is** the source (bit
// identical). Any range of a segment renders to the same samples as the whole segment, so a live
// preview, the final render and an offline export are one algorithm.
//
// Offline code (it allocates; never call it from the audio thread). Deterministic.
#pragma once

#include "tune/edit.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace baccan::tune {

/// The audio a render starts from. `left` / `right` may be the same buffer (mono).
struct RenderAudio {
    const float* left = nullptr;
    const float* right = nullptr;
    std::size_t frames = 0;
    double sample_rate = 48000.0;
    /// Source seconds per second of this buffer: the edit and the contour are in source seconds, so
    /// buffer frame = source seconds / buffer_scale * sample_rate (not 1 for time-stretched clips).
    double buffer_scale = 1.0;
};

/// A recording to render from, with what is derived from it once: the voiced runs of the contour and
/// their pitch marks (computed on first use). Thread-safe; share one between all renders.
class Recording {
public:
    /// A stretch of voiced audio: contour frames [first_frame, end_frame), buffer frames [from, to).
    struct VoicedRun {
        std::size_t first_frame = 0;
        std::size_t end_frame = 0;
        double from = 0.0;
        double to = 0.0;
    };

    /// `keep_alive` owns the samples `audio` points to.
    Recording(const RenderAudio& audio, std::shared_ptr<const void> keep_alive,
              std::shared_ptr<const PitchContour> contour);

    [[nodiscard]] const RenderAudio& audio() const noexcept { return audio_; }
    [[nodiscard]] const PitchContour& contour() const noexcept { return *contour_; }
    [[nodiscard]] const std::vector<VoicedRun>& runs() const noexcept { return runs_; }
    /// Buffer frames per contour frame.
    [[nodiscard]] double hop_frames() const noexcept { return hop_frames_; }
    [[nodiscard]] double frame_of_source(double source_s) const noexcept {
        return source_s / audio_.buffer_scale * audio_.sample_rate;
    }
    /// Index of the run containing buffer frame `position`, or -1.
    [[nodiscard]] int run_at(double position) const noexcept;
    /// Pitch period (buffer frames) the contour gives at `position` of run `run`.
    [[nodiscard]] double period_at(std::size_t run, double position) const noexcept;
    /// The pitch marks of a run: one per period, ascending, in buffer frames, reaching one period
    /// past each end.
    [[nodiscard]] std::shared_ptr<const std::vector<double>> marks(std::size_t run) const;

private:
    [[nodiscard]] std::vector<double> find_marks(const VoicedRun& run, std::size_t index) const;

    RenderAudio audio_;
    std::shared_ptr<const void> keep_alive_;
    std::shared_ptr<const PitchContour> contour_;
    double hop_frames_ = 0.0;
    std::vector<VoicedRun> runs_;
    std::vector<std::vector<float>> run_hz_; ///< per run and contour frame, gaps filled
    mutable std::mutex mutex_;
    mutable std::vector<std::shared_ptr<const std::vector<double>>> marks_;
};

/// One processed stretch of the output: buffer frames [first, first + count).
struct RenderSegment {
    std::size_t first = 0;
    std::size_t count = 0;
    /// Equal signatures (of plans on the same `Recording`) mean equal samples.
    std::uint64_t signature = 0;
    bool synthesis = false; ///< false: the source with a level curve only

    [[nodiscard]] std::size_t end() const noexcept { return first + count; }
};

/// How one edit of a recording is rendered. Immutable once made; `render` is thread-safe.
class RenderPlan {
public:
    /// Plans the render of `edit`. `transpose` is what playback adds (semitones; varispeed clips), so
    /// that scale correction applies to what is heard. Null when `cancel` was set.
    [[nodiscard]] static std::shared_ptr<const RenderPlan>
    make(std::shared_ptr<const Recording> recording, const PitchEdit& edit, double transpose = 0.0,
         const std::atomic<bool>* cancel = nullptr);

    ~RenderPlan();
    RenderPlan(const RenderPlan&) = delete;
    RenderPlan& operator=(const RenderPlan&) = delete;
    RenderPlan(RenderPlan&&) = delete;
    RenderPlan& operator=(RenderPlan&&) = delete;

    [[nodiscard]] const Recording& recording() const noexcept { return *recording_; }
    /// Ordered, not overlapping. Empty: the render is the source.
    [[nodiscard]] const std::vector<RenderSegment>& segments() const noexcept { return segments_; }
    /// Writes output frames [segment.first + offset, ... + count) of segment `index`.
    void render(std::size_t index, std::size_t offset, std::size_t count, float* left, float* right) const;
    /// The whole edited recording (the source outside the segments).
    void render_all(std::vector<float>& left, std::vector<float>& right) const;

private:
    struct SegmentData;
    struct Builder;
    explicit RenderPlan(std::shared_ptr<const Recording> recording);

    std::shared_ptr<const Recording> recording_;
    std::vector<RenderSegment> segments_;
    std::vector<std::unique_ptr<SegmentData>> data_;
};

} // namespace baccan::tune

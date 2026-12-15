#include "tune/render.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>
#include <utility>

namespace baccan::tune {

namespace {

constexpr double kFadeSeconds = 0.008;      ///< seam crossfade
constexpr double kGainRampSeconds = 0.005;  ///< level change at a note edge
constexpr double kRampFrames = 8.0;         ///< pitch ramp next to untouched notes (contour frames)
constexpr int kBoundaryFrames = 3;          ///< smoothing of the shift between two edited notes
constexpr float kShiftEps = 1e-4F;          ///< semitones / cents below this change nothing
constexpr double kIdentityEps = 0.5;        ///< buffer frames
constexpr double kMaxPhaseNudge = 0.04;     ///< period change per period while re-aligning
constexpr double kGrainHopSeconds = 0.006;  ///< unvoiced overlap-add
constexpr double kSearchSeconds = 0.004;    ///< unvoiced similarity search
constexpr double kTransientSeconds = 0.015; ///< half width of the locked zone around an onset
constexpr float kMuteGainDb = -60.0F;

double raised_cosine(double x) noexcept {
    return 0.5 - 0.5 * std::cos(std::numbers::pi * std::clamp(x, 0.0, 1.0));
}

// ---- Band-limited interpolation ---------------------------------------------------------------------

constexpr int kSincHalf = 8; ///< zero crossings on each side
constexpr int kSincSteps = 512;

/// Kaiser-windowed sinc, tabulated for x in [0, kSincHalf].
class SincTable {
public:
    SincTable() {
        const auto bessel = [](double x) {
            double sum = 1.0;
            double term = 1.0;
            for (int k = 1; k < 40; ++k) {
                term *= (x / (2.0 * k)) * (x / (2.0 * k));
                sum += term;
            }
            return sum;
        };
        constexpr double kBeta = 8.0;
        for (std::size_t i = 0; i < table_.size(); ++i) {
            const double x = static_cast<double>(i) / kSincSteps;
            if (x >= kSincHalf) {
                table_[i] = 0.0F;
                continue;
            }
            const double sinc = i == 0 ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
            const double r = x / kSincHalf;
            table_[i] = static_cast<float>(sinc * bessel(kBeta * std::sqrt(1.0 - r * r)) / bessel(kBeta));
        }
    }

    [[nodiscard]] float at(double x) const noexcept {
        const double p = std::fabs(x) * kSincSteps;
        const auto i = static_cast<std::size_t>(p);
        if (i + 1 >= table_.size()) {
            return 0.0F;
        }
        const auto f = static_cast<float>(p - static_cast<double>(i));
        return table_[i] + f * (table_[i + 1] - table_[i]);
    }

private:
    std::array<float, kSincHalf * kSincSteps + 2> table_{};
};

const SincTable& sinc_table() {
    static const SincTable table;
    return table;
}

float read_or_zero(const float* x, std::size_t frames, std::ptrdiff_t i) noexcept {
    return i >= 0 && static_cast<std::size_t>(i) < frames ? x[i] : 0.0F;
}

/// Reads both channels at a fractional position, low-passed to `cutoff` (<= 1) of Nyquist.
void read_band_limited(const RenderAudio& a, double position, double cutoff, float& left, float& right) noexcept {
    const SincTable& table = sinc_table();
    const double half = kSincHalf / cutoff;
    const auto lo = static_cast<std::ptrdiff_t>(std::ceil(position - half));
    const auto hi = static_cast<std::ptrdiff_t>(std::floor(position + half));
    float sl = 0.0F;
    float sr = 0.0F;
    float norm = 0.0F;
    for (std::ptrdiff_t i = lo; i <= hi; ++i) {
        const float h = table.at(cutoff * (position - static_cast<double>(i)));
        sl += h * read_or_zero(a.left, a.frames, i);
        sr += h * read_or_zero(a.right, a.frames, i);
        norm += h;
    }
    if (std::fabs(norm) > 1e-6F) {
        sl /= norm;
        sr /= norm;
    }
    left = sl;
    right = sr;
}

// ---- Signatures ---------------------------------------------------------------------------------------

struct Hash {
    std::uint64_t h = 1469598103934665603ULL;
    void add(std::uint64_t v) noexcept { h = (std::rotl(h, 17) ^ v) * 1099511628211ULL; }
    void add(double v) noexcept { add(std::bit_cast<std::uint64_t>(v)); }
    void add(float v) noexcept { add(static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(v))); }
};

// ---- Plan data ------------------------------------------------------------------------------------------

enum class PartKind : std::uint8_t { Silent, Voiced, Unvoiced };

/// One windowed piece of the source placed in the output.
struct Grain {
    double centre = 0.0;  ///< output frame
    double source = 0.0;  ///< source frame that lands on `centre`
    float left = 0.0F;    ///< window length before the centre (output frames)
    float right = 0.0F;   ///< and after it
    float formant = 1.0F; ///< read speed inside the grain
    float level = 1.0F;   ///< keeps the loudness when grains get closer or longer
};

/// A stretch of a segment made one way, with the crossfades to its neighbours.
struct Part {
    PartKind kind = PartKind::Silent;
    int run = -1;
    double from = 0.0;
    double to = 0.0;
    double fade_in_from = 0.0;
    double fade_in_to = 0.0;
    double fade_out_from = 0.0;
    double fade_out_to = 0.0;
    std::size_t first_grain = 0;
    std::size_t grain_count = 0;
    float max_support = 0.0F; ///< longest grain side

    [[nodiscard]] double weight(double n) const noexcept {
        if (n < fade_in_from || n >= fade_out_to) {
            return 0.0;
        }
        double w = 1.0;
        if (n < fade_in_to) {
            w *= raised_cosine((n - fade_in_from + 0.5) / (fade_in_to - fade_in_from));
        }
        if (n >= fade_out_from) {
            w *= 1.0 - raised_cosine((n - fade_out_from + 0.5) / (fade_out_to - fade_out_from));
        }
        return w;
    }
};

struct GainPoint {
    double frame = 0.0;
    float gain = 1.0F;
};

float gain_at(const std::vector<GainPoint>& points, double n) noexcept {
    if (points.empty()) {
        return 1.0F;
    }
    const auto it = std::upper_bound(points.begin(), points.end(), n,
                                     [](double v, const GainPoint& p) { return v < p.frame; });
    if (it == points.begin()) {
        return points.front().gain;
    }
    if (it == points.end()) {
        return points.back().gain;
    }
    const GainPoint& b = *it;
    const GainPoint& a = *(it - 1);
    const double span = b.frame - a.frame;
    if (span <= 0.0) {
        return b.gain;
    }
    return a.gain + static_cast<float>((n - a.frame) / span) * (b.gain - a.gain);
}

struct Interval {
    double from = 0.0;
    double to = 0.0;
};

} // namespace

// ---- Recording ------------------------------------------------------------------------------------------

Recording::Recording(const RenderAudio& audio, std::shared_ptr<const void> keep_alive,
                     std::shared_ptr<const PitchContour> contour)
    : audio_(audio), keep_alive_(std::move(keep_alive)), contour_(std::move(contour)) {
    if (contour_ == nullptr) {
        contour_ = std::make_shared<const PitchContour>();
    }
    if (audio_.right == nullptr) {
        audio_.right = audio_.left;
    }
    if (audio_.left == nullptr || !(audio_.sample_rate > 0.0) || !(audio_.buffer_scale > 0.0)) {
        audio_.frames = 0;
        audio_.sample_rate = std::max(audio_.sample_rate, 1.0);
        audio_.buffer_scale = 1.0;
    }
    hop_frames_ = frame_of_source(contour_->hop_s);
    const auto& f = contour_->frames;
    if (!(hop_frames_ > 0.0) || audio_.frames == 0) {
        return;
    }
    constexpr std::size_t kBridge = 2;    // unvoiced frames bridged inside a run
    constexpr std::size_t kShortest = 3;  // frames
    std::size_t i = 0;
    const auto voiced = [&](std::size_t k) { return f[k].voiced && f[k].hz > 20.0F; };
    while (i < f.size()) {
        if (!voiced(i)) {
            ++i;
            continue;
        }
        std::size_t last = i;
        for (std::size_t k = i + 1; k < f.size() && k - last <= kBridge + 1; ++k) {
            if (voiced(k)) {
                last = k;
            }
        }
        const std::size_t end = last + 1;
        VoicedRun run;
        run.first_frame = i;
        run.end_frame = end;
        run.from = std::max(0.0, (static_cast<double>(i) - 0.5) * hop_frames_);
        run.to = std::min(static_cast<double>(audio_.frames), (static_cast<double>(end) - 0.5) * hop_frames_);
        if (end - i >= kShortest && run.to > run.from) {
            std::vector<float> hz(end - i, 0.0F);
            std::size_t known = i;
            for (std::size_t k = i; k < end; ++k) {
                if (!voiced(k)) {
                    continue;
                }
                hz[k - i] = f[k].hz;
                for (std::size_t g = known + 1; g < k; ++g) {
                    const double t = static_cast<double>(g - known) / static_cast<double>(k - known);
                    hz[g - i] = static_cast<float>(f[known].hz + t * (f[k].hz - f[known].hz));
                }
                known = k;
            }
            runs_.push_back(run);
            run_hz_.push_back(std::move(hz));
        }
        i = end;
    }
    marks_.resize(runs_.size());
}

int Recording::run_at(double position) const noexcept {
    const auto it = std::upper_bound(runs_.begin(), runs_.end(), position,
                                     [](double v, const VoicedRun& r) { return v < r.from; });
    if (it == runs_.begin()) {
        return -1;
    }
    const auto i = static_cast<std::size_t>(it - runs_.begin()) - 1;
    return position < runs_[i].to ? static_cast<int>(i) : -1;
}

double Recording::period_at(std::size_t run, double position) const noexcept {
    const std::vector<float>& hz = run_hz_[run];
    const double k = std::clamp(position / hop_frames_ - static_cast<double>(runs_[run].first_frame), 0.0,
                                static_cast<double>(hz.size() - 1));
    const auto a = static_cast<std::size_t>(k);
    const std::size_t b = std::min(a + 1, hz.size() - 1);
    const double t = k - static_cast<double>(a);
    const double f = std::clamp(static_cast<double>(hz[a]) + t * static_cast<double>(hz[b] - hz[a]), 40.0, 2000.0);
    return std::max(8.0, audio_.sample_rate / f);
}

std::shared_ptr<const std::vector<double>> Recording::marks(std::size_t run) const {
    const std::scoped_lock lock(mutex_);
    if (marks_[run] == nullptr) {
        marks_[run] = std::make_shared<const std::vector<double>>(find_marks(runs_[run], run));
    }
    return marks_[run];
}

std::vector<double> Recording::find_marks(const VoicedRun& run, std::size_t index) const {
    const auto mono = [this](std::ptrdiff_t i) {
        return 0.5F * (read_or_zero(audio_.left, audio_.frames, i) + read_or_zero(audio_.right, audio_.frames, i));
    };
    // Start where the run is loudest: the largest peak of one period there.
    std::size_t best_frame = run.first_frame;
    float best_db = -1000.0F;
    for (std::size_t k = run.first_frame; k < run.end_frame; ++k) {
        if (contour_->frames[k].rms_db > best_db) {
            best_db = contour_->frames[k].rms_db;
            best_frame = k;
        }
    }
    const double centre = std::clamp(static_cast<double>(best_frame) * hop_frames_, run.from, run.to);
    const double period0 = period_at(index, centre);
    auto anchor = static_cast<std::ptrdiff_t>(std::llround(centre - 0.5 * period0));
    float peak = -1.0F;
    for (auto i = static_cast<std::ptrdiff_t>(centre - 0.5 * period0);
         i <= static_cast<std::ptrdiff_t>(centre + 0.5 * period0); ++i) {
        if (mono(i) > peak) {
            peak = mono(i);
            anchor = i;
        }
    }

    // The distance to the neighbouring period: the lag (near the contour's period) at which one
    // period of audio matches best.
    const auto step = [&](double from, int direction) {
        const double period = period_at(index, from + 0.5 * direction * period_at(index, from));
        const auto half = static_cast<std::ptrdiff_t>(std::max(8.0, std::round(0.5 * period)));
        const std::ptrdiff_t stride = std::max<std::ptrdiff_t>(1, half / 256);
        const auto base = static_cast<std::ptrdiff_t>(std::llround(from));
        const auto lo = static_cast<std::ptrdiff_t>(std::floor(0.75 * period));
        const auto hi = static_cast<std::ptrdiff_t>(std::ceil(1.25 * period));
        const auto score = [&](std::ptrdiff_t lag, std::ptrdiff_t every) {
            double ab = 0.0;
            double aa = 0.0;
            double bb = 0.0;
            for (std::ptrdiff_t j = -half; j < half; j += every) {
                const double a = mono(base + j);
                const double b = mono(base + direction * lag + j);
                ab += a * b;
                aa += a * a;
                bb += b * b;
            }
            return aa > 1e-12 && bb > 1e-12 ? ab / std::sqrt(aa * bb) : 0.0;
        };
        std::ptrdiff_t best = -1;
        double best_value = -1e9;
        double best_ncc = 0.0;
        const auto consider = [&](std::ptrdiff_t lag, std::ptrdiff_t every) {
            const double ncc = score(lag, every);
            const double value = ncc - 0.15 * std::fabs(static_cast<double>(lag) - period) / period;
            if (value > best_value) {
                best_value = value;
                best = lag;
                best_ncc = ncc;
            }
        };
        // A coarse search (every other lag and sample for long periods), then every lag around it.
        const std::ptrdiff_t coarse = period > 64.0 ? 2 : 1;
        for (std::ptrdiff_t lag = lo; lag <= hi; lag += coarse) {
            consider(lag, stride * coarse);
        }
        if (coarse > 1 && best >= 0) {
            const std::ptrdiff_t around = best;
            best_value = -1e9;
            for (std::ptrdiff_t lag = around - coarse; lag <= around + coarse; ++lag) {
                consider(lag, stride);
            }
        }
        if (best < 0 || best_ncc < 0.3) {
            return period; // noise: trust the contour
        }
        const double left = score(best - 1, stride);
        const double right = score(best + 1, stride);
        const double curve = left - 2.0 * best_ncc + right;
        const double offset = curve < -1e-12 ? std::clamp(0.5 * (left - right) / curve, -0.5, 0.5) : 0.0;
        return static_cast<double>(best) + offset;
    };

    std::vector<double> before;
    double m = static_cast<double>(anchor);
    const double reach_lo = run.from - 2.0 * period_at(index, run.from);
    while (m > reach_lo) {
        m -= step(m, -1);
        before.push_back(m);
    }
    std::vector<double> out(before.rbegin(), before.rend());
    m = static_cast<double>(anchor);
    out.push_back(m);
    const double reach_hi = run.to + 2.0 * period_at(index, run.to);
    while (m < reach_hi) {
        m += step(m, 1);
        out.push_back(m);
    }
    // At least three marks, so every grain has a neighbour on both sides.
    while (out.size() < 3) {
        out.push_back(out.back() + period0);
    }
    return out;
}

// ---- Plan -------------------------------------------------------------------------------------------------

struct RenderPlan::SegmentData {
    std::vector<Part> parts;
    std::vector<Grain> grains;
    std::vector<GainPoint> gain;
};

struct RenderPlan::Builder {
    const Recording& rec;
    const PitchEdit& edit;
    const std::atomic<bool>* cancel;
    double frames;
    double fade;

    std::vector<TimeAnchor> map; ///< source -> output, in buffer frames
    std::vector<float> shift;    ///< per contour frame, semitones
    std::vector<float> formant;  ///< per contour frame, cents
    /// Per contour frame, vibrato scale - 1: how much of the period-to-period movement the contour
    /// is too coarse to follow is added or taken away.
    std::vector<float> ripple;
    std::vector<Interval> untouched; ///< output spans of the notes the user did not change
    std::vector<std::uint8_t> neutral_voiced; ///< voiced frames that must come out as they are
    std::vector<GainPoint> gain;
    std::vector<Interval> active; ///< output spans that differ from the source

    Builder(const Recording& r, const PitchEdit& e, double transpose, const std::atomic<bool>* c)
        : rec(r), edit(e), cancel(c), frames(static_cast<double>(r.audio().frames)),
          fade(std::max(2.0, std::round(kFadeSeconds * r.audio().sample_rate))) {
        build_map();
        build_curves(transpose);
        build_gain();
        find_untouched();
        build_active();
    }

    [[nodiscard]] bool cancelled() const noexcept {
        return cancel != nullptr && cancel->load(std::memory_order_relaxed);
    }

    void build_map() {
        for (const TimeAnchor& a : time_map(edit)) {
            TimeAnchor f{rec.frame_of_source(a.source_s), rec.frame_of_source(a.output_s)};
            // The recording's length rules: the edit's duration is the same up to rounding.
            f.source_s = std::clamp(f.source_s, 0.0, frames);
            f.output_s = std::clamp(f.output_s, 0.0, frames);
            if (std::fabs(f.source_s - frames) < 2.0) {
                f.source_s = frames;
            }
            if (std::fabs(f.output_s - frames) < 2.0) {
                f.output_s = frames;
            }
            if (!map.empty()) {
                f.source_s = std::max(f.source_s, map.back().source_s);
                f.output_s = std::max(f.output_s, map.back().output_s);
                if (f.source_s == map.back().source_s && f.output_s == map.back().output_s) {
                    continue;
                }
            }
            map.push_back(f);
        }
        if (map.empty() || map.back().source_s < frames || map.back().output_s < frames) {
            map.push_back({frames, frames});
        }
    }

    /// The pitch and formant change of every contour frame, with smooth transitions that stay inside
    /// the edited notes (an untouched neighbour is reached with no change left).
    void build_curves(double transpose) {
        const PitchContour& contour = rec.contour();
        const std::vector<EditFrame> ef = edit_frames(contour, edit, transpose);
        const std::size_t n = ef.size();
        shift.assign(n, 0.0F);
        formant.assign(n, 0.0F);
        ripple.assign(n, 0.0F);
        neutral_voiced.assign(n, 0);
        std::vector<std::uint32_t> id(n, 0);
        for (std::size_t k = 0; k < n; ++k) {
            id[k] = ef[k].note_id;
            shift[k] = ef[k].note_id != 0 && ef[k].voiced ? ef[k].shift_semitones : 0.0F;
            formant[k] = ef[k].note_id != 0 ? ef[k].formant_cents : 0.0F;
        }
        for (const EditNote& note : edit.notes) {
            if (note.vibrato_amount() == 1.0F) {
                continue;
            }
            for (std::size_t k = 0; k < n; ++k) {
                if (id[k] == note.id && ef[k].voiced) {
                    ripple[k] = note.vibrato_amount() - 1.0F;
                }
            }
        }
        // The note when it is a "hard" one (see EditNote::hard): no glides or ramps around it.
        const bool any_hard = std::any_of(edit.notes.begin(), edit.notes.end(),
                                          [](const EditNote& note) { return note.hard; });
        const auto hard_note = [this, any_hard](std::uint32_t note_id) -> const EditNote* {
            const EditNote* note = any_hard && note_id != 0 ? edit.find(note_id) : nullptr; // find() is linear
            return note != nullptr && note->hard ? note : nullptr;
        };
        for (const Recording::VoicedRun& run : rec.runs()) {
            const std::size_t a = run.first_frame;
            const std::size_t b = std::min(run.end_frame, n);
            if (b <= a) {
                continue;
            }
            // Voiced frames next to a note (the onset or tail the segmenter left out, a slide between
            // two notes) follow it, so the pitch does not jump back for a few milliseconds.
            std::vector<std::uint32_t> owner(id.begin() + static_cast<std::ptrdiff_t>(a),
                                             id.begin() + static_cast<std::ptrdiff_t>(b));
            const std::size_t len = b - a;
            constexpr std::size_t kNone = static_cast<std::size_t>(-1);
            std::vector<std::size_t> prev(len, kNone);
            std::vector<std::size_t> next(len, kNone);
            for (std::size_t i = 0, last = kNone; i < len; ++i) {
                last = owner[i] != 0 ? i : last;
                prev[i] = last;
            }
            for (std::size_t i = len, last = kNone; i-- > 0;) {
                last = owner[i] != 0 ? i : last;
                next[i] = last;
            }
            std::vector<float> s(shift.begin() + static_cast<std::ptrdiff_t>(a),
                                 shift.begin() + static_cast<std::ptrdiff_t>(b));
            std::vector<float> fm(formant.begin() + static_cast<std::ptrdiff_t>(a),
                                  formant.begin() + static_cast<std::ptrdiff_t>(b));
            std::vector<std::uint32_t> bridged = owner;
            for (std::size_t i = 0; i < len; ++i) {
                if (owner[i] != 0 || !ef[a + i].voiced) {
                    continue;
                }
                const std::size_t p = prev[i];
                const std::size_t q = next[i];
                if (p != kNone && q != kNone && q - p <= 20) {
                    const float t = static_cast<float>(i - p) / static_cast<float>(q - p);
                    s[i] = shift[a + p] + t * (shift[a + q] - shift[a + p]);
                    fm[i] = formant[a + p] + t * (formant[a + q] - formant[a + p]);
                    bridged[i] = t < 0.5F ? owner[p] : owner[q];
                } else if (p != kNone && i - p <= 12) {
                    s[i] = shift[a + p];
                    fm[i] = formant[a + p];
                    bridged[i] = owner[p];
                } else if (q != kNone && q - i <= 12) {
                    s[i] = shift[a + q];
                    fm[i] = formant[a + q];
                    bridged[i] = owner[q];
                }
                if (const EditNote* note = hard_note(bridged[i]); note != nullptr) {
                    // Held on the note: the shift follows this frame, not the note's edge.
                    s[i] = static_cast<float>(target_midi(*note, edit.scale, transpose) -
                                              static_cast<double>(ef[a + i].source_midi));
                    ripple[a + i] = -1.0F;
                }
            }
            // Which notes of this run change pitch or formant at all?
            std::vector<std::uint32_t> changed;
            for (std::size_t i = 0; i < len; ++i) {
                if (bridged[i] != 0 && ef[a + i].voiced &&
                    (std::fabs(s[i]) > kShiftEps || std::fabs(fm[i]) > kShiftEps || hard_note(bridged[i]) != nullptr) &&
                    std::find(changed.begin(), changed.end(), bridged[i]) == changed.end()) {
                    changed.push_back(bridged[i]);
                }
            }
            const auto is_changed = [&](std::uint32_t note) {
                return note != 0 && std::find(changed.begin(), changed.end(), note) != changed.end();
            };
            // Two edited notes that touch: glide from one shift to the other.
            for (std::size_t i = 1; i < len; ++i) {
                if (bridged[i] == bridged[i - 1] || !is_changed(bridged[i]) || !is_changed(bridged[i - 1]) ||
                    hard_note(bridged[i]) != nullptr || hard_note(bridged[i - 1]) != nullptr) {
                    continue;
                }
                const std::size_t lo = i > static_cast<std::size_t>(kBoundaryFrames) + 1 ? i - kBoundaryFrames - 1 : 0;
                const std::size_t hi = std::min(len - 1, i + kBoundaryFrames);
                const float sa = s[lo];
                const float sb = s[hi];
                const float fa = fm[lo];
                const float fb = fm[hi];
                for (std::size_t k = lo + 1; k < hi; ++k) {
                    const float t = static_cast<float>(k - lo) / static_cast<float>(hi - lo);
                    s[k] = sa + t * (sb - sa);
                    fm[k] = fa + t * (fb - fa);
                }
            }
            // Next to untouched voiced audio the change ramps to nothing.
            std::vector<std::size_t> dist(len, kNone);
            for (std::size_t i = 0, d = kNone; i < len; ++i) {
                d = !is_changed(bridged[i]) ? 0 : (d == kNone ? kNone : d + 1);
                dist[i] = d;
            }
            for (std::size_t i = len, d = kNone; i-- > 0;) {
                d = !is_changed(bridged[i]) ? 0 : (d == kNone ? kNone : d + 1);
                dist[i] = std::min(dist[i], d);
            }
            for (std::size_t i = 0; i < len; ++i) {
                if (!is_changed(bridged[i])) {
                    s[i] = 0.0F;
                    fm[i] = 0.0F;
                    ripple[a + i] = 0.0F;
                    neutral_voiced[a + i] = 1;
                    continue;
                }
                if (dist[i] == kNone || hard_note(bridged[i]) != nullptr) {
                    continue;
                }
                std::size_t own = 0; // length of the note, for short notes
                for (std::size_t k = i; k < len && bridged[k] == bridged[i]; ++k) {
                    ++own;
                }
                for (std::size_t k = i; k-- > 0 && bridged[k] == bridged[i];) {
                    ++own;
                }
                const double ramp = std::clamp(0.3 * static_cast<double>(own), 1.0, kRampFrames);
                const double x = std::clamp((static_cast<double>(dist[i]) - 0.5) / ramp, 0.0, 1.0);
                const auto k = static_cast<float>(x * x * (3.0 - 2.0 * x));
                s[i] *= k;
                fm[i] *= k;
                ripple[a + i] *= k;
            }
            std::copy(s.begin(), s.end(), shift.begin() + static_cast<std::ptrdiff_t>(a));
            std::copy(fm.begin(), fm.end(), formant.begin() + static_cast<std::ptrdiff_t>(a));
        }
    }

    /// The level curve in output time: 1 everywhere but over the notes with a level change, with a
    /// short ramp at every step, on the edited side of an untouched neighbour.
    void build_gain() {
        struct Step {
            double from;
            double to;
            float gain;
        };
        std::vector<Step> steps;
        for (const EditNote& n : edit.notes) {
            if (n.gain_db == 0.0F) {
                continue;
            }
            const float g = n.gain_db <= kMuteGainDb ? 0.0F : std::pow(10.0F, n.gain_db / 20.0F);
            const double from = std::clamp(rec.frame_of_source(n.start_s), 0.0, frames);
            const double to = std::clamp(rec.frame_of_source(n.end_s), 0.0, frames);
            if (to > from) {
                steps.push_back({from, to, g});
            }
        }
        const double ramp = std::max(1.0, std::round(kGainRampSeconds * rec.audio().sample_rate));
        for (std::size_t i = 0; i < steps.size(); ++i) {
            const Step& s = steps[i];
            const double r = std::min(ramp, 0.4 * (s.to - s.from));
            const bool joins_prev = i > 0 && std::fabs(steps[i - 1].to - s.from) < 1.0;
            const bool joins_next = i + 1 < steps.size() && std::fabs(steps[i + 1].from - s.to) < 1.0;
            if (!joins_prev) { // from 1 into the note, inside it (nothing to fade at the very start)
                if (s.from > 0.0) {
                    gain.push_back({s.from, 1.0F});
                    gain.push_back({s.from + r, s.gain});
                } else {
                    gain.push_back({s.from, s.gain});
                }
            }
            if (joins_next) {
                const Step& t = steps[i + 1];
                const double half = std::min({0.5 * r, 0.4 * (t.to - t.from)});
                gain.push_back({s.to - half, s.gain});
                gain.push_back({s.to + half, t.gain});
            } else if (s.to < frames) {
                gain.push_back({s.to - r, s.gain});
                gain.push_back({s.to, 1.0F});
            } else {
                gain.push_back({s.to, s.gain});
            }
        }
    }

    [[nodiscard]] static bool identity_piece(const TimeAnchor& a, const TimeAnchor& b) noexcept {
        return std::fabs(a.source_s - a.output_s) < kIdentityEps && std::fabs(b.source_s - b.output_s) < kIdentityEps;
    }

    [[nodiscard]] bool is_neutral_voiced(double source) const noexcept {
        const auto k = static_cast<std::ptrdiff_t>(std::llround(source / rec.hop_frames()));
        return k >= 0 && static_cast<std::size_t>(k) < neutral_voiced.size() &&
               neutral_voiced[static_cast<std::size_t>(k)] != 0;
    }

    /// The audio past `output` belongs to a note the user did not change.
    [[nodiscard]] bool untouched_beyond(double output, int direction) const noexcept {
        const double probe = output + direction * 2.0;
        return std::any_of(untouched.begin(), untouched.end(),
                           [&](const Interval& v) { return probe >= v.from && probe <= v.to; });
    }

    void find_untouched() {
        const double hop = rec.hop_frames();
        for (const EditNote& n : edit.notes) {
            // Unpitched blocks are audio between notes as far as the pitch is concerned.
            if (n.unpitched || n.is_moved() || n.gain_db != 0.0F || n.formant_cents != 0.0F) {
                continue;
            }
            const double from = rec.frame_of_source(n.source_start_s);
            const double to = rec.frame_of_source(n.source_end_s);
            bool changed = false;
            for (auto k = static_cast<std::size_t>(std::max(0.0, std::ceil(from / hop)));
                 !changed && k < shift.size() && static_cast<double>(k) * hop < to; ++k) {
                changed = std::fabs(shift[k]) > kShiftEps || std::fabs(formant[k]) > kShiftEps;
            }
            if (!changed) {
                untouched.push_back({from, to});
            }
        }
    }

    /// Untouched voiced audio continues past `output` (the map is the identity there).
    [[nodiscard]] bool neutral_voiced_beyond(double output, int direction) const noexcept {
        const double probe = output + direction * rec.hop_frames();
        if (probe <= 0.0 || probe >= frames) {
            return false;
        }
        return std::fabs(output_to_source(map, probe) - probe) < kIdentityEps && is_neutral_voiced(probe);
    }

    void build_active() {
        const auto add = [&](double from, double to) {
            from = std::clamp(from, 0.0, frames);
            to = std::clamp(to, 0.0, frames);
            if (to - from > 0.5) {
                active.push_back({from, to});
            }
        };
        // Moved or stretched time (and the silence between notes pulled apart).
        for (std::size_t i = 0; i + 1 < map.size(); ++i) {
            if (!identity_piece(map[i], map[i + 1])) {
                add(map[i].output_s, map[i + 1].output_s);
            }
        }
        // Changed pitch or formant.
        const double hop = rec.hop_frames();
        for (std::size_t k = 0; k < shift.size(); ++k) {
            if (std::fabs(shift[k]) <= kShiftEps && std::fabs(formant[k]) <= kShiftEps) {
                continue;
            }
            const double a = (static_cast<double>(k) - 0.5) * hop;
            add(source_to_output(map, a), source_to_output(map, a + hop));
        }
        // Whole notes that change their sound: their ends reach exactly the note edges.
        for (const EditNote& n : edit.notes) {
            const double from = rec.frame_of_source(n.source_start_s);
            const double to = rec.frame_of_source(n.source_end_s);
            bool changed = n.formant_cents != 0.0F;
            for (auto k = static_cast<std::size_t>(std::max(0.0, std::ceil(from / hop)));
                 !changed && k < shift.size() && static_cast<double>(k) * hop < to; ++k) {
                changed = std::fabs(shift[k]) > kShiftEps;
            }
            if (changed) {
                add(rec.frame_of_source(n.start_s), rec.frame_of_source(n.end_s));
            }
        }
        // Level changes.
        for (std::size_t i = 0; i + 1 < gain.size(); ++i) {
            if (gain[i].gain != 1.0F || gain[i + 1].gain != 1.0F) {
                add(gain[i].frame, gain[i + 1].frame);
            }
        }
        if (!gain.empty() && gain.front().gain != 1.0F) {
            add(0.0, gain.front().frame);
        }
        if (!gain.empty() && gain.back().gain != 1.0F) {
            add(gain.back().frame, frames);
        }
        merge(0.0);
        // Room for the crossfade, but never into untouched voiced audio.
        for (Interval& v : active) {
            if (!neutral_voiced_beyond(v.from, -1) && !untouched_beyond(v.from, -1)) {
                v.from = std::max(0.0, v.from - fade);
            }
            if (!neutral_voiced_beyond(v.to, 1) && !untouched_beyond(v.to, 1)) {
                v.to = std::min(frames, v.to + fade);
            }
            v.from = std::floor(v.from);
            v.to = std::min(frames, std::ceil(v.to));
        }
        merge(2.0 * fade);
    }

    void merge(double gap) {
        std::sort(active.begin(), active.end(), [](const Interval& a, const Interval& b) { return a.from < b.from; });
        std::vector<Interval> out;
        for (const Interval& v : active) {
            if (!out.empty() && v.from <= out.back().to + gap + 0.5) {
                out.back().to = std::max(out.back().to, v.to);
            } else {
                out.push_back(v);
            }
        }
        active = std::move(out);
    }

    /// Pitch / formant / time change anywhere in the segment (else a level curve is enough).
    [[nodiscard]] bool needs_synthesis(const Interval& v) const noexcept {
        for (std::size_t i = 0; i + 1 < map.size(); ++i) {
            if (!identity_piece(map[i], map[i + 1]) && map[i + 1].output_s > v.from + 0.5 &&
                map[i].output_s < v.to - 0.5) {
                return true;
            }
        }
        const double hop = rec.hop_frames();
        // Identity map here: output frames are source frames.
        auto k = static_cast<std::size_t>(std::max(0.0, std::floor(v.from / hop)));
        for (; k < shift.size() && static_cast<double>(k) * hop <= v.to; ++k) {
            if (std::fabs(shift[k]) > kShiftEps || std::fabs(formant[k]) > kShiftEps) {
                return true;
            }
        }
        return false;
    }

    // ---- Parts of one segment ---------------------------------------------------------------------

    /// The piece of the map that covers output frame `o` (index of its left anchor).
    [[nodiscard]] std::size_t piece_at_output(double o) const noexcept {
        std::size_t i = 0;
        while (i + 2 < map.size() && map[i + 1].output_s <= o) {
            ++i;
        }
        return i;
    }

    [[nodiscard]] std::vector<Part> parts_of(const Interval& v) const {
        std::vector<double> cuts{v.from, v.to};
        const auto cut = [&](double x) {
            if (x > v.from + 0.5 && x < v.to - 0.5) {
                cuts.push_back(x);
            }
        };
        for (const TimeAnchor& a : map) {
            cut(a.output_s);
        }
        for (const Recording::VoicedRun& run : rec.runs()) {
            cut(source_to_output(map, run.from));
            cut(source_to_output(map, run.to));
        }
        std::sort(cuts.begin(), cuts.end());
        std::vector<Part> parts;
        for (std::size_t i = 0; i + 1 < cuts.size(); ++i) {
            const double a = cuts[i];
            const double b = cuts[i + 1];
            if (b - a < 0.5) {
                continue;
            }
            const double mid = 0.5 * (a + b);
            const std::size_t m = piece_at_output(mid);
            Part p;
            p.from = a;
            p.to = b;
            if (map[m + 1].source_s - map[m].source_s < 0.5) {
                p.kind = PartKind::Silent;
            } else {
                p.run = rec.run_at(output_to_source(map, mid));
                p.kind = p.run >= 0 ? PartKind::Voiced : PartKind::Unvoiced;
            }
            if (!parts.empty() && parts.back().kind == p.kind && parts.back().run == p.run) {
                parts.back().to = b;
            } else {
                parts.push_back(p);
            }
        }
        // Slivers join a neighbour.
        const double sliver = std::max(2.0, 0.002 * rec.audio().sample_rate);
        for (std::size_t i = 0; i < parts.size() && parts.size() > 1;) {
            Part& p = parts[i];
            if (p.kind == PartKind::Silent || p.to - p.from >= sliver) {
                ++i;
                continue;
            }
            if (i > 0 && parts[i - 1].kind != PartKind::Silent) {
                parts[i - 1].to = p.to;
            } else if (i + 1 < parts.size() && parts[i + 1].kind != PartKind::Silent) {
                parts[i + 1].from = p.from;
            } else {
                ++i;
                continue;
            }
            parts.erase(parts.begin() + static_cast<std::ptrdiff_t>(i));
        }
        // Crossfades. Next to silence the fade lies inside the silent part.
        for (Part& p : parts) {
            p.fade_in_from = p.fade_in_to = p.from;
            p.fade_out_from = p.fade_out_to = p.to;
        }
        for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
            Part& a = parts[i];
            Part& b = parts[i + 1];
            if (a.kind == PartKind::Silent) {
                const double f = std::min(fade, a.to - a.from);
                b.fade_in_from = b.from - f;
            } else if (b.kind == PartKind::Silent) {
                const double f = std::min(fade, b.to - b.from);
                a.fade_out_to = a.to + f;
            } else {
                const double half = std::floor(std::min({0.5 * fade, 0.5 * (a.to - a.from), 0.5 * (b.to - b.from)}));
                a.fade_out_from = a.to - half;
                a.fade_out_to = a.to + half;
                b.fade_in_from = b.from - half;
                b.fade_in_to = b.from + half;
            }
        }
        return parts;
    }

    /// The map as seen by one part: extended in a straight line past its ends (a part that fades into
    /// silence keeps reading its own audio).
    struct PartMap {
        const std::vector<TimeAnchor>* map;
        double from;
        double to;
        double source_from;
        double source_to;
        double slope_in;
        double slope_out;

        [[nodiscard]] double source(double o) const noexcept {
            if (o < from) {
                return source_from + (o - from) * slope_in;
            }
            if (o > to) {
                return source_to + (o - to) * slope_out;
            }
            return output_to_source(*map, o);
        }
        [[nodiscard]] double output(double s) const noexcept {
            if (s < source_from) {
                return from + (s - source_from) / slope_in;
            }
            if (s > source_to) {
                return to + (s - source_to) / slope_out;
            }
            return source_to_output(*map, s);
        }
    };

    [[nodiscard]] PartMap map_of(const Part& p) const noexcept {
        const auto slope = [&](double o) {
            const std::size_t i = piece_at_output(o);
            const double span = map[i + 1].output_s - map[i].output_s;
            return span > 0.0 ? std::max(1e-3, (map[i + 1].source_s - map[i].source_s) / span) : 1.0;
        };
        PartMap m{&map, p.from, p.to, 0.0, 0.0, 1.0, 1.0};
        const double inset = std::min(0.5, 0.5 * (p.to - p.from));
        m.slope_in = slope(p.from + inset);
        m.slope_out = slope(p.to - inset);
        m.source_from = output_to_source(map, p.from + inset) - inset * m.slope_in;
        m.source_to = output_to_source(map, p.to - inset) + inset * m.slope_out;
        return m;
    }

    [[nodiscard]] float curve_at(const std::vector<float>& curve, const Recording::VoicedRun& run,
                                 double source) const noexcept {
        const std::size_t last = std::min(run.end_frame, curve.size()) - 1;
        const double k = std::clamp(source / rec.hop_frames(), static_cast<double>(run.first_frame),
                                    static_cast<double>(last));
        const auto a = static_cast<std::size_t>(k);
        const std::size_t b = std::min(a + 1, last);
        const auto t = static_cast<float>(k - static_cast<double>(a));
        return curve[a] + t * (curve[b] - curve[a]);
    }

    [[nodiscard]] static std::size_t nearest_mark(const std::vector<double>& marks, double s) noexcept {
        const auto it = std::lower_bound(marks.begin(), marks.end(), s);
        auto i = static_cast<std::size_t>(it - marks.begin());
        if (i > 0 && (i >= marks.size() || s - marks[i - 1] <= marks[i] - s)) {
            --i;
        }
        return std::clamp<std::size_t>(i, 1, marks.size() - 2);
    }

    /// PSOLA: one grain per output period, taken from the nearest source period. `align_end`: the
    /// last grains move onto the source's own positions, so the copy that follows continues in phase.
    void voiced_grains(const Part& p, bool align_end, std::vector<Grain>& out) const {
        const auto r = static_cast<std::size_t>(p.run);
        const Recording::VoicedRun& run = rec.runs()[r];
        const auto marks_ptr = rec.marks(r);
        const std::vector<double>& marks = *marks_ptr;
        const PartMap pm = map_of(p);
        const std::size_t first = out.size();
        const auto ratio_at = [&](double s, std::size_t k) {
            double semitones = curve_at(shift, run, s);
            const double scale = curve_at(ripple, run, s);
            if (scale != 0.0) {
                // The pitch of these very periods against the (smoother) contour.
                const double period = 0.5 * (marks[k + 1] - marks[k - 1]);
                const double above = 12.0 * std::log2(rec.period_at(r, marks[k]) / period);
                semitones += scale * std::clamp(above, -1.0, 1.0);
            }
            return std::clamp(std::exp2(semitones / 12.0), 0.0625, 16.0);
        };
        // A grain is one windowed source period (two periods long), read `formant` times as fast.
        // More grains per second, or longer ones, would add up louder: each is scaled to keep the power.
        const auto grain_at = [&](double t, std::size_t k, bool as_recorded = false) {
            const double s = pm.source(t);
            const double speed =
                as_recorded ? 1.0 : std::exp2(static_cast<double>(curve_at(formant, run, s)) / 1200.0);
            Grain g;
            g.centre = t;
            g.source = marks[k];
            g.left = static_cast<float>((marks[k] - marks[k - 1]) / speed);
            g.right = static_cast<float>((marks[k + 1] - marks[k]) / speed);
            g.formant = static_cast<float>(speed);
            g.level = as_recorded ? 1.0F : static_cast<float>(std::sqrt(speed / ratio_at(s, k)));
            return g;
        };
        // Start on a source period at or before the part (identity map: exactly the source's own).
        std::size_t start = nearest_mark(marks, pm.source(p.fade_in_from));
        if (start > 1) {
            --start;
        }
        double t = pm.output(marks[start]);
        const double stop = p.fade_out_to + static_cast<double>(marks[nearest_mark(marks, pm.source(p.to))] -
                                                                marks[nearest_mark(marks, pm.source(p.to)) - 1]);
        while (t < stop) {
            const double s = pm.source(t);
            const std::size_t k = nearest_mark(marks, s);
            out.push_back(grain_at(t, k));
            const double ratio = ratio_at(s, k);
            const double period = marks[k + 1] - marks[k];
            double next = t + std::max(2.0, period / ratio);
            if (ratio == 1.0 && std::fabs(next - pm.output(marks[k + 1])) < 1e-6) {
                next = pm.output(marks[k + 1]);
            }
            t = next;
        }
        if (!align_end) {
            return;
        }
        // Choose, among the grains well before the end (so the original rhythm of periods is back
        // before the crossfade), the one closest to a source position.
        const double reach = 0.06 * rec.audio().sample_rate;
        const double margin = 0.022 * rec.audio().sample_rate;
        std::size_t best = out.size();
        std::size_t best_mark = 0;
        double best_delta = 0.0;
        for (std::size_t i = first; i < out.size(); ++i) {
            const double c = out[i].centre;
            if (c > p.to - std::max(margin, 2.0 * static_cast<double>(out[i].right)) || c < p.to - reach) {
                continue;
            }
            const std::size_t k = nearest_mark(marks, pm.source(c));
            const double delta = pm.output(marks[k]) - c;
            if (best == out.size() || std::fabs(delta) < std::fabs(best_delta)) {
                best = i;
                best_mark = k;
                best_delta = delta;
            }
        }
        if (best == out.size()) { // a very short part: align its last grain before the end
            for (std::size_t i = first; i < out.size() && out[i].centre <= p.to - 0.25 * out[i].right; ++i) {
                best = i;
            }
            if (best == out.size()) {
                return;
            }
            best_mark = nearest_mark(marks, pm.source(out[best].centre));
            best_delta = pm.output(marks[best_mark]) - out[best].centre;
        }
        const double period = std::max(2.0, static_cast<double>(out[best].right));
        const auto wanted = static_cast<std::size_t>(std::max(4.0, std::ceil(std::fabs(best_delta) / (kMaxPhaseNudge * period))));
        const std::size_t count = std::min(wanted, best - first + 1);
        for (std::size_t j = best + 1 - count; j <= best; ++j) {
            const double x = static_cast<double>(j + count - best) / static_cast<double>(count);
            const double c = out[j].centre + best_delta * x * x * (3.0 - 2.0 * x);
            const std::size_t k = j == best ? best_mark : nearest_mark(marks, pm.source(c));
            out[j] = grain_at(c, k);
        }
        out.resize(best + 1);
        for (std::size_t k = best_mark + 1; k + 1 < marks.size(); ++k) {
            const double c = pm.output(marks[k]);
            if (c >= stop) {
                break;
            }
            out.push_back(grain_at(c, k, true));
        }
    }

    /// Source frames in [from, to] where a sudden rise of level starts (consonants, hits).
    [[nodiscard]] std::vector<double> onsets(double from, double to) const {
        const RenderAudio& a = rec.audio();
        const auto block = static_cast<std::ptrdiff_t>(std::max(8.0, 0.001 * a.sample_rate));
        const auto begin = static_cast<std::ptrdiff_t>(from) - 12 * block;
        const auto end = static_cast<std::ptrdiff_t>(to);
        std::vector<double> energy;
        for (std::ptrdiff_t i = begin; i < end; i += block) {
            double e = 0.0;
            for (std::ptrdiff_t j = i; j < i + block; ++j) {
                const double x = 0.5 * (read_or_zero(a.left, a.frames, j) + read_or_zero(a.right, a.frames, j));
                e += x * x;
            }
            energy.push_back(e / static_cast<double>(block));
        }
        std::vector<double> out;
        double last = -1e18;
        for (std::size_t k = 10; k < energy.size(); ++k) {
            double mean = 0.0;
            for (std::size_t j = k - 10; j < k - 1; ++j) {
                mean += energy[j];
            }
            mean /= 9.0;
            const double at = static_cast<double>(begin + static_cast<std::ptrdiff_t>(k) * block);
            if (energy[k] > 8.0 * mean && energy[k] > 1e-5 && at >= from &&
                at - last > 0.03 * a.sample_rate) {
                // The first loud sample of the block (or the one before it).
                const double threshold = 0.5 * std::sqrt(energy[k]);
                double exact = at;
                for (std::ptrdiff_t j = static_cast<std::ptrdiff_t>(at) - block;
                     j < static_cast<std::ptrdiff_t>(at) + block; ++j) {
                    if (std::fabs(read_or_zero(a.left, a.frames, j)) > threshold) {
                        exact = static_cast<double>(j);
                        break;
                    }
                }
                out.push_back(exact);
                last = at;
            }
        }
        return out;
    }

    /// Overlap-add for unvoiced audio: fixed grains, each taken where it best continues the one
    /// before; around an onset the source runs at its own speed.
    void unvoiced_grains(const Part& p, std::vector<Grain>& out) const {
        const RenderAudio& a = rec.audio();
        const double hop = std::max(16.0, std::round(kGrainHopSeconds * a.sample_rate));
        const auto search = static_cast<std::ptrdiff_t>(std::round(kSearchSeconds * a.sample_rate));
        const auto half = static_cast<std::ptrdiff_t>(hop);
        const PartMap pm = map_of(p);

        // The part's own time line: its map, bent so that onsets keep their shape.
        struct Point {
            double o;
            double s;
        };
        std::vector<Point> line{{p.from, pm.source(p.from)}};
        for (const TimeAnchor& t : map) {
            if (t.output_s > p.from + 0.5 && t.output_s < p.to - 0.5) {
                line.push_back({t.output_s, t.source_s});
            }
        }
        line.push_back({p.to, pm.source(p.to)});
        std::vector<Interval> locked;
        bool warped = false;
        for (const Point& pt : line) {
            warped = warped || std::fabs(pt.o - pt.s) >= kIdentityEps;
        }
        if (warped) {
            const double w = std::round(kTransientSeconds * a.sample_rate);
            for (const double s : onsets(line.front().s, line.back().s)) {
                const double o = pm.output(s);
                const auto after = std::find_if(line.begin(), line.end(), [&](const Point& q) { return q.o > o - w; });
                if (after == line.begin() || o - w <= p.from + 1.0 || o + w >= p.to - 1.0) {
                    continue;
                }
                const Point before = *(after - 1);
                const auto beyond = std::find_if(line.begin(), line.end(), [&](const Point& q) { return q.o > o + w; });
                if (beyond == line.end() || s - w <= before.s + 1.0 || s + w >= beyond->s - 1.0) {
                    continue; // no room to lock it
                }
                const auto at = line.erase(after, beyond);
                line.insert(at, {{o - w, s - w}, {o + w, s + w}});
                locked.push_back({o - w, o + w});
            }
        }
        const auto source_at = [&](double o) {
            if (o <= line.front().o) {
                return line.front().s + (o - line.front().o) * pm.slope_in;
            }
            for (std::size_t i = 0; i + 1 < line.size(); ++i) {
                if (o <= line[i + 1].o) {
                    const double span = line[i + 1].o - line[i].o;
                    return span > 0.0 ? line[i].s + (o - line[i].o) / span * (line[i + 1].s - line[i].s) : line[i].s;
                }
            }
            return line.back().s + (o - line.back().o) * pm.slope_out;
        };
        const auto mono = [&a](std::ptrdiff_t i) {
            return read_or_zero(a.left, a.frames, i) + read_or_zero(a.right, a.frames, i);
        };

        std::ptrdiff_t previous = 0;
        bool have_previous = false;
        for (double t = std::floor(p.fade_in_from) - hop; t < p.fade_out_to + hop; t += hop) {
            const double ideal = source_at(t);
            auto chosen = static_cast<std::ptrdiff_t>(std::llround(ideal));
            const bool lock = std::any_of(locked.begin(), locked.end(),
                                          [&](const Interval& v) { return t >= v.from && t <= v.to; });
            if (have_previous && !lock) {
                const std::ptrdiff_t target = previous + half; // what would continue the last grain
                if (std::abs(target - chosen) <= search) {
                    chosen = target;
                } else {
                    double best = -1e300;
                    const std::ptrdiff_t nominal = chosen;
                    for (std::ptrdiff_t d = -search; d <= search; d += 2) {
                        double ab = 0.0;
                        double bb = 1e-12;
                        for (std::ptrdiff_t j = -half; j < half; j += 4) {
                            const double x = mono(target + j);
                            const double y = mono(nominal + d + j);
                            ab += x * y;
                            bb += y * y;
                        }
                        const double score = ab / std::sqrt(bb);
                        if (score > best) {
                            best = score;
                            chosen = nominal + d;
                        }
                    }
                }
            }
            previous = chosen;
            have_previous = true;
            Grain g;
            g.centre = t;
            g.source = static_cast<double>(chosen);
            g.left = static_cast<float>(hop);
            g.right = static_cast<float>(hop);
            const auto k = static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(
                static_cast<std::ptrdiff_t>(std::llround(ideal / rec.hop_frames())), 0,
                std::max<std::ptrdiff_t>(0, static_cast<std::ptrdiff_t>(formant.size()) - 1)));
            const float cents = formant.empty() ? 0.0F : formant[k];
            g.formant = static_cast<float>(std::exp2(static_cast<double>(cents) / 1200.0));
            out.push_back(g);
        }
    }

    [[nodiscard]] std::unique_ptr<SegmentData> segment_data(const Interval& v, bool synthesis) const {
        auto data = std::make_unique<SegmentData>();
        // The part of the level curve that covers the segment (with one point on each side).
        std::size_t a = 0;
        while (a + 1 < gain.size() && gain[a + 1].frame <= v.from) {
            ++a;
        }
        std::size_t b = a;
        while (b < gain.size() && gain[b].frame < v.to) {
            ++b;
        }
        if (!gain.empty()) {
            data->gain.assign(gain.begin() + static_cast<std::ptrdiff_t>(a),
                              gain.begin() + static_cast<std::ptrdiff_t>(std::min(b + 1, gain.size())));
        }
        if (!synthesis) {
            return data;
        }
        data->parts = parts_of(v);
        for (std::size_t i = 0; i < data->parts.size(); ++i) {
            if (cancelled()) {
                return data;
            }
            Part& p = data->parts[i];
            p.first_grain = data->grains.size();
            if (p.kind == PartKind::Voiced) {
                const bool last = i + 1 == data->parts.size();
                voiced_grains(p, last && v.to < frames && neutral_voiced_beyond(v.to, 1), data->grains);
            } else if (p.kind == PartKind::Unvoiced) {
                unvoiced_grains(p, data->grains);
            }
            p.grain_count = data->grains.size() - p.first_grain;
            const auto begin = data->grains.begin() + static_cast<std::ptrdiff_t>(p.first_grain);
            std::stable_sort(begin, data->grains.end(),
                             [](const Grain& x, const Grain& y) { return x.centre < y.centre; });
            for (auto it = begin; it != data->grains.end(); ++it) {
                p.max_support = std::max({p.max_support, it->left, it->right});
            }
        }
        return data;
    }
};

RenderPlan::RenderPlan(std::shared_ptr<const Recording> recording)
    : recording_(std::move(recording)) {
}

RenderPlan::~RenderPlan() = default;

std::shared_ptr<const RenderPlan> RenderPlan::make(std::shared_ptr<const Recording> recording, const PitchEdit& edit,
                                                   double transpose, const std::atomic<bool>* cancel) {
    if (recording == nullptr) {
        return nullptr;
    }
    std::shared_ptr<RenderPlan> plan(new RenderPlan(std::move(recording)));
    const Recording& rec = *plan->recording_;
    if (rec.audio().frames == 0 || edit.is_identity()) {
        return plan;
    }
    const Builder builder(rec, edit, transpose, cancel);
    for (const Interval& v : builder.active) {
        if (builder.cancelled()) {
            return nullptr;
        }
        RenderSegment segment;
        segment.first = static_cast<std::size_t>(v.from);
        segment.count = static_cast<std::size_t>(v.to) - segment.first;
        if (segment.count == 0) {
            continue;
        }
        segment.synthesis = builder.needs_synthesis(v);
        auto data = builder.segment_data(v, segment.synthesis);
        Hash h;
        h.add(static_cast<std::uint64_t>(segment.first));
        h.add(static_cast<std::uint64_t>(segment.count));
        h.add(static_cast<std::uint64_t>(segment.synthesis ? 1 : 0));
        for (const Part& p : data->parts) {
            h.add(static_cast<std::uint64_t>(p.kind));
            for (const double x : {p.from, p.to, p.fade_in_from, p.fade_in_to, p.fade_out_from, p.fade_out_to}) {
                h.add(x);
            }
            h.add(static_cast<std::uint64_t>(p.grain_count));
        }
        for (const Grain& g : data->grains) {
            h.add(g.centre);
            h.add(g.source);
            h.add(g.left);
            h.add(g.right);
            h.add(g.formant);
            h.add(g.level);
        }
        for (const GainPoint& p : data->gain) {
            h.add(p.frame);
            h.add(p.gain);
        }
        segment.signature = h.h;
        plan->segments_.push_back(segment);
        plan->data_.push_back(std::move(data));
    }
    if (builder.cancelled()) {
        return nullptr;
    }
    return plan;
}

void RenderPlan::render(std::size_t index, std::size_t offset, std::size_t count, float* left, float* right) const {
    if (index >= segments_.size() || offset >= segments_[index].count) {
        return;
    }
    const RenderSegment& segment = segments_[index];
    const SegmentData& data = *data_[index];
    const RenderAudio& audio = recording_->audio();
    count = std::min(count, segment.count - offset);
    const std::size_t n0 = segment.first + offset;
    const std::size_t n1 = n0 + count;

    if (!segment.synthesis) {
        for (std::size_t n = n0; n < n1; ++n) {
            const float g = gain_at(data.gain, static_cast<double>(n));
            left[n - n0] = audio.left[n] * g;
            right[n - n0] = audio.right[n] * g;
        }
        return;
    }

    std::vector<float> acc_l(count, 0.0F);
    std::vector<float> acc_r(count, 0.0F);
    std::vector<float> sum_l(count);
    std::vector<float> sum_r(count);
    for (const Part& p : data.parts) {
        if (p.kind == PartKind::Silent || p.fade_out_to <= static_cast<double>(n0) ||
            p.fade_in_from >= static_cast<double>(n1)) {
            continue;
        }
        const auto lo = static_cast<std::ptrdiff_t>(std::max(static_cast<double>(n0), std::ceil(p.fade_in_from)));
        const auto hi = static_cast<std::ptrdiff_t>(std::min(static_cast<double>(n1), std::ceil(p.fade_out_to)));
        std::fill(sum_l.begin(), sum_l.end(), 0.0F);
        std::fill(sum_r.begin(), sum_r.end(), 0.0F);
        const auto begin = data.grains.begin() + static_cast<std::ptrdiff_t>(p.first_grain);
        const auto end = begin + static_cast<std::ptrdiff_t>(p.grain_count);
        auto g = std::lower_bound(begin, end, static_cast<double>(lo) - static_cast<double>(p.max_support) - 1.0,
                                  [](const Grain& x, double v) { return x.centre < v; });
        for (; g != end && g->centre - static_cast<double>(p.max_support) <= static_cast<double>(hi); ++g) {
            const double t = g->centre;
            const auto from = std::max(lo, static_cast<std::ptrdiff_t>(std::ceil(t - g->left)));
            const auto to = std::min(hi, static_cast<std::ptrdiff_t>(std::floor(t + g->right)) + 1);
            if (from >= to) {
                continue;
            }
            // Without a formant change every sample of the grain is read at the same fraction.
            const bool straight = std::fabs(g->formant - 1.0F) < 1e-6F;
            const double shift_by = g->source - t;
            const double whole = std::floor(shift_by + 1e-7);
            const double frac = shift_by - whole;
            const bool exact = frac < 2e-7;
            std::array<float, 2 * kSincHalf> kernel{};
            if (straight && !exact) {
                const SincTable& table = sinc_table();
                float norm = 0.0F;
                for (int q = 0; q < 2 * kSincHalf; ++q) {
                    const float h = table.at(frac - static_cast<double>(q - (kSincHalf - 1)));
                    kernel[static_cast<std::size_t>(q)] = h;
                    norm += h;
                }
                for (float& h : kernel) {
                    h /= norm;
                }
            }
            const auto integer = static_cast<std::ptrdiff_t>(whole);
            const double cutoff = std::min(1.0, 1.0 / static_cast<double>(g->formant));
            for (std::ptrdiff_t n = from; n < to; ++n) {
                const double u = static_cast<double>(n) - t;
                const double span = u < 0.0 ? g->left : g->right;
                const auto w = g->level * static_cast<float>(0.5 + 0.5 * std::cos(std::numbers::pi * u / span));
                float sl = 0.0F;
                float sr = 0.0F;
                if (straight) {
                    const std::ptrdiff_t at = n + integer;
                    if (exact) {
                        sl = read_or_zero(audio.left, audio.frames, at);
                        sr = read_or_zero(audio.right, audio.frames, at);
                    } else {
                        const std::ptrdiff_t first = at - (kSincHalf - 1);
                        if (first >= 0 && static_cast<std::size_t>(first) + kernel.size() <= audio.frames) {
                            for (std::size_t q = 0; q < kernel.size(); ++q) {
                                sl += kernel[q] * audio.left[first + static_cast<std::ptrdiff_t>(q)];
                                sr += kernel[q] * audio.right[first + static_cast<std::ptrdiff_t>(q)];
                            }
                        } else {
                            for (std::size_t q = 0; q < kernel.size(); ++q) {
                                const std::ptrdiff_t i = first + static_cast<std::ptrdiff_t>(q);
                                sl += kernel[q] * read_or_zero(audio.left, audio.frames, i);
                                sr += kernel[q] * read_or_zero(audio.right, audio.frames, i);
                            }
                        }
                    }
                } else {
                    read_band_limited(audio, g->source + u * static_cast<double>(g->formant), cutoff, sl, sr);
                }
                const auto i = static_cast<std::size_t>(n) - n0;
                sum_l[i] += w * sl;
                sum_r[i] += w * sr;
            }
        }
        for (std::ptrdiff_t n = lo; n < hi; ++n) {
            const auto i = static_cast<std::size_t>(n) - n0;
            const auto w = static_cast<float>(p.weight(static_cast<double>(n)));
            acc_l[i] += w * sum_l[i];
            acc_r[i] += w * sum_r[i];
        }
    }

    // Level, and the crossfade with the source at the segment's ends (inside the segment).
    const double edge = std::min(std::max(2.0, std::round(kFadeSeconds * audio.sample_rate)),
                                 0.5 * static_cast<double>(segment.count));
    for (std::size_t n = n0; n < n1; ++n) {
        const std::size_t i = n - n0;
        const float g = gain_at(data.gain, static_cast<double>(n));
        double wet = 1.0;
        const double from_start = static_cast<double>(n - segment.first) + 0.5;
        const double to_end = static_cast<double>(segment.end() - n) - 0.5;
        if (segment.first > 0 && from_start < edge) {
            wet = raised_cosine(from_start / edge);
        }
        if (segment.end() < audio.frames && to_end < edge) {
            wet = std::min(wet, raised_cosine(to_end / edge));
        }
        const auto w = static_cast<float>(wet);
        left[i] = w * (acc_l[i] * g) + (1.0F - w) * (audio.left[n] * g);
        right[i] = w * (acc_r[i] * g) + (1.0F - w) * (audio.right[n] * g);
    }
}

void RenderPlan::render_all(std::vector<float>& left, std::vector<float>& right) const {
    const RenderAudio& audio = recording_->audio();
    left.assign(audio.left, audio.left + audio.frames);
    right.assign(audio.right, audio.right + audio.frames);
    for (std::size_t s = 0; s < segments_.size(); ++s) {
        render(s, 0, segments_[s].count, left.data() + segments_[s].first, right.data() + segments_[s].first);
    }
}

} // namespace baccan::tune

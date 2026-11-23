#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace baccan::core {

/// Tempo change at `beat` (quarter notes). With `ramp` the tempo moves linearly with the beat to
/// the next point's tempo; otherwise it steps.
struct TempoPoint {
    double beat = 0.0;
    double bpm = 120.0;
    bool ramp = false;
    bool operator==(const TempoPoint&) const = default;
};

/// Time-signature change; `beat` must be the start of a bar (the map snaps it otherwise).
struct SignaturePoint {
    double beat = 0.0;
    std::uint8_t num = 4;
    std::uint8_t den = 4;
    bool operator==(const SignaturePoint&) const = default;
};

inline constexpr double kMinTempoBpm = 20.0;
inline constexpr double kMaxTempoBpm = 999.0;

/// Immutable tempo + time-signature map (D-017). Beats are quarter notes; a bar is
/// `num * 4 / den` beats. Conversions are exact (ramps are integrated analytically) and allocate
/// nothing, so they can be called from the audio thread on a map owned by the active plan.
class TempoMap {
public:
    /// Constant tempo and 4/4.
    explicit TempoMap(double bpm = 120.0) { build(bpm, {}, 4, 4, {}); }
    /// `base_bpm` / `base_num` / `base_den` apply from beat 0; `points` (beat > 0) and `signatures`
    /// (beat > 0) are sorted and sanitised (tempo clamped, signature beats snapped to bar starts).
    TempoMap(double base_bpm, std::vector<TempoPoint> points, std::uint8_t base_num,
             std::uint8_t base_den, std::vector<SignaturePoint> signatures) {
        build(base_bpm, std::move(points), base_num, base_den, std::move(signatures));
    }

    // ---- tempo ------------------------------------------------------------------------------
    [[nodiscard]] double base_bpm() const noexcept { return segs_.front().bpm0; }
    [[nodiscard]] double bpm_at(double beat) const noexcept;
    [[nodiscard]] double seconds_at(double beat) const noexcept;
    [[nodiscard]] double beat_at_seconds(double seconds) const noexcept;
    [[nodiscard]] double seconds_between(double beat_a, double beat_b) const noexcept {
        return seconds_at(beat_b) - seconds_at(beat_a);
    }
    /// Beats at the base tempo that last as long as [beat_a, beat_b] (audio source offsets, D-017).
    [[nodiscard]] double base_beats_between(double beat_a, double beat_b) const noexcept {
        return seconds_between(beat_a, beat_b) * base_bpm() / 60.0;
    }
    [[nodiscard]] std::uint64_t samples_at(double beat, double sample_rate) const noexcept;
    [[nodiscard]] double beat_at_samples(std::uint64_t samples, double sample_rate) const noexcept;

    /// Sequential beat lookup for per-frame loops: pass the same `hint` (start at 0) while the
    /// seconds increase and each call costs O(1).
    [[nodiscard]] double beat_at_seconds(double seconds, std::size_t& hint) const noexcept;

    // ---- bars -------------------------------------------------------------------------------
    struct BarPosition {
        int bar = 1;               ///< 1-based
        double beat_in_bar = 0.0;  ///< 0-based, in quarter notes
        double beats_per_bar = 4.0;
        std::uint8_t num = 4;
        std::uint8_t den = 4;
    };
    [[nodiscard]] BarPosition bar_at(double beat) const noexcept;
    /// Beat at which bar `bar` (1-based) starts.
    [[nodiscard]] double beat_of_bar(int bar) const noexcept;
    [[nodiscard]] double beats_per_bar_at(double beat) const noexcept { return bar_at(beat).beats_per_bar; }
    /// Start of the bar containing `beat`.
    [[nodiscard]] double bar_start_at(double beat) const noexcept {
        return beat - bar_at(beat).beat_in_bar;
    }

    [[nodiscard]] const std::vector<TempoPoint>& tempo_points() const noexcept { return points_; }
    [[nodiscard]] const std::vector<SignaturePoint>& signature_points() const noexcept { return sigs_; }
    [[nodiscard]] bool is_constant() const noexcept { return points_.empty(); }

private:
    struct Seg {
        double beat0 = 0.0;
        double beat1 = 0.0;  ///< end of the segment (infinity for the last)
        double bpm0 = 120.0;
        double bpm1 = 120.0; ///< tempo at the end (== bpm0 unless ramping)
        double sec0 = 0.0;   ///< seconds at beat0
        double slope = 0.0;  ///< d(bpm)/d(beat)
    };
    struct SigSeg {
        double beat0 = 0.0;
        double bar0 = 1.0;   ///< bar number at beat0 (1-based, integral)
        double beats_per_bar = 4.0;
        std::uint8_t num = 4;
        std::uint8_t den = 4;
    };

    void build(double base_bpm, std::vector<TempoPoint> points, std::uint8_t base_num,
               std::uint8_t base_den, std::vector<SignaturePoint> signatures);
    [[nodiscard]] std::size_t seg_for_beat(double beat) const noexcept;
    [[nodiscard]] double seconds_in(const Seg& s, double beat) const noexcept;

    std::vector<Seg> segs_;
    std::vector<SigSeg> sig_segs_;
    std::vector<TempoPoint> points_;
    std::vector<SignaturePoint> sigs_;
};

} // namespace baccan::core

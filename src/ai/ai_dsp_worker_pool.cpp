#include "ai/ai_dsp_worker_pool.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <utility>

namespace baccan::ai {

namespace {

constexpr std::size_t kPitchFrameSize = 1024;
constexpr std::size_t kPitchHopSize = 512;
constexpr float kPitchRmsThreshold = 0.02F;
constexpr double kPitchMinFreqHz = 65.0;
constexpr double kPitchMaxFreqHz = 1200.0;
constexpr double kYinThreshold = 0.25;
constexpr long kMinMidiPitch = 24L;
constexpr long kMaxMidiPitch = 96L;

constexpr double kStemLowCutoffHz = 250.0;
constexpr double kStemHighCutoffHz = 3500.0;

constexpr float kAutoMixSilenceThresholdLufs = -65.0F;
constexpr float kAutoMixMinDeltaDb = -18.0F;
constexpr float kAutoMixMaxDeltaDb = 12.0F;
constexpr float kAutoMixMinGainDb = -24.0F;
constexpr float kAutoMixMaxGainDb = 6.0F;

[[nodiscard]] float linear_to_db_clamped(float linear) noexcept {
    if (linear <= 1e-4F) {
        return -70.0F;
    }
    return std::clamp(20.0F * std::log10(linear), -70.0F, 6.0F);
}

[[nodiscard]] double compute_one_pole_alpha(double cutoff_hz, double sample_rate) noexcept {
    const double two_pi = 2.0 * std::numbers::pi;
    return std::clamp(1.0 - std::exp(-two_pi * cutoff_hz / sample_rate), 0.0001, 0.9999);
}

[[nodiscard]] int estimate_frame_pitch(const std::vector<float>& mono, std::size_t start,
                                       std::size_t frame_size, double sample_rate,
                                       std::vector<double>& diff_fn, std::vector<double>& cmnd,
                                       float& out_rms) noexcept {
    double sum_sq = 0.0;
    for (std::size_t i = 0; i < frame_size; ++i) {
        const auto s = static_cast<double>(mono[start + i]);
        sum_sq += s * s;
    }
    out_rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(frame_size)));
    if (out_rms < kPitchRmsThreshold) {
        return -1;
    }

    const std::size_t lag_min =
        std::max<std::size_t>(2U, static_cast<std::size_t>(sample_rate / kPitchMaxFreqHz));
    const std::size_t max_safe_lag =
        (frame_size > 8U) ? (frame_size * 3U) / 4U : (frame_size - 1U);
    const std::size_t lag_max =
        std::min<std::size_t>(max_safe_lag, static_cast<std::size_t>(sample_rate / kPitchMinFreqHz));

    if (lag_min >= lag_max) {
        return -1;
    }

    diff_fn.assign(lag_max + 1U, 0.0);
    cmnd.assign(lag_max + 1U, 1.0);

    for (std::size_t tau = 1U; tau <= lag_max; ++tau) {
        const std::size_t overlap = frame_size - tau;
        double diff_sq = 0.0;
        for (std::size_t j = 0; j < overlap; ++j) {
            const double d =
                static_cast<double>(mono[start + j]) - static_cast<double>(mono[start + j + tau]);
            diff_sq += d * d;
        }
        diff_fn[tau] = diff_sq / static_cast<double>(overlap);
    }

    double running_sum = 0.0;
    for (std::size_t tau = 1U; tau <= lag_max; ++tau) {
        running_sum += diff_fn[tau];
        cmnd[tau] =
            (running_sum > 1e-12) ? (diff_fn[tau] * static_cast<double>(tau) / running_sum) : 1.0;
    }

    std::size_t best_tau = 0U;
    for (std::size_t tau = lag_min; tau <= lag_max; ++tau) {
        if (cmnd[tau] < kYinThreshold) {
            while (tau + 1U <= lag_max && cmnd[tau + 1U] < cmnd[tau]) {
                ++tau;
            }
            best_tau = tau;
            break;
        }
    }

    if (best_tau == 0U) {
        return -1;
    }

    auto refined_tau = static_cast<double>(best_tau);
    if (best_tau > 1U && best_tau < lag_max) {
        const double s0 = cmnd[best_tau - 1U];
        const double s1 = cmnd[best_tau];
        const double s2 = cmnd[best_tau + 1U];
        const double denom = 2.0 * (s0 - 2.0 * s1 + s2);
        if (denom > 1e-12) {
            const double delta = (s0 - s2) / denom;
            if (delta > -1.0 && delta < 1.0) {
                refined_tau += delta;
            }
        }
    }

    if (refined_tau <= 0.0) {
        return -1;
    }

    const double freq = sample_rate / refined_tau;
    if (freq < kPitchMinFreqHz * 0.9 || freq > kPitchMaxFreqHz * 1.1) {
        return -1;
    }

    const double midi_float = 69.0 + 12.0 * std::log2(freq / 440.0);
    const long midi_rounded = std::lround(midi_float);
    return static_cast<int>(std::clamp(midi_rounded, kMinMidiPitch, kMaxMidiPitch));
}

[[nodiscard]] std::uint8_t rms_to_midi_velocity(float peak_rms) noexcept {
    const float norm = std::clamp((peak_rms - kPitchRmsThreshold) / 0.68F, 0.0F, 1.0F);
    const long vel = std::lround(40.0F + norm * 80.0F);
    return static_cast<std::uint8_t>(std::clamp(vel, 40L, 120L));
}

void analyze_clip_buffer_offline(const core::AudioClipBuffer& buf, float& out_lufs,
                                 float& out_low_db, float& out_mid_db,
                                 float& out_high_db) noexcept {
    const std::size_t n = buf.frame_count();
    if (n == 0U) {
        out_lufs = -70.0F;
        out_low_db = -70.0F;
        out_mid_db = -70.0F;
        out_high_db = -70.0F;
        return;
    }

    const double sr = (buf.sample_rate > 1000U) ? static_cast<double>(buf.sample_rate) : 48000.0;
    const auto coeff_low = static_cast<float>(compute_one_pole_alpha(250.0, sr));
    const auto coeff_mid = static_cast<float>(compute_one_pole_alpha(4000.0, sr));

    float lp_low = 0.0F;
    float lp_mid = 0.0F;
    double sum_sq_stereo = 0.0;
    double sum_sq_low = 0.0;
    double sum_sq_mid = 0.0;
    double sum_sq_high = 0.0;

    for (std::size_t i = 0; i < n; ++i) {
        const float l = buf.samples_l[i];
        const float r = buf.samples_r[i];
        sum_sq_stereo += 0.5 * (static_cast<double>(l) * static_cast<double>(l) +
                                static_cast<double>(r) * static_cast<double>(r));

        const float mono = 0.5F * (l + r);
        lp_low += coeff_low * (mono - lp_low);
        lp_mid += coeff_mid * (mono - lp_mid);

        const float b_low = lp_low;
        const float b_mid = lp_mid - lp_low;
        const float b_high = mono - lp_mid;

        sum_sq_low += static_cast<double>(b_low) * static_cast<double>(b_low);
        sum_sq_mid += static_cast<double>(b_mid) * static_cast<double>(b_mid);
        sum_sq_high += static_cast<double>(b_high) * static_cast<double>(b_high);
    }

    const double inv_n = 1.0 / static_cast<double>(n);
    const double mean_sq_stereo = sum_sq_stereo * inv_n;
    out_lufs = (mean_sq_stereo <= 1e-7)
                   ? -70.0F
                   : std::clamp(-0.691F + 10.0F * std::log10(static_cast<float>(mean_sq_stereo)),
                                -70.0F, 6.0F);
    out_low_db = linear_to_db_clamped(static_cast<float>(std::sqrt(sum_sq_low * inv_n)));
    out_mid_db = linear_to_db_clamped(static_cast<float>(std::sqrt(sum_sq_mid * inv_n)));
    out_high_db = linear_to_db_clamped(static_cast<float>(std::sqrt(sum_sq_high * inv_n)));
}

void process_stem_channel(const std::vector<float>& input, std::vector<float>& out_bass,
                          std::vector<float>& out_mid, std::vector<float>& out_high,
                          double sample_rate) noexcept {
    const std::size_t n = out_bass.size();
    const auto alpha_low = static_cast<float>(compute_one_pole_alpha(kStemLowCutoffHz, sample_rate));
    const auto alpha_high =
        static_cast<float>(compute_one_pole_alpha(kStemHighCutoffHz, sample_rate));

    // Envelope followers for subtle transient emphasis on high_percussive (1 ms fast, 25 ms slow).
    const float env_fast_coeff = static_cast<float>(
        std::clamp(1.0 - std::exp(-1.0 / (0.001 * sample_rate)), 0.001, 0.999));
    const float env_slow_coeff = static_cast<float>(
        std::clamp(1.0 - std::exp(-1.0 / (0.025 * sample_rate)), 0.0001, 0.999));

    float lp_low1 = 0.0F;
    float lp_low2 = 0.0F;
    float lp_hi1 = 0.0F;
    float lp_hi2 = 0.0F;
    float env_fast = 0.0F;
    float env_slow = 0.0F;

    for (std::size_t i = 0; i < n; ++i) {
        const float x = input[i];

        // 2-stage cascaded 1-pole low-pass (< 250 Hz) -> 12 dB/oct
        lp_low1 += alpha_low * (x - lp_low1);
        lp_low2 += alpha_low * (lp_low1 - lp_low2);
        const float bass = lp_low2;

        // 2-stage cascaded 1-pole high-pass (> 3500 Hz) -> 12 dB/oct
        lp_hi1 += alpha_high * (x - lp_hi1);
        const float hp1 = x - lp_hi1;
        lp_hi2 += alpha_high * (hp1 - lp_hi2);
        const float hp2 = hp1 - lp_hi2;

        const float abs_hp = std::fabs(hp2);
        env_fast += env_fast_coeff * (abs_hp - env_fast);
        env_slow += env_slow_coeff * (abs_hp - env_slow);
        const float transient_ratio =
            (env_fast > env_slow)
                ? std::clamp((env_fast - env_slow) / (env_slow + 1e-4F), 0.0F, 1.0F)
                : 0.0F;
        const float high_perc = hp2 * (1.0F + 0.15F * transient_ratio);

        // Residual mid_harmonic guarantees bass + mid_harmonic + high_percussive == input.
        const float mid = x - bass - high_perc;

        out_bass[i] = bass;
        out_mid[i] = mid;
        out_high[i] = high_perc;
    }
}

} // namespace

AiDspWorkerPool::AiDspWorkerPool() : worker_(&AiDspWorkerPool::worker_loop, this) {}

AiDspWorkerPool::~AiDspWorkerPool() {
    {
        const std::scoped_lock lock(mutex_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

std::uint64_t AiDspWorkerPool::submit_job(std::function<void()> task) {
    std::uint64_t id = 0;
    {
        const std::scoped_lock lock(mutex_);
        if (stopping_) {
            return 0U;
        }
        id = next_job_id_++;
        statuses_[id] = JobStatus::Pending;
        queue_.push_back(JobEntry{id, std::move(task)});
    }
    cv_.notify_one();
    return id;
}

AiDspWorkerPool::JobStatus AiDspWorkerPool::job_status(std::uint64_t job_id) const {
    const std::scoped_lock lock(mutex_);
    const auto it = statuses_.find(job_id);
    if (it == statuses_.end()) {
        return JobStatus::Failed;
    }
    return it->second;
}

void AiDspWorkerPool::wait_for_job(std::uint64_t job_id) const {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_done_.wait(lock, [this, job_id]() {
        const auto it = statuses_.find(job_id);
        if (it == statuses_.end()) {
            return true;
        }
        return it->second == JobStatus::Completed || it->second == JobStatus::Failed;
    });
}

void AiDspWorkerPool::worker_loop() {
    while (true) {
        JobEntry entry;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
            if (stopping_ && queue_.empty()) {
                break;
            }
            entry = std::move(queue_.front());
            queue_.pop_front();
            statuses_[entry.id] = JobStatus::Running;
        }

        JobStatus final_status = JobStatus::Failed;
        if (entry.task) {
            try {
                entry.task();
                final_status = JobStatus::Completed;
            } catch (...) {
                final_status = JobStatus::Failed;
            }
        }

        {
            const std::scoped_lock lock(mutex_);
            statuses_[entry.id] = final_status;
        }
        cv_done_.notify_all();
    }
}

std::vector<core::MidiNote>
AiDspWorkerPool::analyze_audio_to_midi(const core::AudioClipBuffer& buffer, double bpm,
                                       double min_note_beats) {
    const std::size_t total_frames = buffer.frame_count();
    if (total_frames < 8U || buffer.sample_rate == 0U || bpm <= 0.0) {
        return {};
    }

    std::vector<float> mono(total_frames, 0.0F);
    for (std::size_t i = 0; i < total_frames; ++i) {
        mono[i] = 0.5F * (buffer.samples_l[i] + buffer.samples_r[i]);
    }

    const auto sample_rate = static_cast<double>(buffer.sample_rate);
    const double beats_per_sample = (bpm / 60.0) / sample_rate;

    const std::size_t frame_size = std::min(kPitchFrameSize, total_frames);
    const std::size_t hop_size =
        (total_frames >= kPitchFrameSize) ? kPitchHopSize : std::max<std::size_t>(1U, frame_size / 2U);

    std::vector<double> diff_fn;
    std::vector<double> cmnd;
    std::vector<core::MidiNote> notes;
    std::uint32_t next_note_id = 1U;

    int active_pitch = -1;
    std::size_t active_start_sample = 0U;
    float active_peak_rms = 0.0F;

    auto flush_active_note = [&](std::size_t end_sample) {
        if (active_pitch < 0 || end_sample <= active_start_sample) {
            return;
        }
        const double start_beat = static_cast<double>(active_start_sample) * beats_per_sample;
        const double length_beats =
            static_cast<double>(end_sample - active_start_sample) * beats_per_sample;
        if (length_beats >= min_note_beats) {
            core::MidiNote note;
            note.note_id = next_note_id++;
            note.pitch = static_cast<std::uint8_t>(active_pitch);
            note.velocity = rms_to_midi_velocity(active_peak_rms);
            note.start_beat = start_beat;
            note.length_beats = length_beats;
            notes.push_back(note);
        }
        active_pitch = -1;
        active_peak_rms = 0.0F;
    };

    std::size_t last_frame_end = 0U;
    for (std::size_t start = 0U; start + frame_size <= total_frames; start += hop_size) {
        float frame_rms = 0.0F;
        const int pitch =
            estimate_frame_pitch(mono, start, frame_size, sample_rate, diff_fn, cmnd, frame_rms);

        const bool is_last_frame = (start + hop_size + frame_size > total_frames);
        const std::size_t frame_end =
            is_last_frame ? total_frames : std::min(total_frames, start + hop_size);
        last_frame_end = frame_end;

        if (pitch == active_pitch) {
            if (pitch >= 0) {
                active_peak_rms = std::max(active_peak_rms, frame_rms);
            }
        } else {
            flush_active_note(start);
            if (pitch >= 0) {
                active_pitch = pitch;
                active_start_sample = start;
                active_peak_rms = frame_rms;
            }
        }
    }

    flush_active_note(last_frame_end);
    return notes;
}

StemSeparationResult AiDspWorkerPool::separate_audio_stems(const core::AudioClipBuffer& buffer) {
    const std::size_t n = buffer.frame_count();

    StemSeparationResult result;
    result.bass = std::make_shared<core::AudioClipBuffer>();
    result.mid_harmonic = std::make_shared<core::AudioClipBuffer>();
    result.high_percussive = std::make_shared<core::AudioClipBuffer>();

    result.bass->sample_rate = buffer.sample_rate;
    result.mid_harmonic->sample_rate = buffer.sample_rate;
    result.high_percussive->sample_rate = buffer.sample_rate;

    if (n == 0U) {
        return result;
    }

    result.bass->samples_l.resize(n);
    result.bass->samples_r.resize(n);
    result.mid_harmonic->samples_l.resize(n);
    result.mid_harmonic->samples_r.resize(n);
    result.high_percussive->samples_l.resize(n);
    result.high_percussive->samples_r.resize(n);

    const double sr = (buffer.sample_rate > 1000U) ? static_cast<double>(buffer.sample_rate) : 48000.0;
    process_stem_channel(buffer.samples_l, result.bass->samples_l, result.mid_harmonic->samples_l,
                         result.high_percussive->samples_l, sr);
    process_stem_channel(buffer.samples_r, result.bass->samples_r, result.mid_harmonic->samples_r,
                         result.high_percussive->samples_r, sr);

    return result;
}

AutoMixPlan AiDspWorkerPool::compute_auto_mix_plan(const core::ProjectModel& model,
                                                   const audio::AudioGraph& graph,
                                                   float target_lufs, bool suggest_eq) {
    AutoMixPlan plan;
    plan.target_lufs = target_lufs;

    for (const core::TrackModel& trk : model.tracks) {
        if (trk.kind == core::TrackCategory::Aux ||
            trk.track_id == audio::ChannelStrip::kMasterTrackId) {
            continue;
        }

        float measured_lufs = -70.0F;
        float band_low_db = -70.0F;
        float band_mid_db = -70.0F;
        float band_high_db = -70.0F;

        if (const audio::ChannelStrip* strip = graph.find_strip(trk.track_id); strip != nullptr) {
            const audio::StripAnalysisSnapshot snap = strip->analysis_snapshot();
            measured_lufs = snap.lufs_momentary;
            band_low_db = snap.band_low_db;
            band_mid_db = snap.band_mid_db;
            band_high_db = snap.band_high_db;
        }

        if (measured_lufs <= kAutoMixSilenceThresholdLufs) {
            bool found_audio = false;
            for (const core::ClipModel& clip : trk.clips) {
                if (clip.kind == core::ClipKind::Audio && clip.audio_buffer != nullptr &&
                    clip.audio_buffer->frame_count() > 0U) {
                    analyze_clip_buffer_offline(*clip.audio_buffer, measured_lufs, band_low_db,
                                                band_mid_db, band_high_db);
                    found_audio = true;
                    break;
                }
            }
            if (!found_audio || measured_lufs <= kAutoMixSilenceThresholdLufs) {
                continue;
            }
        }

        AutoMixStripAdjustment adj;
        adj.track_id = trk.track_id;
        adj.track_name = trk.name;
        adj.measured_lufs = measured_lufs;
        adj.old_gain_db = trk.strip.gain_db;

        const float delta_db =
            std::clamp(target_lufs - measured_lufs, kAutoMixMinDeltaDb, kAutoMixMaxDeltaDb);
        adj.new_gain_db =
            std::clamp(trk.strip.gain_db + delta_db, kAutoMixMinGainDb, kAutoMixMaxGainDb);

        if (suggest_eq) {
            if (band_low_db > band_mid_db + 6.0F) {
                adj.apply_eq = true;
                adj.eq_low_norm = 0.38F;
            }
            if (band_high_db < band_mid_db - 10.0F && band_mid_db > -50.0F) {
                adj.apply_eq = true;
                adj.eq_high_norm = 0.62F;
            }
        }

        plan.adjustments.push_back(std::move(adj));
    }

    return plan;
}

} // namespace baccan::ai

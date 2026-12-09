#pragma once

#include "audio/devices/device.hpp"
#include "audio/telemetry.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace baccan::audio {

/// Track categories in the 1:1 + Aux routing architecture (SPEC §6.1, RO-1..RO-4).
enum class TrackKind : std::uint8_t {
    Instrument = 0,
    Audio = 1,
    Aux = 2,
    Master = 3,
    Group = 4, ///< M24: receives only through output assignment (D-016)
};

/// M24 offline capture of one strip's signal (stems, bounce, freeze): when attached with
/// `ChannelStrip::set_capture()`, every `process_post_fader()` copies the block's pre-fader (after
/// inserts) and post-fader signal here. Sized by the creator for the engine's maximum block size.
struct StripCapture {
    explicit StripCapture(std::uint32_t max_frames)
        : pre_l(max_frames, 0.0F), pre_r(max_frames, 0.0F), post_l(max_frames, 0.0F), post_r(max_frames, 0.0F) {}
    std::vector<float> pre_l;
    std::vector<float> pre_r;
    std::vector<float> post_l;
    std::vector<float> post_r;
    std::uint32_t frames = 0; ///< valid frames of the last block
};

/// Send slot on a Source Track targeting an Aux Track (SPEC §6.2, SN-1..SN-3).
struct SendSlot {
    std::uint32_t target_aux_id = 0; ///< 0 = unassigned
    std::atomic<bool> enabled{false};
    std::atomic<float> gain_db{-6.0F}; ///< [-60.0, +6.0] dB (<= -60 dB is -inf / silence)
    std::atomic<bool> pre_fader{false};
};

/// Channel strip bound 1:1 to a Track or Bus (SPEC §6.1, RO-1).
///
/// Holds the instrument slot (for Instrument tracks), up to `kMaxInserts` serial FX inserts, up to
/// `kMaxSends` Aux sends, smoothed fader gain and equal-power pan, mute/solo flags, atomic stereo
/// Peak/RMS meters, and pre-allocated stereo scratch buffers.
class ChannelStrip {
public:
    static constexpr std::uint32_t kMasterTrackId = 0;
    static constexpr std::size_t kMaxInserts = 4;
    static constexpr std::size_t kMaxSends = 8;
    static constexpr std::size_t kMaxNotesPerBlock = 128;
    static constexpr std::uint32_t kDefaultMaxFrames = 4096;
    static constexpr float kMinGainDb = -60.0F;
    static constexpr float kMaxGainDb = 6.0F;

    ChannelStrip(std::uint32_t track_id, TrackKind kind, std::string_view name,
                 std::uint32_t color_rgba = 0xD49B3DFF);
    ChannelStrip(const ChannelStrip&) = delete;
    ChannelStrip& operator=(const ChannelStrip&) = delete;
    ChannelStrip(ChannelStrip&&) = delete;
    ChannelStrip& operator=(ChannelStrip&&) = delete;
    ~ChannelStrip() = default;

    [[nodiscard]] std::uint32_t track_id() const noexcept { return track_id_; }
    [[nodiscard]] TrackKind kind() const noexcept { return kind_; }
    [[nodiscard]] const char* name() const noexcept { return name_.data(); }
    void set_name(std::string_view name) noexcept;

    [[nodiscard]] std::uint32_t color_rgba() const noexcept { return color_rgba_; }
    void set_color_rgba(std::uint32_t color) noexcept { color_rgba_ = color; }

    /// Non-RT: pre-allocates work buffers and activates attached devices.
    void prepare(double sample_rate, std::uint32_t max_frames);

    // ---- Controls (thread-safe via atomics) ---------------------------------------------------
    void set_gain_db(float db) noexcept;
    [[nodiscard]] float gain_db() const noexcept {
        return gain_db_.load(std::memory_order_acquire);
    }

    void set_pan(float pan) noexcept;
    [[nodiscard]] float pan() const noexcept { return pan_.load(std::memory_order_acquire); }

    void set_mute(bool mute) noexcept { mute_.store(mute, std::memory_order_release); }
    [[nodiscard]] bool is_muted() const noexcept { return mute_.load(std::memory_order_acquire); }

    void set_solo(bool solo) noexcept { solo_.store(solo, std::memory_order_release); }
    [[nodiscard]] bool is_soloed() const noexcept { return solo_.load(std::memory_order_acquire); }

    // ---- Devices (Instrument & Inserts) -------------------------------------------------------
    /// Non-RT: installs `device` as the instrument (only valid for `TrackKind::Instrument`).
    /// Returns any previously installed device so the caller can retire it if running.
    std::unique_ptr<AudioDevice> set_instrument(std::unique_ptr<AudioDevice> device) noexcept;
    [[nodiscard]] AudioDevice* instrument() const noexcept {
        return rt_instrument_.load(std::memory_order_acquire);
    }

    /// Non-RT: installs `device` in insert slot `slot_index` (0..kMaxInserts-1).
    std::unique_ptr<AudioDevice> set_insert(std::size_t slot_index,
                                            std::unique_ptr<AudioDevice> device) noexcept;
    [[nodiscard]] AudioDevice* insert(std::size_t slot_index) const noexcept;

    /// Look up device by slot index: -1 = instrument, 0..kMaxInserts-1 = insert.
    [[nodiscard]] AudioDevice* device_at_slot(int slot_index) const noexcept;

    /// M24 PDC: total latency (samples) of the instrument and all inserts of this strip.
    [[nodiscard]] std::uint32_t own_latency_samples() const noexcept {
        if (is_frozen()) {
            return 0U;
        }
        std::uint32_t total = instrument_ != nullptr ? instrument_->latency_samples() : 0U;
        for (std::size_t i = 0; i < kMaxInserts; ++i) {
            if (inserts_[i] != nullptr && !is_insert_bypassed(i)) {
                total += inserts_[i]->latency_samples();
            }
        }
        return total;
    }
    /// M24 freeze: a frozen strip plays pre-rendered audio, so its instrument and inserts are
    /// bypassed (no CPU, no latency).
    void set_frozen(bool frozen) noexcept { frozen_.store(frozen, std::memory_order_release); }
    [[nodiscard]] bool is_frozen() const noexcept { return frozen_.load(std::memory_order_acquire); }

    /// M24 offline capture (see `StripCapture`); nullptr detaches. The caller owns the capture.
    void set_capture(StripCapture* capture) noexcept { capture_.store(capture, std::memory_order_release); }

    /// Main thread: lets every device re-read a latency or parameters it announced a change of.
    void refresh_device_latencies() noexcept {
        if (instrument_ != nullptr) {
            instrument_->refresh_latency();
            instrument_->refresh_parameters(false);
        }
        for (const auto& ins : inserts_) {
            if (ins != nullptr) {
                ins->refresh_latency();
                ins->refresh_parameters(false);
            }
        }
    }

    /// M24: keys FX insert `slot_index` from `key`'s pre-fader signal (nullptr = own input). The key
    /// strip must be processed earlier in the block (the graph orders Source strips accordingly).
    void set_sidechain(std::size_t slot_index, const ChannelStrip* key) noexcept {
        if (slot_index < kMaxInserts) {
            sidechain_[slot_index].store(key, std::memory_order_release);
        }
    }
    [[nodiscard]] const ChannelStrip* sidechain_source(std::size_t slot_index) const noexcept {
        return slot_index < kMaxInserts ? sidechain_[slot_index].load(std::memory_order_acquire)
                                        : nullptr;
    }

    /// Editor frame: a bypassed insert is skipped (its input passes through untouched, no CPU, no
    /// latency). Set from the project on every sync; read by the audio thread.
    void set_insert_bypassed(std::size_t slot_index, bool bypassed) noexcept {
        if (slot_index < kMaxInserts) {
            bypassed_[slot_index].store(bypassed, std::memory_order_release);
        }
    }
    [[nodiscard]] bool is_insert_bypassed(std::size_t slot_index) const noexcept {
        return slot_index < kMaxInserts && bypassed_[slot_index].load(std::memory_order_acquire);
    }

    // ---- Sends --------------------------------------------------------------------------------
    [[nodiscard]] SendSlot& send(std::size_t index) noexcept { return sends_[index]; }
    [[nodiscard]] const SendSlot& send(std::size_t index) const noexcept { return sends_[index]; }

    // ---- RT note queue & DSP processing -------------------------------------------------------
    void clear_block_notes() noexcept { block_note_count_ = 0; }
    void push_block_note(const NoteEvent& ev) noexcept;

    /// RT thread: clears accumulation/pre-fader buffers for `nframes`.
    void clear_buffers(std::uint32_t nframes) noexcept;

    /// RT thread: accumulates `in_l`/`in_r` scaled by `gain` into this strip's pre-fader buffer.
    void accumulate_input(const float* in_l, const float* in_r, std::uint32_t nframes,
                          float gain = 1.0F) noexcept;

    /// RT thread: adds a stereo sample pair at `frame_idx` into this strip's pre-fader buffer.
    void add_input_sample(std::uint32_t frame_idx, float sample_l, float sample_r) noexcept {
        if (frame_idx < max_frames_) {
            pre_fader_l_[frame_idx] += sample_l;
            pre_fader_r_[frame_idx] += sample_r;
        }
    }

    /// RT thread: runs instrument (if any) and serial FX inserts into `pre_fader_l_/r_`.
    void process_pre_fader(std::uint32_t nframes, double sample_rate, double bpm) noexcept;

    /// RT thread: applies mute/solo gating, smoothed fader gain & equal-power pan from
    /// `pre_fader_l_/r_` into `post_fader_l_/r_`, and updates Peak/RMS meters.
    void process_post_fader(std::uint32_t nframes, bool audible) noexcept;

    [[nodiscard]] const float* pre_fader_l() const noexcept { return pre_fader_l_.data(); }
    [[nodiscard]] const float* pre_fader_r() const noexcept { return pre_fader_r_.data(); }
    [[nodiscard]] const float* post_fader_l() const noexcept { return post_fader_l_.data(); }
    [[nodiscard]] const float* post_fader_r() const noexcept { return post_fader_r_.data(); }

    [[nodiscard]] MeterSnapshot meter_snapshot() const noexcept { return meter_.snapshot(); }
    [[nodiscard]] StripAnalysisSnapshot analysis_snapshot() const noexcept {
        return analyzer_.snapshot();
    }
    void reset_meter() noexcept {
        meter_.reset();
        analyzer_.reset();
        band_lp_low_ = 0.0F;
        band_lp_mid_ = 0.0F;
    }

    /// Converts dB to linear amplitude (`<= kMinGainDb` yields 0.0F).
    [[nodiscard]] static float db_to_linear(float db) noexcept;

    /// Equal-power stereo pan gains (compensated so center `pan == 0` yields `{1.0, 1.0}`).
    static void compute_pan_gains(float pan, float& gain_l, float& gain_r) noexcept;

private:
    std::uint32_t track_id_ = 0;
    TrackKind kind_ = TrackKind::Instrument;
    std::array<char, 64> name_{};
    std::uint32_t color_rgba_ = 0xD49B3DFF;

    double sample_rate_ = 48000.0;
    std::uint32_t max_frames_ = kDefaultMaxFrames;

    std::atomic<float> gain_db_{0.0F};
    std::atomic<float> pan_{0.0F};
    std::atomic<bool> mute_{false};
    std::atomic<bool> solo_{false};
    std::atomic<bool> frozen_{false};
    std::atomic<StripCapture*> capture_{nullptr};

    OnePoleSmoother gain_smoother_{1.0F};
    OnePoleSmoother pan_smoother_{0.0F};

    // The graph owner holds the unique_ptrs and retires their old objects through a plan swap.
    // Audio readers load the published pointer, never the unique_ptr being updated by the owner.
    std::unique_ptr<AudioDevice> instrument_;
    std::array<std::unique_ptr<AudioDevice>, kMaxInserts> inserts_{};
    static_assert(std::atomic<AudioDevice*>::is_always_lock_free);
    std::atomic<AudioDevice*> rt_instrument_{nullptr};
    std::array<std::atomic<AudioDevice*>, kMaxInserts> rt_inserts_{};
    std::array<std::atomic<const ChannelStrip*>, kMaxInserts> sidechain_{};
    std::array<std::atomic<bool>, kMaxInserts> bypassed_{};
    std::array<bool, kMaxInserts> was_bypassed_{}; ///< audio thread only: reset on the way back on
    std::array<SendSlot, kMaxSends> sends_{};

    std::array<NoteEvent, kMaxNotesPerBlock> block_notes_{};
    std::uint32_t block_note_count_ = 0;

    std::vector<float> pre_fader_l_;
    std::vector<float> pre_fader_r_;
    std::vector<float> post_fader_l_;
    std::vector<float> post_fader_r_;

    AtomicMeter meter_;
    AtomicStripAnalyzer analyzer_;
    float band_lp_low_ = 0.0F;
    float band_lp_mid_ = 0.0F;
    float band_coeff_low_ = 0.032F;
    float band_coeff_mid_ = 0.408F;
};

} // namespace baccan::audio

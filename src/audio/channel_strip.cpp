#include "audio/channel_strip.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace baccan::audio {

ChannelStrip::ChannelStrip(std::uint32_t track_id, TrackKind kind, std::string_view name,
                           std::uint32_t color_rgba)
    : track_id_(track_id)
    , kind_(kind)
    , color_rgba_(color_rgba)
    , pre_fader_l_(kDefaultMaxFrames, 0.0F)
    , pre_fader_r_(kDefaultMaxFrames, 0.0F)
    , post_fader_l_(kDefaultMaxFrames, 0.0F)
    , post_fader_r_(kDefaultMaxFrames, 0.0F) {
    set_name(name);
    gain_smoother_.set_sample_rate(sample_rate_, 5.0F);
    pan_smoother_.set_sample_rate(sample_rate_, 5.0F);
    gain_smoother_.reset(1.0F);
    pan_smoother_.reset(0.0F);
}

void ChannelStrip::set_name(std::string_view name) noexcept {
    name_.fill('\0');
    const std::size_t len = std::min(name.size(), name_.size() - 1);
    std::memcpy(name_.data(), name.data(), len);
}

void ChannelStrip::prepare(double sample_rate, std::uint32_t max_frames) {
    sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    max_frames_ = std::max(max_frames, kDefaultMaxFrames);
    pre_fader_l_.assign(max_frames_, 0.0F);
    pre_fader_r_.assign(max_frames_, 0.0F);
    post_fader_l_.assign(max_frames_, 0.0F);
    post_fader_r_.assign(max_frames_, 0.0F);

    gain_smoother_.set_sample_rate(sample_rate_, 5.0F);
    pan_smoother_.set_sample_rate(sample_rate_, 5.0F);
    gain_smoother_.reset(db_to_linear(gain_db_.load(std::memory_order_relaxed)));
    pan_smoother_.reset(pan_.load(std::memory_order_relaxed));

    if (instrument_ != nullptr) {
        instrument_->activate(sample_rate_, max_frames_);
    }
    for (auto& ins : inserts_) {
        if (ins != nullptr) {
            ins->activate(sample_rate_, max_frames_);
        }
    }
}

void ChannelStrip::set_gain_db(float db) noexcept {
    gain_db_.store(std::clamp(db, kMinGainDb, kMaxGainDb), std::memory_order_release);
}

void ChannelStrip::set_pan(float pan) noexcept {
    pan_.store(std::clamp(pan, -1.0F, 1.0F), std::memory_order_release);
}

std::unique_ptr<AudioDevice>
ChannelStrip::set_instrument(std::unique_ptr<AudioDevice> device) noexcept {
    if (kind_ != TrackKind::Instrument) {
        return device;
    }
    if (device != nullptr) {
        device->activate(sample_rate_, max_frames_);
    }
    std::unique_ptr<AudioDevice> old = std::move(instrument_);
    instrument_ = std::move(device);
    return old;
}

std::unique_ptr<AudioDevice>
ChannelStrip::set_insert(std::size_t slot_index, std::unique_ptr<AudioDevice> device) noexcept {
    if (slot_index >= kMaxInserts) {
        return device;
    }
    if (device != nullptr) {
        device->activate(sample_rate_, max_frames_);
    }
    std::unique_ptr<AudioDevice> old = std::move(inserts_[slot_index]);
    inserts_[slot_index] = std::move(device);
    return old;
}

AudioDevice* ChannelStrip::insert(std::size_t slot_index) const noexcept {
    if (slot_index < kMaxInserts) {
        return inserts_[slot_index].get();
    }
    return nullptr;
}

AudioDevice* ChannelStrip::device_at_slot(int slot_index) const noexcept {
    if (slot_index == -1) {
        return instrument_.get();
    }
    if (slot_index >= 0) {
        const auto idx = static_cast<std::size_t>(slot_index);
        if (idx < kMaxInserts) {
            return inserts_[idx].get();
        }
    }
    return nullptr;
}

void ChannelStrip::push_block_note(const NoteEvent& ev) noexcept {
    if (block_note_count_ < kMaxNotesPerBlock) {
        block_notes_[block_note_count_++] = ev;
    }
}

void ChannelStrip::clear_buffers(std::uint32_t nframes) noexcept {
    const std::uint32_t count = std::min(nframes, max_frames_);
    std::fill_n(pre_fader_l_.data(), count, 0.0F);
    std::fill_n(pre_fader_r_.data(), count, 0.0F);
    std::fill_n(post_fader_l_.data(), count, 0.0F);
    std::fill_n(post_fader_r_.data(), count, 0.0F);
}

void ChannelStrip::accumulate_input(const float* in_l, const float* in_r, std::uint32_t nframes,
                                    float gain) noexcept {
    if (in_l == nullptr || in_r == nullptr || gain <= 0.0F) {
        return;
    }
    const std::uint32_t count = std::min(nframes, max_frames_);
    for (std::uint32_t i = 0; i < count; ++i) {
        pre_fader_l_[i] += in_l[i] * gain;
        pre_fader_r_[i] += in_r[i] * gain;
    }
}

void ChannelStrip::process_pre_fader(std::uint32_t nframes, double sample_rate,
                                     double bpm) noexcept {
    const std::uint32_t count = std::min(nframes, max_frames_);

    if (kind_ == TrackKind::Instrument && instrument_ != nullptr) {
        ProcessContext ctx;
        ctx.out_l = pre_fader_l_.data();
        ctx.out_r = pre_fader_r_.data();
        ctx.in_l = pre_fader_l_.data();
        ctx.in_r = pre_fader_r_.data();
        ctx.nframes = count;
        ctx.sample_rate = sample_rate;
        ctx.bpm = bpm;
        ctx.note_events = block_notes_.data();
        ctx.note_event_count = block_note_count_;
        instrument_->process(ctx);
    }

    for (auto& ins : inserts_) {
        if (ins != nullptr) {
            ProcessContext ctx;
            ctx.out_l = pre_fader_l_.data();
            ctx.out_r = pre_fader_r_.data();
            ctx.in_l = pre_fader_l_.data();
            ctx.in_r = pre_fader_r_.data();
            ctx.nframes = count;
            ctx.sample_rate = sample_rate;
            ctx.bpm = bpm;
            ins->process(ctx);
        }
    }

    block_note_count_ = 0;
}

void ChannelStrip::process_post_fader(std::uint32_t nframes, bool audible) noexcept {
    const std::uint32_t count = std::min(nframes, max_frames_);
    if (count == 0) {
        return;
    }

    const float target_gain =
        audible ? db_to_linear(gain_db_.load(std::memory_order_relaxed)) : 0.0F;
    const float target_pan = pan_.load(std::memory_order_relaxed);
    gain_smoother_.set_target(target_gain);
    pan_smoother_.set_target(target_pan);

    float peak_l = 0.0F;
    float peak_r = 0.0F;
    float sum_sq_l = 0.0F;
    float sum_sq_r = 0.0F;

    for (std::uint32_t i = 0; i < count; ++i) {
        const float g = gain_smoother_.next();
        const float p = pan_smoother_.next();
        float pan_l = 1.0F;
        float pan_r = 1.0F;
        compute_pan_gains(p, pan_l, pan_r);

        const float out_l = pre_fader_l_[i] * g * pan_l;
        const float out_r = pre_fader_r_[i] * g * pan_r;
        post_fader_l_[i] = out_l;
        post_fader_r_[i] = out_r;

        const float abs_l = std::fabs(out_l);
        const float abs_r = std::fabs(out_r);
        if (abs_l > peak_l) {
            peak_l = abs_l;
        }
        if (abs_r > peak_r) {
            peak_r = abs_r;
        }
        sum_sq_l += out_l * out_l;
        sum_sq_r += out_r * out_r;
    }

    const float inv_n = 1.0F / static_cast<float>(count);
    const float rms_l = std::sqrt(sum_sq_l * inv_n);
    const float rms_r = std::sqrt(sum_sq_r * inv_n);
    meter_.update(peak_l, peak_r, rms_l, rms_r);
}

float ChannelStrip::db_to_linear(float db) noexcept {
    if (db <= kMinGainDb) {
        return 0.0F;
    }
    return std::pow(10.0F, db * 0.05F);
}

void ChannelStrip::compute_pan_gains(float pan, float& gain_l, float& gain_r) noexcept {
    const float clamped = std::clamp(pan, -1.0F, 1.0F);
    const float angle = (clamped + 1.0F) * (std::numbers::pi_v<float> * 0.25F);
    gain_l = std::cos(angle) * std::numbers::sqrt2_v<float>;
    gain_r = std::sin(angle) * std::numbers::sqrt2_v<float>;
}

} // namespace baccan::audio

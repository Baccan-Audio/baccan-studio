#include "audio/devices/basic_synth.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace baccan::audio {

namespace {

constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;

constexpr std::array<ParamInfo, BasicSynth::ParamCount> kParamTable{{
    {BasicSynth::Waveform, "Waveform", "", 0.34F},          // Saw
    {BasicSynth::Octave, "Octave", "oct", 0.5F},            // 0
    {BasicSynth::FineTune, "Fine Tune", "ct", 0.5F},        // 0 ct
    {BasicSynth::Cutoff, "Cutoff", "Hz", 0.72F},            // ~2.7 kHz
    {BasicSynth::Resonance, "Resonance", "%", 0.25F},       // 25%
    {BasicSynth::FilterEnvAmount, "Filter Env", "%", 0.7F}, // +40%
    {BasicSynth::Attack, "Attack", "ms", 0.08F},            // ~12 ms
    {BasicSynth::Decay, "Decay", "ms", 0.35F},              // ~300 ms
    {BasicSynth::Sustain, "Sustain", "%", 0.65F},           // 65%
    {BasicSynth::Release, "Release", "ms", 0.30F},          // ~250 ms
    {BasicSynth::Gain, "Output Gain", "dB", 0.70F},         // -3.0 dB
    {BasicSynth::VelocitySens, "Vel Sens", "%", 0.70F},     // 70%
}};

BasicSynth::OscWaveform map_waveform(float norm) noexcept {
    const int idx = std::clamp(static_cast<int>(norm * 4.0F), 0, 3);
    return static_cast<BasicSynth::OscWaveform>(idx);
}

int map_octave(float norm) noexcept {
    return std::clamp(static_cast<int>(std::lround(norm * 4.0F)) - 2, -2, 2);
}

float map_fine_cents(float norm) noexcept {
    return (norm * 200.0F) - 100.0F;
}

float map_cutoff_hz(float norm) noexcept {
    return 20.0F * std::pow(900.0F, std::clamp(norm, 0.0F, 1.0F));
}

float map_resonance(float norm) noexcept {
    return std::clamp(norm, 0.0F, 1.0F) * 0.95F;
}

float map_env_amount(float norm) noexcept {
    return (std::clamp(norm, 0.0F, 1.0F) * 2.0F) - 1.0F;
}

float map_time_ms(float norm, float min_ms, float max_ms) noexcept {
    const float n = std::clamp(norm, 0.0F, 1.0F);
    return min_ms + (max_ms - min_ms) * (n * n);
}

float map_gain_db(float norm) noexcept {
    return -24.0F + 30.0F * std::clamp(norm, 0.0F, 1.0F);
}

float db_to_linear(float db) noexcept {
    return std::pow(10.0F, db * 0.05F);
}

/// PolyBLEP residual for band-limiting step discontinuities at phase 0 (and duty transition).
float poly_blep(float t, float dt) noexcept {
    if (dt <= 0.0F) {
        return 0.0F;
    }
    if (t < dt) {
        const float x = t / dt;
        return x + x - x * x - 1.0F;
    }
    if (t > 1.0F - dt) {
        const float x = (t - 1.0F) / dt;
        return x * x + x + x + 1.0F;
    }
    return 0.0F;
}

} // namespace

BasicSynth::BasicSynth() noexcept {
    for (std::uint32_t i = 0; i < ParamCount; ++i) {
        params_[i].store(kParamTable[i].default_normalized, std::memory_order_relaxed);
    }
    activate(48000.0, 1024);
}

void BasicSynth::activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept {
    sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    cutoff_smoother_.set_sample_rate(sample_rate_, 6.0F);
    res_smoother_.set_sample_rate(sample_rate_, 6.0F);
    env_amt_smoother_.set_sample_rate(sample_rate_, 6.0F);
    gain_smoother_.set_sample_rate(sample_rate_, 6.0F);
    fine_smoother_.set_sample_rate(sample_rate_, 6.0F);

    cutoff_smoother_.reset(params_[Cutoff].load(std::memory_order_relaxed));
    res_smoother_.reset(params_[Resonance].load(std::memory_order_relaxed));
    env_amt_smoother_.reset(params_[FilterEnvAmount].load(std::memory_order_relaxed));
    gain_smoother_.reset(params_[Gain].load(std::memory_order_relaxed));
    fine_smoother_.reset(params_[FineTune].load(std::memory_order_relaxed));
    reset();
}

void BasicSynth::reset() noexcept {
    for (Voice& v : voices_) {
        v = Voice{};
    }
}

ParamInfo BasicSynth::param_info(std::uint32_t index) const noexcept {
    if (index < ParamCount) {
        return kParamTable[index];
    }
    return {};
}

float BasicSynth::get_param_normalized(std::uint32_t param_id) const noexcept {
    if (param_id < ParamCount) {
        return params_[param_id].load(std::memory_order_acquire);
    }
    return 0.0F;
}

void BasicSynth::set_param_normalized(std::uint32_t param_id, float value) noexcept {
    if (param_id < ParamCount) {
        params_[param_id].store(std::clamp(value, 0.0F, 1.0F), std::memory_order_release);
    }
}

void BasicSynth::format_param(std::uint32_t param_id, float normalized, char* buf,
                              std::size_t buf_size) const noexcept {
    if (buf == nullptr || buf_size == 0) {
        return;
    }
    const float n = std::clamp(normalized, 0.0F, 1.0F);
    switch (param_id) {
    case Waveform: {
        constexpr std::array<const char*, 4> kNames{{"Sine", "Saw", "Square", "Triangle"}};
        std::snprintf(buf, buf_size, "%s", kNames[static_cast<std::size_t>(map_waveform(n))]);
        break;
    }
    case Octave:
        std::snprintf(buf, buf_size, "%+d oct", map_octave(n));
        break;
    case FineTune:
        std::snprintf(buf, buf_size, "%+.0f ct", static_cast<double>(map_fine_cents(n)));
        break;
    case Cutoff:
        std::snprintf(buf, buf_size, "%.0f Hz", static_cast<double>(map_cutoff_hz(n)));
        break;
    case Resonance:
        std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F));
        break;
    case FilterEnvAmount:
        std::snprintf(buf, buf_size, "%+.0f %%", static_cast<double>(map_env_amount(n) * 100.0F));
        break;
    case Attack:
        std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(map_time_ms(n, 1.0F, 2000.0F)));
        break;
    case Decay:
        std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(map_time_ms(n, 5.0F, 4000.0F)));
        break;
    case Sustain:
        std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F));
        break;
    case Release:
        std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(map_time_ms(n, 5.0F, 5000.0F)));
        break;
    case Gain:
        std::snprintf(buf, buf_size, "%+.1f dB", static_cast<double>(map_gain_db(n)));
        break;
    case VelocitySens:
        std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F));
        break;
    default:
        std::snprintf(buf, buf_size, "%.2f", static_cast<double>(n));
        break;
    }
}

std::size_t BasicSynth::active_voice_count() const noexcept {
    std::size_t count = 0;
    for (const Voice& v : voices_) {
        if (v.active) {
            ++count;
        }
    }
    return count;
}

void BasicSynth::handle_note_event(const NoteEvent& ev) noexcept {
    switch (ev.type) {
    case NoteEventType::NoteOn:
        if (ev.velocity > 0.0F) {
            note_on(ev.channel, ev.key, ev.velocity);
        } else {
            note_off(ev.channel, ev.key);
        }
        break;
    case NoteEventType::NoteOff:
        note_off(ev.channel, ev.key);
        break;
    case NoteEventType::AllNotesOff:
        all_notes_off();
        break;
    }
}

void BasicSynth::note_on(std::uint8_t channel, std::uint8_t key, float velocity) noexcept {
    Voice* target = nullptr;

    // 1. Retrigger if the same note is already playing.
    for (Voice& v : voices_) {
        if (v.active && v.key == key && v.channel == channel) {
            target = &v;
            break;
        }
    }
    // 2. Otherwise pick an idle voice.
    if (target == nullptr) {
        for (Voice& v : voices_) {
            if (!v.active) {
                target = &v;
                break;
            }
        }
    }
    // 3. Oldest-note stealing when all 16 voices are busy (SPEC §7.1).
    if (target == nullptr) {
        target = &voices_[0];
        for (Voice& v : voices_) {
            if (v.start_order < target->start_order) {
                target = &v;
            }
        }
    }

    const bool was_active = target->active;
    target->active = true;
    target->channel = channel;
    target->key = key;
    target->velocity = std::clamp(velocity, 0.0F, 1.0F);
    target->start_order = ++voice_counter_;
    target->env_stage = EnvStage::Attack;
    if (!was_active) {
        target->phase = 0.0F;
        target->tri_integrator = 0.0F;
        target->env_level = 0.0F;
        target->svf_ic1eq = 0.0F;
        target->svf_ic2eq = 0.0F;
    }
}

void BasicSynth::note_off(std::uint8_t channel, std::uint8_t key) noexcept {
    for (Voice& v : voices_) {
        if (v.active && v.key == key && v.channel == channel && v.env_stage != EnvStage::Release) {
            v.env_stage = EnvStage::Release;
        }
    }
}

void BasicSynth::all_notes_off() noexcept {
    for (Voice& v : voices_) {
        if (v.active) {
            v.env_stage = EnvStage::Release;
        }
    }
}

void BasicSynth::process(const ProcessContext& ctx) noexcept {
    if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
        return;
    }

    const auto sr = static_cast<float>(ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_);
    const OscWaveform wave = map_waveform(params_[Waveform].load(std::memory_order_relaxed));
    const int octave_shift = map_octave(params_[Octave].load(std::memory_order_relaxed));
    const float vel_sens = params_[VelocitySens].load(std::memory_order_relaxed);

    const float attack_ms =
        map_time_ms(params_[Attack].load(std::memory_order_relaxed), 1.0F, 2000.0F);
    const float decay_ms =
        map_time_ms(params_[Decay].load(std::memory_order_relaxed), 5.0F, 4000.0F);
    const float sustain_lvl =
        std::clamp(params_[Sustain].load(std::memory_order_relaxed), 0.0F, 1.0F);
    const float release_ms =
        map_time_ms(params_[Release].load(std::memory_order_relaxed), 5.0F, 5000.0F);

    const float attack_step = 1.0F / std::max(1.0F, sr * (attack_ms * 0.001F));
    const float decay_step = (1.0F - sustain_lvl) / std::max(1.0F, sr * (decay_ms * 0.001F));
    const float release_step = 1.0F / std::max(1.0F, sr * (release_ms * 0.001F));

    cutoff_smoother_.set_target(params_[Cutoff].load(std::memory_order_relaxed));
    res_smoother_.set_target(params_[Resonance].load(std::memory_order_relaxed));
    env_amt_smoother_.set_target(params_[FilterEnvAmount].load(std::memory_order_relaxed));
    gain_smoother_.set_target(params_[Gain].load(std::memory_order_relaxed));
    fine_smoother_.set_target(params_[FineTune].load(std::memory_order_relaxed));

    std::uint32_t event_idx = 0;

    for (std::uint32_t frame = 0; frame < ctx.nframes; ++frame) {
        while (event_idx < ctx.note_event_count &&
               ctx.note_events[event_idx].sample_offset <= frame) {
            handle_note_event(ctx.note_events[event_idx]);
            ++event_idx;
        }

        const float cutoff_norm = cutoff_smoother_.next();
        const float res = map_resonance(res_smoother_.next());
        const float env_amt = map_env_amount(env_amt_smoother_.next());
        const float out_gain = db_to_linear(map_gain_db(gain_smoother_.next()));
        const float fine_semitones = map_fine_cents(fine_smoother_.next()) * 0.01F;
        const float base_cutoff_hz = map_cutoff_hz(cutoff_norm);
        const float svf_k = 2.0F - 2.0F * res;

        float mix_sample = 0.0F;

        for (Voice& v : voices_) {
            if (!v.active) {
                continue;
            }

            // Envelope progression
            switch (v.env_stage) {
            case EnvStage::Attack:
                v.env_level += attack_step;
                if (v.env_level >= 1.0F) {
                    v.env_level = 1.0F;
                    v.env_stage = EnvStage::Decay;
                }
                break;
            case EnvStage::Decay:
                v.env_level -= decay_step;
                if (v.env_level <= sustain_lvl) {
                    v.env_level = sustain_lvl;
                    v.env_stage = EnvStage::Sustain;
                }
                break;
            case EnvStage::Sustain:
                v.env_level = sustain_lvl;
                break;
            case EnvStage::Release:
                v.env_level -= release_step;
                if (v.env_level <= 0.0F) {
                    v.env_level = 0.0F;
                    v.env_stage = EnvStage::Idle;
                    v.active = false;
                    continue;
                }
                break;
            case EnvStage::Idle:
                v.active = false;
                continue;
            }

            const float note_pitch =
                static_cast<float>(static_cast<int>(v.key) + octave_shift * 12) + fine_semitones;
            const float freq = std::clamp(440.0F * std::pow(2.0F, (note_pitch - 69.0F) / 12.0F),
                                          10.0F, sr * 0.45F);
            const float dt = freq / sr;

            // Band-limited PolyBLEP oscillator
            float osc = 0.0F;
            switch (wave) {
            case OscWaveform::Sine:
                osc = std::sin(v.phase * kTwoPi);
                break;
            case OscWaveform::Saw:
                osc = (2.0F * v.phase - 1.0F) - poly_blep(v.phase, dt);
                break;
            case OscWaveform::Square: {
                float sq = v.phase < 0.5F ? 1.0F : -1.0F;
                sq += poly_blep(v.phase, dt);
                sq -= poly_blep(std::fmod(v.phase + 0.5F, 1.0F), dt);
                osc = sq;
                break;
            }
            case OscWaveform::Triangle: {
                float sq = v.phase < 0.5F ? 1.0F : -1.0F;
                sq += poly_blep(v.phase, dt);
                sq -= poly_blep(std::fmod(v.phase + 0.5F, 1.0F), dt);
                v.tri_integrator = dt * sq + (1.0F - dt) * v.tri_integrator;
                osc = v.tri_integrator * 4.0F;
                break;
            }
            }

            v.phase += dt;
            if (v.phase >= 1.0F) {
                v.phase -= 1.0F;
            }

            // Trapezoidal State-Variable Low-Pass Filter (Cytomic SVF)
            const float mod_cutoff = std::clamp(
                base_cutoff_hz * std::pow(2.0F, env_amt * v.env_level * 4.5F), 20.0F, sr * 0.45F);
            const float g = std::tan(std::numbers::pi_v<float> * (mod_cutoff / sr));
            const float a1 = 1.0F / (1.0F + g * (g + svf_k));
            const float a2 = g * a1;
            const float a3 = g * a2;

            const float v3 = osc - v.svf_ic2eq;
            const float v1 = a1 * v.svf_ic1eq + a2 * v3;
            const float v2 = v.svf_ic2eq + a2 * v.svf_ic1eq + a3 * v3;
            v.svf_ic1eq = 2.0F * v1 - v.svf_ic1eq;
            v.svf_ic2eq = 2.0F * v2 - v.svf_ic2eq;

            const float vel_gain = (1.0F - vel_sens) + vel_sens * v.velocity;
            mix_sample += v2 * v.env_level * vel_gain * 0.25F;
        }

        const float out = mix_sample * out_gain;
        ctx.out_l[frame] = out;
        ctx.out_r[frame] = out;
    }

    while (event_idx < ctx.note_event_count) {
        handle_note_event(ctx.note_events[event_idx]);
        ++event_idx;
    }
}

} // namespace baccan::audio

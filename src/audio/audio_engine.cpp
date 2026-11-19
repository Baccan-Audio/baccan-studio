#include "audio/audio_engine.hpp"

#include "audio/devices/device.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "core/wav_io.hpp"

#include <jack/jack.h>
#include <jack/midiport.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <string>
#include <cmath>
#include <numbers>
#include <vector>

namespace baccan::audio {

namespace {

void silence_jack_error(const char* /*msg*/) noexcept {
}

} // namespace

AudioEngine::AudioEngine()
    : capture_queue_(new (std::nothrow) core::SpscQueue<StereoFrame, kCaptureQueueCapacity>()) {
}

AudioEngine::~AudioEngine() {
    (void)stop_recording_capture();
    stop();
    delete pending_audition_.exchange(nullptr, std::memory_order_acq_rel);
    delete active_audition_;
    active_audition_ = nullptr;
}

void AudioEngine::setup_default_m2_session() {
    const std::uint32_t lead_id = graph_.add_track(TrackKind::Instrument, "Lead Synth", 0xD49B3DFF);
    const std::uint32_t pluck_id =
        graph_.add_track(TrackKind::Instrument, "Pluck Synth", 0x4EA3D9FF);
    const std::uint32_t aux_rev_id = graph_.add_track(TrackKind::Aux, "Aux Reverb", 0x4E8E9EFF);
    const std::uint32_t aux_dly_id = graph_.add_track(TrackKind::Aux, "Aux Delay", 0x7A68C8FF);

    graph_.set_track_instrument(lead_id, create_builtin_device("builtin.basic_synth", false));
    if (auto pluck_synth = create_builtin_device("builtin.basic_synth", false)) {
        pluck_synth->set_param_normalized(0, 0.60F); // Square
        pluck_synth->set_param_normalized(6, 0.02F); // Fast attack
        pluck_synth->set_param_normalized(7, 0.18F); // Short decay
        pluck_synth->set_param_normalized(8, 0.25F); // Lower sustain
        graph_.set_track_instrument(pluck_id, std::move(pluck_synth));
    }

    graph_.set_track_insert(aux_rev_id, 0, create_builtin_device("builtin.reverb", true));
    graph_.set_track_insert(aux_dly_id, 0, create_builtin_device("builtin.delay", true));

    graph_.configure_send(lead_id, 0, aux_rev_id, -6.0F, false, true);
    graph_.configure_send(lead_id, 1, aux_dly_id, -12.0F, false, false);

    graph_.configure_send(pluck_id, 0, aux_rev_id, -9.0F, false, true);
    graph_.configure_send(pluck_id, 1, aux_dly_id, -6.0F, false, true);

    set_active_midi_track_id(lead_id);
}

bool AudioEngine::start(bool allow_fallback) {
    stop();
    graveyard_.start_maintenance_thread();

    jack_set_error_function(&silence_jack_error);
    jack_set_info_function(&silence_jack_error);

    apply_pipewire_requests();
    auto status = static_cast<jack_status_t>(0);
    jack_client_t* client = jack_client_open("Baccan Studio", JackNoStartServer, &status);
    jack_client_ = client;

    if (client != nullptr) {
        const std::uint32_t sr = jack_get_sample_rate(client);
        const std::uint32_t buf_size = jack_get_buffer_size(client);
        telemetry_.sample_rate.store(sr, std::memory_order_release);
        telemetry_.buffer_size.store(buf_size, std::memory_order_release);
        transport_.set_sample_rate(static_cast<double>(sr));
        graph_.prepare(static_cast<double>(sr), buf_size);

        out_port_l_ = jack_port_register(client, "master_out_L", JACK_DEFAULT_AUDIO_TYPE,
                                         JackPortIsOutput, 0);
        out_port_r_ = jack_port_register(client, "master_out_R", JACK_DEFAULT_AUDIO_TYPE,
                                         JackPortIsOutput, 0);
        in_port_l_ = jack_port_register(client, "in_L", JACK_DEFAULT_AUDIO_TYPE,
                                        JackPortIsInput, 0);
        in_port_r_ = jack_port_register(client, "in_R", JACK_DEFAULT_AUDIO_TYPE,
                                        JackPortIsInput, 0);
        midi_in_port_ =
            jack_port_register(client, "midi_in", JACK_DEFAULT_MIDI_TYPE, JackPortIsInput, 0);

        jack_set_process_callback(client, &AudioEngine::jack_process_cb, this);
        jack_set_xrun_callback(client, &AudioEngine::jack_xrun_cb, this);
        jack_set_sample_rate_callback(client, &AudioEngine::jack_sample_rate_cb, this);
        jack_set_buffer_size_callback(client, &AudioEngine::jack_buffer_size_cb, this);

        jack_set_port_registration_callback(client, &AudioEngine::jack_port_registration_cb,
                                            this);
        jack_on_shutdown(client, &AudioEngine::jack_shutdown_cb, this);

        if (out_port_l_ != nullptr && out_port_r_ != nullptr && jack_activate(client) == 0) {
            const std::string version = jack_get_version_string();
            backend_name_ = version.find("PipeWire") != std::string::npos
                                ? "PipeWire (JACK API)"
                                : "JACK " + version;
            // Plain jackd honours jack_set_buffer_size(); under PipeWire the per-client
            // PIPEWIRE_LATENCY request (set before opening) is used instead, because
            // jack_set_buffer_size() would force the quantum of the whole system graph.
            if (backend_config_.requested_buffer_size != 0U &&
                version.find("PipeWire") == std::string::npos &&
                jack_get_buffer_size(client) != backend_config_.requested_buffer_size) {
                (void)jack_set_buffer_size(client, backend_config_.requested_buffer_size);
            }
            apply_connections();
            telemetry_.jack_connected.store(true, std::memory_order_release);
            telemetry_.backend_running.store(true, std::memory_order_release);
            return true;
        }

        jack_client_close(client);
        jack_client_ = nullptr;
        out_port_l_ = nullptr;
        out_port_r_ = nullptr;
        in_port_l_ = nullptr;
        in_port_r_ = nullptr;
        midi_in_port_ = nullptr;
    }

    if (!allow_fallback) {
        graveyard_.stop_maintenance_thread();
        backend_name_ = "Not running";
        return false;
    }
    backend_name_ = "Simulated clock (no JACK / PipeWire server)";

    constexpr std::uint32_t kFallbackSr = 48000;
    constexpr std::uint32_t kFallbackFrames = 512;
    telemetry_.sample_rate.store(kFallbackSr, std::memory_order_release);
    telemetry_.buffer_size.store(kFallbackFrames, std::memory_order_release);
    telemetry_.jack_connected.store(false, std::memory_order_release);
    telemetry_.backend_running.store(true, std::memory_order_release);
    transport_.set_sample_rate(static_cast<double>(kFallbackSr));
    graph_.prepare(static_cast<double>(kFallbackSr), kFallbackFrames);

    fallback_running_.store(true, std::memory_order_release);
    fallback_thread_ = std::thread([this]() {
        std::array<float, kFallbackFrames> out_l{};
        std::array<float, kFallbackFrames> out_r{};
        while (fallback_running_.load(std::memory_order_acquire)) {
            const auto t0 = std::chrono::steady_clock::now();
            process_block(out_l.data(), out_r.data(), kFallbackFrames);
            const auto elapsed = std::chrono::steady_clock::now() - t0;
            const double budget_us =
                (static_cast<double>(kFallbackFrames) / static_cast<double>(kFallbackSr)) * 1e6;
            const auto used_us = static_cast<double>(
                std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
            telemetry_.cpu_load_percent.store(
                static_cast<float>(std::clamp((used_us / budget_us) * 100.0, 0.0, 100.0)),
                std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
    return true;
}

void AudioEngine::stop() noexcept {
    fallback_running_.store(false, std::memory_order_release);
    if (fallback_thread_.joinable()) {
        fallback_thread_.join();
    }

    if (jack_client_ != nullptr) {
        auto* client = static_cast<jack_client_t*>(jack_client_);
        jack_deactivate(client);
        jack_client_close(client);
        jack_client_ = nullptr;
        out_port_l_ = nullptr;
        out_port_r_ = nullptr;
        in_port_l_ = nullptr;
        in_port_r_ = nullptr;
        midi_in_port_ = nullptr;
    }

    telemetry_.jack_connected.store(false, std::memory_order_release);
    telemetry_.backend_running.store(false, std::memory_order_release);
    graveyard_.stop_maintenance_thread();
}

int AudioEngine::jack_process_cb(std::uint32_t nframes, void* arg) noexcept {
    auto* self = static_cast<AudioEngine*>(arg);
    if (self == nullptr || self->out_port_l_ == nullptr || self->out_port_r_ == nullptr) {
        return 0;
    }
    auto* port_l = static_cast<jack_port_t*>(self->out_port_l_);
    auto* port_r = static_cast<jack_port_t*>(self->out_port_r_);
    auto* client = static_cast<jack_client_t*>(self->jack_client_);
    auto* out_l = static_cast<float*>(jack_port_get_buffer(port_l, nframes));
    auto* out_r = static_cast<float*>(jack_port_get_buffer(port_r, nframes));
    const float* in_l =
        (self->in_port_l_ != nullptr)
            ? static_cast<const float*>(
                  jack_port_get_buffer(static_cast<jack_port_t*>(self->in_port_l_), nframes))
            : nullptr;
    const float* in_r =
        (self->in_port_r_ != nullptr)
            ? static_cast<const float*>(
                  jack_port_get_buffer(static_cast<jack_port_t*>(self->in_port_r_), nframes))
            : nullptr;
    self->process_jack_midi_rt(nframes);
    self->process_block(out_l, out_r, nframes, in_l, in_r);
    self->telemetry_.cpu_load_percent.store(jack_cpu_load(client), std::memory_order_relaxed);
    return 0;
}

void AudioEngine::set_backend_config(BackendConfig config) {
    backend_config_ = std::move(config);
}

void AudioEngine::apply_pipewire_requests() const {
    // Remember the user's own environment so that "server default" restores it.
    static const std::string original_latency = [] {
        const char* v = std::getenv("PIPEWIRE_LATENCY");
        return v != nullptr ? std::string(v) : std::string{};
    }();
    static const std::string original_rate = [] {
        const char* v = std::getenv("PIPEWIRE_RATE");
        return v != nullptr ? std::string(v) : std::string{};
    }();
    const std::uint32_t rate =
        backend_config_.requested_sample_rate != 0U ? backend_config_.requested_sample_rate : 48000U;
    if (backend_config_.requested_buffer_size != 0U) {
        const std::string v = std::to_string(backend_config_.requested_buffer_size) + "/" +
                              std::to_string(rate);
        (void)setenv("PIPEWIRE_LATENCY", v.c_str(), 1);
    } else if (!original_latency.empty()) {
        (void)setenv("PIPEWIRE_LATENCY", original_latency.c_str(), 1);
    } else {
        (void)unsetenv("PIPEWIRE_LATENCY");
    }
    if (backend_config_.requested_sample_rate != 0U) {
        const std::string v = "1/" + std::to_string(backend_config_.requested_sample_rate);
        (void)setenv("PIPEWIRE_RATE", v.c_str(), 1);
    } else if (!original_rate.empty()) {
        (void)setenv("PIPEWIRE_RATE", original_rate.c_str(), 1);
    } else {
        (void)unsetenv("PIPEWIRE_RATE");
    }
}

std::vector<AudioEngine::PortInfo> AudioEngine::list_ports(PortKind kind) const {
    std::vector<PortInfo> out;
    auto* client = static_cast<jack_client_t*>(jack_client_);
    if (client == nullptr) {
        return out;
    }
    const char* type =
        kind == PortKind::MidiSource ? JACK_DEFAULT_MIDI_TYPE : JACK_DEFAULT_AUDIO_TYPE;
    // Playback ports are inputs of the device; capture / MIDI sources are outputs.
    const unsigned long flags = kind == PortKind::AudioPlayback ? JackPortIsInput : JackPortIsOutput;
    const char** names = jack_get_ports(client, nullptr, type, flags);
    if (names == nullptr) {
        return out;
    }
    const std::string self_prefix = std::string(jack_get_client_name(client)) + ":";
    std::vector<const jack_port_t*> own_ports;
    if (kind == PortKind::AudioPlayback) {
        own_ports = {static_cast<const jack_port_t*>(out_port_l_),
                     static_cast<const jack_port_t*>(out_port_r_)};
    } else if (kind == PortKind::AudioCapture) {
        own_ports = {static_cast<const jack_port_t*>(in_port_l_),
                     static_cast<const jack_port_t*>(in_port_r_)};
    } else {
        own_ports = {static_cast<const jack_port_t*>(midi_in_port_)};
    }
    for (std::size_t i = 0; names[i] != nullptr; ++i) {
        const std::string name = names[i];
        if (name.starts_with(self_prefix)) {
            continue;
        }
        PortInfo info;
        info.name = name;
        if (jack_port_t* port = jack_port_by_name(client, names[i]); port != nullptr) {
            info.physical = (jack_port_flags(port) & JackPortIsPhysical) != 0;
            std::array<char, 320> a1{};
            std::array<char, 320> a2{};
            std::array<char*, 2> aliases{a1.data(), a2.data()};
            if (jack_port_get_aliases(port, aliases.data()) > 0) {
                info.alias = a1.data();
            }
            for (const jack_port_t* own : own_ports) {
                if (own != nullptr && jack_port_connected_to(own, names[i]) != 0) {
                    info.connected = true;
                }
            }
        }
        out.push_back(std::move(info));
    }
    jack_free(static_cast<void*>(names));
    return out;
}

void AudioEngine::apply_connections(bool audio, bool midi) {
    auto* client = static_cast<jack_client_t*>(jack_client_);
    if (client == nullptr) {
        return;
    }
    const auto physical = [client](const char* type, unsigned long flags) {
        std::vector<std::string> v;
        if (const char** p = jack_get_ports(client, nullptr, type, flags | JackPortIsPhysical);
            p != nullptr) {
            for (std::size_t i = 0; p[i] != nullptr; ++i) {
                v.emplace_back(p[i]);
            }
            jack_free(static_cast<void*>(p));
        }
        return v;
    };
    const auto pick_pair = [](const std::vector<std::string>& wanted,
                              const std::vector<std::string>& fallback) {
        std::vector<std::string> v = wanted.empty() ? fallback : wanted;
        if (v.size() > 2U) {
            v.resize(2);
        }
        if (v.size() == 1U) {
            v.push_back(v[0]); // mono device: feed both channels
        }
        return v;
    };

    // Master out → playback
    if (audio && out_port_l_ != nullptr && out_port_r_ != nullptr) {
        auto* pl = static_cast<jack_port_t*>(out_port_l_);
        auto* pr = static_cast<jack_port_t*>(out_port_r_);
        (void)jack_port_disconnect(client, pl);
        (void)jack_port_disconnect(client, pr);
        const auto dst = pick_pair(backend_config_.output_ports,
                                   physical(JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput));
        if (dst.size() == 2U) {
            (void)jack_connect(client, jack_port_name(pl), dst[0].c_str());
            (void)jack_connect(client, jack_port_name(pr), dst[1].c_str());
        }
    }

    // Capture → in L/R
    if (audio && in_port_l_ != nullptr && in_port_r_ != nullptr) {
        auto* il = static_cast<jack_port_t*>(in_port_l_);
        auto* ir = static_cast<jack_port_t*>(in_port_r_);
        (void)jack_port_disconnect(client, il);
        (void)jack_port_disconnect(client, ir);
        if (backend_config_.auto_connect_inputs || !backend_config_.input_ports.empty()) {
            const auto src = pick_pair(backend_config_.input_ports,
                                       physical(JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput));
            if (src.size() == 2U) {
                (void)jack_connect(client, src[0].c_str(), jack_port_name(il));
                (void)jack_connect(client, src[1].c_str(), jack_port_name(ir));
            }
        }
    }

    // MIDI sources → midi_in
    if (midi && midi_in_port_ != nullptr) {
        auto* mp = static_cast<jack_port_t*>(midi_in_port_);
        (void)jack_port_disconnect(client, mp);
        const std::vector<std::string> sources =
            backend_config_.midi_connect_all
                ? physical(JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput)
                : backend_config_.midi_inputs;
        for (const std::string& src : sources) {
            (void)jack_connect(client, src.c_str(), jack_port_name(mp));
        }
    }
}

void AudioEngine::jack_shutdown_cb(void* arg) noexcept {
    if (auto* self = static_cast<AudioEngine*>(arg); self != nullptr) {
        self->telemetry_.jack_connected.store(false, std::memory_order_release);
        self->telemetry_.backend_running.store(false, std::memory_order_release);
        self->server_lost_.store(true, std::memory_order_release);
    }
}

void AudioEngine::jack_port_registration_cb(std::uint32_t /*port_id*/, int /*registered*/,
                                            void* arg) noexcept {
    if (auto* self = static_cast<AudioEngine*>(arg); self != nullptr) {
        self->ports_changed_.store(true, std::memory_order_release);
    }
}

int AudioEngine::jack_xrun_cb(void* arg) noexcept {
    auto* self = static_cast<AudioEngine*>(arg);
    if (self != nullptr) {
        self->telemetry_.xrun_count.fetch_add(1, std::memory_order_relaxed);
    }
    return 0;
}

int AudioEngine::jack_sample_rate_cb(std::uint32_t nframes, void* arg) noexcept {
    auto* self = static_cast<AudioEngine*>(arg);
    if (self != nullptr && nframes > 0) {
        self->telemetry_.sample_rate.store(nframes, std::memory_order_release);
        self->transport_.set_sample_rate(static_cast<double>(nframes));
    }
    return 0;
}

int AudioEngine::jack_buffer_size_cb(std::uint32_t nframes, void* arg) noexcept {
    auto* self = static_cast<AudioEngine*>(arg);
    if (self != nullptr && nframes > 0) {
        self->telemetry_.buffer_size.store(nframes, std::memory_order_release);
    }
    return 0;
}

void AudioEngine::process_jack_midi_rt(std::uint32_t nframes) noexcept {
    if (midi_in_port_ == nullptr) {
        return;
    }
    auto* port_midi = static_cast<jack_port_t*>(midi_in_port_);
    void* port_buf = jack_port_get_buffer(port_midi, nframes);
    if (port_buf == nullptr) {
        return;
    }
    const std::uint32_t target_track = active_midi_track_id_.load(std::memory_order_relaxed);
    const jack_nframes_t event_count = jack_midi_get_event_count(port_buf);
    for (jack_nframes_t i = 0; i < event_count; ++i) {
        jack_midi_event_t ev{};
        if (jack_midi_event_get(&ev, port_buf, i) != 0 || ev.size < 1 || ev.buffer == nullptr) {
            continue;
        }
        const std::uint8_t status = ev.buffer[0] & 0xF0U;
        const std::uint8_t ch = ev.buffer[0] & 0x0FU;
        if (status == 0x90U && ev.size >= 3) {
            const std::uint8_t key = ev.buffer[1] & 0x7FU;
            const std::uint8_t vel = ev.buffer[2] & 0x7FU;
            if (vel > 0) {
                graph_.apply_command_rt(EngineCommand::make_note_on(
                    target_track, key, static_cast<float>(vel) / 127.0F, ch));
            } else {
                graph_.apply_command_rt(EngineCommand::make_note_off(target_track, key, ch));
            }
        } else if (status == 0x80U && ev.size >= 3) {
            const std::uint8_t key = ev.buffer[1] & 0x7FU;
            graph_.apply_command_rt(EngineCommand::make_note_off(target_track, key, ch));
        } else if (status == 0xB0U && ev.size >= 3) {
            const std::uint8_t cc = ev.buffer[1] & 0x7FU;
            if (cc == 120U || cc == 123U) {
                graph_.apply_command_rt(EngineCommand::make_all_notes_off(target_track));
            }
        }
    }
}

void AudioEngine::drain_commands_rt() noexcept {
    EngineCommand cmd;
    while (command_queue_.try_pop(cmd)) {
        switch (cmd.type) {
        case EngineCommandType::Play:
            transport_.set_playing(cmd.u8_a != 0);
            break;
        case EngineCommandType::Stop:
            transport_.stop_and_rewind();
            break;
        case EngineCommandType::SetRecording:
            transport_.set_recording(cmd.u8_a != 0);
            if (cmd.u8_a != 0) {
                transport_.set_playing(true);
            }
            break;
        case EngineCommandType::SetBpm:
            transport_.set_bpm(static_cast<double>(cmd.float_a));
            break;
        case EngineCommandType::SeekSamples:
            transport_.set_sample_position(cmd.u64_a);
            break;
        case EngineCommandType::SetLoop:
            transport_.set_loop(cmd.u8_a != 0, static_cast<double>(cmd.float_a),
                                static_cast<double>(cmd.float_b));
            break;
        case EngineCommandType::SetMetronome:
            transport_.set_metronome_enabled(cmd.u8_a != 0);
            break;
        default:
            graph_.apply_command_rt(cmd);
            break;
        }
    }
}

void AudioEngine::mix_metronome_rt(float* out_l, float* out_r, std::uint32_t nframes) noexcept {
    if (out_l == nullptr || out_r == nullptr || nframes == 0) {
        return;
    }
    if (!transport_.is_playing() || !transport_.metronome_enabled()) {
        metro_env_ = 0.0F;
        last_metro_beat_ = -1;
        return;
    }

    const double sr = transport_.sample_rate();
    const double bpm = transport_.bpm();
    if (sr <= 1000.0 || bpm <= 0.0) {
        return;
    }

    const auto sr_f = static_cast<float>(sr);
    const float decay = std::exp(-1.0F / (0.016F * sr_f));
    const int beats_per_bar = std::max(1, static_cast<int>(transport_.time_sig_numerator()));
    const std::uint64_t s0 = transport_.sample_position();
    const bool loop_en = transport_.loop_enabled();
    const std::uint64_t loop_start = transport_.beats_to_samples(transport_.loop_start_beats());
    const std::uint64_t loop_end = transport_.beats_to_samples(transport_.loop_end_beats());

    for (std::uint32_t i = 0; i < nframes; ++i) {
        std::uint64_t s = s0 + i;
        if (loop_en && loop_end > loop_start && s >= loop_end) {
            s = loop_start + ((s - loop_start) % (loop_end - loop_start));
        }

        const double beat = (static_cast<double>(s) / sr) * (bpm / 60.0);
        const auto whole_beat = static_cast<std::int64_t>(std::floor(beat));
        const double frac = beat - std::floor(beat);

        if (whole_beat != last_metro_beat_ && frac < 0.15) {
            last_metro_beat_ = whole_beat;
            const bool is_downbeat = (whole_beat % beats_per_bar) == 0;
            metro_freq_ = is_downbeat ? 1320.0F : 880.0F;
            metro_env_ = is_downbeat ? 1.0F : 0.70F;
            metro_phase_ = 0.0F;
        }

        if (metro_env_ > 1e-4F) {
            const float click =
                std::sin(metro_phase_ * 2.0F * std::numbers::pi_v<float>) * metro_env_ * 0.24F;
            out_l[i] += click;
            out_r[i] += click;
            metro_phase_ += metro_freq_ / sr_f;
            if (metro_phase_ >= 1.0F) {
                metro_phase_ -= 1.0F;
            }
            metro_env_ *= decay;
        }
    }
}

void AudioEngine::sync_from_project(const core::ProjectModel& project) {
    transport_.set_bpm(project.transport.bpm);
    transport_.set_time_signature(project.transport.time_sig_num, project.transport.time_sig_den);
    transport_.set_loop(project.transport.loop_enabled, project.transport.loop_start_beats,
                        project.transport.loop_end_beats);
    graph_.sync_from_project(project);

    // Ensure active_midi_track_id_ points to a valid Instrument track if possible.
    const std::uint32_t cur_midi = active_midi_track_id_.load(std::memory_order_acquire);
    const ChannelStrip* cur_strip = graph_.find_strip(cur_midi);
    if (cur_strip == nullptr || cur_strip->kind() != TrackKind::Instrument) {
        for (const auto& s : graph_.strips()) {
            if (s->kind() == TrackKind::Instrument) {
                active_midi_track_id_.store(s->track_id(), std::memory_order_release);
                break;
            }
        }
    }
}

bool AudioEngine::render_offline_to_wav(const core::ProjectModel& project,
                                        const std::filesystem::path& wav_path,
                                        double duration_beats, std::uint32_t sample_rate) {
    if (sample_rate < 8000) {
        return false;
    }

    double render_beats = duration_beats;
    if (render_beats <= 0.0) {
        double max_clip_end = 4.0;
        for (const core::TrackModel& trk : project.tracks) {
            for (const core::ClipModel& clp : trk.clips) {
                max_clip_end = std::max(max_clip_end, clp.start_beat + clp.length_beats);
            }
        }
        if (project.transport.loop_enabled) {
            max_clip_end = std::max(max_clip_end, project.transport.loop_end_beats);
        }
        render_beats = max_clip_end + 2.0; // +2 beats for reverb/release tail
    }

    constexpr std::uint32_t kBlockFrames = 256;
    AudioEngine offline;
    offline.transport().set_sample_rate(static_cast<double>(sample_rate));
    offline.graph().prepare(static_cast<double>(sample_rate), kBlockFrames);
    offline.sync_from_project(project);
    // Disable looping and metronome during bounce so we render only musical content.
    offline.transport().set_loop(false, 0.0, render_beats);
    offline.transport().set_metronome_enabled(false);
    offline.transport().set_sample_position(0);
    offline.transport().set_playing(true);

    const std::uint64_t total_frames = offline.transport().beats_to_samples(render_beats);
    if (total_frames == 0 || total_frames > 48000ULL * 600ULL) {
        return false;
    }

    std::vector<float> left(static_cast<std::size_t>(total_frames), 0.0F);
    std::vector<float> right(static_cast<std::size_t>(total_frames), 0.0F);

    std::uint64_t rendered = 0;
    while (rendered < total_frames) {
        const auto chunk = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(kBlockFrames, total_frames - rendered));
        offline.process_block(left.data() + rendered, right.data() + rendered, chunk);
        rendered += chunk;
    }
    offline.graveyard().drain();

    return core::write_wav_file(wav_path, left.data(), right.data(),
                                static_cast<std::size_t>(total_frames), sample_rate);
}

void AudioEngine::start_audition(std::shared_ptr<const core::AudioClipBuffer> buffer,
                                 float gain) noexcept {
    if (buffer == nullptr || buffer->frame_count() == 0) {
        stop_audition();
        return;
    }
    auto* holder = new (std::nothrow) AuditionBufferHolder{std::move(buffer), std::clamp(gain, 0.0F, 2.0F)};
    if (holder == nullptr) {
        return;
    }
    audition_stop_requested_.store(false, std::memory_order_release);
    AuditionBufferHolder* unconsumed = pending_audition_.exchange(holder, std::memory_order_acq_rel);
    delete unconsumed;
    audition_active_.store(true, std::memory_order_release);
}

void AudioEngine::stop_audition() noexcept {
    audition_stop_requested_.store(true, std::memory_order_release);
    AuditionBufferHolder* unconsumed = pending_audition_.exchange(nullptr, std::memory_order_acq_rel);
    delete unconsumed;
    audition_active_.store(false, std::memory_order_release);
}

void AudioEngine::mix_audition_rt(float* out_l, float* out_r, std::uint32_t nframes) noexcept {
    if (AuditionBufferHolder* next = pending_audition_.exchange(nullptr, std::memory_order_acquire);
        next != nullptr) {
        if (active_audition_ != nullptr) {
            graveyard_.retire(active_audition_);
        }
        active_audition_ = next;
        audition_read_pos_ = 0.0;
        audition_active_.store(true, std::memory_order_release);
    }

    if (audition_stop_requested_.exchange(false, std::memory_order_acquire)) {
        if (active_audition_ != nullptr) {
            graveyard_.retire(active_audition_);
            active_audition_ = nullptr;
        }
        audition_read_pos_ = 0.0;
        audition_active_.store(false, std::memory_order_release);
        return;
    }

    if (active_audition_ == nullptr || active_audition_->buffer == nullptr || out_l == nullptr ||
        out_r == nullptr || nframes == 0) {
        return;
    }

    const auto& buf = *active_audition_->buffer;
    const std::size_t total = buf.frame_count();
    if (total == 0) {
        graveyard_.retire(active_audition_);
        active_audition_ = nullptr;
        audition_active_.store(false, std::memory_order_release);
        return;
    }

    const double engine_sr = std::max(8000.0, transport_.sample_rate());
    const double step = static_cast<double>(buf.sample_rate) / engine_sr;
    const float gain = active_audition_->gain;

    for (std::uint32_t i = 0; i < nframes; ++i) {
        const auto idx0 = static_cast<std::size_t>(audition_read_pos_);
        if (idx0 >= total) {
            graveyard_.retire(active_audition_);
            active_audition_ = nullptr;
            audition_read_pos_ = 0.0;
            audition_active_.store(false, std::memory_order_release);
            break;
        }
        const std::size_t idx1 = std::min(idx0 + 1, total - 1);
        const auto frac = static_cast<float>(audition_read_pos_ - std::floor(audition_read_pos_));
        const float sl = buf.samples_l[idx0] + frac * (buf.samples_l[idx1] - buf.samples_l[idx0]);
        const float sr = buf.samples_r[idx0] + frac * (buf.samples_r[idx1] - buf.samples_r[idx0]);
        out_l[i] += sl * gain;
        out_r[i] += sr * gain;
        audition_read_pos_ += step;
    }
}

bool AudioEngine::begin_recording_capture(std::uint32_t target_track_id, double start_beat) {
    if (capture_queue_ == nullptr || capture_active_.load(std::memory_order_acquire)) {
        return false;
    }
    // Drain any stale frames before starting a fresh take
    StereoFrame stale{};
    while (capture_queue_->try_pop(stale)) {
    }

    auto buf = std::make_shared<core::AudioClipBuffer>();
    buf->sample_rate = static_cast<std::uint32_t>(std::max(8000.0, transport_.sample_rate()));
    buf->samples_l.reserve(static_cast<std::size_t>(buf->sample_rate) * 10U);
    buf->samples_r.reserve(static_cast<std::size_t>(buf->sample_rate) * 10U);

    capture_target_track_id_ = target_track_id;
    capture_start_beat_ = std::max(0.0, start_beat);
    capture_buffer_ = std::move(buf);
    capture_live_peak_.store(0.0F, std::memory_order_relaxed);
    capture_active_.store(true, std::memory_order_release);

    capture_thread_ = std::thread([this]() {
        StereoFrame f{};
        while (capture_active_.load(std::memory_order_acquire)) {
            bool got_any = false;
            while (capture_queue_->try_pop(f)) {
                capture_buffer_->samples_l.push_back(f.left);
                capture_buffer_->samples_r.push_back(f.right);
                got_any = true;
            }
            if (!got_any) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        // Final drain after capture_active_ flips to false
        while (capture_queue_->try_pop(f)) {
            capture_buffer_->samples_l.push_back(f.left);
            capture_buffer_->samples_r.push_back(f.right);
        }
    });
    return true;
}

std::optional<AudioEngine::RecordedTake> AudioEngine::stop_recording_capture() {
    if (!capture_active_.exchange(false, std::memory_order_acq_rel)) {
        if (capture_thread_.joinable()) {
            capture_thread_.join();
        }
        return std::nullopt;
    }
    if (capture_thread_.joinable()) {
        capture_thread_.join();
    }
    capture_live_peak_.store(0.0F, std::memory_order_relaxed);
    if (capture_buffer_ == nullptr || capture_buffer_->frame_count() == 0) {
        capture_buffer_.reset();
        return std::nullopt;
    }
    RecordedTake take{capture_target_track_id_, capture_start_beat_, std::move(capture_buffer_)};
    capture_buffer_.reset();
    return take;
}

void AudioEngine::capture_input_rt(const float* in_l, const float* in_r,
                                   std::uint32_t nframes) noexcept {
    if (!capture_active_.load(std::memory_order_acquire) || capture_queue_ == nullptr ||
        nframes == 0) {
        return;
    }
    float block_peak = 0.0F;
    for (std::uint32_t i = 0; i < nframes; ++i) {
        const float sl = (in_l != nullptr) ? in_l[i] : 0.0F;
        const float sr = (in_r != nullptr) ? in_r[i] : sl;
        block_peak = std::max(block_peak, std::max(std::fabs(sl), std::fabs(sr)));
        (void)capture_queue_->try_push(StereoFrame{sl, sr});
    }
    capture_live_peak_.store(block_peak, std::memory_order_relaxed);
}

void AudioEngine::process_block(float* out_l, float* out_r, std::uint32_t nframes,
                                const float* in_l, const float* in_r) noexcept {
    const ScopedRtAudioGuard rt_guard;

    graph_.swap_pending_plan_rt(graveyard_);
    drain_commands_rt();
    capture_input_rt(in_l, in_r, nframes);
    graph_.schedule_timeline_rt(transport_, nframes);

    graph_.process_rt(out_l, out_r, nframes, transport_.sample_rate(), transport_.bpm(),
                      graveyard_);
    mix_metronome_rt(out_l, out_r, nframes);
    mix_audition_rt(out_l, out_r, nframes);
    transport_.advance(nframes);

    if (out_l != nullptr && out_r != nullptr && nframes > 0) {
        telemetry_.scope_queue.try_push(StereoFrame{out_l[0], out_r[0]});
    }
    telemetry_.callbacks_processed.fetch_add(1, std::memory_order_relaxed);
}

} // namespace baccan::audio

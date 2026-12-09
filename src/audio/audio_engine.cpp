#include "audio/audio_engine.hpp"

#include "audio/alsa_backend.hpp"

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
    : capture_queue_(new (std::nothrow) core::SpscQueue<InputFrame, kCaptureQueueCapacity>()) {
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
    jack_client_t* client = backend_config_.backend == Backend::Alsa
                                ? nullptr
                                : jack_client_open("Baccan Studio", JackNoStartServer, &status);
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
        for (std::size_t i = 0; i < kMaxInputs; ++i) { // M17: in_1..in_8 (mono)
            const std::string name = "in_" + std::to_string(i + 1);
            in_ports_[i] = jack_port_register(client, name.c_str(), JACK_DEFAULT_AUDIO_TYPE,
                                              JackPortIsInput, 0);
        }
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
        in_ports_.fill(nullptr);
        midi_in_port_ = nullptr;
    }

    // M18: direct ALSA when JACK / PipeWire is not available (or explicitly selected).
    if (backend_config_.backend != Backend::Jack && start_alsa()) {
        return true;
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
    if (alsa_ != nullptr) {
        alsa_->stop();
        alsa_.reset();
    }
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
        in_ports_.fill(nullptr);
        midi_in_port_ = nullptr;
    }

    telemetry_.jack_connected.store(false, std::memory_order_release);
    telemetry_.backend_running.store(false, std::memory_order_release);
    graveyard_.stop_maintenance_thread();
}

int AudioEngine::jack_process_cb(std::uint32_t nframes, void* arg) noexcept BACCAN_NONBLOCKING {
    auto* self = static_cast<AudioEngine*>(arg);
    if (self == nullptr || self->out_port_l_ == nullptr || self->out_port_r_ == nullptr) {
        return 0;
    }
    auto* port_l = static_cast<jack_port_t*>(self->out_port_l_);
    auto* port_r = static_cast<jack_port_t*>(self->out_port_r_);
    auto* client = static_cast<jack_client_t*>(self->jack_client_);
    auto* out_l = static_cast<float*>(jack_port_get_buffer(port_l, nframes));
    auto* out_r = static_cast<float*>(jack_port_get_buffer(port_r, nframes));
    std::array<const float*, kMaxInputs> inputs{};
    for (std::size_t i = 0; i < kMaxInputs; ++i) {
        if (self->in_ports_[i] != nullptr) {
            inputs[i] = static_cast<const float*>(
                jack_port_get_buffer(static_cast<jack_port_t*>(self->in_ports_[i]), nframes));
        }
    }
    self->process_jack_midi_rt(nframes);
    self->process_block_inputs(out_l, out_r, nframes, inputs.data(),
                               static_cast<std::uint32_t>(kMaxInputs));
    self->telemetry_.cpu_load_percent.store(jack_cpu_load(client), std::memory_order_relaxed);
    return 0;
}

bool AudioEngine::start_alsa() {
    auto alsa = std::make_unique<AlsaBackend>();
    AlsaConfig cfg;
    cfg.playback_device = backend_config_.alsa_playback.empty() ? "default"
                                                                : backend_config_.alsa_playback;
    cfg.capture_device = backend_config_.alsa_capture;
    cfg.sample_rate = backend_config_.requested_sample_rate != 0U
                          ? backend_config_.requested_sample_rate
                          : 48000U;
    cfg.period_frames = backend_config_.requested_buffer_size != 0U
                            ? backend_config_.requested_buffer_size
                            : 256U;
    cfg.periods = std::max<std::uint32_t>(2U, backend_config_.alsa_periods);
    cfg.midi_connect_all = backend_config_.midi_connect_all;
    cfg.midi_inputs = backend_config_.midi_inputs;
    std::string err;
    if (!alsa->open(cfg, &err)) {
        backend_name_ = "ALSA unavailable: " + err;
        return false;
    }
    const std::uint32_t sr = alsa->sample_rate();
    const std::uint32_t period = std::min<std::uint32_t>(alsa->period_frames(), 4096U);
    telemetry_.sample_rate.store(sr, std::memory_order_release);
    telemetry_.buffer_size.store(period, std::memory_order_release);
    transport_.set_sample_rate(static_cast<double>(sr));
    graph_.prepare(static_cast<double>(sr), period);
    backend_name_ = alsa->description();
    AlsaBackend* raw = alsa.get();
    alsa->run(
        [this, raw, sr](float* out_l, float* out_r, std::uint32_t n, const float* const* in,
                        std::uint32_t num_in) {
            const auto t0 = std::chrono::steady_clock::now();
            process_block_inputs(out_l, out_r, n, in, num_in);
            const double used = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const double budget = static_cast<double>(n) / static_cast<double>(sr);
            telemetry_.cpu_load_percent.store(
                static_cast<float>(std::clamp(used / budget * 100.0, 0.0, 100.0)),
                std::memory_order_relaxed);
            telemetry_.xrun_count.store(static_cast<std::uint32_t>(raw->xruns()),
                                        std::memory_order_relaxed);
        },
        [this](const std::uint8_t* data, std::size_t size) { handle_midi_message_rt(data, size); });
    alsa_ = std::move(alsa);
    telemetry_.backend_running.store(true, std::memory_order_release);
    telemetry_.jack_connected.store(false, std::memory_order_release);
    return true;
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
        for (void* p : in_ports_) {
            own_ports.push_back(static_cast<const jack_port_t*>(p));
        }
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

    // Capture → in_1..in_8 (M17): explicit list from Settings, else physical ports in order.
    if (audio) {
        std::vector<std::string> sources = backend_config_.input_ports;
        if (sources.empty() && backend_config_.auto_connect_inputs) {
            sources = physical(JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput);
        }
        for (std::size_t i = 0; i < kMaxInputs; ++i) {
            auto* port = static_cast<jack_port_t*>(in_ports_[i]);
            if (port == nullptr) {
                continue;
            }
            (void)jack_port_disconnect(client, port);
            if (i < sources.size() && !sources[i].empty() &&
                (backend_config_.auto_connect_inputs || !backend_config_.input_ports.empty())) {
                (void)jack_connect(client, sources[i].c_str(), jack_port_name(port));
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
    const jack_nframes_t event_count = jack_midi_get_event_count(port_buf);
    for (jack_nframes_t i = 0; i < event_count; ++i) {
        jack_midi_event_t ev{};
        if (jack_midi_event_get(&ev, port_buf, i) != 0 || ev.size < 1 || ev.buffer == nullptr) {
            continue;
        }
        handle_midi_message_rt(ev.buffer, ev.size);
    }
}

bool AudioEngine::midi_message_to_command(const std::uint8_t* data, std::size_t size,
                                          std::uint32_t target_track, EngineCommand& out) noexcept {
    if (data == nullptr || size < 1) {
        return false;
    }
    const std::uint8_t status = data[0] & 0xF0U;
    const std::uint8_t ch = data[0] & 0x0FU;
    if (status == 0x90U && size >= 3) {
        const std::uint8_t key = data[1] & 0x7FU;
        const std::uint8_t vel = data[2] & 0x7FU;
        out = vel > 0 ? EngineCommand::make_note_on(target_track, key, static_cast<float>(vel) / 127.0F, ch)
                      : EngineCommand::make_note_off(target_track, key, ch);
        return true;
    }
    if (status == 0x80U && size >= 3) {
        out = EngineCommand::make_note_off(target_track, data[1] & 0x7FU, ch);
        return true;
    }
    if (status == 0xB0U && size >= 3) {
        const std::uint8_t cc = data[1] & 0x7FU;
        if (cc == 120U || cc == 123U) {
            out = EngineCommand::make_all_notes_off(target_track);
        } else {
            // Mod wheel, sustain pedal, expression, ... go to the instrument as controller events.
            out = EngineCommand::make_control_change(target_track, cc,
                                                     static_cast<float>(data[2] & 0x7FU) / 127.0F, ch);
        }
        return true;
    }
    if (status == 0xD0U && size >= 2) {
        out = EngineCommand::make_channel_pressure(target_track, static_cast<float>(data[1] & 0x7FU) / 127.0F, ch);
        return true;
    }
    if (status == 0xE0U && size >= 3) {
        // 14-bit pitch bend, centre 8192 -> [-1, 1].
        const int raw = (data[1] & 0x7F) | ((data[2] & 0x7F) << 7);
        out = EngineCommand::make_pitch_bend(
            target_track, std::clamp(static_cast<float>(raw - 8192) / 8192.0F, -1.0F, 1.0F), ch);
        return true;
    }
    return false;
}

void AudioEngine::handle_midi_message_rt(const std::uint8_t* data, std::size_t size) noexcept {
    // M25 MIDI learn: bound (or being learned) control changes go to the main thread, not the synth
    if (data != nullptr && size >= 3 && (data[0] & 0xF0U) == 0xB0U && (data[1] & 0x7FU) < 120U) {
        const std::uint8_t ch = data[0] & 0x0FU;
        const std::uint8_t cc = data[1] & 0x7FU;
        const std::uint32_t bits = midi_cc_map_[cc].load(std::memory_order_relaxed);
        if (midi_learning_.load(std::memory_order_acquire) || (bits & ((1U << ch) | (1U << 16U))) != 0U) {
            (void)midi_cc_queue_.try_push(MidiCcEvent{ch, cc, static_cast<std::uint8_t>(data[2] & 0x7FU)});
            return;
        }
    }
    EngineCommand cmd;
    if (midi_message_to_command(data, size, active_midi_track_id_.load(std::memory_order_relaxed), cmd)) {
        if (cmd.type == EngineCommandType::NoteOn || cmd.type == EngineCommandType::NoteOff ||
            cmd.type == EngineCommandType::PitchBend || cmd.type == EngineCommandType::ControlChange ||
            cmd.type == EngineCommandType::ChannelPressure) {
            midi_capture_rt(cmd);
        }
        graph_.apply_command_rt(cmd);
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
            if (transport_.solo_track_rt() != 0U) { // a clip playing alone: back to its start
                transport_.set_sample_position(transport_.playing_loop_rt(graph_.rt_tempo_map()).start);
            }
            break;
        case EngineCommandType::StartCountIn: {
            const core::TempoMap& map = graph_.rt_tempo_map();
            const double spb = 60.0 / std::max(1.0, map.bpm_at(transport_.beat_position(map))) *
                               transport_.sample_rate();
            count_in_remaining_ =
                static_cast<std::uint64_t>(std::max(0.0, static_cast<double>(cmd.float_a)) * spb);
            count_in_elapsed_ = 0;
            count_in_last_beat_ = -1;
            count_in_record_ = cmd.u8_a != 0;
            transport_.set_playing(false);
            count_in_active_.store(count_in_remaining_ > 0, std::memory_order_release);
            if (count_in_remaining_ == 0) {
                transport_.set_recording(count_in_record_);
                transport_.set_playing(true);
            }
            break;
        }
        case EngineCommandType::SetRecording:
            transport_.set_recording(cmd.u8_a != 0);
            if (cmd.u8_a != 0) {
                transport_.set_playing(true);
            }
            break;
        case EngineCommandType::AutomationOverride:
            graph_.set_lane_override_rt(cmd.param_id, cmd.u8_a != 0);
            break;
        case EngineCommandType::SetBpm:
            // Tempo travels in the plan's TempoMap (D-017); the command is kept for compatibility.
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
            if (cmd.type == EngineCommandType::NoteOn || cmd.type == EngineCommandType::NoteOff ||
                cmd.type == EngineCommandType::PitchBend || cmd.type == EngineCommandType::ControlChange ||
                cmd.type == EngineCommandType::ChannelPressure) {
                midi_capture_rt(cmd);
            }
            graph_.apply_command_rt(cmd);
            break;
        }
    }
}

void AudioEngine::keep_inside_clip_rt() noexcept {
    if (transport_.solo_track_rt() == 0U || !transport_.is_playing()) {
        return;
    }
    const Transport::LoopSamples loop = transport_.playing_loop_rt(graph_.rt_tempo_map());
    const std::uint64_t pos = transport_.sample_position();
    if (loop.enabled && (pos < loop.start || pos >= loop.end)) {
        transport_.set_sample_position(loop.start);
    }
}

void AudioEngine::midi_capture_rt(const EngineCommand& cmd) noexcept {
    if (!midi_capture_active_.load(std::memory_order_acquire) || midi_capture_queue_ == nullptr ||
        cmd.track_id != midi_capture_track_.load(std::memory_order_relaxed) ||
        count_in_active_.load(std::memory_order_acquire) || !transport_.is_playing()) {
        return;
    }
    MidiCaptureEvent ev;
    ev.beat = midi_capture_elapsed_.load(std::memory_order_relaxed); // relative; made absolute at stop
    switch (cmd.type) {
    case EngineCommandType::NoteOn:
    case EngineCommandType::NoteOff:
        ev.key = cmd.u8_a;
        ev.on = cmd.type == EngineCommandType::NoteOn;
        ev.velocity = ev.on ? cmd.float_a : 0.0F;
        break;
    case EngineCommandType::ControlChange:
    case EngineCommandType::PitchBend:
    case EngineCommandType::ChannelPressure: {
        // M26: controller streams are recorded too, only where the value changes (7-bit CC /
        // pressure, 14-bit bend), so a knob sweep stays well within the queue.
        const bool bend = cmd.type == EngineCommandType::PitchBend;
        const bool pressure = cmd.type == EngineCommandType::ChannelPressure;
        const float value = bend ? std::clamp((cmd.float_a + 1.0F) * 0.5F, 0.0F, 1.0F)
                                 : std::clamp(cmd.float_a, 0.0F, 1.0F);
        const std::size_t slot = bend ? 129U : pressure ? 128U : std::min<std::size_t>(cmd.u8_a, 127U);
        const auto q = static_cast<std::int32_t>(std::lround(static_cast<double>(value) * (bend ? 16383.0 : 127.0)));
        if (midi_capture_last_[slot] == q) {
            return;
        }
        midi_capture_last_[slot] = q;
        ev.kind = bend ? MidiCaptureEvent::Kind::PitchBend
                  : pressure ? MidiCaptureEvent::Kind::ChannelPressure
                             : MidiCaptureEvent::Kind::CC;
        ev.key = bend || pressure ? std::uint8_t{0} : cmd.u8_a;
        ev.velocity = value;
        break;
    }
    default:
        return;
    }
    if (!midi_capture_queue_->try_push(ev)) {
        midi_capture_dropped_.fetch_add(1, std::memory_order_relaxed);
    }
}

void AudioEngine::midi_capture_advance_rt(std::uint32_t nframes, bool playing_at_block_start) noexcept {
    if (!playing_at_block_start || !midi_capture_active_.load(std::memory_order_acquire)) {
        return;
    }
    const core::TempoMap& map = graph_.rt_tempo_map();
    const std::uint64_t s0 = transport_.sample_position();
    const double sr = std::max(1.0, transport_.sample_rate());
    midi_capture_elapsed_.store(midi_capture_elapsed_.load(std::memory_order_relaxed) +
                                    map.beat_at_samples(s0 + nframes, sr) - map.beat_at_samples(s0, sr),
                                std::memory_order_relaxed);
}

bool AudioEngine::begin_midi_capture(std::uint32_t track_id) {
    if (midi_capture_queue_ == nullptr) {
        midi_capture_queue_ = std::make_unique<core::SpscQueue<MidiCaptureEvent, 4096>>();
    }
    if (midi_capture_active_.load(std::memory_order_acquire) || track_id == 0) {
        return false;
    }
    MidiCaptureEvent stale;
    while (midi_capture_queue_->try_pop(stale)) { // drop events of a previous take
    }
    midi_capture_dropped_.store(0, std::memory_order_relaxed);
    midi_capture_last_.fill(-1);
    midi_capture_elapsed_.store(0.0, std::memory_order_relaxed);
    midi_capture_start_beat_ = transport_.beat_position();
    midi_capture_track_.store(track_id, std::memory_order_relaxed);
    midi_capture_active_.store(true, std::memory_order_release);
    return true;
}

std::optional<AudioEngine::RecordedMidi> AudioEngine::stop_midi_capture() {
    if (!midi_capture_active_.exchange(false, std::memory_order_acq_rel) || midi_capture_queue_ == nullptr) {
        return std::nullopt;
    }
    RecordedMidi out;
    out.track_id = midi_capture_track_.load(std::memory_order_relaxed);
    out.start_beat = midi_capture_start_beat_;
    // Linear take: positions are the start beat plus the time played since, independent of loop
    // wraps and of the transport having been rewound by Stop before this call.
    out.end_beat = midi_capture_start_beat_ + midi_capture_elapsed_.load(std::memory_order_relaxed);
    out.dropped_events = midi_capture_dropped_.load(std::memory_order_relaxed);
    MidiCaptureEvent ev;
    while (midi_capture_queue_->try_pop(ev)) {
        ev.beat += midi_capture_start_beat_;
        out.events.push_back(ev);
    }
    return out;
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
    if (sr <= 1000.0) {
        return;
    }
    const core::TempoMap& map = graph_.rt_tempo_map();

    const auto sr_f = static_cast<float>(sr);
    const float decay = std::exp(-1.0F / (0.016F * sr_f));
    const std::uint64_t s0 = transport_.sample_position();
    const Transport::LoopSamples loop = transport_.playing_loop_rt(map);
    const bool loop_en = loop.enabled;
    const std::uint64_t loop_start = loop.start;
    const std::uint64_t loop_end = loop.end;
    std::size_t hint = 0;

    for (std::uint32_t i = 0; i < nframes; ++i) {
        std::uint64_t s = s0 + i;
        if (loop_en && loop_end > loop_start && s >= loop_end) {
            s = loop_start + ((s - loop_start) % (loop_end - loop_start));
        }

        const double beat = map.beat_at_seconds(static_cast<double>(s) / sr, hint);
        // One click per beat of the current signature (a beat is the denominator's note value)
        const auto bar = map.bar_at(beat);
        const double unit = 4.0 / static_cast<double>(std::max<std::uint8_t>(1, bar.den));
        const double in_units = beat / unit;
        const auto whole_beat = static_cast<std::int64_t>(std::floor(in_units + 1e-9));
        const double frac = in_units - std::floor(in_units + 1e-9);

        if (whole_beat != last_metro_beat_ && frac < 0.15) {
            last_metro_beat_ = whole_beat;
            const bool is_downbeat = bar.beat_in_bar < unit * 0.5;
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
    transport_.set_tempo_map(project.transport.tempo_map());
    transport_.set_time_signature(project.transport.time_sig_num, project.transport.time_sig_den);
    transport_.set_loop(project.transport.loop_enabled, project.transport.loop_start_beats,
                        project.transport.loop_end_beats);
    graph_.set_playhead_hint(transport_.is_playing()
                                 ? std::optional<double>(static_cast<double>(transport_.sample_position()) /
                                                         std::max(1.0, transport_.sample_rate()))
                                 : std::nullopt);
    graph_.sync_from_project(project);
    follow_clip_playback(project);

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

namespace {

/// The MIDI clip that can play alone, or why it cannot.
const core::ClipModel* clip_to_play(const core::ProjectModel& project, std::uint32_t track_id,
                                    std::uint32_t clip_id, std::string& why) {
    const core::TrackModel* track = project.find_track(track_id);
    if (track == nullptr) {
        why = "there is no track " + std::to_string(track_id);
        return nullptr;
    }
    const core::ClipModel* clip = project.find_clip(track_id, clip_id);
    if (clip == nullptr) {
        why = "track " + std::to_string(track_id) + " has no clip " + std::to_string(clip_id);
        return nullptr;
    }
    if (clip->kind != core::ClipKind::Midi) {
        why = "clip " + std::to_string(clip_id) + " is not a MIDI clip";
        return nullptr;
    }
    if (clip->muted) {
        why = "clip " + std::to_string(clip_id) + " is muted: unmute it to hear it";
        return nullptr;
    }
    if (!(clip->length_beats > 0.0)) {
        why = "clip " + std::to_string(clip_id) + " has no length";
        return nullptr;
    }
    return clip;
}

} // namespace

bool AudioEngine::set_clip_playback(const core::ProjectModel& project, std::uint32_t track_id,
                                    std::uint32_t clip_id, std::string* why) {
    std::string reason;
    const core::ClipModel* clip = clip_to_play(project, track_id, clip_id, reason);
    if (clip == nullptr) {
        if (why != nullptr) {
            *why = reason;
        }
        return false;
    }
    clip_playback_ = ClipPlayback{track_id, clip_id, clip->start_beat, clip->start_beat + clip->length_beats};
    transport_.set_clip_loop(track_id, clip_playback_->start_beat, clip_playback_->end_beat);
    // Stopped outside the clip: the playhead shows where Play will start. (Playing, the audio thread
    // moves it.)
    const double at = transport_.beat_position();
    if (!transport_.is_playing() && (at < clip_playback_->start_beat || at >= clip_playback_->end_beat)) {
        seek_to_beat(clip_playback_->start_beat);
    }
    return true;
}

void AudioEngine::clear_clip_playback() noexcept {
    clip_playback_.reset();
    transport_.set_clip_loop(0, 0.0, 0.0);
}

void AudioEngine::follow_clip_playback(const core::ProjectModel& project) {
    if (!clip_playback_.has_value()) {
        return;
    }
    std::string why;
    const core::ClipModel* clip = clip_to_play(project, clip_playback_->track_id, clip_playback_->clip_id, why);
    if (clip == nullptr) { // deleted, muted or gone with an undo: the whole song again
        clear_clip_playback();
        return;
    }
    clip_playback_->start_beat = clip->start_beat;
    clip_playback_->end_beat = clip->start_beat + clip->length_beats;
    transport_.set_clip_loop(clip_playback_->track_id, clip_playback_->start_beat, clip_playback_->end_beat);
}

void AudioEngine::seek_to_beat(double beat) noexcept {
    submit_command(EngineCommand::make_seek_samples(transport_.start_sample(beat)));
}

namespace {

double song_end_beats(const core::ProjectModel& project) {
    double max_clip_end = 4.0;
    for (const core::TrackModel& trk : project.tracks) {
        for (const core::ClipModel& clp : trk.clips) {
            max_clip_end = std::max(max_clip_end, clp.start_beat + clp.length_beats);
        }
    }
    if (project.transport.loop_enabled) {
        max_clip_end = std::max(max_clip_end, project.transport.loop_end_beats);
    }
    return max_clip_end;
}

/// Offline bounce of `[start_beat, end_beat)` (non-RT).
bool render_beat_range_to_wav(const core::ProjectModel& project,
                              const std::filesystem::path& wav_path, double start_beat,
                              double end_beat, std::uint32_t sample_rate,
                              core::AudioExportFormat format, int lossy_kbps) {
    if (sample_rate < 8000 || end_beat <= start_beat || start_beat < 0.0) {
        return false;
    }
    constexpr std::uint32_t kBlockFrames = 256;
    AudioEngine offline;
    offline.transport().set_sample_rate(static_cast<double>(sample_rate));
    offline.graph().prepare(static_cast<double>(sample_rate), kBlockFrames);
    offline.sync_from_project(project);
    // Disable looping and metronome during bounce so we render only musical content.
    offline.transport().set_loop(false, 0.0, end_beat);
    offline.transport().set_metronome_enabled(false);
    offline.transport().set_sample_position(offline.transport().beats_to_samples(start_beat));
    offline.transport().set_playing(true);

    const std::uint64_t start_frames = offline.transport().beats_to_samples(start_beat);
    const std::uint64_t end_frames = offline.transport().beats_to_samples(end_beat);
    if (end_frames <= start_frames) {
        return false;
    }
    const std::uint64_t total_frames = end_frames - start_frames;
    if (total_frames > static_cast<std::uint64_t>(sample_rate) * 3600ULL) {
        return false; // more than one hour: refuse (memory)
    }

    // M24 plugin delay compensation: the whole mix reaches the Master `latency` frames late. Render
    // that many extra frames first and drop them, so the file lines up with the timeline.
    (void)offline.graph().poll_latency_changes(); // plugins may report their latency only once active
    std::vector<float> left(static_cast<std::size_t>(total_frames), 0.0F);
    std::vector<float> right(static_cast<std::size_t>(total_frames), 0.0F);
    const std::uint64_t latency = offline.graph().total_latency_samples();
    std::vector<float> skip_l(kBlockFrames, 0.0F);
    std::vector<float> skip_r(kBlockFrames, 0.0F);
    for (std::uint64_t skipped = 0; skipped < latency;) {
        const auto chunk = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(kBlockFrames, latency - skipped));
        offline.process_block(skip_l.data(), skip_r.data(), chunk);
        skipped += chunk;
    }

    std::uint64_t rendered = 0;
    while (rendered < total_frames) {
        const auto chunk = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(kBlockFrames, total_frames - rendered));
        offline.process_block(left.data() + rendered, right.data() + rendered, chunk);
        rendered += chunk;
    }
    offline.graveyard().drain();

    return core::write_audio_file(wav_path, left.data(), right.data(),
                                  static_cast<std::size_t>(total_frames), sample_rate, format,
                                  lossy_kbps);
}

} // namespace

bool AudioEngine::render_offline_to_wav(const core::ProjectModel& project,
                                        const std::filesystem::path& wav_path,
                                        double duration_beats, std::uint32_t sample_rate) {
    const double render_beats =
        duration_beats > 0.0 ? duration_beats : song_end_beats(project) + 2.0;
    return render_beat_range_to_wav(project, wav_path, 0.0, render_beats, sample_rate,
                                    core::AudioExportFormat::Wav16, 0);
}

bool AudioEngine::render_to_wav(const core::ProjectModel& project,
                                const std::filesystem::path& wav_path,
                                const ExportOptions& options) {
    if (options.range == ExportOptions::Range::LoopRegion) {
        const auto& tr = project.transport;
        if (!tr.loop_enabled || tr.loop_end_beats <= tr.loop_start_beats) {
            return false;
        }
        return render_beat_range_to_wav(project, wav_path, tr.loop_start_beats, tr.loop_end_beats,
                                        options.sample_rate, options.format, options.lossy_kbps);
    }
    return render_beat_range_to_wav(project, wav_path, 0.0,
                                    song_end_beats(project) + std::max(0.0, options.tail_beats),
                                    options.sample_rate, options.format, options.lossy_kbps);
}

void AudioEngine::start_audition(std::shared_ptr<const core::AudioClipBuffer> buffer,
                                 float gain) noexcept {
    if (buffer == nullptr || buffer->frame_count() == 0) {
        stop_audition();
        return;
    }
    auto* holder = new (std::nothrow) AuditionBufferHolder{};
    if (holder == nullptr) {
        return;
    }
    holder->buffer = std::move(buffer);
    holder->gain = std::clamp(gain, 0.0F, 2.0F);
    start_audition_holder(holder);
}

void AudioEngine::start_clip_audition(std::shared_ptr<const core::AudioClipBuffer> buffer,
                                      std::shared_ptr<TuneSlot> tune, std::size_t first, std::size_t end,
                                      double speed, float gain) noexcept {
    if (buffer == nullptr || first >= std::min(end, buffer->frame_count())) {
        stop_audition();
        return;
    }
    // D-022: a clip that follows the tempo and keeps its pitch asks for its source at the tempo's
    // speed; play the same part of its stretched rendering instead, as the timeline does. While
    // there is none (a pitch edit being rendered) play the source at its own speed: an audition is
    // there to judge the pitch, which tape speed would change.
    if (const TempoStretchService* stretcher = graph_.stretch_service();
        stretcher != nullptr && std::fabs(speed - 1.0) > 1e-6) {
        if (const auto rendering = stretcher->current_rendering(buffer.get())) {
            const auto rate = static_cast<double>(buffer->sample_rate);
            const auto at = [&](std::size_t frame) {
                const double second = rendering->warp.output_at_source(static_cast<double>(frame) / rate);
                return static_cast<std::size_t>(std::llround(std::max(0.0, second) * rate));
            };
            first = at(first);
            end = at(std::min(end, buffer->frame_count()));
            buffer = rendering->buffer;
            tune.reset(); // the rendering holds the pitch edit
            speed = 1.0;
            if (first >= std::min(end, buffer->frame_count())) {
                stop_audition();
                return;
            }
        } else if (stretcher->keeps_pitch_of(buffer.get())) {
            speed = 1.0;
        }
    }
    auto* holder = new (std::nothrow) AuditionBufferHolder{};
    if (holder == nullptr) {
        return;
    }
    holder->first = first;
    holder->end = std::min(end, buffer->frame_count());
    holder->speed = std::clamp(speed, 0.05, 20.0);
    holder->fade = std::min<std::size_t>(buffer->sample_rate / 200, (holder->end - first) / 2); // 5 ms
    holder->gain = std::clamp(gain, 0.0F, 2.0F);
    if (tune != nullptr && tune->source() == buffer) {
        holder->tune = std::move(tune);
    }
    holder->buffer = std::move(buffer);
    start_audition_holder(holder);
}

std::uint32_t AudioEngine::start_range_audition(std::shared_ptr<const core::AudioClipBuffer> buffer,
                                                std::shared_ptr<TuneSlot> tune, std::size_t first,
                                                std::size_t end, double speed, float gain, bool loop) noexcept {
    if (buffer == nullptr || first >= std::min(end, buffer->frame_count())) {
        stop_audition();
        return 0;
    }
    auto* holder = new (std::nothrow) AuditionBufferHolder{};
    if (holder == nullptr) {
        return 0;
    }
    holder->first = first;
    holder->end = std::min(end, buffer->frame_count());
    holder->speed = std::clamp(speed, 0.05, 20.0);
    holder->fade = std::min<std::size_t>(buffer->sample_rate / 500, (holder->end - first) / 2); // 2 ms
    holder->gain = std::clamp(gain, 0.0F, 16.0F); // clip gain reaches +24 dB
    holder->loopable = true;
    if (tune != nullptr && tune->source() == buffer) {
        holder->tune = std::move(tune);
    }
    holder->buffer = std::move(buffer);
    set_audition_loop(loop);
    return start_audition_holder(holder);
}

std::uint32_t AudioEngine::start_audition_holder(AuditionBufferHolder* holder) noexcept {
    // 1 .. 2^24 - 1, so that a serial and a frame fit in one atomic position.
    const std::uint32_t serial = (audition_serial_.load(std::memory_order_relaxed) % 0xFFFFFEU) + 1U;
    holder->serial = serial;
    audition_serial_.store(serial, std::memory_order_release);
    audition_position_.store(0, std::memory_order_release);
    audition_stop_requested_.store(false, std::memory_order_release);
    AuditionBufferHolder* unconsumed = pending_audition_.exchange(holder, std::memory_order_acq_rel);
    delete unconsumed;
    audition_active_.store(true, std::memory_order_release);
    return serial;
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
        audition_read_pos_ = static_cast<double>(next->first);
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
    const std::size_t total = active_audition_->end > 0 ? active_audition_->end : buf.frame_count();
    TuneSlot* const tune = active_audition_->tune.get();
    if (tune != nullptr) { // (the timeline may have done it already in this block)
        tune->begin_block_rt(rt_frame_clock_, tune_fade_frames_rt(), graveyard_);
    }
    if (total == 0) {
        graveyard_.retire(active_audition_);
        active_audition_ = nullptr;
        audition_active_.store(false, std::memory_order_release);
        return;
    }

    const double engine_sr = std::max(8000.0, transport_.sample_rate());
    const double step = static_cast<double>(buf.sample_rate) * active_audition_->speed / engine_sr;
    const float gain = active_audition_->gain;
    const std::size_t fade = active_audition_->fade;
    const std::size_t first = active_audition_->first;
    std::array<std::size_t, 4> cursor{};

    const bool loop = active_audition_->loopable && audition_loop_.load(std::memory_order_relaxed);
    for (std::uint32_t i = 0; i < nframes; ++i) {
        auto idx0 = static_cast<std::size_t>(audition_read_pos_);
        if (idx0 >= total && loop && total > first) {
            // Back to the start of the range, keeping the fraction of a frame.
            audition_read_pos_ = static_cast<double>(first) +
                                 std::fmod(audition_read_pos_ - static_cast<double>(first),
                                           static_cast<double>(total - first));
            idx0 = static_cast<std::size_t>(audition_read_pos_);
            cursor = {};
        }
        if (idx0 >= total) {
            graveyard_.retire(active_audition_);
            active_audition_ = nullptr;
            audition_read_pos_ = 0.0;
            audition_active_.store(false, std::memory_order_release);
            break;
        }
        const std::size_t idx1 = std::min(idx0 + 1, total - 1);
        const auto frac = static_cast<float>(audition_read_pos_ - std::floor(audition_read_pos_));
        float l0 = 0.0F;
        float r0 = 0.0F;
        float l1 = 0.0F;
        float r1 = 0.0F;
        if (tune != nullptr) {
            tune->read_rt(idx0, i, cursor[0], cursor[1], l0, r0);
            tune->read_rt(idx1, i, cursor[2], cursor[3], l1, r1);
        } else {
            l0 = buf.samples_l[idx0];
            r0 = buf.samples_r[idx0];
            l1 = buf.samples_l[idx1];
            r1 = buf.samples_r[idx1];
        }
        float g = gain;
        if (fade > 0) {
            const std::size_t edge = std::min(idx0 - std::min(idx0, first), total - 1 - idx0);
            if (edge < fade) {
                g *= static_cast<float>(edge) / static_cast<float>(fade);
            }
        }
        out_l[i] += (l0 + frac * (l1 - l0)) * g;
        out_r[i] += (r0 + frac * (r1 - r0)) * g;
        audition_read_pos_ += step;
    }
    if (active_audition_ != nullptr && active_audition_->loopable) {
        const auto frame = static_cast<std::uint64_t>(std::max(0.0, audition_read_pos_));
        audition_position_.store((static_cast<std::uint64_t>(active_audition_->serial) << 40U) |
                                     (frame & 0xFFFFFFFFFFULL),
                                 std::memory_order_release);
    }
}

bool AudioEngine::begin_recording(std::vector<CaptureTarget> targets, double start_beat,
                                  CaptureSource source) {
    if (capture_queue_ == nullptr || capture_active_.load(std::memory_order_acquire) ||
        targets.empty()) {
        return false;
    }
    InputFrame stale{};
    while (capture_queue_->try_pop(stale)) { // drop frames from a previous take
    }
    capture_sample_rate_ = static_cast<std::uint32_t>(std::max(8000.0, transport_.sample_rate()));
    for (auto& ch : capture_channels_) {
        ch.clear();
    }
    std::array<bool, kMaxInputs> used{};
    for (CaptureTarget& t : targets) {
        t.first_input = std::clamp(t.first_input, 0, static_cast<int>(kMaxInputs) - 1);
        t.stereo = t.stereo && t.first_input + 1 < static_cast<int>(kMaxInputs);
        used[static_cast<std::size_t>(t.first_input)] = true;
        if (t.stereo) {
            used[static_cast<std::size_t>(t.first_input) + 1U] = true;
        }
    }
    for (std::size_t c = 0; c < kMaxInputs; ++c) {
        if (used[c]) {
            capture_channels_[c].reserve(static_cast<std::size_t>(capture_sample_rate_) * 30U);
        }
    }
    capture_targets_ = std::move(targets);
    capture_target_track_id_ = capture_targets_.front().track_id;
    capture_start_beat_ = std::max(0.0, start_beat);
    capture_first_beat_.store(capture_start_beat_, std::memory_order_relaxed);
    capture_started_.store(false, std::memory_order_relaxed);
    capture_live_peak_.store(0.0F, std::memory_order_relaxed);
    capture_dropped_frames_.store(0, std::memory_order_relaxed);
    capture_from_master_.store(source == CaptureSource::Master, std::memory_order_release);
    capture_active_.store(true, std::memory_order_release);

    capture_thread_ = std::thread([this, used]() {
        InputFrame f{};
        const auto drain = [&]() {
            bool got = false;
            while (capture_queue_->try_pop(f)) {
                for (std::size_t c = 0; c < kMaxInputs; ++c) {
                    if (used[c]) {
                        capture_channels_[c].push_back(f.ch[c]);
                    }
                }
                got = true;
            }
            return got;
        };
        while (capture_active_.load(std::memory_order_acquire)) {
            if (!drain()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        (void)drain(); // final frames after capture_active_ flipped
    });
    return true;
}

std::vector<AudioEngine::RecordedTake> AudioEngine::stop_recording() {
    std::vector<RecordedTake> takes;
    const bool was_active = capture_active_.exchange(false, std::memory_order_acq_rel);
    if (capture_thread_.joinable()) {
        capture_thread_.join();
    }
    capture_live_peak_.store(0.0F, std::memory_order_relaxed);
    if (!was_active) {
        return takes;
    }
    const double start = capture_started_.load(std::memory_order_acquire)
                             ? capture_first_beat_.load(std::memory_order_acquire)
                             : capture_start_beat_;
    for (const CaptureTarget& t : capture_targets_) {
        const auto& l = capture_channels_[static_cast<std::size_t>(t.first_input)];
        const auto& r =
            capture_channels_[static_cast<std::size_t>(t.first_input + (t.stereo ? 1 : 0))];
        if (l.empty()) {
            continue;
        }
        auto buf = std::make_shared<core::AudioClipBuffer>();
        buf->sample_rate = capture_sample_rate_;
        buf->samples_l = l;
        buf->samples_r = r;
        takes.push_back(RecordedTake{t.track_id, start, std::move(buf)});
    }
    for (auto& ch : capture_channels_) {
        ch.clear();
        ch.shrink_to_fit();
    }
    capture_targets_.clear();
    return takes;
}

bool AudioEngine::begin_recording_capture(std::uint32_t target_track_id, double start_beat) {
    return begin_recording({CaptureTarget{target_track_id, 0, true}}, start_beat);
}

std::optional<AudioEngine::RecordedTake> AudioEngine::stop_recording_capture() {
    auto takes = stop_recording();
    if (takes.empty()) {
        return std::nullopt;
    }
    return std::move(takes.front());
}

void AudioEngine::capture_input_rt(const float* const* inputs, std::uint32_t num_inputs,
                                   std::uint32_t nframes, bool capture_inputs) noexcept {
    if (nframes == 0) {
        return;
    }
    // Input meters (always, also for armed-but-not-recording tracks)
    for (std::size_t c = 0; c < kMaxInputs; ++c) {
        float peak = 0.0F;
        if (c < num_inputs && inputs != nullptr && inputs[c] != nullptr) {
            for (std::uint32_t i = 0; i < nframes; ++i) {
                peak = std::max(peak, std::fabs(inputs[c][i]));
            }
        }
        const float prev = input_peaks_[c].load(std::memory_order_relaxed) * 0.85F;
        input_peaks_[c].store(std::max(peak, prev), std::memory_order_relaxed);
    }
    if (capture_inputs) {
        capture_frames_rt(inputs, num_inputs, nframes);
    }
}

void AudioEngine::capture_frames_rt(const float* const* inputs, std::uint32_t num_inputs,
                                    std::uint32_t nframes) noexcept {
    if (nframes == 0 || !capture_active_.load(std::memory_order_acquire) || capture_queue_ == nullptr ||
        count_in_active_.load(std::memory_order_acquire)) {
        return;
    }
    if (!capture_started_.load(std::memory_order_relaxed)) {
        if (transport_.is_playing()) {
            capture_first_beat_.store(transport_.beat_position(graph_.rt_tempo_map()),
                                      std::memory_order_relaxed);
        }
        capture_started_.store(true, std::memory_order_release);
    }
    float block_peak = 0.0F;
    InputFrame f{};
    for (std::uint32_t i = 0; i < nframes; ++i) {
        for (std::size_t c = 0; c < num_inputs && c < kMaxInputs; ++c) {
            if (inputs != nullptr && inputs[c] != nullptr) {
                block_peak = std::max(block_peak, std::fabs(inputs[c][i]));
            }
        }
        for (std::size_t c = 0; c < kMaxInputs; ++c) {
            f.ch[c] = (c < num_inputs && inputs != nullptr && inputs[c] != nullptr) ? inputs[c][i]
                                                                                    : 0.0F;
        }
        if (!capture_queue_->try_push(f)) {
            capture_dropped_frames_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    capture_live_peak_.store(block_peak, std::memory_order_relaxed);
}

void AudioEngine::process_count_in_rt(float* out_l, float* out_r, std::uint32_t nframes) noexcept {
    if (!count_in_active_.load(std::memory_order_acquire)) {
        return;
    }
    const double sr = transport_.sample_rate();
    const core::TempoMap& map = graph_.rt_tempo_map();
    const double here = transport_.beat_position(map);
    const double spb = 60.0 / std::max(1.0, map.bpm_at(here)) * sr;
    const auto beats_per_bar = static_cast<std::int64_t>(std::max<std::uint8_t>(1, map.bar_at(here).num));
    const float sr_f = static_cast<float>(sr);
    const float decay = std::exp(-1.0F / (0.035F * sr_f));
    for (std::uint32_t i = 0; i < nframes; ++i) {
        if (count_in_remaining_ == 0) {
            break;
        }
        const auto beat = static_cast<std::int64_t>(static_cast<double>(count_in_elapsed_) / spb);
        if (beat != count_in_last_beat_) {
            count_in_last_beat_ = beat;
            const bool downbeat = (beat % beats_per_bar) == 0;
            metro_freq_ = downbeat ? 1320.0F : 880.0F;
            metro_env_ = downbeat ? 1.0F : 0.7F;
            metro_phase_ = 0.0F;
        }
        if (metro_env_ > 1e-4F && out_l != nullptr && out_r != nullptr) {
            const float s = std::sin(metro_phase_ * 2.0F * std::numbers::pi_v<float>) * metro_env_ * 0.24F;
            out_l[i] += s;
            out_r[i] += s;
            metro_phase_ += metro_freq_ / sr_f;
            if (metro_phase_ >= 1.0F) {
                metro_phase_ -= 1.0F;
            }
            metro_env_ *= decay;
        }
        ++count_in_elapsed_;
        --count_in_remaining_;
    }
    if (count_in_remaining_ == 0) { // start at the next block boundary
        count_in_active_.store(false, std::memory_order_release);
        transport_.set_recording(count_in_record_);
        transport_.set_playing(true);
    }
}

void AudioEngine::process_block(float* out_l, float* out_r, std::uint32_t nframes,
                                const float* in_l, const float* in_r) noexcept {
    const std::array<const float*, 2> inputs{in_l, in_r};
    process_block_inputs(out_l, out_r, nframes, inputs.data(), 2U);
}

void AudioEngine::process_block_inputs(float* out_l, float* out_r, std::uint32_t nframes,
                                      const float* const* inputs,
                                      std::uint32_t num_inputs) noexcept BACCAN_NONBLOCKING {
    const ScopedRtAudioGuard rt_guard;

    graph_.swap_pending_plan_rt(graveyard_);
    graph_.begin_tune_block_rt(rt_frame_clock_, tune_fade_frames_rt(), graveyard_);
    transport_.latch_clip_loop_rt();
    drain_commands_rt();
    keep_inside_clip_rt();
    const bool capturing = capture_active_.load(std::memory_order_acquire);
    // Read both flags once so a block is captured from the inputs or the Master, never both.
    const bool from_master = capturing && capture_from_master_.load(std::memory_order_acquire);
    capture_input_rt(inputs, num_inputs, nframes, capturing && !from_master);
    graph_.set_focus_track_rt(transport_.solo_track_rt());
    graph_.schedule_timeline_rt(transport_, nframes);
    graph_.mix_monitor_inputs_rt(inputs, num_inputs, nframes);

    const core::TempoMap& block_map = graph_.rt_tempo_map();
    graph_.process_rt(out_l, out_r, nframes, transport_.sample_rate(),
                      block_map.bpm_at(transport_.beat_position(block_map)), graveyard_);
    if (from_master && out_l != nullptr && out_r != nullptr) {
        const std::array<const float*, 2> mix{out_l, out_r}; // resampling the Master
        capture_frames_rt(mix.data(), 2U, nframes);
    }
    mix_metronome_rt(out_l, out_r, nframes);
    process_count_in_rt(out_l, out_r, nframes);
    mix_audition_rt(out_l, out_r, nframes);
    rt_frame_clock_ += nframes;
    midi_capture_advance_rt(nframes, transport_.is_playing());
    transport_.advance(nframes, graph_.rt_tempo_map());
    if (out_l != nullptr && out_r != nullptr) {
        master_analysis_.push_rt(out_l, out_r, nframes);
    }

    if (out_l != nullptr && out_r != nullptr && nframes > 0) {
        telemetry_.scope_queue.try_push(StereoFrame{out_l[0], out_r[0]});
    }
    telemetry_.callbacks_processed.fetch_add(1, std::memory_order_relaxed);
}

} // namespace baccan::audio

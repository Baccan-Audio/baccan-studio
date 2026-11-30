#include "audio/alsa_backend.hpp"

#include <alsa/asoundlib.h>
#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstring>

namespace baccan::audio {

namespace {

constexpr std::uint32_t kMaxCapture = 8;

snd_pcm_t* pcm(void* p) {
    return static_cast<snd_pcm_t*>(p);
}

/// Configures `handle` (interleaved, preferred formats float → S32 → S24 (in 32) → S16).
bool configure_pcm(snd_pcm_t* handle, std::uint32_t& rate, std::uint32_t& period,
                   std::uint32_t periods, std::uint32_t& channels, snd_pcm_format_t& format,
                   std::string* error) {
    snd_pcm_hw_params_t* hw = nullptr;
    snd_pcm_hw_params_alloca(&hw);
    if (snd_pcm_hw_params_any(handle, hw) < 0 ||
        snd_pcm_hw_params_set_access(handle, hw, SND_PCM_ACCESS_RW_INTERLEAVED) < 0) {
        *error = "no interleaved access";
        return false;
    }
    bool fmt_ok = false;
    for (const snd_pcm_format_t f : {SND_PCM_FORMAT_FLOAT_LE, SND_PCM_FORMAT_S32_LE,
                                     SND_PCM_FORMAT_S16_LE}) {
        if (snd_pcm_hw_params_test_format(handle, hw, f) == 0 &&
            snd_pcm_hw_params_set_format(handle, hw, f) == 0) {
            format = f;
            fmt_ok = true;
            break;
        }
    }
    if (!fmt_ok) {
        *error = "no supported sample format (float / S32 / S16)";
        return false;
    }
    unsigned int ch = channels;
    if (snd_pcm_hw_params_set_channels_near(handle, hw, &ch) < 0) {
        *error = "cannot set channels";
        return false;
    }
    channels = ch;
    unsigned int r = rate;
    if (snd_pcm_hw_params_set_rate_near(handle, hw, &r, nullptr) < 0) {
        *error = "cannot set sample rate";
        return false;
    }
    rate = r;
    snd_pcm_uframes_t p = period;
    int dir = 0;
    (void)snd_pcm_hw_params_set_period_size_near(handle, hw, &p, &dir);
    unsigned int n = periods;
    (void)snd_pcm_hw_params_set_periods_near(handle, hw, &n, &dir);
    if (int e = snd_pcm_hw_params(handle, hw); e < 0) {
        *error = std::string("hw_params: ") + snd_strerror(e);
        return false;
    }
    snd_pcm_hw_params_get_period_size(hw, &p, &dir);
    period = static_cast<std::uint32_t>(p);
    return true;
}

float to_float(const void* buf, snd_pcm_format_t f, std::size_t i) {
    switch (f) {
    case SND_PCM_FORMAT_FLOAT_LE:
        return static_cast<const float*>(buf)[i];
    case SND_PCM_FORMAT_S32_LE:
        return static_cast<float>(static_cast<const std::int32_t*>(buf)[i]) / 2147483648.0F;
    default:
        return static_cast<float>(static_cast<const std::int16_t*>(buf)[i]) / 32768.0F;
    }
}

void from_float(void* buf, snd_pcm_format_t f, std::size_t i, float v) {
    v = std::clamp(v, -1.0F, 1.0F);
    switch (f) {
    case SND_PCM_FORMAT_FLOAT_LE:
        static_cast<float*>(buf)[i] = v;
        break;
    case SND_PCM_FORMAT_S32_LE:
        static_cast<std::int32_t*>(buf)[i] = static_cast<std::int32_t>(v * 2147483647.0F);
        break;
    default:
        static_cast<std::int16_t*>(buf)[i] = static_cast<std::int16_t>(v * 32767.0F);
        break;
    }
}

bool is_hardware_midi(snd_seq_port_info_t* pinfo) {
    const unsigned int caps = snd_seq_port_info_get_capability(pinfo);
    const unsigned int type = snd_seq_port_info_get_type(pinfo);
    return (caps & SND_SEQ_PORT_CAP_READ) != 0U && (caps & SND_SEQ_PORT_CAP_SUBS_READ) != 0U &&
           (caps & SND_SEQ_PORT_CAP_NO_EXPORT) == 0U &&
           (type & (SND_SEQ_PORT_TYPE_HARDWARE | SND_SEQ_PORT_TYPE_MIDI_GENERIC)) != 0U;
}

} // namespace

bool AlsaBackend::open(const AlsaConfig& config, std::string* error) {
    stop();
    std::string err;
    const auto fail = [&](const std::string& what) {
        if (error != nullptr) {
            *error = what;
        }
        stop();
        return false;
    };
    snd_pcm_t* play = nullptr;
    if (int e = snd_pcm_open(&play, config.playback_device.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
        e < 0) {
        return fail("cannot open playback '" + config.playback_device + "': " + snd_strerror(e));
    }
    playback_ = play;
    sample_rate_ = config.sample_rate;
    period_ = config.period_frames;
    play_channels_ = 2;
    snd_pcm_format_t pf = SND_PCM_FORMAT_FLOAT_LE;
    if (!configure_pcm(play, sample_rate_, period_, config.periods, play_channels_, pf, &err)) {
        return fail("playback: " + err);
    }
    play_format_ = pf;

    if (!config.capture_device.empty()) {
        snd_pcm_t* cap = nullptr;
        if (snd_pcm_open(&cap, config.capture_device.c_str(), SND_PCM_STREAM_CAPTURE, 0) == 0) {
            capture_ = cap;
            std::uint32_t rate = sample_rate_;
            std::uint32_t period = period_;
            capture_channels_ = kMaxCapture;
            snd_pcm_format_t cf = SND_PCM_FORMAT_FLOAT_LE;
            if (!configure_pcm(cap, rate, period, config.periods, capture_channels_, cf, &err) ||
                rate != sample_rate_) {
                snd_pcm_close(cap); // capture optional: keep playback running
                capture_ = nullptr;
                capture_channels_ = 0;
            } else {
                cap_format_ = cf;
                (void)snd_pcm_link(play, cap); // same clock when on the same card
            }
        }
    }

    // MIDI input through the ALSA sequencer (optional)
    snd_seq_t* seq = nullptr;
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_INPUT, SND_SEQ_NONBLOCK) == 0) {
        seq_ = seq;
        snd_seq_set_client_name(seq, "Baccan Studio");
        seq_port_ = snd_seq_create_simple_port(
            seq, "midi_in", SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        const int self = snd_seq_client_id(seq);
        snd_seq_client_info_t* cinfo = nullptr;
        snd_seq_port_info_t* pinfo = nullptr;
        snd_seq_client_info_alloca(&cinfo);
        snd_seq_port_info_alloca(&pinfo);
        snd_seq_client_info_set_client(cinfo, -1);
        while (snd_seq_query_next_client(seq, cinfo) >= 0) {
            const int client = snd_seq_client_info_get_client(cinfo);
            if (client == self || client == SND_SEQ_CLIENT_SYSTEM) {
                continue;
            }
            snd_seq_port_info_set_client(pinfo, client);
            snd_seq_port_info_set_port(pinfo, -1);
            while (snd_seq_query_next_port(seq, pinfo) >= 0) {
                const std::string id = std::to_string(client) + ":" +
                                       std::to_string(snd_seq_port_info_get_port(pinfo));
                const bool wanted = config.midi_connect_all
                                        ? is_hardware_midi(pinfo)
                                        : std::ranges::find(config.midi_inputs, id) !=
                                              config.midi_inputs.end();
                if (wanted) {
                    (void)snd_seq_connect_from(seq, seq_port_, client,
                                               snd_seq_port_info_get_port(pinfo));
                }
            }
        }
    }

    description_ = "ALSA " + config.playback_device +
                   (capture_ != nullptr ? " + " + config.capture_device : std::string{});
    return true;
}

void AlsaBackend::run(BlockCallback block, MidiCallback midi) {
    if (playback_ == nullptr || running_.load()) {
        return;
    }
    block_ = std::move(block);
    midi_ = std::move(midi);
    running_.store(true);
    thread_ = std::thread(&AlsaBackend::thread_main, this);
}

void AlsaBackend::stop() noexcept {
    running_.store(false);
    if (thread_.joinable()) {
        thread_.join();
    }
    if (capture_ != nullptr) {
        snd_pcm_close(pcm(capture_));
        capture_ = nullptr;
    }
    if (playback_ != nullptr) {
        snd_pcm_drop(pcm(playback_));
        snd_pcm_close(pcm(playback_));
        playback_ = nullptr;
    }
    if (seq_ != nullptr) {
        snd_seq_close(static_cast<snd_seq_t*>(seq_));
        seq_ = nullptr;
        seq_port_ = -1;
    }
    capture_channels_ = 0;
}

void AlsaBackend::thread_main() {
    // Best effort real-time priority (needs rtprio limits, e.g. the "audio" group).
    sched_param sp{};
    sp.sched_priority = 70;
    (void)pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    const std::size_t frames = period_;
    const auto pf = static_cast<snd_pcm_format_t>(play_format_);
    const auto cf = static_cast<snd_pcm_format_t>(cap_format_);
    std::vector<std::uint8_t> play_buf(frames * play_channels_ * 4U);
    std::vector<std::uint8_t> cap_buf(frames * std::max<std::uint32_t>(capture_channels_, 1U) * 4U);
    std::vector<float> out_l(frames);
    std::vector<float> out_r(frames);
    std::array<std::vector<float>, kMaxCapture> in{};
    std::array<const float*, kMaxCapture> in_ptrs{};
    // A card may insist on more channels than asked for (`capture_channels_` is the interleave
    // stride); the engine takes the first kMaxCapture of them.
    const std::uint32_t inputs = std::min(capture_channels_, kMaxCapture);
    for (std::uint32_t c = 0; c < inputs; ++c) {
        in[c].assign(frames, 0.0F);
        in_ptrs[c] = in[c].data();
    }

    snd_pcm_t* play = pcm(playback_);
    snd_pcm_t* cap = pcm(capture_);
    snd_pcm_prepare(play);
    // Prime the playback buffer with silence so the first writes do not underrun.
    std::fill(play_buf.begin(), play_buf.end(), std::uint8_t{0});
    for (int i = 0; i < 2; ++i) {
        (void)snd_pcm_writei(play, play_buf.data(), frames);
    }
    if (cap != nullptr) {
        snd_pcm_prepare(cap);
        snd_pcm_start(cap);
    }

    auto* seq = static_cast<snd_seq_t*>(seq_);
    while (running_.load(std::memory_order_acquire)) {
        if (cap != nullptr) {
            snd_pcm_sframes_t got = snd_pcm_readi(cap, cap_buf.data(), frames);
            if (got < 0) {
                xruns_.fetch_add(1, std::memory_order_relaxed);
                snd_pcm_recover(cap, static_cast<int>(got), 1);
                got = 0;
            }
            for (std::size_t f = 0; f < frames; ++f) {
                for (std::uint32_t c = 0; c < inputs; ++c) {
                    in[c][f] = f < static_cast<std::size_t>(got)
                                   ? to_float(cap_buf.data(), cf, f * capture_channels_ + c)
                                   : 0.0F;
                }
            }
        }
        if (seq != nullptr && midi_) {
            snd_seq_event_t* ev = nullptr;
            while (snd_seq_event_input(seq, &ev) >= 0 && ev != nullptr) {
                std::array<std::uint8_t, 3> msg{};
                std::size_t len = 0;
                if (ev->type == SND_SEQ_EVENT_NOTEON) {
                    msg = {static_cast<std::uint8_t>(0x90U | (ev->data.note.channel & 0x0FU)),
                           ev->data.note.note, ev->data.note.velocity};
                    len = 3;
                } else if (ev->type == SND_SEQ_EVENT_NOTEOFF) {
                    msg = {static_cast<std::uint8_t>(0x80U | (ev->data.note.channel & 0x0FU)),
                           ev->data.note.note, 0};
                    len = 3;
                } else if (ev->type == SND_SEQ_EVENT_CONTROLLER) {
                    msg = {static_cast<std::uint8_t>(0xB0U | (ev->data.control.channel & 0x0FU)),
                           static_cast<std::uint8_t>(ev->data.control.param & 0x7F),
                           static_cast<std::uint8_t>(ev->data.control.value & 0x7F)};
                    len = 3;
                } else if (ev->type == SND_SEQ_EVENT_PITCHBEND) {
                    // ALSA delivers the bend as -8192..8191; MIDI wire format is 14-bit, centre 8192.
                    const int raw = std::clamp(ev->data.control.value + 8192, 0, 16383);
                    msg = {static_cast<std::uint8_t>(0xE0U | (ev->data.control.channel & 0x0FU)),
                           static_cast<std::uint8_t>(raw & 0x7F),
                           static_cast<std::uint8_t>((raw >> 7) & 0x7F)};
                    len = 3;
                }
                if (len > 0) {
                    midi_(msg.data(), len);
                }
            }
        }

        block_(out_l.data(), out_r.data(), static_cast<std::uint32_t>(frames), in_ptrs.data(),
               inputs);

        for (std::size_t f = 0; f < frames; ++f) {
            for (std::uint32_t c = 0; c < play_channels_; ++c) {
                const float v = c == 0 ? out_l[f] : (c == 1 ? out_r[f] : 0.0F);
                from_float(play_buf.data(), pf, f * play_channels_ + c, v);
            }
        }
        snd_pcm_sframes_t written = snd_pcm_writei(play, play_buf.data(), frames);
        if (written < 0) {
            xruns_.fetch_add(1, std::memory_order_relaxed);
            if (snd_pcm_recover(play, static_cast<int>(written), 1) < 0) {
                break; // device gone
            }
        }
    }
    running_.store(false, std::memory_order_release);
}

std::vector<AlsaDeviceInfo> AlsaBackend::list_pcm_devices(bool capture) {
    std::vector<AlsaDeviceInfo> out;
    void** hints = nullptr;
    if (snd_device_name_hint(-1, "pcm", &hints) < 0) {
        return out;
    }
    for (void** h = hints; *h != nullptr; ++h) {
        char* name = snd_device_name_get_hint(*h, "NAME");
        char* desc = snd_device_name_get_hint(*h, "DESC");
        char* ioid = snd_device_name_get_hint(*h, "IOID");
        const bool dir_ok = ioid == nullptr || std::strcmp(ioid, capture ? "Input" : "Output") == 0;
        if (name != nullptr && dir_ok && std::strcmp(name, "null") != 0) {
            // keep the line break: the first line is the card, the second what the entry is
            out.push_back({name, desc != nullptr ? desc : ""});
        }
        std::free(name);
        std::free(desc);
        std::free(ioid);
    }
    snd_device_name_free_hint(hints);
    return out;
}

std::vector<AlsaDeviceInfo> AlsaBackend::list_midi_sources() {
    std::vector<AlsaDeviceInfo> out;
    snd_seq_t* seq = nullptr;
    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_INPUT, SND_SEQ_NONBLOCK) < 0) {
        return out;
    }
    snd_seq_client_info_t* cinfo = nullptr;
    snd_seq_port_info_t* pinfo = nullptr;
    snd_seq_client_info_alloca(&cinfo);
    snd_seq_port_info_alloca(&pinfo);
    snd_seq_client_info_set_client(cinfo, -1);
    while (snd_seq_query_next_client(seq, cinfo) >= 0) {
        const int client = snd_seq_client_info_get_client(cinfo);
        if (client == SND_SEQ_CLIENT_SYSTEM) {
            continue;
        }
        snd_seq_port_info_set_client(pinfo, client);
        snd_seq_port_info_set_port(pinfo, -1);
        while (snd_seq_query_next_port(seq, pinfo) >= 0) {
            const unsigned int caps = snd_seq_port_info_get_capability(pinfo);
            if ((caps & SND_SEQ_PORT_CAP_READ) == 0U || (caps & SND_SEQ_PORT_CAP_SUBS_READ) == 0U) {
                continue;
            }
            out.push_back({std::to_string(client) + ":" +
                               std::to_string(snd_seq_port_info_get_port(pinfo)),
                           std::string(snd_seq_client_info_get_name(cinfo)) + " - " +
                               snd_seq_port_info_get_name(pinfo)});
        }
    }
    snd_seq_close(seq);
    return out;
}

} // namespace baccan::audio

#include "plugins/clap_host.hpp"

#include "baccan/version.hpp"
#include "plugins/main_thread.hpp"
#include "plugins/plugin_event_loop.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace baccan::plugins {

namespace {

void copy_str(char* dst, std::size_t cap, std::string_view src) noexcept {
    if (dst == nullptr || cap == 0) {
        return;
    }
    const std::size_t len = std::min(src.size(), cap - 1);
    std::memcpy(dst, src.data(), len);
    dst[len] = '\0';
}

struct BufferWriteStream {
    std::uint8_t* dst = nullptr;
    std::size_t capacity = 0;
    std::size_t written = 0;

    static std::int64_t write_cb(const clap_ostream_t* stream, const void* buffer,
                                 std::uint64_t size) noexcept {
        auto* self = static_cast<BufferWriteStream*>(stream->ctx);
        if (self == nullptr || buffer == nullptr) {
            return -1;
        }
        const auto avail = self->capacity > self->written ? (self->capacity - self->written) : 0;
        const auto to_copy = std::min<std::size_t>(avail, static_cast<std::size_t>(size));
        if (to_copy > 0 && self->dst != nullptr) {
            std::memcpy(self->dst + self->written, buffer, to_copy);
        }
        self->written += static_cast<std::size_t>(size);
        return static_cast<std::int64_t>(size);
    }
};

struct BufferReadStream {
    const std::uint8_t* src = nullptr;
    std::size_t size = 0;
    std::size_t offset = 0;

    static std::int64_t read_cb(const clap_istream_t* stream, void* buffer,
                                std::uint64_t req_size) noexcept {
        auto* self = static_cast<BufferReadStream*>(stream->ctx);
        if (self == nullptr || buffer == nullptr) {
            return -1;
        }
        const std::size_t avail = self->size > self->offset ? (self->size - self->offset) : 0;
        const auto to_copy = std::min<std::size_t>(avail, static_cast<std::size_t>(req_size));
        if (to_copy > 0 && self->src != nullptr) {
            std::memcpy(buffer, self->src + self->offset, to_copy);
            self->offset += to_copy;
        }
        return static_cast<std::int64_t>(to_copy);
    }
};

} // namespace

ClapHost::ClapHost() noexcept {
    host_.clap_version = CLAP_VERSION;
    host_.host_data = this;
    host_.name = kAppName;
    host_.vendor = "Baccan Studio";
    host_.url = "https://github.com/Baccan-Audio/baccan-studio";
    host_.version = kVersionString;
    host_.get_extension = &ClapHost::host_get_extension;
    host_.request_restart = &ClapHost::host_request_restart;
    host_.request_process = &ClapHost::host_request_process;
    host_.request_callback = &ClapHost::host_request_callback;

    host_latency_ext_.changed = &ClapHost::host_latency_changed;

    host_timer_ext_.register_timer = &ClapHost::host_register_timer;
    host_timer_ext_.unregister_timer = &ClapHost::host_unregister_timer;

    host_fd_ext_.register_fd = &ClapHost::host_register_fd;
    host_fd_ext_.modify_fd = &ClapHost::host_modify_fd;
    host_fd_ext_.unregister_fd = &ClapHost::host_unregister_fd;
}

ClapHost::~ClapHost() {
    detach_gui();
    deactivate();

    for (std::size_t i = 0; i < registered_timer_count_; ++i) {
        PluginEventLoop::instance().unregister_timer(registered_timers_[i]);
    }
    for (std::size_t i = 0; i < registered_fd_count_; ++i) {
        PluginEventLoop::instance().unregister_fd(registered_fds_[i]);
    }

    if (plugin_ != nullptr) {
        plugin_->destroy(plugin_);
        plugin_ = nullptr;
    }
    if (entry_ != nullptr) {
        entry_->deinit();
        entry_ = nullptr;
    }
    if (dl_handle_ != nullptr) {
        ::dlclose(dl_handle_);
        dl_handle_ = nullptr;
    }
}

std::unique_ptr<ClapHost> ClapHost::create(std::string_view binary_path,
                                           std::string_view plugin_id) {
    std::unique_ptr<ClapHost> instance(new ClapHost());
    if (!instance->init_plugin(binary_path, plugin_id)) {
        return nullptr;
    }
    return instance;
}

bool ClapHost::init_plugin(std::string_view binary_path, std::string_view plugin_id) {
    copy_str(binary_path_.data(), binary_path_.size(), binary_path);
    copy_str(plugin_id_.data(), plugin_id_.size(), plugin_id);

    dl_handle_ = ::dlopen(binary_path_.data(), RTLD_LOCAL | RTLD_NOW);
    if (dl_handle_ == nullptr) {
        return false;
    }

    const auto* entry =
        static_cast<const clap_plugin_entry_t*>(::dlsym(dl_handle_, "clap_entry"));
    if (entry == nullptr || !clap_version_is_compatible(entry->clap_version)) {
        return false;
    }
    if (!entry->init(binary_path_.data())) {
        return false;
    }
    entry_ = entry;

    const auto* factory = static_cast<const clap_plugin_factory_t*>(
        entry_->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (factory == nullptr) {
        return false;
    }

    const std::uint32_t count = factory->get_plugin_count(factory);
    const clap_plugin_descriptor_t* target_desc = nullptr;
    for (std::uint32_t i = 0; i < count; ++i) {
        const clap_plugin_descriptor_t* desc = factory->get_plugin_descriptor(factory, i);
        if (desc != nullptr && desc->id != nullptr) {
            if (plugin_id.empty() || plugin_id == desc->id) {
                target_desc = desc;
                break;
            }
        }
    }
    if (target_desc == nullptr) {
        return false;
    }

    copy_str(plugin_id_.data(), plugin_id_.size(), target_desc->id);
    copy_str(plugin_name_.data(), plugin_name_.size(),
             target_desc->name != nullptr ? target_desc->name : target_desc->id);

    kind_ = audio::DeviceKind::AudioEffect;
    if (target_desc->features != nullptr) {
        for (std::size_t i = 0; target_desc->features[i] != nullptr; ++i) {
            if (std::string_view(target_desc->features[i]) == CLAP_PLUGIN_FEATURE_INSTRUMENT ||
                std::string_view(target_desc->features[i]) == CLAP_PLUGIN_FEATURE_SYNTHESIZER) {
                kind_ = audio::DeviceKind::Instrument;
                break;
            }
        }
    }

    plugin_ = factory->create_plugin(factory, &host_, target_desc->id);
    if (plugin_ == nullptr) {
        return false;
    }
    if (!plugin_->init(plugin_)) {
        plugin_->destroy(plugin_);
        plugin_ = nullptr;
        return false;
    }

    if (plugin_->get_extension != nullptr) {
        ext_params_ = static_cast<const clap_plugin_params_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
        ext_state_ = static_cast<const clap_plugin_state_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_STATE));
        ext_gui_ = static_cast<const clap_plugin_gui_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_GUI));
        ext_timer_ = static_cast<const clap_plugin_timer_support_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_TIMER_SUPPORT));
        ext_fd_ = static_cast<const clap_plugin_posix_fd_support_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_POSIX_FD_SUPPORT));
        ext_latency_ = static_cast<const clap_plugin_latency_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_LATENCY));
    }

    if (!init_audio_ports()) {
        return false;
    }
    cache_parameters();
    activate(48000.0, 1024); // also reads the plugin's latency
    return true;
}

bool ClapHost::init_audio_ports() {
    const auto* ports = plugin_->get_extension != nullptr
        ? static_cast<const clap_plugin_audio_ports_t*>(plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS))
        : nullptr;
    if (ports != nullptr && (ports->count == nullptr || ports->get == nullptr)) {
        return false;
    }

    const auto prepare = [&](AudioPorts& direction, bool input) {
        // Older Baccan CLAP binaries did not advertise ports but expected stereo I/O. Keep that
        // fallback only when the extension is absent; a declared count of zero is respected.
        direction.count = ports != nullptr ? ports->count(plugin_, input) : 1U;
        if (direction.count > kMaxAudioPorts) {
            return false;
        }
        std::uint32_t total = 0;
        for (std::uint32_t index = 0; index < direction.count; ++index) {
            clap_audio_port_info_t info{};
            if (ports == nullptr) {
                info.channel_count = 2;
            } else if (!ports->get(plugin_, index, input, &info)) {
                return false;
            }
            if (info.channel_count == 0 || info.channel_count > kMaxAudioChannels - total ||
                (index != 0 && (info.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0U)) {
                return false;
            }
            auto& buffer = direction.buffers[index];
            buffer.channel_count = info.channel_count;
            buffer.data32 = direction.channels.data() + total;
            total += info.channel_count;

            if (input && index != 0 && sidechain_port_ == 0 && kind_ == audio::DeviceKind::AudioEffect &&
                info.channel_count <= 2) {
                sidechain_port_ = index;
            }
        }
        direction.scratch.resize(static_cast<std::size_t>(total) * kMaxFrames);
        for (std::uint32_t channel = 0; channel < total; ++channel) {
            direction.channels[channel] = direction.scratch.data() + channel * kMaxFrames;
        }
        return true;
    };
    return prepare(audio_inputs_, true) && prepare(audio_outputs_, false);
}

void ClapHost::cache_parameters() noexcept {
    param_count_ = 0;
    if (ext_params_ == nullptr || plugin_ == nullptr) {
        return;
    }
    const std::uint32_t total =
        std::min<std::uint32_t>(ext_params_->count(plugin_), static_cast<std::uint32_t>(kMaxParams));
    for (std::uint32_t i = 0; i < total; ++i) {
        clap_param_info_t info{};
        if (!ext_params_->get_info(plugin_, i, &info)) {
            continue;
        }
        CachedParam& cp = params_[param_count_];
        cp.clap_param_id = info.id;
        copy_str(cp.name.data(), cp.name.size(), info.name);
        cp.min_plain = static_cast<float>(info.min_value);
        cp.max_plain = static_cast<float>(info.max_value);
        const float span = cp.max_plain - cp.min_plain;
        const auto def_plain = static_cast<float>(info.default_value);
        cp.default_norm =
            span > 1e-7F ? std::clamp((def_plain - cp.min_plain) / span, 0.0F, 1.0F) : 0.0F;

        double cur_val = info.default_value;
        if (ext_params_->get_value(plugin_, info.id, &cur_val)) {
            const auto cur_plain = static_cast<float>(cur_val);
            cp.current_norm.store(
                span > 1e-7F ? std::clamp((cur_plain - cp.min_plain) / span, 0.0F, 1.0F) : 0.0F,
                std::memory_order_relaxed);
        } else {
            cp.current_norm.store(cp.default_norm, std::memory_order_relaxed);
        }
        ++param_count_;
    }
}

void ClapHost::activate(double sample_rate, std::uint32_t max_frames) noexcept {
    if (plugin_ == nullptr) {
        return;
    }
    deactivate();
    sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    max_frames_ = std::clamp(max_frames, 1U, kMaxFrames);
    if (plugin_->activate(plugin_, sample_rate_, 1, max_frames_)) {
        activated_ = true;
        if (plugin_->start_processing != nullptr) {
            processing_ = plugin_->start_processing(plugin_);
        } else {
            processing_ = true;
        }
        latency_dirty_.store(true, std::memory_order_release); // sample rate may change the latency
        refresh_latency();
    }
}

void ClapHost::deactivate() noexcept {
    if (plugin_ == nullptr) {
        return;
    }
    if (processing_) {
        if (plugin_->stop_processing != nullptr) {
            plugin_->stop_processing(plugin_);
        }
        processing_ = false;
    }
    if (activated_) {
        plugin_->deactivate(plugin_);
        activated_ = false;
    }
}

void ClapHost::reset() noexcept {
    held_notes_.fill(0);
    if (plugin_ != nullptr && activated_ && plugin_->reset != nullptr) {
        plugin_->reset(plugin_);
    }
}

audio::ParamInfo ClapHost::param_info(std::uint32_t index) const noexcept {
    if (index < param_count_) {
        audio::ParamInfo info;
        info.id = index;
        info.name = params_[index].name.data();
        info.unit = "";
        info.default_normalized = params_[index].default_norm;
        return info;
    }
    return {};
}

float ClapHost::get_param_normalized(std::uint32_t param_id) const noexcept {
    if (param_id < param_count_) {
        return params_[param_id].current_norm.load(std::memory_order_acquire);
    }
    return 0.0F;
}

void ClapHost::set_param_normalized(std::uint32_t param_id, float value) noexcept {
    if (param_id >= param_count_) {
        return;
    }
    const float norm = std::clamp(value, 0.0F, 1.0F);
    CachedParam& cp = params_[param_id];
    cp.current_norm.store(norm, std::memory_order_release);
    cp.pending.store(true, std::memory_order_release);
    params_pending_.store(true, std::memory_order_release);
}

bool ClapHost::parse_param_text(std::uint32_t param_id, const char* text,
                                float& normalized_out) const noexcept {
    if (text == nullptr || ext_params_ == nullptr || ext_params_->text_to_value == nullptr ||
        param_id >= param_count_) {
        return false;
    }
    const CachedParam& cp = params_[param_id];
    double plain = 0.0;
    if (!ext_params_->text_to_value(plugin_, cp.clap_param_id, text, &plain)) {
        return false;
    }
    const float span = cp.max_plain - cp.min_plain;
    if (span <= 1e-7F) {
        return false;
    }
    normalized_out = std::clamp((static_cast<float>(plain) - cp.min_plain) / span, 0.0F, 1.0F);
    return true;
}

void ClapHost::format_param(std::uint32_t param_id, float normalized, char* buf,
                            std::size_t buf_size) const noexcept {
    if (buf == nullptr || buf_size == 0) {
        return;
    }
    if (param_id >= param_count_) {
        std::snprintf(buf, buf_size, "%.2f", static_cast<double>(normalized));
        return;
    }
    const CachedParam& cp = params_[param_id];
    const float norm = std::clamp(normalized, 0.0F, 1.0F);
    const auto plain =
        static_cast<double>(cp.min_plain + norm * (cp.max_plain - cp.min_plain));
    if (ext_params_ != nullptr && ext_params_->value_to_text != nullptr &&
        ext_params_->value_to_text(plugin_, cp.clap_param_id, plain, buf,
                                   static_cast<std::uint32_t>(buf_size))) {
        return;
    }
    std::snprintf(buf, buf_size, "%.2f", plain);
}

void ClapHost::process(const audio::ProcessContext& ctx) noexcept {
    if (plugin_ == nullptr || !processing_ || ctx.out_l == nullptr || ctx.out_r == nullptr ||
        ctx.nframes == 0) {
        return;
    }

    const std::uint32_t nframes = std::min(ctx.nframes, max_frames_);

    // Build pre-allocated input event list (changed parameters + block note events).
    rt_event_count_ = 0;
    const std::uint32_t changed = params_pending_.exchange(false, std::memory_order_acq_rel) ? param_count_ : 0U;
    static_assert(kMaxParams < kMaxBlockEvents);
    for (std::uint32_t index = 0; index < changed; ++index) {
        CachedParam& cp = params_[index];
        if (!cp.pending.exchange(false, std::memory_order_acq_rel)) {
            continue;
        }
        const float norm = cp.current_norm.load(std::memory_order_acquire);
        clap_event_param_value_t& pev = rt_events_[rt_event_count_++].param;
        pev = {};
        pev.header.size = sizeof(clap_event_param_value_t);
        pev.header.time = 0;
        pev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        pev.header.type = CLAP_EVENT_PARAM_VALUE;
        pev.header.flags = 0;
        pev.param_id = cp.clap_param_id;
        pev.note_id = -1;
        pev.port_index = -1;
        pev.channel = -1;
        pev.key = -1;
        pev.value = static_cast<double>(cp.min_plain + norm * (cp.max_plain - cp.min_plain));
    }

    for (std::uint32_t i = 0; i < ctx.note_event_count && rt_event_count_ < kMaxBlockEvents; ++i) {
        const audio::NoteEvent& nev = ctx.note_events[i];
        if (nev.type == audio::NoteEventType::PitchBend ||
            nev.type == audio::NoteEventType::ControlChange ||
            nev.type == audio::NoteEventType::ChannelPressure) {
            // M22/M26: forwarded as raw MIDI (pitch bend 0xE0, controller 0xB0, channel pressure
            // 0xD0) on port 0.
            clap_event_midi_t& mev = rt_events_[rt_event_count_++].midi;
            mev = {};
            mev.header.size = sizeof(clap_event_midi_t);
            mev.header.time = std::min(nev.sample_offset, nframes - 1);
            mev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            mev.header.type = CLAP_EVENT_MIDI;
            mev.port_index = 0;
            if (nev.type == audio::NoteEventType::PitchBend) {
                const int raw = std::clamp(static_cast<int>((nev.velocity + 1.0F) * 8192.0F), 0, 16383);
                mev.data[0] = static_cast<std::uint8_t>(0xE0U | (nev.channel & 0x0FU));
                mev.data[1] = static_cast<std::uint8_t>(raw & 0x7F);
                mev.data[2] = static_cast<std::uint8_t>((raw >> 7) & 0x7F);
            } else if (nev.type == audio::NoteEventType::ChannelPressure) {
                mev.data[0] = static_cast<std::uint8_t>(0xD0U | (nev.channel & 0x0FU));
                mev.data[1] = static_cast<std::uint8_t>(std::clamp(nev.velocity, 0.0F, 1.0F) * 127.0F);
            } else {
                mev.data[0] = static_cast<std::uint8_t>(0xB0U | (nev.channel & 0x0FU));
                mev.data[1] = static_cast<std::uint8_t>(nev.key & 0x7FU);
                mev.data[2] = static_cast<std::uint8_t>(std::clamp(nev.velocity, 0.0F, 1.0F) * 127.0F);
            }
            continue;
        }
        if (nev.type == audio::NoteEventType::NoteTuning) {
            // M23 glide notes: per-note tuning in semitones for the voices of that key.
            clap_event_note_expression_t& xev = rt_events_[rt_event_count_++].expression;
            xev = {};
            xev.header.size = sizeof(clap_event_note_expression_t);
            xev.header.time = std::min(nev.sample_offset, nframes - 1);
            xev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            xev.header.type = CLAP_EVENT_NOTE_EXPRESSION;
            xev.expression_id = CLAP_NOTE_EXPRESSION_TUNING;
            xev.note_id = -1;
            xev.port_index = 0;
            xev.channel = static_cast<std::int16_t>(nev.channel);
            xev.key = static_cast<std::int16_t>(nev.key);
            xev.value = static_cast<double>(nev.velocity);
            continue;
        }
        if (nev.type == audio::NoteEventType::AllNotesOff) {
            // Stop, pause, loop wrap, Panic: end every note this plugin was given and has not
            // received a note-off for, then also send the MIDI "all notes off" controller.
            for (std::uint32_t key = 0; key < held_notes_.size() && rt_event_count_ < kMaxBlockEvents; ++key) {
                for (std::uint32_t ch = 0; ch < 16U && held_notes_[key] != 0U && rt_event_count_ < kMaxBlockEvents; ++ch) {
                    if ((held_notes_[key] & (1U << ch)) == 0U) {
                        continue;
                    }
                    clap_event_note_t& off = rt_events_[rt_event_count_++].note;
                    off = {};
                    off.header.size = sizeof(clap_event_note_t);
                    off.header.time = std::min(nev.sample_offset, nframes - 1);
                    off.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                    off.header.type = CLAP_EVENT_NOTE_OFF;
                    off.note_id = -1;
                    off.port_index = 0;
                    off.channel = static_cast<std::int16_t>(ch);
                    off.key = static_cast<std::int16_t>(key);
                    off.velocity = 0.0;
                    held_notes_[key] = static_cast<std::uint16_t>(held_notes_[key] & ~(1U << ch));
                }
            }
            held_notes_.fill(0);
            if (rt_event_count_ < kMaxBlockEvents) {
                clap_event_midi_t& mev = rt_events_[rt_event_count_++].midi;
                mev = {};
                mev.header.size = sizeof(clap_event_midi_t);
                mev.header.time = std::min(nev.sample_offset, nframes - 1);
                mev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                mev.header.type = CLAP_EVENT_MIDI;
                mev.port_index = 0;
                mev.data[0] = 0xB0U;
                mev.data[1] = 123U; // all notes off
                mev.data[2] = 0U;
            }
            continue;
        }
        if (nev.key < 128U && nev.channel < 16U) {
            if (nev.type == audio::NoteEventType::NoteOn && nev.velocity > 0.0F) {
                held_notes_[nev.key] = static_cast<std::uint16_t>(held_notes_[nev.key] | (1U << nev.channel));
            } else {
                held_notes_[nev.key] = static_cast<std::uint16_t>(held_notes_[nev.key] & ~(1U << nev.channel));
            }
        }
        clap_event_note_t& cev = rt_events_[rt_event_count_++].note;
        cev = {};
        cev.header.size = sizeof(clap_event_note_t);
        cev.header.time = std::min(nev.sample_offset, nframes - 1);
        cev.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        if (nev.type == audio::NoteEventType::NoteOn && nev.velocity > 0.0F) {
            cev.header.type = CLAP_EVENT_NOTE_ON;
            cev.velocity = static_cast<double>(nev.velocity);
        } else {
            cev.header.type = CLAP_EVENT_NOTE_OFF;
            cev.velocity = 0.0;
        }
        cev.note_id = -1;
        cev.port_index = 0;
        cev.channel = static_cast<std::int16_t>(nev.channel);
        cev.key = static_cast<std::int16_t>(nev.key);
    }

    clap_input_events_t in_events{};
    in_events.ctx = this;
    in_events.size = [](const clap_input_events_t* list) noexcept -> std::uint32_t {
        return static_cast<const ClapHost*>(list->ctx)->rt_event_count_;
    };
    in_events.get = [](const clap_input_events_t* list,
                       std::uint32_t index) noexcept -> const clap_event_header_t* {
        const auto* self = static_cast<const ClapHost*>(list->ctx);
        if (index < self->rt_event_count_) {
            return &self->rt_events_[index].header;
        }
        return nullptr;
    };

    clap_output_events_t out_events{};
    out_events.ctx = this;
    out_events.try_push = [](const clap_output_events_t* /*list*/,
                             const clap_event_header_t* /*event*/) noexcept -> bool {
        return true;
    };

    for (std::uint32_t index = 0; index < audio_inputs_.count; ++index) {
        auto& port = audio_inputs_.buffers[index];
        const float* left = nullptr;
        const float* right = nullptr;
        if (index == 0) {
            left = ctx.in_l != nullptr ? ctx.in_l : ctx.out_l;
            right = ctx.in_r != nullptr ? ctx.in_r : ctx.out_r;
        } else if (index == sidechain_port_) {
            left = ctx.sidechain_l;
            right = ctx.sidechain_r;
        }
        port.constant_mask = 0;
        if (left == nullptr || right == nullptr) {
            for (std::uint32_t ch = 0; ch < port.channel_count; ++ch) {
                std::fill_n(port.data32[ch], nframes, 0.0F);
            }
        } else if (port.channel_count == 1) {
            for (std::uint32_t frame = 0; frame < nframes; ++frame) {
                port.data32[0][frame] = 0.5F * left[frame] + 0.5F * right[frame];
            }
        } else {
            std::copy_n(left, nframes, port.data32[0]);
            std::copy_n(right, nframes, port.data32[1]);
            for (std::uint32_t ch = 2; ch < port.channel_count; ++ch) {
                std::fill_n(port.data32[ch], nframes, 0.0F);
            }
        }
    }
    for (std::uint32_t index = 0; index < audio_outputs_.count; ++index) {
        audio_outputs_.buffers[index].constant_mask = 0;
    }
    if (audio_outputs_.count != 0) {
        auto& main = audio_outputs_.buffers[0];
        main.data32[0] = ctx.out_l;
        if (main.channel_count >= 2) {
            main.data32[1] = ctx.out_r;
        }
    }

    clap_event_transport_t tp{};
    tp.header.size = sizeof(clap_event_transport_t);
    tp.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    tp.header.type = CLAP_EVENT_TRANSPORT;
    tp.flags = CLAP_TRANSPORT_HAS_TEMPO;
    tp.tempo = ctx.bpm;

    clap_process_t proc{};
    proc.steady_time = steady_time_;
    proc.frames_count = nframes;
    proc.transport = &tp;
    proc.audio_inputs = audio_inputs_.count != 0 ? audio_inputs_.buffers.data() : nullptr;
    proc.audio_inputs_count = audio_inputs_.count;
    proc.audio_outputs = audio_outputs_.count != 0 ? audio_outputs_.buffers.data() : nullptr;
    proc.audio_outputs_count = audio_outputs_.count;
    proc.in_events = &in_events;
    proc.out_events = &out_events;

    plugin_->process(plugin_, &proc);
    if (audio_outputs_.count != 0 && audio_outputs_.buffers[0].channel_count == 1 && ctx.out_l != ctx.out_r) {
        std::copy_n(ctx.out_l, nframes, ctx.out_r);
    }
    steady_time_ += nframes;
}

std::size_t ClapHost::save_state_to_buffer(std::uint8_t* dst,
                                           std::size_t capacity) const noexcept {
    if (plugin_ == nullptr || ext_state_ == nullptr || ext_state_->save == nullptr) {
        return 0;
    }
    BufferWriteStream writer{dst, capacity, 0};
    clap_ostream_t stream{};
    stream.ctx = &writer;
    stream.write = &BufferWriteStream::write_cb;
    if (!ext_state_->save(plugin_, &stream)) {
        return 0;
    }
    return writer.written;
}

bool ClapHost::load_state_from_buffer(const std::uint8_t* src, std::size_t size) noexcept {
    if (plugin_ == nullptr || ext_state_ == nullptr || ext_state_->load == nullptr ||
        src == nullptr || size == 0) {
        return false;
    }
    BufferReadStream reader{src, size, 0};
    clap_istream_t stream{};
    stream.ctx = &reader;
    stream.read = &BufferReadStream::read_cb;
    const bool ok = ext_state_->load(plugin_, &stream);
    if (ok) {
        cache_parameters();
    }
    return ok;
}

bool ClapHost::has_gui() const noexcept {
    if (plugin_ == nullptr || ext_gui_ == nullptr || ext_gui_->is_api_supported == nullptr) {
        return false;
    }
    return ext_gui_->is_api_supported(plugin_, CLAP_WINDOW_API_X11, false);
}

bool ClapHost::attach_gui_x11(unsigned long parent_x11_window_id, std::uint32_t& width_out,
                              std::uint32_t& height_out) noexcept {
    if (!has_gui()) {
        return false;
    }
    detach_gui();
    if (!ext_gui_->create(plugin_, CLAP_WINDOW_API_X11, false)) {
        return false;
    }
    gui_created_ = true;

    if (ext_gui_->set_scale != nullptr) {
        ext_gui_->set_scale(plugin_, 1.0);
    }

    std::uint32_t w = 640;
    std::uint32_t h = 400;
    if (ext_gui_->get_size != nullptr) {
        ext_gui_->get_size(plugin_, &w, &h);
    }
    width_out = std::max(160U, w);
    height_out = std::max(120U, h);

    clap_window_t win{};
    win.api = CLAP_WINDOW_API_X11;
    win.x11 = parent_x11_window_id;
    if (!ext_gui_->set_parent(plugin_, &win)) {
        detach_gui();
        return false;
    }
    if (ext_gui_->show != nullptr) {
        ext_gui_->show(plugin_);
    }
    return true;
}

void ClapHost::detach_gui() noexcept {
    if (plugin_ != nullptr && ext_gui_ != nullptr && gui_created_) {
        if (ext_gui_->hide != nullptr) {
            ext_gui_->hide(plugin_);
        }
        if (ext_gui_->destroy != nullptr) {
            ext_gui_->destroy(plugin_);
        }
        gui_created_ = false;
    }
}

void ClapHost::resize_gui(std::uint32_t width, std::uint32_t height) noexcept {
    if (plugin_ != nullptr && ext_gui_ != nullptr && gui_created_ && ext_gui_->set_size != nullptr) {
        std::uint32_t w = width;
        std::uint32_t h = height;
        if (ext_gui_->adjust_size != nullptr) {
            ext_gui_->adjust_size(plugin_, &w, &h);
        }
        ext_gui_->set_size(plugin_, w, h);
    }
}

// -------------------------------------------------------------------------------------------------
// CLAP Host Extension Callbacks (SPEC PL-5)
// -------------------------------------------------------------------------------------------------

const void* ClapHost::host_get_extension(const clap_host_t* host, const char* ext_id) noexcept {
    if (host == nullptr || ext_id == nullptr) {
        return nullptr;
    }
    const auto* self = static_cast<const ClapHost*>(host->host_data);
    if (self == nullptr) {
        return nullptr;
    }
    const std::string_view id(ext_id);
    if (id == CLAP_EXT_TIMER_SUPPORT) {
        return &self->host_timer_ext_;
    }
    if (id == CLAP_EXT_POSIX_FD_SUPPORT) {
        return &self->host_fd_ext_;
    }
    if (id == CLAP_EXT_LATENCY) {
        return &self->host_latency_ext_;
    }
    return nullptr;
}

void ClapHost::host_latency_changed(const clap_host_t* host) noexcept {
    if (host != nullptr) {
        if (auto* self = static_cast<ClapHost*>(host->host_data)) {
            self->latency_dirty_.store(true, std::memory_order_release);
        }
    }
}

void ClapHost::refresh_latency() noexcept {
    if (on_main_thread_outside_audio() && callback_requested_.exchange(false, std::memory_order_acq_rel) &&
        plugin_ != nullptr && plugin_->on_main_thread != nullptr) {
        plugin_->on_main_thread(plugin_);
    }
    if (ext_latency_ == nullptr || ext_latency_->get == nullptr || plugin_ == nullptr) {
        return;
    }
    if (latency_dirty_.exchange(false, std::memory_order_acq_rel)) {
        latency_.store(ext_latency_->get(plugin_), std::memory_order_release);
    }
}

void ClapHost::host_request_restart(const clap_host_t* /*host*/) noexcept {}
void ClapHost::host_request_process(const clap_host_t* /*host*/) noexcept {}
void ClapHost::host_request_callback(const clap_host_t* host) noexcept {
    if (host == nullptr) {
        return;
    }
    auto* self = static_cast<ClapHost*>(host->host_data);
    if (self == nullptr || self->plugin_ == nullptr || self->plugin_->on_main_thread == nullptr) {
        return;
    }
    // The plugin may ask from any thread, the audio one included: never run it there.
    if (on_main_thread_outside_audio()) {
        self->plugin_->on_main_thread(self->plugin_);
    } else {
        self->callback_requested_.store(true, std::memory_order_release);
    }
}

bool ClapHost::host_register_timer(const clap_host_t* host, std::uint32_t period_ms,
                                   clap_id* timer_id) noexcept {
    if (host == nullptr || timer_id == nullptr) {
        return false;
    }
    auto* self = static_cast<ClapHost*>(host->host_data);
    if (self == nullptr || self->registered_timer_count_ >= self->registered_timers_.size()) {
        return false;
    }
    std::uint32_t id = 0;
    const bool ok = PluginEventLoop::instance().register_timer(
        period_ms,
        [self](std::uint32_t tid) {
            if (self->plugin_ != nullptr && self->ext_timer_ != nullptr &&
                self->ext_timer_->on_timer != nullptr) {
                self->ext_timer_->on_timer(self->plugin_, tid);
            }
        },
        id);
    if (ok) {
        *timer_id = id;
        self->registered_timers_[self->registered_timer_count_++] = id;
    }
    return ok;
}

bool ClapHost::host_unregister_timer(const clap_host_t* host, clap_id timer_id) noexcept {
    if (host == nullptr) {
        return false;
    }
    auto* self = static_cast<ClapHost*>(host->host_data);
    if (self != nullptr) {
        for (std::size_t i = 0; i < self->registered_timer_count_; ++i) {
            if (self->registered_timers_[i] == timer_id) {
                self->registered_timers_[i] =
                    self->registered_timers_[--self->registered_timer_count_];
                break;
            }
        }
    }
    return PluginEventLoop::instance().unregister_timer(timer_id);
}

bool ClapHost::host_register_fd(const clap_host_t* host, int fd,
                                clap_posix_fd_flags_t flags) noexcept {
    if (host == nullptr || fd < 0) {
        return false;
    }
    auto* self = static_cast<ClapHost*>(host->host_data);
    if (self == nullptr || self->registered_fd_count_ >= self->registered_fds_.size()) {
        return false;
    }
    const bool ok = PluginEventLoop::instance().register_fd(
        fd, flags, [self](int ready_fd, std::uint32_t revents) {
            if (self->plugin_ != nullptr && self->ext_fd_ != nullptr &&
                self->ext_fd_->on_fd != nullptr) {
                self->ext_fd_->on_fd(self->plugin_, ready_fd, revents);
            }
        });
    if (ok) {
        self->registered_fds_[self->registered_fd_count_++] = fd;
    }
    return ok;
}

bool ClapHost::host_modify_fd(const clap_host_t* /*host*/, int fd,
                              clap_posix_fd_flags_t flags) noexcept {
    return PluginEventLoop::instance().modify_fd(fd, flags);
}

bool ClapHost::host_unregister_fd(const clap_host_t* host, int fd) noexcept {
    if (host != nullptr) {
        auto* self = static_cast<ClapHost*>(host->host_data);
        if (self != nullptr) {
            for (std::size_t i = 0; i < self->registered_fd_count_; ++i) {
                if (self->registered_fds_[i] == fd) {
                    self->registered_fds_[i] =
                        self->registered_fds_[--self->registered_fd_count_];
                    break;
                }
            }
        }
    }
    return PluginEventLoop::instance().unregister_fd(fd);
}

} // namespace baccan::plugins

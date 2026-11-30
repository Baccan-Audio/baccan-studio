#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>
#include <numbers>
#include <utility>

namespace {

struct DummyClapStateBlob {
    std::uint32_t magic{0x434C4150U}; // "CLAP"
    double        gain{0.8};
    double        tone{0.5};
    std::uint32_t preset_tag{42U};
};

struct DummyClapInstance {
    clap_plugin_t        plugin{};
    const clap_host_t*   host{nullptr};
    double               sample_rate{48000.0};
    double               gain{0.8};
    double               tone{0.5};
    std::uint32_t        preset_tag{42U};
    bool                 note_active{false};
    std::uint8_t         active_key{60};
    std::array<bool, 128> held{}; ///< keys currently held (a note-off for one key must not end the others)
    double               phase{0.0};
    bool                 gui_open{false};
    unsigned long        x11_window{0};
    std::uint32_t        gui_width{520};
    std::uint32_t        gui_height{340};
    clap_id              timer_id{0};
    bool                 timer_registered{false};
    std::uint32_t        timer_ticks{0};
};

constexpr const char* const kFeatures[] = {
    CLAP_PLUGIN_FEATURE_INSTRUMENT,
    CLAP_PLUGIN_FEATURE_SYNTHESIZER,
    CLAP_PLUGIN_FEATURE_STEREO,
    nullptr,
};

constexpr clap_plugin_descriptor_t kDescriptor = {
    .clap_version = CLAP_VERSION,
    .id           = "org.baccan.test.clap_synth",
    .name         = "Baccan Test CLAP Synth",
    .vendor       = "Baccan Test Suite",
    .url          = "https://github.com/daino-selvatico/baccan-studio",
    .manual_url   = "",
    .support_url  = "",
    .version      = "1.0.0",
    .description  = "Synthetic CLAP instrument for M4 automated tests",
    .features     = kFeatures,
};

// ---- Params extension -------------------------------------------------------

std::uint32_t params_count(const clap_plugin_t* /*plugin*/) noexcept {
    return 2U;
}

bool params_get_info(
    const clap_plugin_t* /*plugin*/,
    std::uint32_t        param_index,
    clap_param_info_t*   param_info) noexcept {
    if (param_info == nullptr || param_index >= 2U) {
        return false;
    }
    *param_info = {};
    param_info->id    = param_index;
    param_info->flags = CLAP_PARAM_IS_AUTOMATABLE;
    if (param_index == 0U) {
        std::snprintf(param_info->name, sizeof(param_info->name), "%s", "Gain");
        param_info->min_value     = 0.0;
        param_info->max_value     = 1.0;
        param_info->default_value = 0.8;
    } else {
        std::snprintf(param_info->name, sizeof(param_info->name), "%s", "Tone");
        param_info->min_value     = 100.0;
        param_info->max_value     = 1100.0;
        param_info->default_value = 600.0;
    }
    return true;
}

bool params_get_value(
    const clap_plugin_t* plugin,
    clap_id              param_id,
    double*              out_value) noexcept {
    const auto* self = static_cast<const DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr || out_value == nullptr) {
        return false;
    }
    if (param_id == 0U) {
        *out_value = self->gain;
        return true;
    }
    if (param_id == 1U) {
        *out_value = 100.0 + self->tone * 1000.0;
        return true;
    }
    return false;
}

bool params_value_to_text(
    const clap_plugin_t* /*plugin*/,
    clap_id              param_id,
    double               value,
    char*                out_buffer,
    std::uint32_t        out_buffer_capacity) noexcept {
    if (out_buffer == nullptr || out_buffer_capacity == 0U) {
        return false;
    }
    if (param_id == 0U) {
        std::snprintf(out_buffer, out_buffer_capacity, "%.2f", value);
        return true;
    }
    if (param_id == 1U) {
        std::snprintf(out_buffer, out_buffer_capacity, "%.0f Hz", value);
        return true;
    }
    return false;
}

bool params_text_to_value(
    const clap_plugin_t* /*plugin*/,
    clap_id              /*param_id*/,
    const char*          /*param_value_text*/,
    double*              /*out_value*/) noexcept {
    return false;
}

void params_flush(
    const clap_plugin_t*        plugin,
    const clap_input_events_t*  in,
    const clap_output_events_t* /*out*/) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr || in == nullptr || in->size == nullptr || in->get == nullptr) {
        return;
    }
    const std::uint32_t n = in->size(in);
    for (std::uint32_t i = 0; i < n; ++i) {
        const clap_event_header_t* hdr = in->get(in, i);
        if (hdr != nullptr && hdr->space_id == CLAP_CORE_EVENT_SPACE_ID &&
            hdr->type == CLAP_EVENT_PARAM_VALUE) {
            const auto* pev = reinterpret_cast<const clap_event_param_value_t*>(hdr);
            if (pev->param_id == 0U) {
                self->gain = pev->value;
            } else if (pev->param_id == 1U) {
                self->tone = (pev->value - 100.0) / 1000.0;
            }
        }
    }
}

constexpr clap_plugin_params_t kExtParams = {
    .count         = params_count,
    .get_info      = params_get_info,
    .get_value     = params_get_value,
    .value_to_text = params_value_to_text,
    .text_to_value = params_text_to_value,
    .flush         = params_flush,
};

// ---- State extension --------------------------------------------------------

bool state_save(const clap_plugin_t* plugin, const clap_ostream_t* stream) noexcept {
    // Stall tests: BACCAN_TEST_PLUGIN_STATE_DELAY_MS makes reading the state slow, as a bridged
    // Windows plugin answering over Wine is.
    if (const char* ms = std::getenv("BACCAN_TEST_PLUGIN_STATE_DELAY_MS"); ms != nullptr && *ms != '\0') {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(ms)));
    }
    const auto* self = static_cast<const DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr || stream == nullptr || stream->write == nullptr) {
        return false;
    }
    DummyClapStateBlob blob{};
    blob.magic      = 0x434C4150U;
    blob.gain       = self->gain;
    blob.tone       = self->tone;
    blob.preset_tag = self->preset_tag;
    const auto written = stream->write(stream, &blob, sizeof(blob));
    return std::cmp_equal(written, sizeof(blob));
}

bool state_load(const clap_plugin_t* plugin, const clap_istream_t* stream) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr || stream == nullptr || stream->read == nullptr) {
        return false;
    }
    DummyClapStateBlob blob{};
    const auto read_bytes = stream->read(stream, &blob, sizeof(blob));
    if (!std::cmp_equal(read_bytes, sizeof(blob)) || blob.magic != 0x434C4150U) {
        return false;
    }
    self->gain       = blob.gain;
    self->tone       = blob.tone;
    self->preset_tag = blob.preset_tag;
    return true;
}

constexpr clap_plugin_state_t kExtState = {
    .save = state_save,
    .load = state_load,
};

// ---- GUI extension (X11) ----------------------------------------------------

bool gui_is_api_supported(
    const clap_plugin_t* /*plugin*/,
    const char*          api,
    bool                 is_floating) noexcept {
    return !is_floating && api != nullptr && std::strcmp(api, CLAP_WINDOW_API_X11) == 0;
}

bool gui_get_preferred_api(
    const clap_plugin_t* /*plugin*/,
    const char**         api,
    bool*                is_floating) noexcept {
    if (api == nullptr || is_floating == nullptr) {
        return false;
    }
    *api         = CLAP_WINDOW_API_X11;
    *is_floating = false;
    return true;
}

bool gui_create(
    const clap_plugin_t* plugin,
    const char*          api,
    bool                 is_floating) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr || !gui_is_api_supported(plugin, api, is_floating)) {
        return false;
    }
    self->gui_open = true;
    if (self->host != nullptr && self->host->get_extension != nullptr && !self->timer_registered) {
        const auto* timer_ext = static_cast<const clap_host_timer_support_t*>(
            self->host->get_extension(self->host, CLAP_EXT_TIMER_SUPPORT));
        if (timer_ext != nullptr && timer_ext->register_timer != nullptr) {
            self->timer_registered =
                timer_ext->register_timer(self->host, 10U, &self->timer_id);
        }
    }
    return true;
}

void gui_destroy(const clap_plugin_t* plugin) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr) {
        return;
    }
    if (self->timer_registered && self->host != nullptr && self->host->get_extension != nullptr) {
        const auto* timer_ext = static_cast<const clap_host_timer_support_t*>(
            self->host->get_extension(self->host, CLAP_EXT_TIMER_SUPPORT));
        if (timer_ext != nullptr && timer_ext->unregister_timer != nullptr) {
            (void)timer_ext->unregister_timer(self->host, self->timer_id);
        }
        self->timer_registered = false;
    }
    self->gui_open   = false;
    self->x11_window = 0;
}

bool gui_set_scale(const clap_plugin_t* /*plugin*/, double /*scale*/) noexcept {
    return true;
}

bool gui_get_size(
    const clap_plugin_t* plugin,
    std::uint32_t*       width,
    std::uint32_t*       height) noexcept {
    const auto* self = static_cast<const DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr || width == nullptr || height == nullptr) {
        return false;
    }
    *width  = self->gui_width;
    *height = self->gui_height;
    return true;
}

bool gui_can_resize(const clap_plugin_t* /*plugin*/) noexcept {
    return true;
}

bool gui_get_resize_hints(
    const clap_plugin_t*     /*plugin*/,
    clap_gui_resize_hints_t* /*hints*/) noexcept {
    return false;
}

bool gui_adjust_size(
    const clap_plugin_t* /*plugin*/,
    std::uint32_t*       /*width*/,
    std::uint32_t*       /*height*/) noexcept {
    return true;
}

bool gui_set_size(
    const clap_plugin_t* plugin,
    std::uint32_t        width,
    std::uint32_t        height) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr) {
        return false;
    }
    self->gui_width  = width;
    self->gui_height = height;
    return true;
}

bool gui_set_parent(
    const clap_plugin_t* plugin,
    const clap_window_t* window) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr || window == nullptr) {
        return false;
    }
    self->x11_window = window->x11;
    return self->x11_window != 0UL;
}

bool gui_set_transient(
    const clap_plugin_t* /*plugin*/,
    const clap_window_t* /*window*/) noexcept {
    return false;
}

void gui_suggest_title(const clap_plugin_t* /*plugin*/, const char* /*title*/) noexcept {}

bool gui_show(const clap_plugin_t* plugin) noexcept {
    const auto* self = static_cast<const DummyClapInstance*>(plugin->plugin_data);
    return self != nullptr && self->gui_open;
}

bool gui_hide(const clap_plugin_t* /*plugin*/) noexcept {
    return true;
}

constexpr clap_plugin_gui_t kExtGui = {
    .is_api_supported  = gui_is_api_supported,
    .get_preferred_api = gui_get_preferred_api,
    .create            = gui_create,
    .destroy           = gui_destroy,
    .set_scale         = gui_set_scale,
    .get_size          = gui_get_size,
    .can_resize        = gui_can_resize,
    .get_resize_hints  = gui_get_resize_hints,
    .adjust_size       = gui_adjust_size,
    .set_size          = gui_set_size,
    .set_parent        = gui_set_parent,
    .set_transient     = gui_set_transient,
    .suggest_title     = gui_suggest_title,
    .show              = gui_show,
    .hide              = gui_hide,
};

// ---- Timer support ----------------------------------------------------------

void timer_on_timer(const clap_plugin_t* plugin, clap_id /*timer_id*/) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    if (self != nullptr) {
        ++self->timer_ticks;
    }
}

constexpr clap_plugin_timer_support_t kExtTimer = {
    .on_timer = timer_on_timer,
};

// ---- Core plugin callbacks --------------------------------------------------

bool plugin_init(const clap_plugin_t* /*plugin*/) noexcept {
    return true;
}

void plugin_destroy(const clap_plugin_t* plugin) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    delete self;
}

bool plugin_activate(
    const clap_plugin_t* plugin,
    double               sample_rate,
    std::uint32_t        /*min_frames_count*/,
    std::uint32_t        /*max_frames_count*/) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr) {
        return false;
    }
    self->sample_rate = (sample_rate > 1000.0) ? sample_rate : 48000.0;
    return true;
}

void plugin_deactivate(const clap_plugin_t* /*plugin*/) noexcept {}

bool plugin_start_processing(const clap_plugin_t* /*plugin*/) noexcept {
    return true;
}

void plugin_stop_processing(const clap_plugin_t* /*plugin*/) noexcept {}

void plugin_reset(const clap_plugin_t* plugin) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    if (self != nullptr) {
        self->note_active = false;
        self->held.fill(false);
        self->phase       = 0.0;
    }
}

clap_process_status plugin_process(
    const clap_plugin_t*  plugin,
    const clap_process_t* process) noexcept {
    auto* self = static_cast<DummyClapInstance*>(plugin->plugin_data);
    if (self == nullptr || process == nullptr || process->audio_outputs_count == 0U) {
        return CLAP_PROCESS_ERROR;
    }

    if (process->in_events != nullptr && process->in_events->size != nullptr &&
        process->in_events->get != nullptr) {
        const std::uint32_t ev_count = process->in_events->size(process->in_events);
        for (std::uint32_t i = 0; i < ev_count; ++i) {
            const clap_event_header_t* hdr = process->in_events->get(process->in_events, i);
            if (hdr == nullptr || hdr->space_id != CLAP_CORE_EVENT_SPACE_ID) {
                continue;
            }
            if (hdr->type == CLAP_EVENT_NOTE_ON) {
                const auto* nev = reinterpret_cast<const clap_event_note_t*>(hdr);
                self->active_key  = static_cast<std::uint8_t>(nev->key);
                if (nev->key >= 0 && nev->key < 128) {
                    self->held[static_cast<std::size_t>(nev->key)] = true;
                }
                self->note_active = true;
            } else if (hdr->type == CLAP_EVENT_NOTE_OFF || hdr->type == CLAP_EVENT_NOTE_CHOKE) {
                const auto* nev = reinterpret_cast<const clap_event_note_t*>(hdr);
                if (nev->key < 0) {
                    self->held.fill(false); // wildcard: every note
                } else if (nev->key < 128) {
                    self->held[static_cast<std::size_t>(nev->key)] = false;
                }
                self->note_active = std::ranges::any_of(self->held, [](bool h) { return h; });
            } else if (hdr->type == CLAP_EVENT_PARAM_VALUE) {
                const auto* pev = reinterpret_cast<const clap_event_param_value_t*>(hdr);
                if (pev->param_id == 0U) {
                    self->gain = pev->value;
                } else if (pev->param_id == 1U) {
                    self->tone = (pev->value - 100.0) / 1000.0;
                }
            }
        }
    }

    float* out_l = process->audio_outputs[0].data32[0];
    float* out_r = (process->audio_outputs[0].channel_count > 1U)
                       ? process->audio_outputs[0].data32[1]
                       : out_l;
    const double freq = 100.0 + self->tone * 1000.0;
    const double inc  = (2.0 * std::numbers::pi * freq) / self->sample_rate;

    for (std::uint32_t f = 0; f < process->frames_count; ++f) {
        float s = 0.0F;
        if (self->note_active) {
            s = static_cast<float>(std::sin(self->phase) * self->gain);
            self->phase += inc;
        }
        out_l[f] = s;
        out_r[f] = s;
    }
    return CLAP_PROCESS_CONTINUE;
}

const void* plugin_get_extension(const clap_plugin_t* /*plugin*/, const char* id) noexcept {
    if (id == nullptr) {
        return nullptr;
    }
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
        return &kExtParams;
    }
    if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
        return &kExtState;
    }
    if (std::strcmp(id, CLAP_EXT_GUI) == 0) {
        return &kExtGui;
    }
    if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0) {
        return &kExtTimer;
    }
    return nullptr;
}

void plugin_on_main_thread(const clap_plugin_t* /*plugin*/) noexcept {}

// ---- Factory ----------------------------------------------------------------

std::uint32_t factory_get_plugin_count(const clap_plugin_factory_t* /*factory*/) noexcept {
    return 1U;
}

const clap_plugin_descriptor_t* factory_get_plugin_descriptor(
    const clap_plugin_factory_t* /*factory*/,
    std::uint32_t                index) noexcept {
    return (index == 0U) ? &kDescriptor : nullptr;
}

const clap_plugin_t* factory_create_plugin(
    const clap_plugin_factory_t* /*factory*/,
    const clap_host_t*           host,
    const char*                  plugin_id) noexcept {
    if (host == nullptr || plugin_id == nullptr ||
        std::strcmp(plugin_id, kDescriptor.id) != 0) {
        return nullptr;
    }
    // Stall tests: BACCAN_TEST_PLUGIN_CREATE_DELAY_MS makes every new instance slow to create.
    if (const char* ms = std::getenv("BACCAN_TEST_PLUGIN_CREATE_DELAY_MS"); ms != nullptr && *ms != '\0') {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(ms)));
    }
    auto* inst = new (std::nothrow) DummyClapInstance{};
    if (inst == nullptr) {
        return nullptr;
    }
    inst->host                    = host;
    inst->plugin.desc             = &kDescriptor;
    inst->plugin.plugin_data      = inst;
    inst->plugin.init             = plugin_init;
    inst->plugin.destroy          = plugin_destroy;
    inst->plugin.activate         = plugin_activate;
    inst->plugin.deactivate       = plugin_deactivate;
    inst->plugin.start_processing = plugin_start_processing;
    inst->plugin.stop_processing  = plugin_stop_processing;
    inst->plugin.reset            = plugin_reset;
    inst->plugin.process          = plugin_process;
    inst->plugin.get_extension    = plugin_get_extension;
    inst->plugin.on_main_thread   = plugin_on_main_thread;
    return &inst->plugin;
}

constexpr clap_plugin_factory_t kFactory = {
    .get_plugin_count      = factory_get_plugin_count,
    .get_plugin_descriptor = factory_get_plugin_descriptor,
    .create_plugin         = factory_create_plugin,
};

/// Stall tests: BACCAN_TEST_PLUGIN_DELAY_MS makes loading the binary (scan and instantiation) slow,
/// as a Windows plugin starting under Wine is.
bool entry_init(const char* /*plugin_path*/) noexcept {
    if (const char* ms = std::getenv("BACCAN_TEST_PLUGIN_DELAY_MS"); ms != nullptr && *ms != '\0') {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(ms)));
    }
    return true;
}

void entry_deinit() noexcept {}

const void* entry_get_factory(const char* factory_id) noexcept {
    if (factory_id != nullptr && std::strcmp(factory_id, CLAP_PLUGIN_FACTORY_ID) == 0) {
        return &kFactory;
    }
    return nullptr;
}

} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    .clap_version = CLAP_VERSION,
    .init         = entry_init,
    .deinit       = entry_deinit,
    .get_factory  = entry_get_factory,
};

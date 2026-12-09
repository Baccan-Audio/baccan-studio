// CLAP host test effect with a sidechain, extra auxiliary buses and 100 samples of latency.
// Out = in * 0.1 while the key (port 1) peaks above 0.5, else out = in. The result is delayed by
// kLatency samples. The unused auxiliary input must be silent and auxiliary outputs writable.
#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

constexpr uint32_t kLatency = 100;

struct Instance {
    clap_plugin_t plugin{};
    std::array<float, kLatency> ring_l{};
    std::array<float, kLatency> ring_r{};
    uint32_t pos = 0;
};

uint32_t latency_get(const clap_plugin_t*) { return kLatency; }
constexpr clap_plugin_latency_t kLatencyExt = {.get = latency_get};

constexpr const char* kFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr};

constexpr clap_plugin_descriptor_t kDesc = {
    .clap_version = CLAP_VERSION_INIT,
    .id = "org.baccan.test.clap_sidechain_fx",
    .name = "Test Sidechain FX",
    .vendor = "Baccan",
    .url = "",
    .manual_url = "",
    .support_url = "",
    .version = "1.0",
    .description = "Test",
    .features = kFeatures,
};

constexpr std::array<uint32_t, 3> kInputChannels{2, 2, 3};
constexpr std::array<uint32_t, 3> kOutputChannels{2, 1, 4};

uint32_t ports_count(const clap_plugin_t*, bool) { return 3; }

bool ports_get(const clap_plugin_t*, uint32_t index, bool is_input, clap_audio_port_info_t* info) {
    const auto& channels = is_input ? kInputChannels : kOutputChannels;
    if (info == nullptr || index >= channels.size()) {
        return false;
    }
    *info = {};
    info->id = is_input ? index : 10U + index;
    std::snprintf(info->name, sizeof(info->name), "%s %u", is_input ? "Input" : "Output", index);
    info->flags = index == 0U ? static_cast<uint32_t>(CLAP_AUDIO_PORT_IS_MAIN) : 0U;
    info->channel_count = channels[index];
    info->port_type = info->channel_count == 2U ? CLAP_PORT_STEREO : nullptr;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}

constexpr clap_plugin_audio_ports_t kPorts = {.count = ports_count, .get = ports_get};

bool p_init(const clap_plugin_t*) { return true; }
void p_destroy(const clap_plugin_t* plug) { delete static_cast<Instance*>(plug->plugin_data); }
bool p_activate(const clap_plugin_t*, double, uint32_t, uint32_t) { return true; }
void p_deactivate(const clap_plugin_t*) {}
bool p_start(const clap_plugin_t*) { return true; }
void p_stop(const clap_plugin_t*) {}
void p_reset(const clap_plugin_t*) {}
void p_main(const clap_plugin_t*) {}
const void* p_ext(const clap_plugin_t*, const char* id) {
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
        return &kPorts;
    }
    return std::strcmp(id, CLAP_EXT_LATENCY) == 0 ? &kLatencyExt : nullptr;
}

clap_process_status p_process(const clap_plugin_t* plug, const clap_process_t* p) {
    auto* self = static_cast<Instance*>(plug->plugin_data);
    const auto correct_layout = [](const clap_audio_buffer_t* ports, uint32_t count, const auto& channels) {
        if (ports == nullptr || count != channels.size()) {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            if (ports[i].channel_count != channels[i] || ports[i].data32 == nullptr) {
                return false;
            }
            for (uint32_t ch = 0; ch < channels[i]; ++ch) {
                if (ports[i].data32[ch] == nullptr) {
                    return false;
                }
            }
        }
        return true;
    };
    if (!correct_layout(p->audio_inputs, p->audio_inputs_count, kInputChannels) ||
        !correct_layout(p->audio_outputs, p->audio_outputs_count, kOutputChannels)) {
        return CLAP_PROCESS_ERROR;
    }
    const clap_audio_buffer_t& out = p->audio_outputs[0];
    const clap_audio_buffer_t& in = p->audio_inputs[0];
    for (uint32_t i = 0; i < p->frames_count; ++i) {
        for (uint32_t ch = 0; ch < kInputChannels[2]; ++ch) {
            if (p->audio_inputs[2].data32[ch][i] != 0.0F) {
                return CLAP_PROCESS_ERROR;
            }
        }
        const float key = std::max(std::fabs(p->audio_inputs[1].data32[0][i]),
                                  std::fabs(p->audio_inputs[1].data32[1][i]));
        const float gain = key > 0.5F ? 0.1F : 1.0F;
        const float l = in.data32[0][i] * gain;
        const float r = in.data32[1][i] * gain;
        out.data32[0][i] = self->ring_l[self->pos];
        out.data32[1][i] = self->ring_r[self->pos];
        self->ring_l[self->pos] = l;
        self->ring_r[self->pos] = r;
        self->pos = (self->pos + 1U) % kLatency;
    }
    for (uint32_t port = 1; port < p->audio_outputs_count; ++port) {
        for (uint32_t ch = 0; ch < kOutputChannels[port]; ++ch) {
            std::fill_n(p->audio_outputs[port].data32[ch], p->frames_count, 0.25F);
        }
    }
    return CLAP_PROCESS_CONTINUE;
}

uint32_t f_count(const clap_plugin_factory_t*) { return 1U; }
const clap_plugin_descriptor_t* f_desc(const clap_plugin_factory_t*, uint32_t i) {
    return i == 0U ? &kDesc : nullptr;
}
const clap_plugin_t* f_create(const clap_plugin_factory_t*, const clap_host_t*, const char* id) {
    if (std::strcmp(id, kDesc.id) != 0) {
        return nullptr;
    }
    auto* inst = new Instance{};
    clap_plugin_t* plug = &inst->plugin;
    plug->plugin_data = inst;
    plug->desc = &kDesc;
    plug->init = p_init;
    plug->destroy = p_destroy;
    plug->activate = p_activate;
    plug->deactivate = p_deactivate;
    plug->start_processing = p_start;
    plug->stop_processing = p_stop;
    plug->reset = p_reset;
    plug->process = p_process;
    plug->get_extension = p_ext;
    plug->on_main_thread = p_main;
    return plug;
}

constexpr clap_plugin_factory_t kFactory = {f_count, f_desc, f_create};

bool e_init(const char*) { return true; }
void e_deinit() {}
const void* e_factory(const char* id) {
    return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr;
}

} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {CLAP_VERSION_INIT, e_init, e_deinit,
                                                              e_factory};

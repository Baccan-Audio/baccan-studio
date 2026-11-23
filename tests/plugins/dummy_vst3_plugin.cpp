#include "plugins/vst3_abi.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <utility>

// NOLINTBEGIN(readability-identifier-naming)

namespace {

using namespace baccan::plugins::vst3;

#if defined(BACCAN_TEST_YABRIDGE_MARKER)
extern "C" __attribute__((used)) const char kYabridgeMarker[] =
    "libyabridge-vst3.so yabridge_version_test_marker";
constexpr auto kTestVst3Cid =
    make_tuid(0xBACCAA02U, 0x11223344U, 0x55667788U, 0x99AABBCCU);
constexpr const char* kTestVst3Name = "Baccan Yabridge Test Synth";
#else
constexpr auto kTestVst3Cid =
    make_tuid(0xBACCAA01U, 0x11223344U, 0x55667788U, 0x99AABBCCU);
constexpr const char* kTestVst3Name = "Baccan Native VST3 Synth";
#endif

struct DummyVst3StateBlob {
    std::uint32_t magic{0x56535433U}; // "VST3"
    double        gain{0.75};
    double        color{0.5};
    std::uint32_t patch_id{99U};
};

void ascii_to_utf16(const char* src, char16* dst, std::size_t cap) noexcept {
    if (cap == 0) {
        return;
    }
    std::size_t i = 0;
    while (src != nullptr && src[i] != '\0' && (i + 1) < cap) {
        dst[i] = static_cast<char16>(static_cast<unsigned char>(src[i]));
        ++i;
    }
    dst[i] = 0;
}

class DummyPlugView final : public IPlugView {
public:
    tresult queryInterface(const TUID iid, void** obj) override {
        if (obj == nullptr) {
            return kInvalidArgument;
        }
        if (tuid_equal(iid, kFUnknownIid) || tuid_equal(iid, kIPlugViewIid)) {
            addRef();
            *obj = static_cast<IPlugView*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }

    uint32 addRef() override { return ++ref_count_; }
    uint32 release() override {
        const uint32 r = --ref_count_;
        if (r == 0U) {
            delete this;
        }
        return r;
    }

    tresult isPlatformTypeSupported(const char* type) override {
        if (type != nullptr && std::strcmp(type, kPlatformTypeX11EmbedWindowID) == 0) {
            return kResultOk;
        }
        return kResultFalse;
    }

    tresult attached(void* parent, const char* type) override {
        if (isPlatformTypeSupported(type) != kResultOk || parent == nullptr) {
            return kResultFalse;
        }
        x11_window_ = reinterpret_cast<unsigned long>(parent);
        attached_   = true;
        return kResultOk;
    }

    tresult removed() override {
        attached_   = false;
        x11_window_ = 0;
        return kResultOk;
    }

    tresult onWheel(float /*distance*/) override { return kResultOk; }
    tresult onKeyDown(char16 /*key*/, int16 /*key_code*/, int16 /*modifiers*/) override {
        return kResultOk;
    }
    tresult onKeyUp(char16 /*key*/, int16 /*key_code*/, int16 /*modifiers*/) override {
        return kResultOk;
    }

    tresult getSize(ViewRect* size) override {
        if (size == nullptr) {
            return kInvalidArgument;
        }
        *size = rect_;
        return kResultOk;
    }

    tresult onSize(ViewRect* new_size) override {
        if (new_size == nullptr) {
            return kInvalidArgument;
        }
        rect_ = *new_size;
        return kResultOk;
    }

    tresult onFocus(TBool /*state*/) override { return kResultOk; }
    tresult setFrame(IPlugFrame* frame) override {
        frame_ = frame;
        return kResultOk;
    }
    tresult canResize() override { return kResultTrue; }
    tresult checkSizeConstraint(ViewRect* /*rect*/) override { return kResultOk; }

private:
    std::atomic<uint32> ref_count_{1};
    ViewRect            rect_{0, 0, 560, 360};
    IPlugFrame*         frame_{nullptr};
    bool                attached_{false};
    unsigned long       x11_window_{0};
};

// Single-object VST3 Component + AudioProcessor + EditController
class DummyVst3Plugin final : public IComponent, public IAudioProcessor, public IEditController,
                              public IMidiMapping {
public:
    tresult queryInterface(const TUID iid, void** obj) override {
        if (obj == nullptr) {
            return kInvalidArgument;
        }
        if (tuid_equal(iid, kFUnknownIid) || tuid_equal(iid, kIComponentIid)) {
            addRef();
            *obj = static_cast<IComponent*>(this);
            return kResultOk;
        }
        if (tuid_equal(iid, kIAudioProcessorIid)) {
            addRef();
            *obj = static_cast<IAudioProcessor*>(this);
            return kResultOk;
        }
        if (tuid_equal(iid, kIEditControllerIid)) {
            addRef();
            *obj = static_cast<IEditController*>(this);
            return kResultOk;
        }
        if (tuid_equal(iid, kIMidiMappingIid)) {
            addRef();
            *obj = static_cast<IMidiMapping*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }

    // ---- IMidiMapping: mod wheel -> "color", sustain -> hidden 100, pitch bend -> hidden 101 ----
    tresult getMidiControllerAssignment(int32 /*bus*/, int16 /*channel*/, int16 controller,
                                        ParamID& id) override {
        if (controller == 1) {
            id = 1U;
            return kResultOk;
        }
        if (controller == 64) {
            id = 100U;
            return kResultOk;
        }
        if (controller == kMidiCtrlPitchBend) {
            id = 101U;
            return kResultOk;
        }
        return kResultFalse;
    }

    uint32 addRef() override { return ++ref_count_; }
    uint32 release() override {
        const uint32 r = --ref_count_;
        if (r == 0U) {
            delete this;
        }
        return r;
    }

    // ---- IPluginBase --------------------------------------------------------
    tresult initialize(FUnknown* /*context*/) override { return kResultOk; }
    tresult terminate() override { return kResultOk; }

    // ---- IComponent ---------------------------------------------------------
    tresult getControllerClassId(TUID /*class_id*/) override { return kNotImplemented; }
    tresult setIoMode(int32 /*mode*/) override { return kResultOk; }

    int32 getBusCount(int32 type, int32 dir) override {
        if (type == kAudio && dir == kOutput) {
            return 1;
        }
        if (type == kEvent && dir == kInput) {
            return 1;
        }
        return 0;
    }

    tresult getBusInfo(int32 type, int32 dir, int32 index, BusInfo& bus) override {
        if (index != 0) {
            return kInvalidArgument;
        }
        bus = {};
        bus.media_type    = type;
        bus.direction     = dir;
        bus.channel_count = (type == kAudio) ? 2 : 1;
        bus.bus_type      = kMain;
        ascii_to_utf16("Main", bus.name, 128);
        return kResultOk;
    }

    tresult getRoutingInfo(RoutingInfo& /*in_info*/, RoutingInfo& /*out_info*/) override {
        return kNotImplemented;
    }
    tresult activateBus(int32 /*type*/, int32 /*dir*/, int32 /*index*/, TBool /*state*/) override {
        return kResultOk;
    }
    tresult setActive(TBool /*state*/) override {
        phase_ = 0.0;
        return kResultOk;
    }

    tresult setState(IBStream* state) override {
        if (state == nullptr) {
            return kInvalidArgument;
        }
        DummyVst3StateBlob blob{};
        int32 num_read = 0;
        if (state->read(&blob, static_cast<int32>(sizeof(blob)), &num_read) != kResultOk ||
            !std::cmp_equal(num_read, sizeof(blob)) || blob.magic != 0x56535433U) {
            return kResultFalse;
        }
        gain_     = blob.gain;
        color_    = blob.color;
        patch_id_ = blob.patch_id;
        return kResultOk;
    }

    tresult getState(IBStream* state) override {
        if (state == nullptr) {
            return kInvalidArgument;
        }
        DummyVst3StateBlob blob{};
        blob.magic    = 0x56535433U;
        blob.gain     = gain_;
        blob.color    = color_;
        blob.patch_id = patch_id_;
        int32 num_written = 0;
        if (state->write(&blob, static_cast<int32>(sizeof(blob)), &num_written) != kResultOk ||
            !std::cmp_equal(num_written, sizeof(blob))) {
            return kResultFalse;
        }
        return kResultOk;
    }

    // ---- IAudioProcessor ----------------------------------------------------
    tresult setBusArrangements(
        SpeakerArrangement* /*inputs*/,
        int32               /*num_ins*/,
        SpeakerArrangement* /*outputs*/,
        int32               /*num_outs*/) override {
        return kResultOk;
    }

    tresult getBusArrangement(
        int32               /*dir*/,
        int32               /*index*/,
        SpeakerArrangement& arr) override {
        arr = 0x3U; // Stereo
        return kResultOk;
    }

    tresult canProcessSampleSize(int32 symbolic_sample_size) override {
        return (symbolic_sample_size == kSample32) ? kResultTrue : kResultFalse;
    }

    uint32 getLatencySamples() override { return 0; }

    tresult setupProcessing(ProcessSetup& setup) override {
        sample_rate_ = (setup.sample_rate > 1000.0) ? setup.sample_rate : 48000.0;
        return kResultOk;
    }

    tresult setProcessing(TBool /*state*/) override { return kResultOk; }

    tresult process(ProcessData& data) override {
        if (data.input_parameter_changes != nullptr) {
            const int32 nparams = data.input_parameter_changes->getParameterCount();
            for (int32 i = 0; i < nparams; ++i) {
                IParamValueQueue* q = data.input_parameter_changes->getParameterData(i);
                if (q == nullptr) {
                    continue;
                }
                const int32 pts = q->getPointCount();
                if (pts > 0) {
                    int32      offset = 0;
                    ParamValue val    = 0.0;
                    if (q->getPoint(pts - 1, offset, val) == kResultOk) {
                        if (q->getParameterId() == 0U) {
                            gain_ = val;
                        } else if (q->getParameterId() == 1U) {
                            color_ = val;
                        } else if (q->getParameterId() == 100U) {
                            sustain_ = val >= 0.5;
                            if (!sustain_ && release_pending_) {
                                note_on_ = false;
                                release_pending_ = false;
                            }
                        } else if (q->getParameterId() == 101U) {
                            bend_ = val;
                        }
                    }
                }
            }
        }

        if (data.input_events != nullptr) {
            const int32 nev = data.input_events->getEventCount();
            for (int32 i = 0; i < nev; ++i) {
                Event ev{};
                if (data.input_events->getEvent(i, ev) == kResultOk) {
                    if (ev.type == 0U) { // kNoteOnEvent
                        note_on_ = (ev.note_on.velocity > 0.0F);
                    } else if (ev.type == 1U) { // kNoteOffEvent
                        if (sustain_) {
                            release_pending_ = true; // held by the pedal
                        } else {
                            note_on_ = false;
                        }
                    }
                }
            }
        }

        if (data.num_outputs > 0 && data.outputs != nullptr &&
            data.outputs[0].channel_buffers32 != nullptr &&
            data.outputs[0].num_channels >= 2) {
            float* out_l = data.outputs[0].channel_buffers32[0];
            float* out_r = data.outputs[0].channel_buffers32[1];
            const double freq = (220.0 + color_ * 440.0) * std::pow(2.0, (bend_ * 2.0 - 1.0) * 2.0 / 12.0);
            const double inc  = (2.0 * std::numbers::pi * freq) / sample_rate_;
            for (int32 f = 0; f < data.num_samples; ++f) {
                float s = 0.0F;
                if (note_on_) {
                    s = static_cast<float>(std::sin(phase_) * gain_);
                    phase_ += inc;
                }
                out_l[f] = s;
                out_r[f] = s;
            }
        }
        return kResultOk;
    }

    uint32 getTailSamples() override { return 0; }

    // ---- IEditController ----------------------------------------------------
    tresult setComponentState(IBStream* /*state*/) override { return kResultOk; }

    int32 getParameterCount() override { return 4; } // 2 visible + 2 hidden controller targets

    tresult getParameterInfo(int32 param_index, ParameterInfo& info) override {
        if (param_index < 0 || param_index >= 4) {
            return kInvalidArgument;
        }
        info = {};
        if (param_index >= 2) { // hidden targets of the MIDI mapping: sustain (100), pitch bend (101)
            info.id = param_index == 2 ? 100U : 101U;
            info.flags = 1 | 16; // kCanAutomate | kIsHidden
            ascii_to_utf16(param_index == 2 ? "Sustain" : "Pitch Bend", info.title, 128);
            info.default_normalized_value = param_index == 2 ? 0.0 : 0.5;
            return kResultOk;
        }
        info.id    = static_cast<ParamID>(param_index);
        info.flags = 1; // kCanAutomate
        if (param_index == 0) {
            ascii_to_utf16("Master Gain", info.title, 128);
            ascii_to_utf16("dB", info.units, 128);
            info.default_normalized_value = 0.75;
        } else {
            ascii_to_utf16("Harmonic Color", info.title, 128);
            ascii_to_utf16("%", info.units, 128);
            info.default_normalized_value = 0.5;
        }
        return kResultOk;
    }

    tresult getParamStringByValue(
        ParamID     id,
        ParamValue  value_normalized,
        char16      string[128]) override {
        char buf[32]{};
        if (id == 0U) {
            std::snprintf(buf, sizeof(buf), "%.2f", value_normalized);
        } else {
            std::snprintf(buf, sizeof(buf), "%.0f%%", value_normalized * 100.0);
        }
        ascii_to_utf16(buf, string, 128);
        return kResultOk;
    }

    tresult getParamValueByString(
        ParamID     /*id*/,
        char16*     /*string*/,
        ParamValue& /*value_normalized*/) override {
        return kNotImplemented;
    }

    ParamValue normalizedParamToPlain(ParamID /*id*/, ParamValue value_normalized) override {
        return value_normalized;
    }
    ParamValue plainParamToNormalized(ParamID /*id*/, ParamValue plain_value) override {
        return plain_value;
    }

    ParamValue getParamNormalized(ParamID id) override {
        if (id == 0U) {
            return gain_;
        }
        if (id == 1U) {
            return color_;
        }
        return 0.0;
    }

    tresult setParamNormalized(ParamID id, ParamValue value) override {
        if (id == 0U) {
            gain_ = value;
            return kResultOk;
        }
        if (id == 1U) {
            color_ = value;
            return kResultOk;
        }
        return kInvalidArgument;
    }

    tresult setComponentHandler(IComponentHandler* /*handler*/) override { return kResultOk; }

    IPlugView* createView(const char* name) override {
        if (name != nullptr && std::strcmp(name, "editor") == 0) {
            return new DummyPlugView();
        }
        return nullptr;
    }

private:
    std::atomic<uint32> ref_count_{1};
    double              sample_rate_{48000.0};
    double              gain_{0.75};
    double              color_{0.5};
    std::uint32_t       patch_id_{99U};
    bool                note_on_{false};
    bool                sustain_{false};
    bool                release_pending_{false};
    double              bend_{0.5};
    double              phase_{0.0};
};

class DummyVst3Factory final : public IPluginFactory2 {
public:
    tresult queryInterface(const TUID iid, void** obj) override {
        if (obj == nullptr) {
            return kInvalidArgument;
        }
        if (tuid_equal(iid, kFUnknownIid) || tuid_equal(iid, kIPluginFactoryIid) ||
            tuid_equal(iid, kIPluginFactory2Iid)) {
            addRef();
            *obj = static_cast<IPluginFactory2*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }

    uint32 addRef() override { return 1; }
    uint32 release() override { return 1; }

    tresult getFactoryInfo(PFactoryInfo* info) override {
        if (info == nullptr) {
            return kInvalidArgument;
        }
        *info = {};
        std::snprintf(info->vendor, sizeof(info->vendor), "%s", "Baccan Test Suite");
        std::snprintf(info->url, sizeof(info->url), "%s",
                      "https://github.com/daino-selvatico/baccan-studio");
        std::snprintf(info->email, sizeof(info->email), "%s", "test@baccan.studio");
        return kResultOk;
    }

    int32 countClasses() override { return 1; }

    tresult getClassInfo(int32 index, PClassInfo* info) override {
        if (index != 0 || info == nullptr) {
            return kInvalidArgument;
        }
        *info = {};
        std::memcpy(info->cid, kTestVst3Cid.data(), 16);
        info->cardinality = 0x7FFFFFFF;
        std::snprintf(info->category, sizeof(info->category), "%s", kVstAudioEffectClass);
        std::snprintf(info->name, sizeof(info->name), "%s", kTestVst3Name);
        return kResultOk;
    }

    tresult getClassInfo2(int32 index, PClassInfo2* info) override {
        if (index != 0 || info == nullptr) {
            return kInvalidArgument;
        }
        *info = {};
        std::memcpy(info->cid, kTestVst3Cid.data(), 16);
        info->cardinality = 0x7FFFFFFF;
        std::snprintf(info->category, sizeof(info->category), "%s", kVstAudioEffectClass);
        std::snprintf(info->name, sizeof(info->name), "%s", kTestVst3Name);
        std::snprintf(info->sub_categories, sizeof(info->sub_categories), "%s",
                      "Instrument|Synth");
        std::snprintf(info->vendor, sizeof(info->vendor), "%s", "Baccan Test Suite");
        std::snprintf(info->version, sizeof(info->version), "%s", "1.0.0");
        std::snprintf(info->sdk_version, sizeof(info->sdk_version), "%s", "VST 3.7");
        return kResultOk;
    }

    tresult createInstance(const char* cid, const char* iid, void** obj) override {
        if (cid == nullptr || iid == nullptr || obj == nullptr) {
            return kInvalidArgument;
        }
        if (!tuid_equal(reinterpret_cast<const std::uint8_t*>(cid), kTestVst3Cid)) {
            return kNoInterface;
        }
        auto* inst = new DummyVst3Plugin();
        const tresult res =
            inst->queryInterface(reinterpret_cast<const std::uint8_t*>(iid), obj);
        inst->release();
        return res;
    }
};

DummyVst3Factory g_factory;

} // namespace

extern "C" __attribute__((visibility("default"))) bool ModuleEntry(void* /*shared_library_handle*/) {
    return true;
}

extern "C" __attribute__((visibility("default"))) bool ModuleExit() {
    return true;
}

extern "C" __attribute__((visibility("default"))) IPluginFactory* GetPluginFactory() {
    return &g_factory;
}

// NOLINTEND(readability-identifier-naming)

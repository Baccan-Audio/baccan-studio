#pragma once

#include <algorithm>
#include <array>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Steinberg VST3 COM ABI requires exact method names and 32-bit int32 enum sizes.
// NOLINTBEGIN(readability-identifier-naming,performance-enum-size)

namespace baccan::plugins::vst3 {

using tresult = std::int32_t;
using int32 = std::int32_t;
using uint32 = std::uint32_t;
using int64 = std::int64_t;
using uint64 = std::uint64_t;
using int16 = std::int16_t;
using uint16 = std::uint16_t;
using char8 = char;
using char16 = char16_t;
using TBool = std::uint8_t;
using ParamID = std::uint32_t;
using ParamValue = double;
using Sample32 = float;
using Sample64 = double;
using SampleRate = double;
using SpeakerArrangement = std::uint64_t;
using TUID = std::uint8_t[16];

inline constexpr tresult kResultOk = 0;
inline constexpr tresult kResultTrue = kResultOk;
inline constexpr tresult kResultFalse = 1;
inline constexpr tresult kNoInterface = -1;
inline constexpr tresult kInvalidArgument = 2;
inline constexpr tresult kNotImplemented = 4;

inline constexpr SpeakerArrangement kSpeakerStereo = 0x3ULL; // L | R

/// 128-bit COM interface identifier helper (big-endian layout used by Linux VST3 ABI).
constexpr std::array<std::uint8_t, 16> make_tuid(std::uint32_t l1, std::uint32_t l2,
                                                 std::uint32_t l3, std::uint32_t l4) noexcept {
    return {{
        static_cast<std::uint8_t>((l1 >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((l1 >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((l1 >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(l1 & 0xFFU),
        static_cast<std::uint8_t>((l2 >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((l2 >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((l2 >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(l2 & 0xFFU),
        static_cast<std::uint8_t>((l3 >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((l3 >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((l3 >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(l3 & 0xFFU),
        static_cast<std::uint8_t>((l4 >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((l4 >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((l4 >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(l4 & 0xFFU),
    }};
}

inline bool tuid_equal(const std::uint8_t* a, const std::array<std::uint8_t, 16>& b) noexcept {
    return a != nullptr && std::memcmp(a, b.data(), 16) == 0;
}

// Canonical Steinberg VST3 Interface IDs
inline constexpr auto kFUnknownIid =
    make_tuid(0x00000000, 0x00000000, 0xC0000000, 0x00000046);
inline constexpr auto kIBStreamIid =
    make_tuid(0xC3BF6EA2, 0x30994752, 0x9B6BF990, 0x1EE33E9B);
inline constexpr auto kIPluginFactoryIid =
    make_tuid(0x7A4D811C, 0x52114A1F, 0xAED9D2EE, 0x0B43BF9F);
inline constexpr auto kIPluginFactory2Iid =
    make_tuid(0x0007B650, 0xF24B4C0B, 0xA464EDB9, 0xF00B2ABB);
inline constexpr auto kIComponentIid =
    make_tuid(0xE831FF31, 0xF2D54301, 0x928EBBEE, 0x25697802);
inline constexpr auto kIAudioProcessorIid =
    make_tuid(0x42043F99, 0xB7DA453C, 0xA569E79D, 0x9AAEC33D);
inline constexpr auto kIEditControllerIid =
    make_tuid(0xDCD7BBE3, 0x7742448D, 0xA874AACC, 0x979C759E);
inline constexpr auto kIComponentHandlerIid =
    make_tuid(0x93A0BEA3, 0x0BD045DB, 0x8E890B0C, 0xC1E46AC6);
inline constexpr auto kIPlugViewIid =
    make_tuid(0x5BC32507, 0xD06049EA, 0xA6151B52, 0x2B755B29);
inline constexpr auto kIPlugFrameIid =
    make_tuid(0x367FAF01, 0xAFA94693, 0x8D4DA2A0, 0xED0882A3);
inline constexpr auto kIHostApplicationIid =
    make_tuid(0x58E595CC, 0xDB2D4969, 0x8B6AAF8C, 0x36A664E5);
// Steinberg::Vst::IMidiMapping (ivsteditcontroller.h): maps MIDI controllers to parameters.
inline constexpr auto kIMidiMappingIid =
    make_tuid(0xDF0FF9F7, 0x49B74669, 0xB63AB732, 0x7ADBF5E5);
inline constexpr auto kIConnectionPointIid =
    make_tuid(0x70A4156F, 0x6E6E4026, 0x989148BF, 0xAA60D8D1);
// Steinberg::Linux::IRunLoop (pluginterfaces/gui/iplugview.h). A wrong IID here makes
// yabridge fall back to "naive GUI function execution" (black / unresponsive editors).
inline constexpr auto kIRunLoopIid =
    make_tuid(0x18C35366, 0x97764F1A, 0x9C5B8385, 0x7A871389);
inline constexpr auto kIEventHandlerIid =
    make_tuid(0x561E65C9, 0x13A0496F, 0x813A2C35, 0x654D7983);
inline constexpr auto kITimerHandlerIid =
    make_tuid(0x10BDD94F, 0x41424774, 0x821FAD8F, 0xECA72CA9);

inline constexpr const char* kVstAudioEffectClass = "Audio Module Class";
inline constexpr const char* kVstComponentControllerClass = "Component Controller Class";
inline constexpr const char* kPlatformTypeX11EmbedWindowID = "X11EmbedWindowID";

class FUnknown {
public:
    virtual tresult queryInterface(const TUID iid, void** obj) = 0;
    virtual uint32 addRef() = 0;
    virtual uint32 release() = 0;
};

class IBStream : public FUnknown {
public:
    enum IStreamSeekMode : int32 {
        kIBSeekSet = 0,
        kIBSeekCur = 1,
        kIBSeekEnd = 2,
    };
    virtual tresult read(void* buffer, int32 num_bytes, int32* num_bytes_read = nullptr) = 0;
    virtual tresult write(void* buffer, int32 num_bytes, int32* num_bytes_written = nullptr) = 0;
    virtual tresult seek(int64 pos, int32 mode, int64* result = nullptr) = 0;
    virtual tresult tell(int64* pos) = 0;
};

class IPluginBase : public FUnknown {
public:
    virtual tresult initialize(FUnknown* context) = 0;
    virtual tresult terminate() = 0;
};

struct PFactoryInfo {
    char8 vendor[64];
    char8 url[256];
    char8 email[128];
    int32 flags;
};

struct PClassInfo {
    TUID cid;
    int32 cardinality;
    char8 category[32];
    char8 name[64];
};

struct PClassInfo2 {
    TUID cid;
    int32 cardinality;
    char8 category[32];
    char8 name[64];
    uint32 class_flags;
    char8 sub_categories[128];
    char8 vendor[64];
    char8 version[64];
    char8 sdk_version[64];
};

class IPluginFactory : public FUnknown {
public:
    virtual tresult getFactoryInfo(PFactoryInfo* info) = 0;
    virtual int32 countClasses() = 0;
    virtual tresult getClassInfo(int32 index, PClassInfo* info) = 0;
    virtual tresult createInstance(const char* cid, const char* iid, void** obj) = 0;
};

class IPluginFactory2 : public IPluginFactory {
public:
    virtual tresult getClassInfo2(int32 index, PClassInfo2* info) = 0;
};

enum MediaTypes : int32 {
    kAudio = 0,
    kEvent = 1,
};

enum BusDirections : int32 {
    kInput = 0,
    kOutput = 1,
};

enum BusTypes : int32 {
    kMain = 0,
    kAux = 1,
};

struct BusInfo {
    int32 media_type;
    int32 direction;
    int32 channel_count;
    char16 name[128];
    int32 bus_type;
    uint32 flags;
};

struct RoutingInfo {
    int32 media_type;
    int32 bus_index;
    int32 channel;
};

class IComponent : public IPluginBase {
public:
    virtual tresult getControllerClassId(TUID class_id) = 0;
    virtual tresult setIoMode(int32 mode) = 0;
    virtual int32 getBusCount(int32 type, int32 dir) = 0;
    virtual tresult getBusInfo(int32 type, int32 dir, int32 index, BusInfo& bus) = 0;
    virtual tresult getRoutingInfo(RoutingInfo& in_info, RoutingInfo& out_info) = 0;
    virtual tresult activateBus(int32 type, int32 dir, int32 index, TBool state) = 0;
    virtual tresult setActive(TBool state) = 0;
    virtual tresult setState(IBStream* state) = 0;
    virtual tresult getState(IBStream* state) = 0;
};

enum SymbolicSampleSizes : int32 {
    kSample32 = 0,
    kSample64 = 1,
};

enum ProcessModes : int32 {
    kRealtime = 0,
    kPrefetch = 1,
    kOffline = 2,
};

struct ProcessSetup {
    int32 process_mode;
    int32 symbolic_sample_size;
    int32 max_samples_per_block;
    SampleRate sample_rate;
};

struct AudioBusBuffers {
    int32 num_channels;
    uint64 silence_flags;
    union {
        Sample32** channel_buffers32;
        Sample64** channel_buffers64;
    };
};

class IParamValueQueue : public FUnknown {
public:
    virtual ParamID getParameterId() = 0;
    virtual int32 getPointCount() = 0;
    virtual tresult getPoint(int32 index, int32& sample_offset, ParamValue& value) = 0;
    virtual tresult addPoint(int32 sample_offset, ParamValue value, int32& index) = 0;
};

class IParameterChanges : public FUnknown {
public:
    virtual int32 getParameterCount() = 0;
    virtual IParamValueQueue* getParameterData(int32 index) = 0;
    virtual IParamValueQueue* addParameterData(const ParamID& id, int32& index) = 0;
};

struct NoteOnEvent {
    int16 channel;
    int16 pitch;
    float tuning;
    float velocity;
    int32 length;
    int32 note_id;
};

struct NoteOffEvent {
    int16 channel;
    int16 pitch;
    float velocity;
    int32 note_id;
    float tuning;
};

struct Event {
    int32 bus_index;
    int32 sample_offset;
    double ppq_position;
    uint16 flags;
    uint16 type; // 0 = kNoteOnEvent, 1 = kNoteOffEvent
    union {
        NoteOnEvent note_on;
        NoteOffEvent note_off;
        // The SDK union holds pointer-carrying events (DataEvent, NoteExpressionTextEvent...):
        // 24 bytes, 8-byte aligned → sizeof(Event) == 48 on 64-bit.
        alignas(8) std::uint8_t raw_padding[24];
    };
};
static_assert(sizeof(Event) == 48, "vst3::Event must match Steinberg::Vst::Event");
static_assert(offsetof(Event, note_on) == 24, "vst3::Event union offset mismatch");

class IEventList : public FUnknown {
public:
    virtual int32 getEventCount() = 0;
    virtual tresult getEvent(int32 index, Event& e) = 0;
    virtual tresult addEvent(Event& e) = 0;
};

struct VstProcessContext {
    uint32 state;
    double sample_rate;
    int64 project_time_samples;
    int64 system_time;
    int64 continous_time_samples;
    double project_time_music;
    double bar_position_music;
    double cycle_start_music;
    double cycle_end_music;
    double tempo;
    int32 time_sig_numerator;
    int32 time_sig_denominator;
    int32 chord; ///< Steinberg::Vst::Chord {uint8 keyNote, uint8 rootNote, int16 chordMask}
    int32 smpte_offset_subframes;
    uint32 frame_rate_fps;   ///< Steinberg::Vst::FrameRate::framesPerSecond
    uint32 frame_rate_flags; ///< Steinberg::Vst::FrameRate::flags
    int32 samples_to_next_clock;
};
static_assert(sizeof(VstProcessContext) == 112,
              "vst3::VstProcessContext must match Steinberg::Vst::ProcessContext");

static_assert(sizeof(AudioBusBuffers) == 24, "AudioBusBuffers layout");
static_assert(sizeof(ProcessSetup) == 24, "ProcessSetup layout");

struct ProcessData {
    int32 process_mode;
    int32 symbolic_sample_size;
    int32 num_samples;
    int32 num_inputs;
    int32 num_outputs;
    AudioBusBuffers* inputs;
    AudioBusBuffers* outputs;
    IParameterChanges* input_parameter_changes;
    IParameterChanges* output_parameter_changes;
    IEventList* input_events;
    IEventList* output_events;
    VstProcessContext* process_context;
};

static_assert(sizeof(ProcessData) == 80, "ProcessData layout");

class IAudioProcessor : public FUnknown {
public:
    virtual tresult setBusArrangements(SpeakerArrangement* inputs, int32 num_ins,
                                       SpeakerArrangement* outputs, int32 num_outs) = 0;
    virtual tresult getBusArrangement(int32 dir, int32 index, SpeakerArrangement& arr) = 0;
    virtual tresult canProcessSampleSize(int32 symbolic_sample_size) = 0;
    virtual uint32 getLatencySamples() = 0;
    virtual tresult setupProcessing(ProcessSetup& setup) = 0;
    virtual tresult setProcessing(TBool state) = 0;
    virtual tresult process(ProcessData& data) = 0;
    virtual uint32 getTailSamples() = 0;
};

struct ParameterInfo {
    ParamID id;
    char16 title[128];
    char16 short_title[128];
    char16 units[128];
    int32 step_count;
    ParamValue default_normalized_value;
    int32 unit_id;
    int32 flags;
};

/// Host application interface handed to IPluginBase::initialize() (getName / createInstance).
class IHostApplication : public FUnknown {
public:
    virtual tresult getName(char16 name[128]) = 0;
    virtual tresult createInstance(TUID cid, TUID iid, void** obj) = 0;
};

class IMessage;

/// Component ↔ controller messaging (Steinberg::Vst::IConnectionPoint).
class IConnectionPoint : public FUnknown {
public:
    virtual tresult connect(IConnectionPoint* other) = 0;
    virtual tresult disconnect(IConnectionPoint* other) = 0;
    virtual tresult notify(IMessage* message) = 0;
};

class IComponentHandler : public FUnknown {
public:
    virtual tresult beginEdit(ParamID id) = 0;
    virtual tresult performEdit(ParamID id, ParamValue value_normalized) = 0;
    virtual tresult endEdit(ParamID id) = 0;
    virtual tresult restartComponent(int32 flags) = 0;
};

struct ViewRect {
    int32 left = 0;
    int32 top = 0;
    int32 right = 640;
    int32 bottom = 400;

    [[nodiscard]] int32 getWidth() const noexcept { return right - left; }
    [[nodiscard]] int32 getHeight() const noexcept { return bottom - top; }
};

class IPlugView;

class IPlugFrame : public FUnknown {
public:
    virtual tresult resizeView(IPlugView* view, ViewRect* new_size) = 0;
};

class IPlugView : public FUnknown {
public:
    virtual tresult isPlatformTypeSupported(const char* type) = 0;
    virtual tresult attached(void* parent, const char* type) = 0;
    virtual tresult removed() = 0;
    virtual tresult onWheel(float distance) = 0;
    virtual tresult onKeyDown(char16 key, int16 key_code, int16 modifiers) = 0;
    virtual tresult onKeyUp(char16 key, int16 key_code, int16 modifiers) = 0;
    virtual tresult getSize(ViewRect* size) = 0;
    virtual tresult onSize(ViewRect* new_size) = 0;
    virtual tresult onFocus(TBool state) = 0;
    virtual tresult setFrame(IPlugFrame* frame) = 0;
    virtual tresult canResize() = 0;
    virtual tresult checkSizeConstraint(ViewRect* rect) = 0;
};

/// Steinberg::Vst::IMidiMapping, implemented by the plugin's edit controller. Controller numbers
/// 0..127 are MIDI CCs, 128 = channel aftertouch, 129 = pitch bend (Vst::ControllerNumbers).
class IMidiMapping : public FUnknown {
public:
    virtual tresult getMidiControllerAssignment(int32 bus_index, int16 channel,
                                                int16 midi_controller_number, ParamID& id) = 0;
};

/// Vst::ParameterInfo::ParameterFlags
inline constexpr int32 kParamIsHidden = 1 << 4;

inline constexpr int kMidiCtrlAfterTouch = 128;
inline constexpr int kMidiCtrlPitchBend = 129;
inline constexpr int kMidiCtrlCount = 130;

/// Filters the answers of IMidiMapping::getMidiControllerAssignment. An assignment is trusted only
/// if its id names a parameter the controller really has and no other controller shares it: some
/// plugins (reFX Nexus through yabridge) answer "ok" for every controller with meaningless ids.
/// `answered[cc]` = the plugin returned kResultOk, `ids[cc]` = the id it reported.
inline void trusted_midi_assignments(const std::vector<ParamID>& known_params,
                                     const std::array<ParamID, kMidiCtrlCount>& ids,
                                     const std::array<bool, kMidiCtrlCount>& answered,
                                     std::array<bool, kMidiCtrlCount>& trusted) {
    std::array<bool, kMidiCtrlCount> candidate{};
    for (std::size_t cc = 0; cc < candidate.size(); ++cc) {
        candidate[cc] = answered[cc] && std::find(known_params.begin(), known_params.end(), ids[cc]) !=
                                            known_params.end();
    }
    for (std::size_t cc = 0; cc < trusted.size(); ++cc) {
        trusted[cc] = false;
        if (!candidate[cc]) {
            continue;
        }
        int shared = 0;
        for (std::size_t other = 0; other < candidate.size(); ++other) {
            shared += (candidate[other] && ids[other] == ids[cc]) ? 1 : 0;
        }
        trusted[cc] = shared == 1;
    }
}

class IEditController : public IPluginBase {
public:
    virtual tresult setComponentState(IBStream* state) = 0;
    virtual tresult setState(IBStream* state) = 0;
    virtual tresult getState(IBStream* state) = 0;
    virtual int32 getParameterCount() = 0;
    virtual tresult getParameterInfo(int32 param_index, ParameterInfo& info) = 0;
    virtual tresult getParamStringByValue(ParamID id, ParamValue value_normalized,
                                          char16 string[128]) = 0;
    virtual tresult getParamValueByString(ParamID id, char16* string,
                                          ParamValue& value_normalized) = 0;
    virtual ParamValue normalizedParamToPlain(ParamID id, ParamValue value_normalized) = 0;
    virtual ParamValue plainParamToNormalized(ParamID id, ParamValue plain_value) = 0;
    virtual ParamValue getParamNormalized(ParamID id) = 0;
    virtual tresult setParamNormalized(ParamID id, ParamValue value) = 0;
    virtual tresult setComponentHandler(IComponentHandler* handler) = 0;
    virtual IPlugView* createView(const char* name) = 0;
};

// Linux RunLoop integration (SPEC PL-5)
class IEventHandler : public FUnknown {
public:
    virtual void onFDIsSet(int fd) = 0;
};

class ITimerHandler : public FUnknown {
public:
    virtual void onTimer() = 0;
};

class IRunLoop : public FUnknown {
public:
    virtual tresult registerEventHandler(IEventHandler* handler, int fd) = 0;
    virtual tresult unregisterEventHandler(IEventHandler* handler) = 0;
    virtual tresult registerTimer(ITimerHandler* handler, uint64 milliseconds) = 0;
    virtual tresult unregisterTimer(ITimerHandler* handler) = 0;
};

using GetFactoryProc = IPluginFactory* (*)();
using ModuleEntryProc = bool (*)(void*);
using ModuleExitProc = bool (*)();

} // namespace baccan::plugins::vst3

// NOLINTEND(readability-identifier-naming,performance-enum-size)

#include "plugins/vst3_host.hpp"

#include "plugins/plugin_event_loop.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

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

void utf16_to_ascii(char* dst, std::size_t cap, const vst3::char16* src) noexcept {
    if (dst == nullptr || cap == 0) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    std::size_t i = 0;
    for (; i + 1 < cap && src[i] != 0; ++i) {
        const vst3::char16 ch = src[i];
        dst[i] = (ch >= 32 && ch < 127) ? static_cast<char>(ch) : '?';
    }
    dst[i] = '\0';
}

void tuid_to_hex(const vst3::TUID cid, char* out, std::size_t cap) noexcept {
    if (out == nullptr || cap < 33) {
        return;
    }
    for (std::size_t i = 0; i < 16; ++i) {
        std::snprintf(out + (i * 2), 3, "%02X", static_cast<unsigned>(cid[i]));
    }
    out[32] = '\0';
}

/// Fixed-buffer IBStream implementation for saving/loading VST3 component state (SPEC PS-4).
class BufferBStream final : public vst3::IBStream {
public:
    BufferBStream(std::uint8_t* write_buf, std::size_t capacity) noexcept
        : write_buf_(write_buf)
        , read_buf_(write_buf)
        , capacity_(capacity) {}

    BufferBStream(const std::uint8_t* read_buf, std::size_t size) noexcept
        : read_buf_(read_buf)
        , size_(size)
        , capacity_(size) {}

    vst3::tresult queryInterface(const vst3::TUID iid, void** obj) override {
        if (obj == nullptr) {
            return vst3::kInvalidArgument;
        }
        if (vst3::tuid_equal(iid, vst3::kFUnknownIid) ||
            vst3::tuid_equal(iid, vst3::kIBStreamIid)) {
            *obj = static_cast<vst3::IBStream*>(this);
            return vst3::kResultOk;
        }
        *obj = nullptr;
        return vst3::kNoInterface;
    }
    vst3::uint32 addRef() override { return 1; }
    vst3::uint32 release() override { return 1; }

    vst3::tresult read(void* buffer, vst3::int32 num_bytes,
                       vst3::int32* num_bytes_read) override {
        if (buffer == nullptr || num_bytes < 0) {
            return vst3::kInvalidArgument;
        }
        const std::size_t avail = size_ > pos_ ? (size_ - pos_) : 0;
        const auto to_copy = std::min<std::size_t>(avail, static_cast<std::size_t>(num_bytes));
        if (to_copy > 0 && read_buf_ != nullptr) {
            std::memcpy(buffer, read_buf_ + pos_, to_copy);
            pos_ += to_copy;
        }
        if (num_bytes_read != nullptr) {
            *num_bytes_read = static_cast<vst3::int32>(to_copy);
        }
        return vst3::kResultOk;
    }

    vst3::tresult write(void* buffer, vst3::int32 num_bytes,
                        vst3::int32* num_bytes_written) override {
        if (buffer == nullptr || num_bytes < 0) {
            return vst3::kInvalidArgument;
        }
        const std::size_t avail = capacity_ > pos_ ? (capacity_ - pos_) : 0;
        const auto to_copy = std::min<std::size_t>(avail, static_cast<std::size_t>(num_bytes));
        if (to_copy > 0 && write_buf_ != nullptr) {
            std::memcpy(write_buf_ + pos_, buffer, to_copy);
        }
        pos_ += static_cast<std::size_t>(num_bytes);
        size_ = std::max(size_, pos_);
        if (num_bytes_written != nullptr) {
            *num_bytes_written = num_bytes;
        }
        return vst3::kResultOk;
    }

    vst3::tresult seek(vst3::int64 pos, vst3::int32 mode, vst3::int64* result) override {
        std::int64_t next = 0;
        if (mode == kIBSeekSet) {
            next = pos;
        } else if (mode == kIBSeekCur) {
            next = static_cast<std::int64_t>(pos_) + pos;
        } else if (mode == kIBSeekEnd) {
            next = static_cast<std::int64_t>(size_) + pos;
        }
        if (next < 0) {
            return vst3::kInvalidArgument;
        }
        pos_ = static_cast<std::size_t>(next);
        if (result != nullptr) {
            *result = static_cast<vst3::int64>(pos_);
        }
        return vst3::kResultOk;
    }

    vst3::tresult tell(vst3::int64* pos) override {
        if (pos == nullptr) {
            return vst3::kInvalidArgument;
        }
        *pos = static_cast<vst3::int64>(pos_);
        return vst3::kResultOk;
    }

    [[nodiscard]] std::size_t bytes_written() const noexcept { return size_; }

private:
    std::uint8_t* write_buf_ = nullptr;
    const std::uint8_t* read_buf_ = nullptr;
    std::size_t pos_ = 0;
    std::size_t size_ = 0;
    std::size_t capacity_ = 0;
};

/// Stack-allocated RT IParamValueQueue implementation (zero heap allocations).
class StaticParamQueue final : public vst3::IParamValueQueue {
public:
    vst3::ParamID id = 0;
    vst3::ParamValue value = 0.0;

    vst3::tresult queryInterface(const vst3::TUID /*iid*/, void** obj) override {
        if (obj != nullptr) {
            *obj = nullptr;
        }
        return vst3::kNoInterface;
    }
    vst3::uint32 addRef() override { return 1; }
    vst3::uint32 release() override { return 1; }
    vst3::ParamID getParameterId() override { return id; }
    vst3::int32 getPointCount() override { return 1; }
    vst3::tresult getPoint(vst3::int32 index, vst3::int32& sample_offset,
                           vst3::ParamValue& val) override {
        if (index != 0) {
            return vst3::kInvalidArgument;
        }
        sample_offset = 0;
        val = value;
        return vst3::kResultOk;
    }
    vst3::tresult addPoint(vst3::int32 /*sample_offset*/, vst3::ParamValue val,
                           vst3::int32& index) override {
        value = val;
        index = 0;
        return vst3::kResultOk;
    }
};

/// Stack-allocated RT IParameterChanges implementation (zero heap allocations).
class StaticParameterChanges final : public vst3::IParameterChanges {
public:
    static constexpr vst3::int32 kMaxQueues = 32;
    std::array<StaticParamQueue, 32> queues{};
    vst3::int32 count = 0;

    vst3::tresult queryInterface(const vst3::TUID /*iid*/, void** obj) override {
        if (obj != nullptr) {
            *obj = nullptr;
        }
        return vst3::kNoInterface;
    }
    vst3::uint32 addRef() override { return 1; }
    vst3::uint32 release() override { return 1; }
    vst3::int32 getParameterCount() override { return count; }
    vst3::IParamValueQueue* getParameterData(vst3::int32 index) override {
        if (index >= 0 && index < count) {
            return &queues[static_cast<std::size_t>(index)];
        }
        return nullptr;
    }
    vst3::IParamValueQueue* addParameterData(const vst3::ParamID& id,
                                             vst3::int32& index) override {
        if (count >= kMaxQueues) {
            return nullptr;
        }
        index = count++;
        queues[static_cast<std::size_t>(index)].id = id;
        return &queues[static_cast<std::size_t>(index)];
    }
};

/// Stack-allocated RT IEventList implementation (zero heap allocations).
class StaticEventList final : public vst3::IEventList {
public:
    static constexpr vst3::int32 kMaxEvents = 128;
    std::array<vst3::Event, 128> events{};
    vst3::int32 count = 0;

    vst3::tresult queryInterface(const vst3::TUID /*iid*/, void** obj) override {
        if (obj != nullptr) {
            *obj = nullptr;
        }
        return vst3::kNoInterface;
    }
    vst3::uint32 addRef() override { return 1; }
    vst3::uint32 release() override { return 1; }
    vst3::int32 getEventCount() override { return count; }
    vst3::tresult getEvent(vst3::int32 index, vst3::Event& e) override {
        if (index >= 0 && index < count) {
            e = events[static_cast<std::size_t>(index)];
            return vst3::kResultOk;
        }
        return vst3::kInvalidArgument;
    }
    vst3::tresult addEvent(vst3::Event& e) override {
        if (count >= kMaxEvents) {
            return vst3::kResultFalse;
        }
        events[static_cast<std::size_t>(count++)] = e;
        return vst3::kResultOk;
    }
};

} // namespace

/// Host IPlugFrame + Linux::IRunLoop + IComponentHandler implementation (SPEC PL-5).
struct Vst3Host::HostFrameAndRunLoop final : public vst3::IPlugFrame,
                                             public vst3::IRunLoop,
                                             public vst3::IComponentHandler {
    Vst3Host* owner = nullptr;
    std::vector<std::pair<vst3::IEventHandler*, int>> fd_handlers;
    std::vector<std::pair<vst3::ITimerHandler*, std::uint32_t>> timer_handlers;

    explicit HostFrameAndRunLoop(Vst3Host* host) noexcept
        : owner(host) {}

    ~HostFrameAndRunLoop() {
        for (const auto& [h, fd] : fd_handlers) {
            (void)h;
            PluginEventLoop::instance().unregister_fd(fd);
        }
        for (const auto& [h, tid] : timer_handlers) {
            (void)h;
            PluginEventLoop::instance().unregister_timer(tid);
        }
    }

    vst3::tresult queryInterface(const vst3::TUID iid, void** obj) override {
        if (obj == nullptr) {
            return vst3::kInvalidArgument;
        }
        if (vst3::tuid_equal(iid, vst3::kFUnknownIid) ||
            vst3::tuid_equal(iid, vst3::kIPlugFrameIid)) {
            *obj = static_cast<vst3::IPlugFrame*>(this);
            return vst3::kResultOk;
        }
        if (vst3::tuid_equal(iid, vst3::kIRunLoopIid)) {
            *obj = static_cast<vst3::IRunLoop*>(this);
            return vst3::kResultOk;
        }
        if (vst3::tuid_equal(iid, vst3::kIComponentHandlerIid)) {
            *obj = static_cast<vst3::IComponentHandler*>(this);
            return vst3::kResultOk;
        }
        *obj = nullptr;
        return vst3::kNoInterface;
    }
    vst3::uint32 addRef() override { return 1; }
    vst3::uint32 release() override { return 1; }

    vst3::tresult resizeView(vst3::IPlugView* view, vst3::ViewRect* new_size) override {
        if (view == nullptr || new_size == nullptr) {
            return vst3::kInvalidArgument;
        }
        return view->onSize(new_size);
    }

    vst3::tresult registerEventHandler(vst3::IEventHandler* handler, int fd) override {
        if (handler == nullptr || fd < 0) {
            return vst3::kInvalidArgument;
        }
        const bool ok = PluginEventLoop::instance().register_fd(
            fd, kPosixFdRead, [handler](int ready_fd, std::uint32_t /*flags*/) {
                handler->onFDIsSet(ready_fd);
            });
        if (ok) {
            fd_handlers.emplace_back(handler, fd);
            return vst3::kResultOk;
        }
        return vst3::kResultFalse;
    }

    vst3::tresult unregisterEventHandler(vst3::IEventHandler* handler) override {
        for (auto it = fd_handlers.begin(); it != fd_handlers.end(); ++it) {
            if (it->first == handler) {
                PluginEventLoop::instance().unregister_fd(it->second);
                fd_handlers.erase(it);
                return vst3::kResultOk;
            }
        }
        return vst3::kResultFalse;
    }

    vst3::tresult registerTimer(vst3::ITimerHandler* handler,
                                vst3::uint64 milliseconds) override {
        if (handler == nullptr) {
            return vst3::kInvalidArgument;
        }
        std::uint32_t tid = 0;
        const bool ok = PluginEventLoop::instance().register_timer(
            static_cast<std::uint32_t>(std::max<vst3::uint64>(1, milliseconds)),
            [handler](std::uint32_t /*id*/) { handler->onTimer(); }, tid);
        if (ok) {
            timer_handlers.emplace_back(handler, tid);
            return vst3::kResultOk;
        }
        return vst3::kResultFalse;
    }

    vst3::tresult unregisterTimer(vst3::ITimerHandler* handler) override {
        for (auto it = timer_handlers.begin(); it != timer_handlers.end(); ++it) {
            if (it->first == handler) {
                PluginEventLoop::instance().unregister_timer(it->second);
                timer_handlers.erase(it);
                return vst3::kResultOk;
            }
        }
        return vst3::kResultFalse;
    }

    vst3::tresult beginEdit(vst3::ParamID /*id*/) override { return vst3::kResultOk; }
    vst3::tresult performEdit(vst3::ParamID id, vst3::ParamValue value_normalized) override {
        if (owner != nullptr) {
            for (std::uint32_t i = 0; i < owner->param_count_; ++i) {
                if (owner->params_[i].vst_id == id) {
                    owner->set_param_normalized(i, static_cast<float>(value_normalized));
                    break;
                }
            }
        }
        return vst3::kResultOk;
    }
    vst3::tresult endEdit(vst3::ParamID /*id*/) override { return vst3::kResultOk; }
    vst3::tresult restartComponent(vst3::int32 /*flags*/) override { return vst3::kResultOk; }
};

std::filesystem::path Vst3Host::resolve_vst3_binary(const std::filesystem::path& bundle_or_so) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(bundle_or_so, ec)) {
        return bundle_or_so;
    }
    if (std::filesystem::is_directory(bundle_or_so, ec)) {
        const std::filesystem::path arch_dir = bundle_or_so / "Contents" / "x86_64-linux";
        if (std::filesystem::is_directory(arch_dir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(arch_dir, ec)) {
                if (entry.is_regular_file(ec) && entry.path().extension() == ".so") {
                    return entry.path();
                }
            }
        }
    }
    return {};
}

Vst3Host::Vst3Host() noexcept
    : host_frame_(std::make_unique<HostFrameAndRunLoop>(this)) {}

Vst3Host::~Vst3Host() {
    detach_gui();
    deactivate();
    host_frame_.reset();

    if (controller_ != nullptr && controller_is_separate_) {
        controller_->terminate();
        controller_->release();
        controller_ = nullptr;
    }
    if (processor_ != nullptr) {
        processor_->release();
        processor_ = nullptr;
    }
    if (component_ != nullptr) {
        component_->terminate();
        component_->release();
        component_ = nullptr;
    }
    if (factory_ != nullptr) {
        factory_->release();
        factory_ = nullptr;
    }
    if (module_exit_ != nullptr) {
        module_exit_();
        module_exit_ = nullptr;
    }
    if (dl_handle_ != nullptr) {
        ::dlclose(dl_handle_);
        dl_handle_ = nullptr;
    }
}

std::unique_ptr<Vst3Host> Vst3Host::create(std::string_view bundle_or_so_path,
                                           std::string_view class_id_hex) {
    std::unique_ptr<Vst3Host> instance(new Vst3Host());
    if (!instance->init_plugin(bundle_or_so_path, class_id_hex)) {
        return nullptr;
    }
    return instance;
}

bool Vst3Host::init_plugin(std::string_view bundle_or_so_path, std::string_view class_id_hex) {
    const std::filesystem::path so_path =
        resolve_vst3_binary(std::filesystem::path(bundle_or_so_path));
    if (so_path.empty()) {
        return false;
    }
    copy_str(binary_path_.data(), binary_path_.size(), so_path.string());

    dl_handle_ = ::dlopen(binary_path_.data(), RTLD_LOCAL | RTLD_NOW);
    if (dl_handle_ == nullptr) {
        return false;
    }

    if (auto entry_fn =
            reinterpret_cast<vst3::ModuleEntryProc>(::dlsym(dl_handle_, "ModuleEntry"));
        entry_fn != nullptr) {
        if (!entry_fn(dl_handle_)) {
            return false;
        }
        module_exit_ = reinterpret_cast<vst3::ModuleExitProc>(::dlsym(dl_handle_, "ModuleExit"));
    }

    auto get_factory =
        reinterpret_cast<vst3::GetFactoryProc>(::dlsym(dl_handle_, "GetPluginFactory"));
    if (get_factory == nullptr) {
        return false;
    }
    factory_ = get_factory();
    if (factory_ == nullptr) {
        return false;
    }

    vst3::IPluginFactory2* factory2 = nullptr;
    void* f2_raw = nullptr;
    if (factory_->queryInterface(vst3::kIPluginFactory2Iid.data(), &f2_raw) == vst3::kResultOk) {
        factory2 = static_cast<vst3::IPluginFactory2*>(f2_raw);
    }

    const vst3::int32 num_classes = factory_->countClasses();
    vst3::PClassInfo chosen_info{};
    bool found = false;

    for (vst3::int32 i = 0; i < num_classes; ++i) {
        vst3::PClassInfo info{};
        if (factory_->getClassInfo(i, &info) != vst3::kResultOk) {
            continue;
        }
        if (std::string_view(info.category) != vst3::kVstAudioEffectClass) {
            continue;
        }
        char hex[33]{};
        tuid_to_hex(info.cid, hex, sizeof(hex));
        if (class_id_hex.empty() || class_id_hex == hex ||
            class_id_hex == std::string("vst3.") + hex) {
            chosen_info = info;
            found = true;
            if (factory2 != nullptr) {
                vst3::PClassInfo2 info2{};
                if (factory2->getClassInfo2(i, &info2) == vst3::kResultOk) {
                    const std::string_view sub(info2.sub_categories);
                    if (sub.find("Instrument") == std::string_view::npos &&
                        sub.find("Synth") == std::string_view::npos) {
                        kind_ = audio::DeviceKind::AudioEffect;
                    }
                }
            }
            break;
        }
    }
    if (factory2 != nullptr) {
        factory2->release();
    }
    if (!found) {
        return false;
    }

    char hex_id[40] = "vst3.";
    tuid_to_hex(chosen_info.cid, hex_id + 5, sizeof(hex_id) - 5);
    copy_str(plugin_id_.data(), plugin_id_.size(), hex_id);
    copy_str(plugin_name_.data(), plugin_name_.size(), chosen_info.name);

    void* comp_raw = nullptr;
    if (factory_->createInstance(reinterpret_cast<const char*>(chosen_info.cid),
                                 reinterpret_cast<const char*>(vst3::kIComponentIid.data()),
                                 &comp_raw) != vst3::kResultOk ||
        comp_raw == nullptr) {
        return false;
    }
    component_ = static_cast<vst3::IComponent*>(comp_raw);
    if (component_->initialize(static_cast<vst3::IPlugFrame*>(host_frame_.get())) !=
        vst3::kResultOk) {
        return false;
    }

    void* proc_raw = nullptr;
    if (component_->queryInterface(vst3::kIAudioProcessorIid.data(), &proc_raw) !=
            vst3::kResultOk ||
        proc_raw == nullptr) {
        return false;
    }
    processor_ = static_cast<vst3::IAudioProcessor*>(proc_raw);

    void* ctrl_raw = nullptr;
    if (component_->queryInterface(vst3::kIEditControllerIid.data(), &ctrl_raw) ==
            vst3::kResultOk &&
        ctrl_raw != nullptr) {
        controller_ = static_cast<vst3::IEditController*>(ctrl_raw);
        controller_is_separate_ = false;
    } else {
        vst3::TUID ctrl_cid{};
        if (component_->getControllerClassId(ctrl_cid) == vst3::kResultOk) {
            if (factory_->createInstance(
                    reinterpret_cast<const char*>(ctrl_cid),
                    reinterpret_cast<const char*>(vst3::kIEditControllerIid.data()),
                    &ctrl_raw) == vst3::kResultOk &&
                ctrl_raw != nullptr) {
                controller_ = static_cast<vst3::IEditController*>(ctrl_raw);
                controller_->initialize(static_cast<vst3::IPlugFrame*>(host_frame_.get()));
                controller_is_separate_ = true;
            }
        }
    }

    if (controller_ != nullptr) {
        controller_->setComponentHandler(host_frame_.get());
    }

    component_->activateBus(vst3::kAudio, vst3::kInput, 0, 1);
    component_->activateBus(vst3::kAudio, vst3::kOutput, 0, 1);
    component_->activateBus(vst3::kEvent, vst3::kInput, 0, 1);

    cache_parameters();
    activate(48000.0, 1024);
    return true;
}

void Vst3Host::cache_parameters() noexcept {
    param_count_ = 0;
    if (controller_ == nullptr) {
        return;
    }
    const vst3::int32 total =
        std::min<vst3::int32>(controller_->getParameterCount(), static_cast<vst3::int32>(kMaxParams));
    for (vst3::int32 i = 0; i < total; ++i) {
        vst3::ParameterInfo pinfo{};
        if (controller_->getParameterInfo(i, pinfo) != vst3::kResultOk) {
            continue;
        }
        CachedParam& cp = params_[param_count_];
        cp.vst_id = pinfo.id;
        utf16_to_ascii(cp.name.data(), cp.name.size(), pinfo.title);
        utf16_to_ascii(cp.unit.data(), cp.unit.size(), pinfo.units);
        cp.default_norm =
            std::clamp(static_cast<float>(pinfo.default_normalized_value), 0.0F, 1.0F);
        cp.current_norm.store(
            std::clamp(static_cast<float>(controller_->getParamNormalized(pinfo.id)), 0.0F, 1.0F),
            std::memory_order_relaxed);
        ++param_count_;
    }
}

void Vst3Host::activate(double sample_rate, std::uint32_t max_frames) noexcept {
    if (component_ == nullptr || processor_ == nullptr) {
        return;
    }
    deactivate();
    sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    max_frames_ = std::clamp(max_frames, 1U, 4096U);

    vst3::ProcessSetup setup{};
    setup.process_mode = vst3::kRealtime;
    setup.symbolic_sample_size = vst3::kSample32;
    setup.max_samples_per_block = static_cast<vst3::int32>(max_frames_);
    setup.sample_rate = sample_rate_;

    processor_->setupProcessing(setup);
    component_->setActive(1);
    active_ = true;
    processor_->setProcessing(1);
    processing_ = true;
}

void Vst3Host::deactivate() noexcept {
    if (processor_ != nullptr && processing_) {
        processor_->setProcessing(0);
        processing_ = false;
    }
    if (component_ != nullptr && active_) {
        component_->setActive(0);
        active_ = false;
    }
}

void Vst3Host::reset() noexcept {}

audio::ParamInfo Vst3Host::param_info(std::uint32_t index) const noexcept {
    if (index < param_count_) {
        audio::ParamInfo info;
        info.id = index;
        info.name = params_[index].name.data();
        info.unit = params_[index].unit.data();
        info.default_normalized = params_[index].default_norm;
        return info;
    }
    return {};
}

float Vst3Host::get_param_normalized(std::uint32_t param_id) const noexcept {
    if (param_id < param_count_) {
        return params_[param_id].current_norm.load(std::memory_order_acquire);
    }
    return 0.0F;
}

void Vst3Host::set_param_normalized(std::uint32_t param_id, float value) noexcept {
    if (param_id >= param_count_) {
        return;
    }
    const float norm = std::clamp(value, 0.0F, 1.0F);
    CachedParam& cp = params_[param_id];
    cp.current_norm.store(norm, std::memory_order_release);
    if (controller_ != nullptr) {
        controller_->setParamNormalized(cp.vst_id, static_cast<double>(norm));
    }
    param_queue_.try_push(QueuedParamChange{cp.vst_id, static_cast<double>(norm)});
}

void Vst3Host::format_param(std::uint32_t param_id, float normalized, char* buf,
                            std::size_t buf_size) const noexcept {
    if (buf == nullptr || buf_size == 0) {
        return;
    }
    const float norm = std::clamp(normalized, 0.0F, 1.0F);
    if (param_id < param_count_ && controller_ != nullptr) {
        vst3::char16 u16_str[128]{};
        if (controller_->getParamStringByValue(params_[param_id].vst_id,
                                               static_cast<double>(norm),
                                               u16_str) == vst3::kResultOk &&
            u16_str[0] != 0) {
            utf16_to_ascii(buf, buf_size, u16_str);
            return;
        }
    }
    std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(norm * 100.0F));
}

void Vst3Host::process(const audio::ProcessContext& ctx) noexcept {
    if (processor_ == nullptr || !active_ || ctx.out_l == nullptr || ctx.out_r == nullptr ||
        ctx.nframes == 0) {
        return;
    }

    const std::uint32_t nframes = std::min<std::uint32_t>(ctx.nframes, 4096U);

    StaticParameterChanges param_changes;
    QueuedParamChange pq{};
    while (param_queue_.try_pop(pq)) {
        vst3::int32 q_idx = 0;
        if (vst3::IParamValueQueue* q = param_changes.addParameterData(pq.vst_id, q_idx);
            q != nullptr) {
            vst3::int32 pt_idx = 0;
            q->addPoint(0, pq.normalized_value, pt_idx);
        }
    }

    StaticEventList event_list;
    for (std::uint32_t i = 0; i < ctx.note_event_count; ++i) {
        const audio::NoteEvent& nev = ctx.note_events[i];
        vst3::Event vev{};
        vev.bus_index = 0;
        vev.sample_offset = static_cast<vst3::int32>(std::min(nev.sample_offset, nframes - 1));
        if (nev.type == audio::NoteEventType::NoteOn && nev.velocity > 0.0F) {
            vev.type = 0; // kNoteOnEvent
            vev.note_on.channel = static_cast<vst3::int16>(nev.channel);
            vev.note_on.pitch = static_cast<vst3::int16>(nev.key);
            vev.note_on.velocity = nev.velocity;
            vev.note_on.note_id = -1;
        } else {
            vev.type = 1; // kNoteOffEvent
            vev.note_off.channel = static_cast<vst3::int16>(nev.channel);
            vev.note_off.pitch = static_cast<vst3::int16>(nev.key);
            vev.note_off.velocity = 0.0F;
            vev.note_off.note_id = -1;
        }
        event_list.addEvent(vev);
    }

    const float* src_l = ctx.in_l != nullptr ? ctx.in_l : ctx.out_l;
    const float* src_r = ctx.in_r != nullptr ? ctx.in_r : ctx.out_r;
    std::copy_n(src_l, nframes, scratch_in_l_.data());
    std::copy_n(src_r, nframes, scratch_in_r_.data());

    std::array<float*, 2> in_ch{{scratch_in_l_.data(), scratch_in_r_.data()}};
    std::array<float*, 2> out_ch{{ctx.out_l, ctx.out_r}};

    vst3::AudioBusBuffers in_bus{};
    in_bus.num_channels = 2;
    in_bus.channel_buffers32 = in_ch.data();

    vst3::AudioBusBuffers out_bus{};
    out_bus.num_channels = 2;
    out_bus.channel_buffers32 = out_ch.data();

    vst3::VstProcessContext vst_ctx{};
    vst_ctx.sample_rate = ctx.sample_rate;
    vst_ctx.tempo = ctx.bpm;

    vst3::ProcessData data{};
    data.process_mode = vst3::kRealtime;
    data.symbolic_sample_size = vst3::kSample32;
    data.num_samples = static_cast<vst3::int32>(nframes);
    data.num_inputs = 1;
    data.num_outputs = 1;
    data.inputs = &in_bus;
    data.outputs = &out_bus;
    data.input_parameter_changes = &param_changes;
    data.input_events = &event_list;
    data.process_context = &vst_ctx;

    processor_->process(data);
}

std::size_t Vst3Host::save_state_to_buffer(std::uint8_t* dst,
                                           std::size_t capacity) const noexcept {
    if (component_ == nullptr) {
        return 0;
    }
    BufferBStream stream(dst, capacity);
    if (component_->getState(&stream) != vst3::kResultOk) {
        return 0;
    }
    return stream.bytes_written();
}

bool Vst3Host::load_state_from_buffer(const std::uint8_t* src, std::size_t size) noexcept {
    if (component_ == nullptr || src == nullptr || size == 0) {
        return false;
    }
    BufferBStream comp_stream(src, size);
    if (component_->setState(&comp_stream) != vst3::kResultOk) {
        return false;
    }
    if (controller_ != nullptr) {
        BufferBStream ctrl_stream(src, size);
        controller_->setComponentState(&ctrl_stream);
        cache_parameters();
    }
    return true;
}

bool Vst3Host::has_gui() const noexcept {
    if (controller_ == nullptr) {
        return false;
    }
    vst3::IPlugView* test_view = controller_->createView("editor");
    if (test_view == nullptr) {
        return false;
    }
    const bool supported =
        (test_view->isPlatformTypeSupported(vst3::kPlatformTypeX11EmbedWindowID) ==
         vst3::kResultOk);
    test_view->release();
    return supported;
}

bool Vst3Host::attach_gui_x11(unsigned long parent_x11_window_id, std::uint32_t& width_out,
                              std::uint32_t& height_out) noexcept {
    if (controller_ == nullptr) {
        return false;
    }
    detach_gui();
    view_ = controller_->createView("editor");
    if (view_ == nullptr) {
        return false;
    }
    if (view_->isPlatformTypeSupported(vst3::kPlatformTypeX11EmbedWindowID) != vst3::kResultOk) {
        view_->release();
        view_ = nullptr;
        return false;
    }
    view_->setFrame(host_frame_.get());

    vst3::ViewRect rect{};
    if (view_->getSize(&rect) == vst3::kResultOk && rect.getWidth() > 0 && rect.getHeight() > 0) {
        width_out = static_cast<std::uint32_t>(rect.getWidth());
        height_out = static_cast<std::uint32_t>(rect.getHeight());
    } else {
        width_out = 640;
        height_out = 400;
    }

    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    if (view_->attached(reinterpret_cast<void*>(parent_x11_window_id),
                        vst3::kPlatformTypeX11EmbedWindowID) != vst3::kResultOk) {
        view_->setFrame(nullptr);
        view_->release();
        view_ = nullptr;
        return false;
    }
    view_attached_ = true;
    return true;
}

void Vst3Host::detach_gui() noexcept {
    if (view_ != nullptr) {
        if (view_attached_) {
            view_->removed();
            view_attached_ = false;
        }
        view_->setFrame(nullptr);
        view_->release();
        view_ = nullptr;
    }
}

void Vst3Host::resize_gui(std::uint32_t width, std::uint32_t height) noexcept {
    if (view_ != nullptr && view_attached_) {
        vst3::ViewRect rect{0, 0, static_cast<vst3::int32>(width),
                            static_cast<vst3::int32>(height)};
        view_->onSize(&rect);
    }
}

} // namespace baccan::plugins

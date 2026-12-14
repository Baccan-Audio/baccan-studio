#include "plugins/plugin_scanner.hpp"

#include "audio/devices/basic_synth.hpp"
#include "audio/devices/builtin_delay.hpp"
#include "audio/devices/builtin_reverb.hpp"
#include "core/project_model.hpp"
#include "plugins/clap_host.hpp"
#include "plugins/vst3_abi.hpp"
#include "plugins/vst3_host.hpp"

#include <clap/clap.h>
#include <dlfcn.h>
#include <nlohmann/json.hpp>
#include <sys/types.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>
#include <thread>

namespace baccan::plugins {

namespace {

std::int64_t file_mtime_seconds(const std::filesystem::path& p) noexcept {
    std::error_code ec;
    const auto ftime = std::filesystem::last_write_time(p, ec);
    if (ec) {
        return 0;
    }
    return std::chrono::duration_cast<std::chrono::seconds>(ftime.time_since_epoch()).count();
}

bool contains_case_insensitive(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty() || haystack.size() < needle.size()) {
        return false;
    }
    const auto found = std::ranges::search(
        haystack, needle,
        [](char a, char b) {
            const auto ua = static_cast<unsigned char>((a >= 'A' && a <= 'Z') ? (a - 'A' + 'a') : a);
            const auto ub = static_cast<unsigned char>((b >= 'A' && b <= 'Z') ? (b - 'A' + 'a') : b);
            return ua == ub;
        });
    return !found.empty();
}

void split_colon_paths(const char* env_val, std::vector<std::filesystem::path>& out) {
    if (env_val == nullptr || *env_val == '\0') {
        return;
    }
    const std::string_view sv{env_val};
    std::size_t start = 0;
    while (start <= sv.size()) {
        const std::size_t pos = sv.find(':', start);
        const std::string_view token =
            (pos == std::string_view::npos) ? sv.substr(start) : sv.substr(start, pos - start);
        if (!token.empty()) {
            out.emplace_back(token);
        }
        if (pos == std::string_view::npos) {
            break;
        }
        start = pos + 1;
    }
}

std::filesystem::path detect_default_worker_executable() {
    std::error_code ec;
    const auto self_exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !self_exe.empty()) {
        std::filesystem::path sibling = self_exe.parent_path() / "baccan-plugin-worker";
        if (std::filesystem::exists(sibling, ec)) {
            return sibling;
        }
        std::filesystem::path parent_sibling =
            self_exe.parent_path().parent_path() / "baccan-plugin-worker";
        if (std::filesystem::exists(parent_sibling, ec)) {
            return parent_sibling;
        }
    }
    return {};
}

std::vector<PluginDescriptor> scan_clap_binary_in_process(
    const std::filesystem::path& binary_path,
    bool                         is_yabridge,
    std::int64_t                 mtime) {
    std::vector<PluginDescriptor> result;
    const std::string path_str = binary_path.string();

    void* handle = ::dlopen(path_str.c_str(), RTLD_LOCAL | RTLD_NOW);
    if (handle == nullptr) {
        PluginDescriptor failed{};
        failed.id          = path_str;
        failed.name        = binary_path.filename().string();
        failed.format      = PluginFormat::Clap;
        failed.binary_path = path_str;
        failed.is_yabridge = is_yabridge;
        failed.status      = ScanStatus::Failed;
        failed.mtime       = mtime;
        result.push_back(std::move(failed));
        return result;
    }

    const auto* entry =
         static_cast<const clap_plugin_entry_t*>(::dlsym(handle, "clap_entry"));
    if (entry == nullptr || !entry->init(path_str.c_str())) {
        ::dlclose(handle);
        PluginDescriptor failed{};
        failed.id          = path_str;
        failed.name        = binary_path.filename().string();
        failed.format      = PluginFormat::Clap;
        failed.binary_path = path_str;
        failed.is_yabridge = is_yabridge;
        failed.status      = ScanStatus::Failed;
        failed.mtime       = mtime;
        result.push_back(std::move(failed));
        return result;
    }

    const auto* factory = static_cast<const clap_plugin_factory_t*>(
        entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    std::vector<std::string> ids_to_probe;
    if (factory != nullptr && factory->get_plugin_count != nullptr &&
        factory->get_plugin_descriptor != nullptr) {
        const std::uint32_t count = factory->get_plugin_count(factory);
        for (std::uint32_t i = 0; i < count; ++i) {
            const clap_plugin_descriptor_t* desc = factory->get_plugin_descriptor(factory, i);
            if (desc == nullptr || desc->id == nullptr) {
                continue;
            }
            PluginDescriptor pd{};
            pd.id          = desc->id;
            pd.name        = (desc->name != nullptr && *desc->name != '\0') ? desc->name : desc->id;
            pd.vendor      = (desc->vendor != nullptr) ? desc->vendor : "";
            pd.version     = (desc->version != nullptr) ? desc->version : "";
            pd.format      = PluginFormat::Clap;
            pd.binary_path = path_str;
            pd.is_yabridge = is_yabridge;
            pd.status      = ScanStatus::Ok;
            pd.mtime       = mtime;

            bool has_inst = false;
            bool has_fx   = false;
            if (desc->features != nullptr) {
                for (const char* const* f = desc->features; *f != nullptr; ++f) {
                    if (std::strcmp(*f, CLAP_PLUGIN_FEATURE_INSTRUMENT) == 0) {
                        has_inst = true;
                    }
                    if (std::strcmp(*f, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT) == 0) {
                        has_fx = true;
                    }
                }
            }
            pd.is_instrument = has_inst;
            pd.is_effect     = has_fx || !has_inst;
            ids_to_probe.push_back(pd.id);
            result.push_back(std::move(pd));
        }
    }

    entry->deinit();
    ::dlclose(handle);

    // Probe GUI support via ClapHost::create
    for (std::size_t i = 0; i < result.size() && i < ids_to_probe.size(); ++i) {
        if (auto host = ClapHost::create(path_str, ids_to_probe[i])) {
            result[i].has_gui = host->has_gui();
        }
    }

    return result;
}

std::vector<PluginDescriptor> scan_vst3_binary_in_process(
    const std::filesystem::path& bundle_or_so_path,
    bool                         is_yabridge,
    std::int64_t                 mtime) {
    std::vector<PluginDescriptor> result;
    const std::string bundle_str = bundle_or_so_path.string();
    const std::filesystem::path so_path = Vst3Host::resolve_vst3_binary(bundle_or_so_path);
    if (so_path.empty()) {
        PluginDescriptor failed{};
        failed.id          = bundle_str;
        failed.name        = bundle_or_so_path.filename().string();
        failed.format      = PluginFormat::Vst3;
        failed.binary_path = bundle_str;
        failed.is_yabridge = is_yabridge;
        failed.status      = ScanStatus::Failed;
        failed.mtime       = mtime;
        result.push_back(std::move(failed));
        return result;
    }

    const std::string so_str = so_path.string();
    void* handle = ::dlopen(so_str.c_str(), RTLD_LOCAL | RTLD_NOW);
    if (handle == nullptr) {
        PluginDescriptor failed{};
        failed.id          = bundle_str;
        failed.name        = bundle_or_so_path.filename().string();
        failed.format      = PluginFormat::Vst3;
        failed.binary_path = bundle_str;
        failed.is_yabridge = is_yabridge;
        failed.status      = ScanStatus::Failed;
        failed.mtime       = mtime;
        result.push_back(std::move(failed));
        return result;
    }

    auto module_entry =
        reinterpret_cast<vst3::ModuleEntryProc>(::dlsym(handle, "ModuleEntry"));
    auto module_exit =
        reinterpret_cast<vst3::ModuleExitProc>(::dlsym(handle, "ModuleExit"));
    auto get_factory =
        reinterpret_cast<vst3::GetFactoryProc>(::dlsym(handle, "GetPluginFactory"));

    if (module_entry != nullptr && !module_entry(handle)) {
        ::dlclose(handle);
        return result;
    }

    if (get_factory != nullptr) {
        if (vst3::IPluginFactory* factory = get_factory()) {
            vst3::PFactoryInfo finfo{};
            (void)factory->getFactoryInfo(&finfo);

            vst3::IPluginFactory2* factory2 = nullptr;
            void* raw_f2 = nullptr;
            if (factory->queryInterface(vst3::kIPluginFactory2Iid.data(), &raw_f2) ==
                vst3::kResultOk) {
                factory2 = static_cast<vst3::IPluginFactory2*>(raw_f2);
            }

            const std::int32_t count = factory->countClasses();
            for (std::int32_t i = 0; i < count; ++i) {
                vst3::PClassInfo cinfo{};
                if (factory->getClassInfo(i, &cinfo) != vst3::kResultOk) {
                    continue;
                }
                if (std::strcmp(cinfo.category, "Audio Module Class") != 0) {
                    continue;
                }
                static constexpr char kHex[] = "0123456789ABCDEF";
                std::array<char, 33> cid_hex{};
                for (std::size_t b = 0; b < 16; ++b) {
                    cid_hex[b * 2]     = kHex[(cinfo.cid[b] >> 4U) & 0x0FU];
                    cid_hex[b * 2 + 1] = kHex[cinfo.cid[b] & 0x0FU];
                }
                cid_hex[32] = '\0';

                PluginDescriptor pd{};
                pd.id          = std::string("vst3.") + cid_hex.data();
                pd.name        = cinfo.name;
                pd.vendor      = finfo.vendor;
                pd.version     = "1.0";
                pd.format      = PluginFormat::Vst3;
                pd.binary_path = bundle_str;
                pd.is_yabridge = is_yabridge;
                pd.status      = ScanStatus::Ok;
                pd.mtime       = mtime;

                bool is_inst = contains_case_insensitive(pd.name, "synth") ||
                               contains_case_insensitive(pd.name, "instrument");
                if (factory2 != nullptr) {
                    vst3::PClassInfo2 cinfo2{};
                    if (factory2->getClassInfo2(i, &cinfo2) == vst3::kResultOk) {
                        if (cinfo2.vendor[0] != '\0') {
                            pd.vendor = cinfo2.vendor;
                        }
                        if (cinfo2.version[0] != '\0') {
                            pd.version = cinfo2.version;
                        }
                        if (contains_case_insensitive(cinfo2.sub_categories, "Instrument")) {
                            is_inst = true;
                        }
                    }
                }
                pd.is_instrument = is_inst;
                pd.is_effect     = true;
                result.push_back(std::move(pd));
            }

            if (factory2 != nullptr) {
                factory2->release();
            }
            factory->release();
        }
    }

    if (module_exit != nullptr) {
        module_exit();
    }
    ::dlclose(handle);

    for (auto& pd : result) {
        std::string_view cid_hex = pd.id;
        if (cid_hex.starts_with("vst3.")) {
            cid_hex.remove_prefix(5);
        }
        if (auto host = Vst3Host::create(bundle_str, cid_hex)) {
            pd.has_gui       = host->has_gui();
            pd.is_instrument = (host->kind() == audio::DeviceKind::Instrument);
            pd.is_effect     = true;
        }
    }

    return result;
}

void collect_candidate_binaries(
    const std::filesystem::path& dir,
    std::vector<std::filesystem::path>& out) {
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) {
        return;
    }
    if (std::filesystem::is_regular_file(dir, ec)) {
        const auto ext = dir.extension().string();
        if (ext == ".clap" || ext == ".vst3") {
            out.push_back(dir);
        }
        return;
    }

    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
         !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec)) {
        const auto& p = it->path();
        const auto ext = p.extension().string();
        if (ext == ".clap" || ext == ".vst3") {
            out.push_back(p);
            if (it->is_directory(ec)) {
                it.disable_recursion_pending();
            }
        }
    }
}

} // namespace

const char* plugin_format_label(PluginFormat fmt) noexcept {
    switch (fmt) {
    case PluginFormat::Builtin:
        return "builtin";
    case PluginFormat::Clap:
        return "clap";
    case PluginFormat::Vst3:
        return "vst3";
    }
    return "unknown";
}

bool detect_yabridge_binary(const std::filesystem::path& binary_or_bundle_path) {
    std::error_code ec;
    if (!std::filesystem::exists(binary_or_bundle_path, ec)) {
        return false;
    }

    const std::string path_str = binary_or_bundle_path.string();
    if (contains_case_insensitive(path_str, "yabridge")) {
        return true;
    }

    // Check companion .dll files next to the plugin or inside bundle
    const auto parent = binary_or_bundle_path.parent_path();
    const auto stem   = binary_or_bundle_path.stem().string();
    if (!parent.empty()) {
        if (std::filesystem::exists(parent / (stem + ".dll"), ec)) {
            return true;
        }
    }

    std::filesystem::path binary_file = binary_or_bundle_path;
    if (std::filesystem::is_directory(binary_or_bundle_path, ec)) {
        for (auto it = std::filesystem::recursive_directory_iterator(binary_or_bundle_path, ec);
             !ec && it != std::filesystem::recursive_directory_iterator();
             it.increment(ec)) {
            const auto ext = it->path().extension().string();
            if (ext == ".dll" || contains_case_insensitive(it->path().filename().string(), "yabridge")) {
                return true;
            }
            if (ext == ".so") {
                binary_file = it->path();
            }
        }
    }

    if (std::filesystem::is_regular_file(binary_file, ec)) {
        std::ifstream ifs(binary_file, std::ios::binary);
        if (ifs) {
            std::string buf(65536, '\0');
            ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            buf.resize(static_cast<std::size_t>(ifs.gcount()));
            if (buf.find("libyabridge") != std::string::npos ||
                buf.find("yabridge_version") != std::string::npos ||
                buf.find("yabridge") != std::string::npos) {
                return true;
            }
        }
    }
    return false;
}

std::vector<PluginDescriptor> scan_single_binary_in_process(
    const std::filesystem::path& binary_or_bundle_path) {
    const bool is_yab = detect_yabridge_binary(binary_or_bundle_path);
    const std::int64_t mtime = file_mtime_seconds(binary_or_bundle_path);
    const auto ext = binary_or_bundle_path.extension().string();

    if (ext == ".clap") {
        return scan_clap_binary_in_process(binary_or_bundle_path, is_yab, mtime);
    }
    if (ext == ".vst3") {
        return scan_vst3_binary_in_process(binary_or_bundle_path, is_yab, mtime);
    }
    return {};
}

std::string serialize_descriptors_json(const std::vector<PluginDescriptor>& list) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& d : list) {
        arr.push_back({
            {"id", d.id},
            {"name", d.name},
            {"vendor", d.vendor},
            {"version", d.version},
            {"format", static_cast<int>(d.format)},
            {"binary_path", d.binary_path},
            {"is_instrument", d.is_instrument},
            {"is_effect", d.is_effect},
            {"is_yabridge", d.is_yabridge},
            {"has_gui", d.has_gui},
            {"status", static_cast<int>(d.status)},
            {"mtime", d.mtime},
        });
    }
    return arr.dump(2);
}

std::vector<PluginDescriptor> deserialize_descriptors_json(std::string_view json_text) {
    std::vector<PluginDescriptor> out;
    if (json_text.empty()) {
        return out;
    }
    const auto parsed = nlohmann::json::parse(json_text, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_array()) {
        return out;
    }
    for (const auto& item : parsed) {
        if (!item.is_object()) {
            continue;
        }
        PluginDescriptor d{};
        d.id            = item.value("id", std::string{});
        d.name          = item.value("name", std::string{});
        d.vendor        = item.value("vendor", std::string{});
        d.version       = item.value("version", std::string{});
        d.format        = static_cast<PluginFormat>(item.value("format", 0));
        d.binary_path   = item.value("binary_path", std::string{});
        d.is_instrument = item.value("is_instrument", false);
        d.is_effect     = item.value("is_effect", true);
        d.is_yabridge   = item.value("is_yabridge", false);
        d.has_gui       = item.value("has_gui", false);
        d.status        = static_cast<ScanStatus>(item.value("status", 0));
        d.mtime         = item.value("mtime", std::int64_t{0});
        if (!d.id.empty()) {
            out.push_back(std::move(d));
        }
    }
    return out;
}

PluginScanner::PluginScanner() : worker_path_(detect_default_worker_executable()) {
    populate_builtins_locked();
}

PluginScanner& PluginScanner::global() {
    static PluginScanner instance;
    return instance;
}

void PluginScanner::set_worker_executable(std::filesystem::path worker_path) {
    const std::scoped_lock lock(mutex_);
    worker_path_ = std::move(worker_path);
}

std::filesystem::path PluginScanner::worker_executable() const {
    const std::scoped_lock lock(mutex_);
    return worker_path_;
}

std::vector<std::filesystem::path> PluginScanner::default_search_paths() {
    std::vector<std::filesystem::path> paths;
    const char* home = std::getenv("HOME");
    if (home != nullptr && *home != '\0') {
        const std::filesystem::path home_dir{home};
        paths.push_back(home_dir / ".clap");
        paths.push_back(home_dir / ".vst3");
    }
    paths.emplace_back("/usr/lib/clap");
    paths.emplace_back("/usr/local/lib/clap");
    paths.emplace_back("/usr/lib/vst3");
    paths.emplace_back("/usr/local/lib/vst3");

    split_colon_paths(std::getenv("CLAP_PATH"), paths);
    split_colon_paths(std::getenv("VST3_PATH"), paths);

    std::error_code ec;
    const auto self_exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !self_exe.empty()) {
        const auto local_plugins = self_exe.parent_path() / "plugins";
        if (std::filesystem::exists(local_plugins, ec)) {
            paths.push_back(local_plugins);
        }
    }
    return paths;
}

void PluginScanner::populate_builtins_locked() {
    auto add_builtin = [this](const char* id, const char* name, bool is_inst, bool is_fx) {
        auto it = std::ranges::find_if(descriptors_,
                                       [id](const PluginDescriptor& d) { return d.id == id; });
        if (it != descriptors_.end()) {
            return;
        }
        PluginDescriptor d{};
        d.id            = id;
        d.name          = name;
        d.vendor        = "Baccan Audio";
        d.version       = "0.1.0";
        d.format        = PluginFormat::Builtin;
        d.is_instrument = is_inst;
        d.is_effect     = is_fx;
        d.has_gui       = false;
        d.status        = ScanStatus::Ok;
        descriptors_.push_back(std::move(d));
    };

    add_builtin("builtin.basic_synth", "Baccan Multi-Wave Synth", true, false);
    add_builtin("baccan.synth", "Baccan Multi-Wave Synth", true, false);
    add_builtin("baccan.drums", "Baccan Drum Machine", true, false);
    add_builtin("baccan.sampler", "Baccan Sampler", true, false);
    add_builtin("baccan.player", core::kPlayerName, true, false);
    add_builtin("builtin.delay", "Baccan Delay Pro", false, true);
    add_builtin("baccan.delay", "Baccan Delay Pro", false, true);
    add_builtin("builtin.reverb", "Baccan Reverb Pro", false, true);
    add_builtin("baccan.reverb", "Baccan Reverb Pro", false, true);
    add_builtin("baccan.chorus", "Baccan Stereo Chorus", false, true);
    add_builtin("baccan.vocoder", "Baccan Vocoder", false, true);
    add_builtin("baccan.livetune", "Baccan Live Tune", false, true);
    add_builtin("baccan.eq3", "Baccan Equalizer", false, true);
    add_builtin("baccan.voice", "Baccan Voice", false, true);
    add_builtin("baccan.compressor", "Baccan Bus Compressor", false, true);
    add_builtin("baccan.limiter", "Baccan Limiter", false, true);
    add_builtin("baccan.spectrum", "Baccan Spectrum", false, true);
    add_builtin("baccan.scope", "Baccan Scope", false, true);
    add_builtin("baccan.vectorscope", "Baccan Vectorscope", false, true);
    add_builtin("baccan.meter", "Baccan Meter", false, true);
    add_builtin("baccan.visualizer", "Baccan Visualizer", false, true);
}

std::vector<PluginDescriptor> PluginScanner::scan_binary_out_of_process(
    const std::filesystem::path& candidate_path) const {
    const std::filesystem::path worker = worker_executable();
    std::error_code ec;
    if (worker.empty() || !std::filesystem::exists(worker, ec)) {
        return scan_single_binary_in_process(candidate_path);
    }

    std::array<int, 2> pipe_fds{-1, -1};
    if (::pipe(pipe_fds.data()) != 0) {
        return scan_single_binary_in_process(candidate_path);
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipe_fds[0]);
        ::close(pipe_fds[1]);
        return scan_single_binary_in_process(candidate_path);
    }

    if (pid == 0) {
        // Child process: redirect stdout to pipe and exec worker
        ::close(pipe_fds[0]);
        (void)::dup2(pipe_fds[1], STDOUT_FILENO);
        ::close(pipe_fds[1]);

        const std::string worker_str = worker.string();
        const std::string arg_scan   = "--scan";
        const std::string path_str   = candidate_path.string();
        std::array<char*, 4> argv{
            const_cast<char*>(worker_str.c_str()),
            const_cast<char*>(arg_scan.c_str()),
            const_cast<char*>(path_str.c_str()),
            nullptr,
        };
        ::execv(worker_str.c_str(), argv.data());
        ::_exit(127);
    }

    ::close(pipe_fds[1]);

    std::string output;
    std::array<char, 1024> buf{};
    int status = 0;
    bool finished = false;
    // Bridged Windows plugins start a Wine process (cold prefix start can take >10 s).
    const auto timeout = detect_yabridge_binary(candidate_path) ? std::chrono::milliseconds(45000)
                                                                : std::chrono::milliseconds(8000);
    const auto deadline = std::chrono::steady_clock::now() + timeout;

    // Drain the pipe while waiting (a full pipe would block the worker) and never block on
    // read(): Wine helper processes spawned by yabridge may inherit the pipe and keep it open.
    const auto drain = [&](int timeout_ms) {
        pollfd pfd{pipe_fds[0], POLLIN, 0};
        while (::poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN) != 0) {
            const ssize_t n = ::read(pipe_fds[0], buf.data(), buf.size());
            if (n <= 0) {
                break;
            }
            output.append(buf.data(), static_cast<std::size_t>(n));
            timeout_ms = 0;
        }
    };
    while (std::chrono::steady_clock::now() < deadline) {
        drain(5);
        const pid_t w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            finished = true;
            break;
        }
    }

    if (!finished) {
        ::kill(pid, SIGKILL);
        (void)::waitpid(pid, &status, 0);
    } else {
        drain(50);
    }
    ::close(pipe_fds[0]);

    const bool crashed = !finished || WIFSIGNALED(status) ||
                         (WIFEXITED(status) && (WEXITSTATUS(status) >= 128));
    if (crashed) {
        PluginDescriptor crashed_desc{};
        crashed_desc.id          = candidate_path.string();
        crashed_desc.name        = candidate_path.filename().string();
        crashed_desc.format      = (candidate_path.extension() == ".clap") ? PluginFormat::Clap
                                                                           : PluginFormat::Vst3;
        crashed_desc.binary_path = candidate_path.string();
        crashed_desc.is_yabridge = detect_yabridge_binary(candidate_path);
        crashed_desc.status      = ScanStatus::Crashed;
        crashed_desc.mtime       = file_mtime_seconds(candidate_path);
        return {std::move(crashed_desc)};
    }

    auto parsed = deserialize_descriptors_json(output);
    if (parsed.empty()) {
        PluginDescriptor failed_desc{};
        failed_desc.id          = candidate_path.string();
        failed_desc.name        = candidate_path.filename().string();
        failed_desc.format      = (candidate_path.extension() == ".clap") ? PluginFormat::Clap
                                                                          : PluginFormat::Vst3;
        failed_desc.binary_path = candidate_path.string();
        failed_desc.is_yabridge = detect_yabridge_binary(candidate_path);
        failed_desc.status      = ScanStatus::Failed;
        failed_desc.mtime       = file_mtime_seconds(candidate_path);
        return {std::move(failed_desc)};
    }
    return parsed;
}

std::vector<std::filesystem::path> PluginScanner::search_paths(
    const std::vector<std::filesystem::path>& extra) {
    std::vector<std::filesystem::path> paths = default_search_paths();
    for (const auto& p : extra) {
        auto norm = p.lexically_normal();
        if (norm.has_parent_path() && !norm.has_filename()) {
            norm = norm.parent_path(); // "/a/b/" → "/a/b"
        }
        if (!p.empty() && std::ranges::find(paths, norm) == paths.end()) {
            paths.push_back(norm);
        }
    }
    return paths;
}

std::size_t PluginScanner::scan_directories(
    const std::vector<std::filesystem::path>& directories,
    bool                                      out_of_process,
    const ScanProgress&                       progress) {
    std::vector<std::filesystem::path> candidates;
    for (const auto& dir : directories) {
        collect_candidate_binaries(dir, candidates);
    }
    // Overlapping search paths (e.g. ~/.vst3 and ~/.vst3/yabridge) must not scan twice.
    std::ranges::sort(candidates);
    candidates.erase(std::ranges::unique(candidates).begin(), candidates.end());

    std::size_t added_or_updated = 0;
    std::size_t done = 0;
    for (const auto& candidate : candidates) {
        if (progress && !progress(done, candidates.size(), candidate)) {
            break;
        }
        ++done;
        auto scanned = out_of_process ? scan_binary_out_of_process(candidate)
                                      : scan_single_binary_in_process(candidate);
        const std::scoped_lock lock(mutex_);
        // A binary's new scan result replaces everything previously known about that binary.
        // Matching by id is not enough: a failed scan is stored under the file path as its id, so a
        // later successful scan (real plugin id) would otherwise leave the stale "Crashed" entry
        // next to the good one (seen with Kontakt 8 via yabridge after a 45 s cold-start timeout).
        const std::string candidate_str = candidate.string();
        std::erase_if(descriptors_, [&candidate_str](const PluginDescriptor& existing) {
            return existing.format != PluginFormat::Builtin &&
                   existing.binary_path == candidate_str;
        });
        for (auto& desc : scanned) {
            descriptors_.push_back(std::move(desc));
            ++added_or_updated;
        }
    }
    return added_or_updated;
}

std::size_t PluginScanner::scan_default_paths(bool out_of_process) {
    return scan_directories(default_search_paths(), out_of_process);
}

bool PluginScanner::save_cache(const std::filesystem::path& cache_path) const {
    std::vector<PluginDescriptor> copy;
    {
        const std::scoped_lock lock(mutex_);
        for (const auto& d : descriptors_) {
            if (d.format != PluginFormat::Builtin) {
                copy.push_back(d);
            }
        }
    }
    std::error_code ec;
    if (cache_path.has_parent_path()) {
        std::filesystem::create_directories(cache_path.parent_path(), ec);
    }
    std::ofstream ofs(cache_path);
    if (!ofs) {
        return false;
    }
    ofs << serialize_descriptors_json(copy);
    return ofs.good();
}

bool PluginScanner::load_cache(const std::filesystem::path& cache_path) {
    const std::ifstream ifs(cache_path);
    if (!ifs) {
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    auto loaded = deserialize_descriptors_json(oss.str());

    const std::scoped_lock lock(mutex_);
    descriptors_.clear();
    populate_builtins_locked();
    for (auto& d : loaded) {
        if (d.format != PluginFormat::Builtin) {
            descriptors_.push_back(std::move(d));
        }
    }
    return true;
}

std::vector<PluginDescriptor> PluginScanner::descriptors() const {
    const std::scoped_lock lock(mutex_);
    return descriptors_;
}

void PluginScanner::add_descriptor(PluginDescriptor descriptor) {
    const std::scoped_lock lock(mutex_);
    descriptors_.push_back(std::move(descriptor));
}

std::vector<PluginDescriptor> PluginScanner::listed_descriptors() const {
    const std::scoped_lock lock(mutex_);
    static constexpr std::array<std::string_view, 3> kLegacyAliases{"builtin.basic_synth", "builtin.delay",
                                                                    "builtin.reverb"};
    std::vector<PluginDescriptor> out;
    for (const PluginDescriptor& d : descriptors_) {
        if (d.format == PluginFormat::Builtin &&
            std::ranges::find(kLegacyAliases, std::string_view(d.id)) != kLegacyAliases.end()) {
            continue;
        }
        if (d.format != PluginFormat::Builtin && d.vendor == "Baccan Audio") {
            const bool has_builtin_twin = std::ranges::any_of(descriptors_, [&d](const PluginDescriptor& b) {
                return b.format == PluginFormat::Builtin && b.name == d.name;
            });
            if (has_builtin_twin) {
                continue;
            }
        }
        out.push_back(d);
    }
    return out;
}

std::optional<PluginDescriptor> PluginScanner::find_descriptor(std::string_view plugin_id) const {
    const std::scoped_lock lock(mutex_);
    for (const auto& d : descriptors_) {
        if (d.id == plugin_id && d.status == ScanStatus::Ok) {
            return d;
        }
    }
    return std::nullopt;
}

void PluginScanner::register_descriptor(PluginDescriptor desc) {
    const std::scoped_lock lock(mutex_);
    auto it = std::ranges::find_if(descriptors_,
                                   [&desc](const PluginDescriptor& existing) {
                                       return existing.id == desc.id;
                                   });
    if (it != descriptors_.end()) {
        *it = std::move(desc);
    } else {
        descriptors_.push_back(std::move(desc));
    }
}

void PluginScanner::clear_external_descriptors() {
    const std::scoped_lock lock(mutex_);
    descriptors_.clear();
    populate_builtins_locked();
}

std::unique_ptr<audio::AudioDevice> PluginScanner::create_device(
    std::string_view plugin_id,
    bool             is_on_aux) const {
    if (auto builtin = audio::create_builtin_device(plugin_id, is_on_aux)) {
        return builtin;
    }

    const auto desc_opt = find_descriptor(plugin_id);
    if (!desc_opt.has_value()) {
        return nullptr;
    }
    const auto& desc = *desc_opt;
    if (desc.format == PluginFormat::Clap) {
        return ClapHost::create(desc.binary_path, desc.id);
    }
    if (desc.format == PluginFormat::Vst3) {
        std::string_view cid_hex = desc.id;
        if (cid_hex.starts_with("vst3.")) {
            cid_hex.remove_prefix(5);
        }
        auto host = Vst3Host::create(desc.binary_path, cid_hex);
        if (host != nullptr && desc.status == ScanStatus::Ok) {
            host->set_has_gui_hint(desc.has_gui); // avoid creating an editor just to probe
        }
        return host;
    }
    return nullptr;
}

} // namespace baccan::plugins

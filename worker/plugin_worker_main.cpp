#include "audio/devices/basic_synth.hpp"
#include "audio/devices/builtin_delay.hpp"
#include "baccan/version.hpp"
#include "plugins/clap_host.hpp"
#include "plugins/plugin_scanner.hpp"
#include "plugins/sandbox_ipc.hpp"
#include "plugins/vst3_host.hpp"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace {

int run_scan_mode(const std::filesystem::path& binary_path) {
    const auto descriptors = baccan::plugins::scan_single_binary_in_process(binary_path);
    std::cout << baccan::plugins::serialize_descriptors_json(descriptors) << '\n';
    std::cout.flush();
    return descriptors.empty() ? 1 : 0;
}

int run_worker_session(std::string_view shm_name, std::string_view socket_path) {
    baccan::plugins::SandboxShmChannel    shm;
    baccan::plugins::SandboxControlSocket sock;

    if (!shm.open_worker(shm_name)) {
        return 2;
    }
    if (!sock.connect_to_host(socket_path)) {
        return 3;
    }

    std::unique_ptr<baccan::audio::AudioDevice> device =
        std::make_unique<baccan::audio::BuiltinDelay>();
    device->activate(48000.0, 4096U);

    std::array<char, 256> cmd_buf{};
    while (shm.worker_process_once(device.get())) {
        if (sock.recv_line(cmd_buf.data(), cmd_buf.size(), 1U)) {
            const std::string_view cmd{cmd_buf.data()};
            if (cmd == "PING") {
                (void)sock.send_line("PONG");
            } else if (cmd == "SHUTDOWN") {
                (void)sock.send_line("BYE");
                break;
            } else if (cmd.starts_with("LOAD_CLAP ")) {
                const std::string_view rest = cmd.substr(10);
                const std::size_t sep       = rest.find(' ');
                if (sep != std::string_view::npos) {
                    const std::string_view bin_path = rest.substr(0, sep);
                    const std::string_view plug_id  = rest.substr(sep + 1);
                    if (auto loaded = baccan::plugins::ClapHost::create(bin_path, plug_id)) {
                        loaded->activate(48000.0, 4096U);
                        device = std::move(loaded);
                        (void)sock.send_line("OK");
                    } else {
                        (void)sock.send_line("ERR");
                    }
                } else {
                    (void)sock.send_line("ERR");
                }
            } else if (cmd.starts_with("LOAD_VST3 ")) {
                const std::string_view rest = cmd.substr(10);
                const std::size_t sep       = rest.find(' ');
                const std::string_view bin_path =
                    (sep != std::string_view::npos) ? rest.substr(0, sep) : rest;
                const std::string_view cid_hex =
                    (sep != std::string_view::npos) ? rest.substr(sep + 1) : std::string_view{};
                if (auto loaded = baccan::plugins::Vst3Host::create(bin_path, cid_hex)) {
                    loaded->activate(48000.0, 4096U);
                    device = std::move(loaded);
                    (void)sock.send_line("OK");
                } else {
                    (void)sock.send_line("ERR");
                }
            } else if (cmd.starts_with("SET_PARAM ")) {
                std::uint32_t pid = 0U;
                float val         = 0.0F;
                if (std::sscanf(cmd_buf.data() + 10, "%u %f", &pid, &val) == 2 &&
                    device != nullptr) {
                    device->set_param_normalized(pid, val);
                    (void)sock.send_line("OK");
                } else {
                    (void)sock.send_line("ERR");
                }
            } else if (cmd == "CRASH_TEST") {
                // Deliberate worker process termination to verify host auto-bypass isolation (M10)
                std::_Exit(139);
            }
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::string scan_path;
    std::string shm_name;
    std::string socket_path;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--scan" && (i + 1) < argc) {
            scan_path = argv[++i];
        } else if (arg == "--shm" && (i + 1) < argc) {
            shm_name = argv[++i];
        } else if (arg == "--socket" && (i + 1) < argc) {
            socket_path = argv[++i];
        } else if (arg == "--version") {
            std::cout << "baccan-plugin-worker " << baccan::kVersionString << '\n';
            return 0;
        }
    }

    if (!scan_path.empty()) {
        return run_scan_mode(scan_path);
    }
    if (!shm_name.empty() && !socket_path.empty()) {
        return run_worker_session(shm_name, socket_path);
    }

    std::cerr << "Usage: baccan-plugin-worker --scan <plugin_path> | --shm <name> --socket <path>\n";
    return 1;
}

#include "audio/audio_graph.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "core/base64.hpp"
#include "core/project_io.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "plugins/clap_host.hpp"
#include "plugins/plugin_event_loop.hpp"
#include "plugins/plugin_scanner.hpp"
#include "plugins/sandbox_host.hpp"
#include "plugins/sandbox_ipc.hpp"
#include "plugins/vst3_abi.hpp"
#include "plugins/vst3_host.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

std::filesystem::path test_plugins_dir() {
#if defined(BACCAN_TEST_PLUGINS_DIR)
    return {BACCAN_TEST_PLUGINS_DIR};
#else
    return std::filesystem::current_path();
#endif
}

std::filesystem::path test_worker_exe() {
#if defined(BACCAN_TEST_WORKER_EXE)
    return {BACCAN_TEST_WORKER_EXE};
#else
    return std::filesystem::current_path() / "baccan-plugin-worker";
#endif
}

float rms_energy(const float* buf, std::size_t n) noexcept {
    if (n == 0) {
        return 0.0F;
    }
    double sum = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        sum += static_cast<double>(buf[i]) * static_cast<double>(buf[i]);
    }
    return static_cast<float>(std::sqrt(sum / static_cast<double>(n)));
}

} // namespace

TEST_CASE("Base64 encode and decode round-trip for plugin state blobs", "[plugins][m4]") {
    const std::vector<std::uint8_t> payload = {0x00, 0x01, 0x42, 0xFF, 0x7F, 0x80, 0x55, 0xAA, 0x13};
    const std::string encoded = baccan::core::base64_encode(payload.data(), payload.size());
    REQUIRE(!encoded.empty());
    const std::vector<std::uint8_t> decoded = baccan::core::base64_decode(encoded);
    REQUIRE(decoded == payload);
}

TEST_CASE("VST3 Linux GUI interface IDs match the Steinberg SDK", "[plugins][m4]") {
    // Values from pluginterfaces/gui/iplugview.h (DECLARE_CLASS_IID), non-COM byte order.
    CHECK(baccan::plugins::vst3::kIPlugViewIid ==
          baccan::plugins::vst3::make_tuid(0x5BC32507, 0xD06049EA, 0xA6151B52, 0x2B755B29));
    CHECK(baccan::plugins::vst3::kIPlugFrameIid ==
          baccan::plugins::vst3::make_tuid(0x367FAF01, 0xAFA94693, 0x8D4DA2A0, 0xED0882A3));
    CHECK(baccan::plugins::vst3::kIEventHandlerIid ==
          baccan::plugins::vst3::make_tuid(0x561E65C9, 0x13A0496F, 0x813A2C35, 0x654D7983));
    CHECK(baccan::plugins::vst3::kITimerHandlerIid ==
          baccan::plugins::vst3::make_tuid(0x10BDD94F, 0x41424774, 0x821FAD8F, 0xECA72CA9));
    CHECK(baccan::plugins::vst3::kIRunLoopIid ==
          baccan::plugins::vst3::make_tuid(0x18C35366, 0x97764F1A, 0x9C5B8385, 0x7A871389));
}

TEST_CASE("A VST3 bundle resolves to the binary for this CPU only", "[plugins][m4][arm64]") {
    namespace fs = std::filesystem;
    using baccan::plugins::Vst3Host;
    REQUIRE(*Vst3Host::kBundleArchDir != '\0'); // every CPU Baccan builds on has a VST3 folder name
    const fs::path root = fs::temp_directory_path() / ("baccan-vst3-arch-" + std::to_string(::getpid()));
    fs::remove_all(root);
    const fs::path native = root / "Native.vst3";
    const fs::path foreign = root / "Foreign.vst3";
    const std::string other = std::string_view(Vst3Host::kBundleArchDir) == "x86_64-linux" ? "aarch64-linux"
                                                                                            : "x86_64-linux";
    fs::create_directories(native / "Contents" / Vst3Host::kBundleArchDir);
    fs::create_directories(foreign / "Contents" / other);
    for (const fs::path& so : {native / "Contents" / Vst3Host::kBundleArchDir / "Native.so",
                               foreign / "Contents" / other / "Foreign.so"}) {
        std::FILE* f = std::fopen(so.c_str(), "wb");
        REQUIRE(f != nullptr);
        std::fclose(f);
    }

    CHECK(Vst3Host::resolve_vst3_binary(native) == native / "Contents" / Vst3Host::kBundleArchDir / "Native.so");
    CHECK(Vst3Host::resolve_vst3_binary(foreign).empty()); // another CPU's binary is never loaded
    const fs::path loose = native / "Contents" / Vst3Host::kBundleArchDir / "Native.so";
    CHECK(Vst3Host::resolve_vst3_binary(loose) == loose); // a plain .so stays as given
    fs::remove_all(root);
}

TEST_CASE("PluginEventLoop dispatches POSIX FDs and repeating timers", "[plugins][m4]") {
    auto& loop = baccan::plugins::PluginEventLoop::instance();

    std::array<int, 2> pipe_fds{-1, -1};
    REQUIRE(::pipe(pipe_fds.data()) == 0);

    int fd_callbacks = 0;
    const auto fd_cb = [&fd_callbacks](int /*fd*/, std::uint32_t /*flags*/) {
        ++fd_callbacks;
    };
    const bool fd_ok = loop.register_fd(pipe_fds[0], baccan::plugins::kPosixFdRead, fd_cb);
    REQUIRE(fd_ok);

    const char byte = 'x';
    REQUIRE(::write(pipe_fds[1], &byte, 1) == 1);
    (void)loop.poll_once();
    CHECK(fd_callbacks >= 1);

    char drain = '\0';
    CHECK(::read(pipe_fds[0], &drain, 1) == 1);
    (void)loop.unregister_fd(pipe_fds[0]);
    ::close(pipe_fds[0]);
    ::close(pipe_fds[1]);

    int timer_callbacks = 0;
    std::uint32_t timer_id = 0;
    const auto timer_cb = [&timer_callbacks](std::uint32_t /*id*/) {
        ++timer_callbacks;
    };
    const bool timer_ok = loop.register_timer(5U, timer_cb, timer_id);
    REQUIRE(timer_ok);
    REQUIRE(timer_id != 0U);

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    (void)loop.poll_once();
    CHECK(timer_callbacks >= 1);
    CHECK(loop.unregister_timer(timer_id));
}

TEST_CASE("Out-of-process PluginScanner isolates crashing plugin and caches CLAP/VST3/yabridge",
          "[plugins][m4]") {
    // The crash test plugin raises SIGSEGV: under AddressSanitizer the worker would catch it and
    // exit with status 1 instead of dying from the signal the scanner is meant to detect.
    ::setenv("ASAN_OPTIONS", "handle_segv=0", 0);
    auto& scanner = baccan::plugins::PluginScanner::global();
    scanner.clear_external_descriptors();
    scanner.set_worker_executable(test_worker_exe());

    const auto plugin_dir = test_plugins_dir();
    REQUIRE(std::filesystem::exists(plugin_dir / "test_synth.clap"));
    REQUIRE(std::filesystem::exists(plugin_dir / "test_vst3.vst3"));
    REQUIRE(std::filesystem::exists(plugin_dir / "test_yabridge.vst3"));
    REQUIRE(std::filesystem::exists(plugin_dir / "crash_on_scan.clap"));

    const std::size_t found = scanner.scan_directories({plugin_dir}, /*out_of_process=*/true);
    REQUIRE(found >= 4U);

    const auto all = scanner.descriptors();
    bool saw_clap     = false;
    bool saw_vst3     = false;
    bool saw_yabridge = false;
    bool saw_crashed  = false;

    for (const auto& d : all) {
        if (d.id == "org.baccan.test.clap_synth") {
            saw_clap = true;
            CHECK(d.status == baccan::plugins::ScanStatus::Ok);
            CHECK(d.format == baccan::plugins::PluginFormat::Clap);
            CHECK(d.is_instrument);
            CHECK(d.has_gui);
        } else if (d.name == "Baccan Native VST3 Synth") {
            saw_vst3 = true;
            CHECK(d.status == baccan::plugins::ScanStatus::Ok);
            CHECK(d.format == baccan::plugins::PluginFormat::Vst3);
            CHECK(d.is_instrument);
            CHECK(!d.is_yabridge);
            CHECK(d.has_gui);
        } else if (d.name == "Baccan Yabridge Test Synth") {
            saw_yabridge = true;
            CHECK(d.status == baccan::plugins::ScanStatus::Ok);
            CHECK(d.format == baccan::plugins::PluginFormat::Vst3);
            CHECK(d.is_yabridge);
            CHECK(d.has_gui);
        } else if (d.status == baccan::plugins::ScanStatus::Crashed) {
            saw_crashed = true;
        }
    }

    CHECK(saw_clap);
    CHECK(saw_vst3);
    CHECK(saw_yabridge);
    CHECK(saw_crashed);

    const auto cache_path = std::filesystem::temp_directory_path() / "baccan_m4_cache_test.json";
    REQUIRE(scanner.save_cache(cache_path));
    scanner.clear_external_descriptors();
    REQUIRE(scanner.load_cache(cache_path));
    CHECK(scanner.find_descriptor("org.baccan.test.clap_synth").has_value());
    std::error_code ec;
    std::filesystem::remove(cache_path, ec);
}

TEST_CASE("A successful rescan replaces a binary's stale Crashed entry", "[plugins][m4]") {
    auto& scanner = baccan::plugins::PluginScanner::global();
    scanner.clear_external_descriptors();
    scanner.set_worker_executable(test_worker_exe());

    const auto binary = test_plugins_dir() / "test_synth.clap";
    REQUIRE(std::filesystem::exists(binary));

    // What a timed-out scan leaves behind: id = file path, status Crashed.
    baccan::plugins::PluginDescriptor stale{};
    stale.id          = binary.string();
    stale.name        = binary.filename().string();
    stale.format      = baccan::plugins::PluginFormat::Clap;
    stale.binary_path = binary.string();
    stale.status      = baccan::plugins::ScanStatus::Crashed;
    scanner.register_descriptor(stale);

    (void)scanner.scan_directories({test_plugins_dir()}, /*out_of_process=*/true);

    std::size_t entries_for_binary = 0;
    for (const auto& d : scanner.descriptors()) {
        if (d.binary_path == binary.string()) {
            ++entries_for_binary;
            CHECK(d.status == baccan::plugins::ScanStatus::Ok);
            CHECK(d.id == "org.baccan.test.clap_synth");
        }
    }
    CHECK(entries_for_binary == 1U);
}

TEST_CASE("ClapHost processes RT audio/MIDI with zero allocations, saves state, and attaches X11 GUI",
          "[plugins][m4]") {
    const auto clap_path = test_plugins_dir() / "test_synth.clap";
    auto host = baccan::plugins::ClapHost::create(clap_path.string(), "org.baccan.test.clap_synth");
    REQUIRE(host != nullptr);
    CHECK(host->kind() == baccan::audio::DeviceKind::Instrument);
    REQUIRE(host->param_count() == 2U);
    CHECK(host->has_state_stream());
    CHECK(host->has_gui());

    host->activate(48000.0, 256U);

    // Parameter read/write/format
    host->set_param_normalized(0U, 0.5F);
    CHECK(host->get_param_normalized(0U) == Catch::Approx(0.5F));
    std::array<char, 32> fmt_buf{};
    host->format_param(1U, 0.5F, fmt_buf.data(), fmt_buf.size());
    CHECK(std::string_view(fmt_buf.data()).find("Hz") != std::string_view::npos);

    // RT audio + MIDI processing with 0 heap allocations
    std::array<float, 256> out_l{};
    std::array<float, 256> out_r{};
    baccan::audio::NoteEvent note_on{};
    note_on.type          = baccan::audio::NoteEventType::NoteOn;
    note_on.key           = 60;
    note_on.velocity      = 0.9F;
    note_on.sample_offset = 0;

    baccan::audio::ProcessContext ctx{};
    ctx.out_l            = out_l.data();
    ctx.out_r            = out_r.data();
    ctx.nframes          = 256U;
    ctx.sample_rate      = 48000.0;
    ctx.note_events      = &note_on;
    ctx.note_event_count = 1U;

    baccan::audio::reset_rt_alloc_violations();
    {
        const baccan::audio::ScopedRtAudioGuard rt_guard;
        host->process(ctx);
    }
    CHECK(baccan::audio::rt_alloc_violations() == 0U);
    CHECK(rms_energy(out_l.data(), out_l.size()) > 0.05F);

    // State save & restore
    std::array<std::uint8_t, 512> state_buf{};
    const std::size_t state_len = host->save_state_to_buffer(state_buf.data(), state_buf.size());
    REQUIRE(state_len > 0U);

    host->set_param_normalized(0U, 0.1F);
    ctx.note_events      = nullptr;
    ctx.note_event_count = 0U;
    host->process(ctx);

    REQUIRE(host->load_state_from_buffer(state_buf.data(), state_len));
    CHECK(host->get_param_normalized(0U) == Catch::Approx(0.5F).margin(0.01F));

    // X11 GUI attach, timer tick, resize, detach
    std::uint32_t gui_w = 0;
    std::uint32_t gui_h = 0;
    REQUIRE(host->attach_gui_x11(0x123456UL, gui_w, gui_h));
    CHECK(gui_w == 520U);
    CHECK(gui_h == 340U);
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    (void)baccan::plugins::PluginEventLoop::instance().poll_once();
    host->resize_gui(800U, 600U);
    host->detach_gui();
}

TEST_CASE("Vst3Host and yabridge wrapper process RT audio/MIDI, save state, and attach X11 GUI",
          "[plugins][m4]") {
    for (const char* filename : {"test_vst3.vst3", "test_yabridge.vst3"}) {
        const auto vst_path = test_plugins_dir() / filename;
        auto host = baccan::plugins::Vst3Host::create(vst_path.string());
        REQUIRE(host != nullptr);
        CHECK(host->kind() == baccan::audio::DeviceKind::Instrument);
        REQUIRE(host->param_count() == 2U);
        CHECK(host->has_state_stream());
        CHECK(host->has_gui());

        host->activate(48000.0, 256U);
        host->set_param_normalized(0U, 0.6F);

        std::array<float, 256> out_l{};
        std::array<float, 256> out_r{};
        baccan::audio::NoteEvent note_on{};
        note_on.type          = baccan::audio::NoteEventType::NoteOn;
        note_on.key           = 64;
        note_on.velocity      = 0.85F;
        note_on.sample_offset = 0;

        baccan::audio::ProcessContext ctx{};
        ctx.out_l            = out_l.data();
        ctx.out_r            = out_r.data();
        ctx.nframes          = 256U;
        ctx.sample_rate      = 48000.0;
        ctx.note_events      = &note_on;
        ctx.note_event_count = 1U;

        baccan::audio::reset_rt_alloc_violations();
        {
            const baccan::audio::ScopedRtAudioGuard rt_guard;
            host->process(ctx);
        }
        CHECK(baccan::audio::rt_alloc_violations() == 0U);
        CHECK(rms_energy(out_l.data(), out_l.size()) > 0.05F);

        std::array<std::uint8_t, 512> state_buf{};
        const std::size_t state_len =
            host->save_state_to_buffer(state_buf.data(), state_buf.size());
        REQUIRE(state_len > 0U);
        host->set_param_normalized(0U, 0.2F);
        ctx.note_events      = nullptr;
        ctx.note_event_count = 0U;
        host->process(ctx);

        REQUIRE(host->load_state_from_buffer(state_buf.data(), state_len));
        CHECK(host->get_param_normalized(0U) == Catch::Approx(0.6F).margin(0.01F));

        std::uint32_t gui_w = 0;
        std::uint32_t gui_h = 0;
        REQUIRE(host->attach_gui_x11(0x654321UL, gui_w, gui_h));
        CHECK(gui_w == 560U);
        CHECK(gui_h == 360U);
        host->resize_gui(720U, 480U);
        host->detach_gui();
    }
}

TEST_CASE("Project .baccan.json persists and restores CLAP plugin state_b64 via AudioGraph",
          "[plugins][m4]") {
    auto& scanner = baccan::plugins::PluginScanner::global();
    scanner.set_worker_executable(test_worker_exe());
    (void)scanner.scan_directories({test_plugins_dir()}, /*out_of_process=*/true);

    baccan::core::ProjectModel proj = baccan::core::make_first_playable_demo_project();
    REQUIRE(!proj.tracks.empty());
    baccan::core::DeviceInstanceModel inst_model{};
    inst_model.plugin_id = "org.baccan.test.clap_synth";
    proj.tracks[0].instrument = inst_model;

    baccan::audio::AudioGraph graph;
    graph.prepare(48000.0, 256U);
    graph.sync_from_project(proj);

    const baccan::audio::ChannelStrip* strip = graph.find_strip(proj.tracks[0].track_id);
    REQUIRE(strip != nullptr);
    REQUIRE(strip->instrument() != nullptr);
    strip->instrument()->set_param_normalized(0U, 0.33F);

    // Flush parameter queue via one dummy block
    std::array<float, 64> l{};
    std::array<float, 64> r{};
    baccan::audio::ProcessContext ctx{};
    ctx.out_l       = l.data();
    ctx.out_r       = r.data();
    ctx.nframes     = 64U;
    ctx.sample_rate = 48000.0;
    strip->instrument()->process(ctx);

    graph.capture_plugin_states(proj);
    REQUIRE(proj.tracks[0].instrument.has_value());
    const std::string saved_b64 = proj.tracks[0].instrument.value_or(inst_model).state_b64;
    REQUIRE(!saved_b64.empty());

    const auto tmp_proj =
        std::filesystem::temp_directory_path() / "baccan_m4_plugin_state_roundtrip.baccan.json";
    std::string err;
    REQUIRE(baccan::core::save_project_file(proj, tmp_proj, &err));

    const auto loaded_opt = baccan::core::load_project_file(tmp_proj, &err);
    REQUIRE(loaded_opt.has_value());
    const baccan::core::ProjectModel loaded_proj = loaded_opt.value_or(proj);
    REQUIRE(!loaded_proj.tracks.empty());
    CHECK(loaded_proj.tracks[0].instrument.value_or(inst_model).state_b64 == saved_b64);

    baccan::audio::AudioGraph graph2;
    graph2.prepare(48000.0, 256U);
    graph2.sync_from_project(loaded_proj);
    const baccan::audio::ChannelStrip* strip2 = graph2.find_strip(loaded_proj.tracks[0].track_id);
    REQUIRE(strip2 != nullptr);
    REQUIRE(strip2->instrument() != nullptr);
    CHECK(strip2->instrument()->get_param_normalized(0U) == Catch::Approx(0.33F).margin(0.01F));

    std::error_code ec;
    std::filesystem::remove(tmp_proj, ec);
}

TEST_CASE("SandboxShmChannel and SandboxControlSocket process audio and auto-bypass on timeout",
          "[plugins][m4]") {
    const std::string shm_name  = "/baccan_test_shm_m4";
    const std::string sock_path = (std::filesystem::temp_directory_path() / "baccan_m4.sock").string();

    baccan::plugins::SandboxShmChannel    host_shm;
    baccan::plugins::SandboxControlSocket host_sock;
    REQUIRE(host_shm.create_host(shm_name));
    REQUIRE(host_sock.bind_and_listen(sock_path));

    const auto clap_path = test_plugins_dir() / "test_synth.clap";
    auto worker_dev =
        baccan::plugins::ClapHost::create(clap_path.string(), "org.baccan.test.clap_synth");
    REQUIRE(worker_dev != nullptr);
    worker_dev->activate(48000.0, 128U);

    std::atomic<bool> worker_active{true};
    std::thread worker_thread([&]() {
        baccan::plugins::SandboxShmChannel    w_shm;
        baccan::plugins::SandboxControlSocket w_sock;
        if (!w_shm.open_worker(shm_name) || !w_sock.connect_to_host(sock_path)) {
            return;
        }
        std::array<char, 64> line{};
        if (w_sock.recv_line(line.data(), line.size(), 1000U)) {
            if (std::string_view(line.data()) == "PING") {
                (void)w_sock.send_line("PONG");
            }
        }
        while (worker_active.load(std::memory_order_acquire)) {
            if (!w_shm.worker_process_once(worker_dev.get())) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    });

    REQUIRE(host_sock.accept_client(2000U));
    REQUIRE(host_sock.send_line("PING"));
    std::array<char, 64> reply{};
    REQUIRE(host_sock.recv_line(reply.data(), reply.size(), 2000U));
    CHECK(std::string_view(reply.data()) == "PONG");

    std::array<float, 128> left{};
    std::array<float, 128> right{};
    baccan::audio::NoteEvent ev{};
    ev.type     = baccan::audio::NoteEventType::NoteOn;
    ev.key      = 60;
    ev.velocity = 0.9F;

    REQUIRE(host_shm.host_process_block(left.data(), right.data(), 128U, 48000.0, &ev, 1U, 50000U));
    CHECK(!host_shm.bypassed_on_timeout());
    CHECK(rms_energy(left.data(), left.size()) > 0.05F);

    // Stop worker and verify automatic dry bypass on timeout
    worker_active.store(false, std::memory_order_release);
    worker_thread.join();

    left.fill(0.25F);
    right.fill(-0.25F);
    CHECK(!host_shm.host_process_block(left.data(), right.data(), 128U, 48000.0, nullptr, 0U, 500U));
    CHECK(host_shm.bypassed_on_timeout());
    CHECK(left[0] == Catch::Approx(0.25F));
    CHECK(right[0] == Catch::Approx(-0.25F));
}

TEST_CASE("SandboxedPluginHost runs CLAP plugin out-of-process and auto-bypasses cleanly on worker crash",
          "[plugins][sandbox][m10]") {
    const auto clap_path = test_plugins_dir() / "test_synth.clap";
    REQUIRE(std::filesystem::exists(clap_path));
    REQUIRE(std::filesystem::exists(test_worker_exe()));

    auto host = baccan::plugins::SandboxedPluginHost::create(
        test_worker_exe(),
        baccan::plugins::PluginFormat::Clap,
        clap_path.string(),
        "org.baccan.test.clap_synth",
        baccan::audio::DeviceKind::Instrument);
    REQUIRE(host != nullptr);
    CHECK(host->ping_worker());
    CHECK(!host->is_worker_crashed());

    std::array<float, 128> out_l{};
    std::array<float, 128> out_r{};
    baccan::audio::NoteEvent ev{};
    ev.type     = baccan::audio::NoteEventType::NoteOn;
    ev.key      = 60;
    ev.velocity = 0.9F;

    baccan::audio::ProcessContext ctx{};
    ctx.out_l            = out_l.data();
    ctx.out_r            = out_r.data();
    ctx.nframes          = 128U;
    ctx.sample_rate      = 48000.0;
    ctx.note_events      = &ev;
    ctx.note_event_count = 1U;

    baccan::audio::reset_rt_alloc_violations();
    {
        const baccan::audio::ScopedRtAudioGuard rt_guard;
        host->process(ctx);
    }
    CHECK(baccan::audio::rt_alloc_violations() == 0U);
    CHECK(!host->is_worker_crashed());
    CHECK(rms_energy(out_l.data(), out_l.size()) > 0.05F);

    // Deliberately crash the isolated worker process and verify host survives with dry bypass
    host->trigger_worker_crash_for_test();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    std::array<float, 128> dry_in{};
    dry_in.fill(0.35F);
    ctx.in_l             = dry_in.data();
    ctx.in_r             = dry_in.data();
    ctx.note_events      = nullptr;
    ctx.note_event_count = 0U;

    baccan::audio::reset_rt_alloc_violations();
    {
        const baccan::audio::ScopedRtAudioGuard rt_guard;
        host->process(ctx);
    }
    CHECK(baccan::audio::rt_alloc_violations() == 0U);
    CHECK(host->is_worker_crashed());
    CHECK(out_l[0] == Catch::Approx(0.35F));
    CHECK(out_r[0] == Catch::Approx(0.35F));
}

#include "core/command_bus.hpp"

TEST_CASE("Duplicating a track carries the plugin's live state, not the last saved one",
          "[plugins][m22]") {
    auto& scanner = baccan::plugins::PluginScanner::global();
    scanner.set_worker_executable(test_worker_exe());
    (void)scanner.scan_directories({test_plugins_dir()}, /*out_of_process=*/true);

    baccan::core::ProjectModel proj = baccan::core::make_first_playable_demo_project();
    baccan::core::DeviceInstanceModel inst_model{};
    inst_model.plugin_id = "org.baccan.test.clap_synth";
    proj.tracks[0].instrument = inst_model;
    const std::uint32_t track = proj.tracks[0].track_id;

    baccan::audio::AudioGraph graph;
    graph.prepare(48000.0, 256U);
    graph.sync_from_project(proj);
    const baccan::audio::ChannelStrip* strip = graph.find_strip(track);
    REQUIRE(strip != nullptr);
    REQUIRE(strip->instrument() != nullptr);

    // Change the plugin live (as its own editor would); the model's state_b64 stays empty.
    strip->instrument()->set_param_normalized(0U, 0.77F);
    std::array<float, 64> l{};
    std::array<float, 64> r{};
    baccan::audio::ProcessContext ctx{};
    ctx.out_l = l.data();
    ctx.out_r = r.data();
    ctx.nframes = 64U;
    ctx.sample_rate = 48000.0;
    strip->instrument()->process(ctx);
    CHECK(proj.tracks[0].instrument->state_b64.empty());

    const auto live = graph.capture_track_plugin_states(track);
    REQUIRE(live.size() == 1);
    CHECK(live[0].first == -1);

    baccan::core::CommandBus bus{proj};
    const std::uint32_t copy = bus.duplicate_track(track, live);
    REQUIRE(copy != 0);
    const auto* dup = bus.model().find_track(copy);
    REQUIRE(dup != nullptr);
    REQUIRE(dup->instrument.has_value());
    CHECK(dup->instrument->state_b64 == live[0].second);       // the live state travelled
    CHECK(dup->instrument->instance_id != bus.model().find_track(track)->instrument->instance_id);

    // Without live states the copy only has what the model had (nothing): the reason for the API.
    const std::uint32_t plain = bus.duplicate_track(track);
    REQUIRE(plain != 0);
    CHECK(bus.model().find_track(plain)->instrument->state_b64.empty());

    // The duplicate's device restores the tweaked parameter when the engine builds it.
    baccan::audio::AudioGraph graph2;
    graph2.prepare(48000.0, 256U);
    graph2.sync_from_project(bus.model());
    const baccan::audio::ChannelStrip* strip2 = graph2.find_strip(copy);
    REQUIRE(strip2 != nullptr);
    REQUIRE(strip2->instrument() != nullptr);
    CHECK(strip2->instrument()->get_param_normalized(0U) == Catch::Approx(0.77F).margin(0.01F));
}

TEST_CASE("Vst3Host maps pitch bend, mod wheel and sustain through IMidiMapping", "[plugins][m22]") {
    namespace audio = baccan::audio;
    for (const char* filename : {"test_vst3.vst3", "test_yabridge.vst3"}) {
        const auto vst_path = test_plugins_dir() / filename;
        const auto render = [&](std::vector<audio::NoteEvent> first, std::vector<audio::NoteEvent> second = {},
                                bool* second_silent = nullptr) {
            auto host = baccan::plugins::Vst3Host::create(vst_path.string());
            REQUIRE(host != nullptr);
            host->activate(48000.0, 4096U);
            host->set_param_normalized(0U, 0.8F);
            const auto block = [&](std::vector<audio::NoteEvent>& ev) {
                std::vector<float> l(4096, 0.0F);
                std::vector<float> r(4096, 0.0F);
                audio::ProcessContext ctx{};
                ctx.out_l = l.data();
                ctx.out_r = r.data();
                ctx.nframes = 4096;
                ctx.sample_rate = 48000.0;
                ctx.note_events = ev.data();
                ctx.note_event_count = static_cast<std::uint32_t>(ev.size());
                host->process(ctx);
                return l;
            };
            auto a = block(first);
            if (second_silent != nullptr) {
                auto b = block(second);
                double e = 0.0;
                for (float v : b) {
                    e += static_cast<double>(v) * v;
                }
                *second_silent = e < 1e-6;
            }
            return a;
        };
        const auto hz = [](const std::vector<float>& x) {
            int c = 0;
            for (std::size_t i = 1; i < x.size(); ++i) {
                if (x[i - 1] <= 0.0F && x[i] > 0.0F) {
                    ++c;
                }
            }
            return c * 48000.0 / static_cast<double>(x.size());
        };
        const auto note = [](audio::NoteEventType t, std::uint8_t key, float v = 0.8F) {
            audio::NoteEvent e{};
            e.type = t;
            e.key = key;
            e.velocity = v;
            return e;
        };

        const double flat = hz(render({note(audio::NoteEventType::NoteOn, 69)}));
        REQUIRE(flat > 200.0);
        // Pitch bend up (+1 = +2 semitones in the dummy) raises the pitch by ~12 %.
        const double bent = hz(render({note(audio::NoteEventType::PitchBend, 0, 1.0F),
                                       note(audio::NoteEventType::NoteOn, 69)}));
        CHECK(bent / flat > 1.08);
        CHECK(bent / flat < 1.16);
        // Mod wheel is mapped to the plugin's "color" parameter: it changes the oscillator.
        const double wheel = hz(render({note(audio::NoteEventType::ControlChange, 1, 1.0F),
                                        note(audio::NoteEventType::NoteOn, 69)}));
        CHECK(wheel > flat * 1.2);
        // Sustain pedal down holds a released note; lifting the pedal ends it.
        bool silent_while_held = true;
        (void)render({note(audio::NoteEventType::ControlChange, 64, 1.0F), note(audio::NoteEventType::NoteOn, 60),
                      note(audio::NoteEventType::NoteOff, 60)},
                     {}, &silent_while_held);
        CHECK_FALSE(silent_while_held);              // still sounding in the next block
        bool silent_after_release = false;
        (void)render({note(audio::NoteEventType::ControlChange, 64, 1.0F), note(audio::NoteEventType::NoteOn, 60),
                      note(audio::NoteEventType::NoteOff, 60)},
                     {note(audio::NoteEventType::ControlChange, 64, 0.0F)}, &silent_after_release);
        CHECK(silent_after_release);                 // pedal up: the note stops
        // Unmapped controllers are ignored (no spurious note-offs / crashes).
        const double ignored = hz(render({note(audio::NoteEventType::ControlChange, 11, 1.0F),
                                          note(audio::NoteEventType::NoteOn, 69)}));
        CHECK(ignored == flat);
    }
}

TEST_CASE("VST3 MIDI mapping answers are only trusted when they name a real, unshared parameter",
          "[plugins][m22]") {
    namespace v = baccan::plugins::vst3;
    std::vector<v::ParamID> known{0, 1, 2, 500};
    std::array<v::ParamID, v::kMidiCtrlCount> ids{};
    std::array<bool, v::kMidiCtrlCount> answered{};
    std::array<bool, v::kMidiCtrlCount> trusted{};

    // A sane plugin: mod wheel -> 1, sustain -> 2, pitch bend -> 500; the rest "not assigned".
    answered[1] = answered[64] = answered[v::kMidiCtrlPitchBend] = true;
    ids[1] = 1;
    ids[64] = 2;
    ids[v::kMidiCtrlPitchBend] = 500;
    v::trusted_midi_assignments(known, ids, answered, trusted);
    CHECK(trusted[1]);
    CHECK(trusted[64]);
    CHECK(trusted[v::kMidiCtrlPitchBend]);
    CHECK_FALSE(trusted[7]);

    // A plugin that says "ok" for everything with garbage ids (observed with Nexus via yabridge):
    // ids that are not parameters are dropped, and id 0 shared by many controllers is not trusted.
    answered.fill(true);
    ids.fill(0);
    ids[10] = 1088784512U;
    ids[11] = 1157234688U;
    v::trusted_midi_assignments(known, ids, answered, trusted);
    for (int cc = 0; cc < v::kMidiCtrlCount; ++cc) {
        CHECK_FALSE(trusted[static_cast<std::size_t>(cc)]);
    }

    // Two controllers on the same parameter are ambiguous; a lone owner of an id is fine.
    answered.fill(false);
    ids.fill(0);
    answered[1] = answered[2] = answered[64] = true;
    ids[1] = ids[2] = 1;
    ids[64] = 2;
    v::trusted_midi_assignments(known, ids, answered, trusted);
    CHECK_FALSE(trusted[1]);
    CHECK_FALSE(trusted[2]);
    CHECK(trusted[64]);
}

TEST_CASE("Plugin lists offer each first-party device once", "[plugins][scanner]") {
    using namespace baccan::plugins;
    PluginScanner scanner;
    scanner.clear_external_descriptors(); // built-ins only
    // a scanned .clap build of a first-party device, as found in the build's plugins folder
    PluginDescriptor twin{};
    twin.id = "baccan.delay.clap";
    twin.name = "Baccan Delay Pro";
    twin.vendor = "Baccan Audio";
    twin.format = PluginFormat::Clap;
    twin.status = ScanStatus::Ok;
    scanner.add_descriptor(twin);
    PluginDescriptor third{};
    third.id = "acme.reverb";
    third.name = "Acme Reverb";
    third.vendor = "Acme";
    third.format = PluginFormat::Clap;
    third.status = ScanStatus::Ok;
    scanner.add_descriptor(third);

    const auto all = scanner.descriptors();
    const auto listed = scanner.listed_descriptors();
    const auto count_name = [](const std::vector<PluginDescriptor>& v, std::string_view name) {
        return std::ranges::count_if(v, [name](const PluginDescriptor& d) { return d.name == name; });
    };
    CHECK(count_name(all, "Baccan Delay Pro") == 3);    // baccan.delay, builtin.delay, the .clap
    CHECK(count_name(listed, "Baccan Delay Pro") == 1);
    CHECK(count_name(listed, "Baccan Multi-Wave Synth") == 1);
    CHECK(count_name(listed, "Baccan Reverb Pro") == 1);
    CHECK(count_name(listed, "Acme Reverb") == 1);       // third-party plugins are never hidden
    CHECK(scanner.find_descriptor("builtin.delay").has_value()); // hidden entries still load by id
}

namespace {

/// Plays two notes, then "all notes off" (what Stop / Pause / Panic send), and returns the energy
/// of the block after it: every held note must end, not just one of them.
float energy_after_all_notes_off(baccan::audio::AudioDevice& host) {
    using namespace baccan::audio;
    host.activate(48000.0, 256U);
    std::array<float, 256> out_l{};
    std::array<float, 256> out_r{};
    std::array<NoteEvent, 3> on{};
    on[0].type = NoteEventType::NoteOn;
    on[0].key = 60;
    on[0].velocity = 0.9F;
    on[1].type = NoteEventType::NoteOn;
    on[1].key = 67;
    on[1].velocity = 0.9F;
    on[2].type = NoteEventType::NoteOn; // the same key on another channel counts separately
    on[2].key = 72;
    on[2].channel = 3;
    on[2].velocity = 0.9F;
    ProcessContext ctx{};
    ctx.out_l = out_l.data();
    ctx.out_r = out_r.data();
    ctx.nframes = 256U;
    ctx.sample_rate = 48000.0;
    ctx.note_events = on.data();
    ctx.note_event_count = 3U;
    host.process(ctx);
    const float sounding = rms_energy(out_l.data(), out_l.size());
    REQUIRE(sounding > 0.05F); // the notes do sound

    NoteEvent off{};
    off.type = NoteEventType::AllNotesOff;
    ctx.note_events = &off;
    ctx.note_event_count = 1U;
    host.process(ctx);
    ctx.note_events = nullptr;
    ctx.note_event_count = 0U;
    host.process(ctx);
    return rms_energy(out_l.data(), out_l.size());
}

} // namespace

TEST_CASE("All notes off releases every held note in CLAP and VST3 hosts", "[plugins][m26]") {
    {
        auto clap = baccan::plugins::ClapHost::create((test_plugins_dir() / "test_synth.clap").string(),
                                                     "org.baccan.test.clap_synth");
        REQUIRE(clap != nullptr);
        CHECK(energy_after_all_notes_off(*clap) < 1e-6F);
    }
    for (const char* filename : {"test_vst3.vst3", "test_yabridge.vst3"}) {
        auto vst = baccan::plugins::Vst3Host::create((test_plugins_dir() / filename).string());
        REQUIRE(vst != nullptr);
        CHECK(energy_after_all_notes_off(*vst) < 1e-6F);
    }
}

namespace {

/// Parameter 0 of both test synths is the output gain.
void check_parameters_reach_the_processor(baccan::audio::AudioDevice& host) {
    using namespace baccan::audio;
    host.activate(48000.0, 256U);
    std::array<float, 256> out_l{};
    std::array<float, 256> out_r{};
    NoteEvent on{};
    on.type = NoteEventType::NoteOn;
    on.key = 60;
    on.velocity = 0.9F;
    ProcessContext ctx{};
    ctx.out_l = out_l.data();
    ctx.out_r = out_r.data();
    ctx.nframes = 256U;
    ctx.sample_rate = 48000.0;
    ctx.note_events = &on;
    ctx.note_event_count = 1U;
    const auto block = [&] {
        const ScopedRtAudioGuard rt_guard; // as automation does
        host.process(ctx);
        return rms_energy(out_l.data(), out_l.size());
    };
    {
        const ScopedRtAudioGuard rt_guard;
        host.set_param_normalized(0U, 0.0F);
    }
    CHECK(block() < 1e-6F);
    CHECK(host.get_param_normalized(0U) == 0.0F);
    ctx.note_events = nullptr;
    ctx.note_event_count = 0U;
    host.set_param_normalized(0U, 0.9F); // from the main thread
    CHECK(block() > 0.05F);

    // Several threads set parameters while audio runs (UI, plugin GUI, automation).
    std::atomic<bool> stop{false};
    std::thread audio_thread([&] {
        while (!stop.load()) {
            const ScopedRtAudioGuard rt_guard;
            host.set_param_normalized(0U, 0.4F);
            host.process(ctx);
        }
    });
    for (int i = 0; i < 20000; ++i) {
        host.set_param_normalized(static_cast<std::uint32_t>(i % 2), static_cast<float>(i % 100) / 100.0F);
    }
    stop.store(true);
    audio_thread.join();
    host.set_param_normalized(0U, 0.0F); // the last value wins
    host.refresh_latency();              // main-thread housekeeping
    CHECK(block() < 1e-6F);
}

} // namespace

TEST_CASE("Plugin parameters set from any thread reach the processor (CLAP and VST3)", "[plugins][params]") {
    {
        auto clap = baccan::plugins::ClapHost::create((test_plugins_dir() / "test_synth.clap").string(),
                                                     "org.baccan.test.clap_synth");
        REQUIRE(clap != nullptr);
        check_parameters_reach_the_processor(*clap);
    }
    auto vst = baccan::plugins::Vst3Host::create((test_plugins_dir() / "test_vst3.vst3").string());
    REQUIRE(vst != nullptr);
    check_parameters_reach_the_processor(*vst);
}


TEST_CASE("Undo after a batch on a CLAP plugin brings its earlier values back (randomise, presets, A/B)",
          "[plugins][m4][frame]") {
    auto& scanner = baccan::plugins::PluginScanner::global();
    scanner.set_worker_executable(test_worker_exe());
    (void)scanner.scan_directories({test_plugins_dir()}, /*out_of_process=*/true);

    baccan::core::CommandBus bus{baccan::core::make_empty_project()};
    baccan::audio::AudioGraph graph;
    graph.prepare(48000.0, 256U);
    bus.set_change_listener([&graph](const baccan::core::ProjectModel& p) { graph.sync_from_project(p); });
    const std::uint32_t track = bus.model().tracks.front().track_id;
    REQUIRE(bus.load_device(track, -1, "org.baccan.test.clap_synth"));
    baccan::audio::AudioDevice* dev = graph.find_strip(track)->instrument();
    REQUIRE(dev != nullptr);
    REQUIRE(dev->param_count() > 0U);
    const float before = dev->get_param_normalized(0U);
    const float other = before > 0.5F ? 0.1F : 0.9F;
    // a batch that sets a parameter the project never listed (what Randomise and a preset do)
    REQUIRE(bus.set_device_params_batch(track, -1, {{0U, other}}, "Randomise"));
    CHECK(dev->get_param_normalized(0U) == Catch::Approx(other).margin(0.01F));
    REQUIRE(bus.undo());
    CHECK(dev->get_param_normalized(0U) == Catch::Approx(before).margin(0.01F));
}

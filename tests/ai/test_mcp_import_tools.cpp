#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using nlohmann::json;

json call_tool(baccan::ai::McpServer& mcp, const std::string& name, const json& args) {
    const json req{{"jsonrpc", "2.0"},
                   {"id", 1},
                   {"method", "tools/call"},
                   {"params", {{"name", name}, {"arguments", args}}}};
    return json::parse(mcp.handle_jsonrpc_message(req.dump()))["result"]["structuredContent"];
}

int connect_unix(const std::filesystem::path& path) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

std::string roundtrip_line(int fd, const std::string& line) {
    const std::string msg = line + "\n";
    (void)::send(fd, msg.data(), msg.size(), MSG_NOSIGNAL);
    std::string resp;
    char c = 0;
    while (::recv(fd, &c, 1, 0) == 1 && c != '\n') {
        resp.push_back(c);
    }
    return resp;
}

struct Fixture {
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus   bus{baccan::core::make_first_playable_demo_project()};
    baccan::ai::McpServer      mcp{bus, engine};
    Fixture() {
        bus.set_change_listener(
            [this](const baccan::core::ProjectModel& p) { engine.sync_from_project(p); });
        engine.sync_from_project(bus.model());
    }
};

} // namespace

TEST_CASE("McpServer main-thread dispatch executes socket requests only inside pump",
          "[mcp][import]") {
    Fixture f;
    const auto sock = std::filesystem::temp_directory_path() / "baccan_mt_dispatch_test.sock";
    f.mcp.set_main_thread_dispatch(true);
    REQUIRE(f.mcp.start_unix_socket_server(sock));

    const std::size_t before = f.bus.model().tracks.size();
    std::atomic<bool> done{false};
    std::string response;
    std::thread client([&] {
        const int fd = connect_unix(sock);
        REQUIRE(fd >= 0);
        response = roundtrip_line(
            fd, R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"track_create","arguments":{"name":"Queued","kind":"instrument"}}})");
        ::close(fd);
        done.store(true);
    });

    // Nothing may mutate the model until the owner thread pumps.
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK(f.bus.model().tracks.size() == before);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done.load() && std::chrono::steady_clock::now() < deadline) {
        (void)f.mcp.pump_main_thread_requests();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    client.join();
    CHECK(f.bus.model().tracks.size() == before + 1U);
    CHECK(json::parse(response)["result"]["structuredContent"]["ok"].get<bool>());
    f.mcp.stop();
}

TEST_CASE("McpServer never steals or unlinks the socket of another live instance",
          "[mcp][import]") {
    Fixture a;
    Fixture b;
    const auto sock = std::filesystem::temp_directory_path() / "baccan_owner_test.sock";
    REQUIRE(a.mcp.start_unix_socket_server(sock));
    CHECK_FALSE(b.mcp.start_unix_socket_server(sock));
    b.mcp.stop();
    REQUIRE(std::filesystem::exists(sock));

    const int fd = connect_unix(sock);
    REQUIRE(fd >= 0);
    const auto resp = json::parse(
        roundtrip_line(fd, R"({"jsonrpc":"2.0","id":1,"method":"ping"})"));
    CHECK(resp.contains("result"));
    ::close(fd);

    a.mcp.stop();
    CHECK_FALSE(std::filesystem::exists(sock));

    // A stale socket file (no listener) is replaced.
    REQUIRE(b.mcp.start_unix_socket_server(sock));
    b.mcp.stop();
}

TEST_CASE("MCP clip_create_audio imports a WAV with source offset; track rename/remove and "
          "clip_delete are undoable",
          "[mcp][import]") {
    Fixture f;
    const auto dir = std::filesystem::temp_directory_path() / "baccan_import_tool_test";
    std::filesystem::create_directories(dir);
    const auto wav = dir / "loop.wav";
    // 2 seconds at 48 kHz = 4 beats at 120 BPM.
    std::vector<float> l(96000, 0.25F);
    std::vector<float> r(96000, -0.25F);
    REQUIRE(baccan::core::write_wav_file(wav, l.data(), r.data(), l.size(), 48000));

    const auto trk = call_tool(f.mcp, "track_create", {{"name", "Loops"}, {"kind", "audio"}});
    const auto tid = trk["track_id"].get<std::uint32_t>();

    const auto clip = call_tool(f.mcp, "clip_create_audio",
                                {{"track_id", tid},
                                 {"audio_path", wav.string()},
                                 {"start_beat", 8.0},
                                 {"source_offset_beats", 1.0}});
    REQUIRE(clip["ok"].get<bool>());
    CHECK(clip["file_length_beats"].get<double>() == Catch::Approx(4.0));
    CHECK(clip["length_beats"].get<double>() == Catch::Approx(3.0));

    const auto* tm = f.bus.model().find_track(tid);
    REQUIRE(tm != nullptr);
    REQUIRE(tm->clips.size() == 1U);
    CHECK(tm->clips[0].source_offset_beats == Catch::Approx(1.0));
    CHECK(tm->clips[0].audio_buffer != nullptr);

    // Offset survives save/load.
    const auto proj_path = dir / "p.baccan.json";
    REQUIRE(baccan::core::save_project_file(f.bus.model(), proj_path));
    const auto loaded = baccan::core::load_project_file(proj_path);
    REQUIRE(loaded.has_value());
    const auto* lt = loaded->find_track(tid);
    REQUIRE(lt != nullptr);
    CHECK(lt->clips[0].source_offset_beats == Catch::Approx(1.0));

    CHECK(call_tool(f.mcp, "clip_create_audio",
                    {{"track_id", tid}, {"audio_path", (dir / "missing.wav").string()},
                     {"start_beat", 0.0}})
              .contains("error"));

    const auto cid = clip["clip_id"].get<std::uint32_t>();
    CHECK(call_tool(f.mcp, "clip_delete", {{"track_id", tid}, {"clip_id", cid}})["ok"].get<bool>());
    CHECK(f.bus.model().find_track(tid)->clips.empty());
    REQUIRE(f.bus.undo());
    CHECK(f.bus.model().find_track(tid)->clips.size() == 1U);

    CHECK(call_tool(f.mcp, "track_rename", {{"track_id", tid}, {"name", "Drum Loops"}})["ok"]
              .get<bool>());
    CHECK(f.bus.model().find_track(tid)->name == "Drum Loops");

    const std::size_t n = f.bus.model().tracks.size();
    CHECK(call_tool(f.mcp, "track_remove", {{"track_id", tid}})["ok"].get<bool>());
    CHECK(f.bus.model().tracks.size() == n - 1U);
    REQUIRE(f.bus.undo());
    CHECK(f.bus.model().tracks.size() == n);

    std::filesystem::remove_all(dir);
}

TEST_CASE("MCP project_import_flp reports errors without touching the project", "[mcp][import]") {
    Fixture f;
    const std::size_t undo_before = f.bus.undo_count();
    const auto res = call_tool(f.mcp, "project_import_flp",
                               {{"path", "/nonexistent/definitely_missing.flp"}});
    CHECK(res.contains("error"));
    CHECK(f.bus.undo_count() == undo_before);
}

namespace {

std::string http_exchange(std::uint16_t port, const std::string& raw, int read_timeout_ms = 3000) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return {};
    }
    (void)::send(fd, raw.data(), raw.size(), MSG_NOSIGNAL);
    std::string out;
    std::array<char, 4096> buf{};
    pollfd pfd{fd, POLLIN, 0};
    while (::poll(&pfd, 1, read_timeout_ms) > 0) {
        const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
        if (n <= 0) {
            break;
        }
        out.append(buf.data(), static_cast<std::size_t>(n));
    }
    ::close(fd);
    return out;
}

constexpr std::string_view kTestHttpToken = "this-is-a-test-only-http-token-0000";
const std::string kHttpAuthorization = "Authorization: Bearer " + std::string(kTestHttpToken) + "\r\n";
const std::string kAuthenticatedHeaders = "Host: 127.0.0.1\r\n" + kHttpAuthorization;

std::string post(const std::string& path, const std::string& body,
                 const std::string& extra_headers = kAuthenticatedHeaders) {
    return "POST " + path + " HTTP/1.1\r\n" + extra_headers +
           "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\n\r\n" + body;
}


} // namespace

TEST_CASE("MCP HTTP transport: Streamable HTTP POST /mcp, loopback checks", "[mcp][http][m12]") {
    Fixture f;
    CHECK_FALSE(f.mcp.start_http_server(0, ""));
    CHECK_FALSE(f.mcp.start_http_server(0, "short"));
    CHECK_FALSE(f.mcp.start_http_server(0, "this invalid token contains spaces"));
    CHECK_FALSE(f.mcp.is_http_running());
    REQUIRE(f.mcp.start_http_server(0, kTestHttpToken)); // ephemeral port for parallel tests
    const std::uint16_t port = f.mcp.http_port();
    REQUIRE(port != 0U);
    CHECK(f.mcp.is_http_running());

    const std::string no_auth = http_exchange(port, post("/mcp", "{}", "Host: 127.0.0.1\r\n"));
    CHECK(no_auth.starts_with("HTTP/1.1 401"));
    CHECK(no_auth.find("WWW-Authenticate: Bearer") != std::string::npos);
    CHECK(http_exchange(port, post("/mcp", "{}",
              "Host: 127.0.0.1\r\nAuthorization: Bearer this-is-a-test-only-http-token-0001\r\n"))
              .starts_with("HTTP/1.1 401"));
    CHECK(http_exchange(port, post("/mcp", "{}", kHttpAuthorization)).starts_with("HTTP/1.1 403"));
    CHECK(http_exchange(port, "POST /mcp HTTP/1.1\r\n" + kAuthenticatedHeaders +
              "Content-Length: 2junk\r\n\r\n{}").starts_with("HTTP/1.1 400"));

    const std::string init = http_exchange(
        port, post("/mcp", R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})"));
    CHECK(init.starts_with("HTTP/1.1 200"));
    CHECK(init.find("baccan-studio-mcp") != std::string::npos);

    const std::string tools = http_exchange(
        port, post("/mcp", R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})"));
    CHECK(tools.find("settings_set") != std::string::npos);

    const std::string notif = http_exchange(
        port, post("/mcp", R"({"jsonrpc":"2.0","method":"notifications/initialized"})"));
    CHECK(notif.starts_with("HTTP/1.1 202"));

    const std::string batch = http_exchange(
        port, post("/mcp", R"([{"jsonrpc":"2.0","id":5,"method":"ping"},{"jsonrpc":"2.0","id":6,"method":"ping"}])"));
    CHECK(batch.find("\"id\":5") != std::string::npos);
    CHECK(batch.find("\"id\":6") != std::string::npos);

    // DNS-rebinding / browser protection
    CHECK(http_exchange(port, post("/mcp", "{}", "Host: evil.example.com\r\n"))
              .starts_with("HTTP/1.1 403"));
    CHECK(http_exchange(port, post("/mcp", "{}", "Host: 127.0.0.1\r\nOrigin: https://evil.example\r\n"))
              .starts_with("HTTP/1.1 403"));
    CHECK(http_exchange(port, "GET /mcp HTTP/1.1\r\n" + kAuthenticatedHeaders + "\r\n").starts_with("HTTP/1.1 405"));
    CHECK(http_exchange(port, "GET /nope HTTP/1.1\r\n" + kAuthenticatedHeaders + "\r\n").starts_with("HTTP/1.1 404"));
    CHECK(http_exchange(port, "GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n").starts_with("HTTP/1.1 200"));

    f.mcp.stop_http_server();
    CHECK_FALSE(f.mcp.is_http_running());
    CHECK(http_exchange(port, "GET /health HTTP/1.1\r\n\r\n").empty());
}

TEST_CASE("MCP HTTP transport: legacy SSE endpoint + /messages", "[mcp][http][m12]") {
    Fixture f;
    REQUIRE(f.mcp.start_http_server(0, kTestHttpToken));
    const std::uint16_t port = f.mcp.http_port();
    CHECK(http_exchange(port, "GET /sse HTTP/1.1\r\nHost: localhost\r\n\r\n").starts_with("HTTP/1.1 401"));

    const int sse = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::connect(sse, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
    const std::string get = "GET /sse HTTP/1.1\r\n" + kAuthenticatedHeaders + "Accept: text/event-stream\r\n\r\n";
    (void)::send(sse, get.data(), get.size(), MSG_NOSIGNAL);

    std::string stream;
    std::array<char, 4096> buf{};
    const auto read_until = [&](std::string_view needle) {
        pollfd pfd{sse, POLLIN, 0};
        while (stream.find(needle) == std::string::npos && ::poll(&pfd, 1, 3000) > 0) {
            const ssize_t n = ::recv(sse, buf.data(), buf.size(), 0);
            if (n <= 0) {
                break;
            }
            stream.append(buf.data(), static_cast<std::size_t>(n));
        }
        return stream.find(needle) != std::string::npos;
    };
    REQUIRE(read_until("session_id="));
    const std::size_t at = stream.find("/messages?session_id=");
    const std::string endpoint = stream.substr(at, stream.find('\n', at) - at);
    CHECK(http_exchange(port, post(endpoint, "{}", "Host: 127.0.0.1\r\n")).starts_with("HTTP/1.1 401"));

    const std::string ack = http_exchange(
        port, post(endpoint, R"({"jsonrpc":"2.0","id":42,"method":"tools/list"})"));
    CHECK(ack.starts_with("HTTP/1.1 202"));
    REQUIRE(read_until("\"id\":42"));
    CHECK(stream.find("event: message") != std::string::npos);

    CHECK(http_exchange(port, post("/messages?session_id=bogus", "{}")).starts_with("HTTP/1.1 404"));
    ::close(sse);
    f.mcp.stop_http_server();
}

TEST_CASE("MCP settings resource and settings_set tool use the host bridge", "[mcp][m12]") {
    Fixture f;
    // Headless: no bridge installed → tool error
    CHECK(call_tool(f.mcp, "settings_set", {{"path", "vsync"}, {"value", false}}).contains("error"));

    nlohmann::json store = {{"vsync", true}, {"audio", {{"requested_buffer_size", 0}}}};
    f.mcp.set_settings_handlers(
        [&store]() { return store.dump(); },
        [&store](const std::string& patch, std::string& err) {
            const auto p = nlohmann::json::parse(patch, nullptr, false);
            if (!p.is_object()) {
                err = "bad";
                return false;
            }
            store.merge_patch(p);
            return true;
        });

    const auto res = call_tool(f.mcp, "settings_set",
                               {{"path", "audio.requested_buffer_size"}, {"value", 256}});
    REQUIRE(res["ok"].get<bool>());
    CHECK(store["audio"]["requested_buffer_size"] == 256);
    CHECK(res["settings"]["audio"]["requested_buffer_size"] == 256);

    CHECK(call_tool(f.mcp, "settings_set", {{"patch", {{"vsync", false}}}})["ok"].get<bool>());
    CHECK(store["vsync"] == false);

    const auto read = nlohmann::json::parse(f.mcp.handle_jsonrpc_message(
        R"({"jsonrpc":"2.0","id":9,"method":"resources/read","params":{"uri":"baccan://settings"}})"));
    const auto payload = nlohmann::json::parse(read["result"]["contents"][0]["text"].get<std::string>());
    CHECK(payload["vsync"] == false);
}

TEST_CASE("MCP project_set_title is undoable and project_save writes the project", "[mcp][project]") {
    Fixture f;
    const std::string original = f.bus.model().title;

    // Title: one undo step, empty titles rejected, unchanged titles accepted as no-ops.
    auto res = call_tool(f.mcp, "project_set_title", {{"title", "Scrapyard Orbit"}});
    REQUIRE(res["ok"].get<bool>());
    CHECK(res["changed"].get<bool>());
    CHECK(f.bus.model().title == "Scrapyard Orbit");
    CHECK_FALSE(call_tool(f.mcp, "project_set_title", {{"title", "Scrapyard Orbit"}})["changed"].get<bool>());
    CHECK(call_tool(f.mcp, "project_set_title", {{"title", ""}}).contains("error"));
    REQUIRE(call_tool(f.mcp, "command_undo", json::object())["ok"].get<bool>());
    CHECK(f.bus.model().title == original);
    REQUIRE(call_tool(f.mcp, "command_redo", json::object())["ok"].get<bool>());
    CHECK(f.bus.model().title == "Scrapyard Orbit");

    const auto dir = std::filesystem::temp_directory_path() /
                     ("baccan_mcp_save_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    // Headless (no host saver): a path is required; `.baccan` is appended and a container written.
    CHECK(call_tool(f.mcp, "project_save", json::object()).contains("error"));
    res = call_tool(f.mcp, "project_save", {{"path", (dir / "song").string()}});
    REQUIRE(res["ok"].get<bool>());
    const std::filesystem::path written = res["path"].get<std::string>();
    CHECK(written == dir / "song.baccan");
    std::string err;
    const auto loaded = baccan::core::load_project_file(written, &err);
    REQUIRE(loaded.has_value());
    CHECK(loaded->title == "Scrapyard Orbit");

    // Host saver: the request is forwarded as-is and its errors are reported.
    std::filesystem::path seen{"unset"};
    f.mcp.set_project_saver([&seen, &dir](const std::filesystem::path& requested, std::filesystem::path& saved,
                                         std::string& error) {
        seen = requested;
        if (requested.empty()) {
            error = "never saved";
            return false;
        }
        saved = dir / "via_host.baccan";
        return true;
    });
    res = call_tool(f.mcp, "project_save", json::object());
    CHECK(seen.empty());
    CHECK(res["error"] == "never saved");
    res = call_tool(f.mcp, "project_save", {{"path", "x"}});
    CHECK(seen == "x");
    CHECK(res["path"] == (dir / "via_host.baccan").string());

    std::filesystem::remove_all(dir);
}

TEST_CASE("MCP loop and marker tools (M14)", "[mcp][m14]") {
    Fixture f;
    auto r = call_tool(f.mcp, "transport_set_loop",
                       {{"enabled", true}, {"start_beat", 8.0}, {"end_beat", 4.0}});
    REQUIRE(r["ok"].get<bool>());
    CHECK(f.bus.model().transport.loop_enabled);
    CHECK(f.bus.model().transport.loop_start_beats == Catch::Approx(8.0));
    CHECK(f.bus.model().transport.loop_end_beats == Catch::Approx(8.25)); // end clamped > start
    r = call_tool(f.mcp, "transport_set_loop", {{"enabled", false}});
    CHECK_FALSE(f.bus.model().transport.loop_enabled);
    CHECK(f.bus.model().transport.loop_start_beats == Catch::Approx(8.0)); // range kept

    const auto id = call_tool(f.mcp, "marker_add", {{"beat", 16.0}, {"name", "Drop"}})["marker_id"]
                        .get<std::uint32_t>();
    REQUIRE(id != 0U);
    CHECK(call_tool(f.mcp, "marker_update", {{"marker_id", id}, {"name", "Chorus"}})["ok"]
              .get<bool>());
    CHECK(f.bus.model().find_marker(id)->name == "Chorus");
    CHECK(f.bus.model().find_marker(id)->beat == Catch::Approx(16.0)); // kept
    CHECK(call_tool(f.mcp, "marker_update", {{"marker_id", 999}})
              .contains("error"));

    const auto summary = nlohmann::json::parse(nlohmann::json::parse(f.mcp.handle_jsonrpc_message(
        R"({"jsonrpc":"2.0","id":3,"method":"resources/read","params":{"uri":"baccan://project/summary"}})"))
        ["result"]["contents"][0]["text"].get<std::string>());
    REQUIRE(summary["markers"].size() == 1U);
    CHECK(summary["markers"][0]["name"] == "Chorus");

    CHECK(call_tool(f.mcp, "marker_delete", {{"marker_id", id}})["ok"].get<bool>());
    CHECK(f.bus.model().markers.empty());
}

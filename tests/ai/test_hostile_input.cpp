// Input from outside the program (files received from others, MCP clients): it must
// produce an error, never end the app, leak another file or reach the network. See docs/AUDIT.md.

#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/atomic_file.hpp"
#include "core/command_bus.hpp"
#include "core/flp_reader.hpp"
#include "core/midi_file.hpp"
#include "core/project_io.hpp"
#include "core/user_presets.hpp"
#include "core/utf8.hpp"
#include "core/wav_io.hpp"
#include "core/zip_archive.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <sstream>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

using namespace baccan;
using namespace std::chrono_literals;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

struct Folder {
    fs::path path;
    explicit Folder(const char* name)
        : path(fs::temp_directory_path() / (std::string("baccan_hostile_") + name + "_" +
                                            std::to_string(::getpid()))) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~Folder() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;
};

std::string read_all(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

struct Server {
    core::CommandBus bus;
    audio::AudioEngine engine;
    ai::McpServer mcp{bus, engine};
};

} // namespace

TEST_CASE("an FLP header length that overflows is rejected", "[security]") {
    std::vector<std::uint8_t> data(32, 0);
    const std::string magic = "FLhd";
    std::copy(magic.begin(), magic.end(), data.begin());
    data[4] = 0xF0; // header length 0xFFFFFFF0: adding the chunk sizes used to wrap to zero
    data[5] = data[6] = data[7] = 0xFF;
    std::string error;
    CHECK_FALSE(core::flp::parse_flp(data, &error).has_value());
    CHECK_FALSE(error.empty());
}

TEST_CASE("wrong JSON types in a project or preset are errors, not a crash", "[security]") {
    for (const char* text : {R"({"format_version":1,"title":1})",
                             R"({"format_version":1,"transport":{"bpm":"fast"}})",
                             R"({"format_version":1,"transport":{"time_signature":["a","b"]}})",
                             R"({"format_version":1,"tracks":[{"track_id":"x","name":[]}]})"}) {
        INFO(text);
        std::string error;
        CHECK_FALSE(core::project_from_json_string(text, {}, &error).has_value());
        CHECK_FALSE(error.empty());
    }
    Folder dir("preset");
    const fs::path file = dir.path / "bad.json";
    std::ofstream(file) << R"({"format":"baccan-preset","name":1,"params":[{"id":"x","value":0}]})";
    core::UserPresetData preset;
    std::string error;
    CHECK_FALSE(core::load_user_preset(file, preset, &error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("only real local files are decoded as audio", "[security]") {
    Folder dir("audio");
    CHECK(core::load_audio_file("http://127.0.0.1:9/beacon.wav") == nullptr);
    CHECK(core::load_audio_file(dir.path) == nullptr);
    CHECK(core::load_audio_file("/dev/zero") == nullptr);
}

TEST_CASE("saving never copies a file that is not audio into the project", "[security]") {
    Folder dir("embed");
    ::setenv("BACCAN_CACHE_DIR", (dir.path / "cache").c_str(), 1);
    const std::string secret = "-----PRIVATE----- not audio, long enough to have a header";
    std::ofstream(dir.path / "id_secret") << secret;
    const json project{
        {"format_version", 1},
        {"tracks",
         json::array({{{"track_id", 1},
                       {"kind", "audio"},
                       {"name", "A"},
                       {"clips", json::array({{{"clip_id", 1},
                                               {"kind", "audio"},
                                               {"start_beat", 0.0},
                                               {"length_beats", 4.0},
                                               {"audio_path", (dir.path / "id_secret").string()}}})}}})}};
    const auto loaded = core::project_from_json_string(project.dump(), {});
    REQUIRE(loaded.has_value());
    const fs::path saved = dir.path / "out.baccan";
    REQUIRE(core::save_project_file(*loaded, saved));
    core::ZipReader zip;
    REQUIRE(zip.open(saved));
    CHECK(zip.entries().size() == 1U); // project.json only
}

TEST_CASE("a ZIP entry larger than it declares stops early", "[security]") {
    Folder dir("zip");
    const fs::path file = dir.path / "bomb.zip";
    {
        core::ZipWriter w;
        REQUIRE(w.open(file));
        REQUIRE(w.add_data("big.txt", std::string(2'000'000, 'a'), true));
        REQUIRE(w.close());
    }
    core::ZipReader r;
    REQUIRE(r.open(file));
    core::ZipReader::Entry lie = *r.find("big.txt");
    lie.size = 10; // what a hostile central directory would claim
    std::string out;
    CHECK_FALSE(r.read(lie, out));
    CHECK(out.size() <= 10U);
    CHECK_FALSE(r.extract(lie, dir.path / "extracted.txt"));
    CHECK_FALSE(fs::exists(dir.path / "extracted.txt"));
}

TEST_CASE("text that is not UTF-8 cannot break saving", "[security]") {
    CHECK(core::is_valid_utf8("Café ♯"));
    CHECK_FALSE(core::is_valid_utf8("Caf\xE9"));
    CHECK_FALSE(core::is_valid_utf8("\xED\xA0\x80")); // a surrogate
    CHECK(core::text_to_utf8("Caf\xE9") == "Café");
    std::string long_name = std::string(59, 'x') + "é";
    core::truncate_utf8(long_name, 60);
    CHECK(long_name == std::string(59, 'x'));

    // A MIDI file with a Latin-1 track name.
    const std::vector<std::uint8_t> midi{'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 1, 1, 0xE0,
                                         'M', 'T', 'r', 'k', 0, 0, 0, 20,
                                         0, 0xFF, 0x03, 4, 'C', 'a', 'f', 0xE9,
                                         0, 0x90, 60, 100, 0x60, 0x80, 60, 0,
                                         0, 0xFF, 0x2F, 0};
    const auto parsed = core::parse_midi_file(midi);
    REQUIRE(parsed.has_value());
    REQUIRE_FALSE(parsed->tracks.empty());
    CHECK(parsed->tracks.front().name == "Café");

    core::ProjectModel project;
    project.title = "bad \xFF title";
    Folder dir("utf8");
    std::string error;
    CHECK(core::save_project_file(project, dir.path / "p.baccan", &error));
    CHECK(core::load_project_file(dir.path / "p.baccan", &error).has_value());
}

TEST_CASE("a failed atomic write leaves the old file alone", "[security]") {
    Folder dir("atomic");
    const fs::path file = dir.path / "settings.json";
    REQUIRE(core::write_file_atomically(file, "old"));
    fs::create_directory(dir.path / "settings.json.tmp"); // the temporary file cannot be created
    std::string error;
    CHECK_FALSE(core::write_file_atomically(file, "new", &error));
    CHECK_FALSE(error.empty());
    CHECK(read_all(file) == "old");
}

TEST_CASE("malformed MCP requests get an error response", "[security][mcp]") {
    Server s;
    for (const char* text : {R"({"jsonrpc":"2.0","id":1,"method":1})",
                             R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":[]})",
                             R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":7}})",
                             R"({"jsonrpc":"2.0","id":1,"method":"tools/call",
                                 "params":{"name":"track_create","arguments":{"name":5}}})"}) {
        INFO(text);
        const json res = json::parse(s.mcp.handle_jsonrpc_message(text));
        CHECK(res["id"] == 1);
        const bool is_error = res.contains("error") || res["result"].value("isError", false);
        CHECK(is_error);
    }
}

TEST_CASE("settings cannot be changed over HTTP", "[security][mcp]") {
    Server s;
    int writes = 0;
    s.mcp.set_settings_handlers([] { return std::string("{}"); },
                                [&writes](const std::string&, std::string&) {
                                    ++writes;
                                    return true;
                                });
    const std::string call = R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":
        "settings_set","arguments":{"path":"plugins.extra_paths","value":["/tmp/x"]}}})";
    const json over_http = json::parse(s.mcp.handle_jsonrpc_message(call, true));
    CHECK(over_http["result"].value("isError", false));
    CHECK(writes == 0);
    (void)s.mcp.handle_jsonrpc_message(call); // local socket and stdio keep working
    CHECK(writes == 1);
}

TEST_CASE("the MCP socket is for its owner only", "[security][mcp]") {
    Folder dir("sock");
    Server s;
    const fs::path socket = fs::path("/tmp") / ("bs-sec-" + std::to_string(::getpid()) + ".sock");
    const mode_t before = ::umask(0);
    const bool started = s.mcp.start_unix_socket_server(socket);
    (void)::umask(before);
    REQUIRE(started);
    struct stat st {};
    REQUIRE(::stat(socket.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
    s.mcp.stop();
}

TEST_CASE("midi_export only writes MIDI files", "[security][mcp]") {
    Server s;
    Folder dir("midi");
    const fs::path victim = dir.path / "profile";
    std::ofstream(victim) << "keep me";
    const auto call = [&](const fs::path& path) {
        const json request{{"jsonrpc", "2.0"},
                           {"id", 1},
                           {"method", "tools/call"},
                           {"params", {{"name", "midi_export"}, {"arguments", {{"path", path.string()}}}}}};
        return json::parse(s.mcp.handle_jsonrpc_message(request.dump()));
    };
    CHECK(call(victim)["result"].value("isError", false));
    CHECK(read_all(victim) == "keep me");
    CHECK_FALSE(call(dir.path / "song.MID")["result"].value("isError", false));
}


// Sound packs (docs/PLAYER.md): what a manifest must say, what is refused, and that nothing outside
// the pack is read.

#include "player_test_utils.hpp"

#include "core/sound_pack.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <functional>
#include <string>

using namespace baccan;
using baccan::test::TempDir;
using nlohmann::json;

TEST_CASE("A sound pack lists its instruments with their credits", "[core][player][pack]") {
    TempDir dir("pack");
    test::write_grid_pack(dir.path);
    std::string error;
    const auto info = core::read_pack_info(dir.path, &error);
    INFO(error);
    REQUIRE(info);
    CHECK(info->name == "Test Tones");
    CHECK(info->credits.authors == std::vector<std::string>{"Ada Example"});
    REQUIRE(info->instruments.size() == 2U);
    CHECK(info->instruments[0].zones == 4U);

    const auto grid = core::read_pack_instrument(dir.path, "grid", &error);
    REQUIRE(grid);
    CHECK(grid->zones.size() == 4U);
    CHECK(grid->reference.origin == "pack");
    CHECK(grid->reference.pack_version == "1.2");
    CHECK(grid->reference.licence == "CC0-1.0");
    CHECK(grid->reference.source_version == "abc123");
    CHECK(grid->reference.requests == std::vector<std::string>{"Please say where the tones come from."});
    CHECK(grid->zones[1].credit.author == "Ada Example");
    CHECK(grid->zones[1].credit.source == "https://example.org/tones (version abc123)");
    CHECK(grid->zones[1].zone.velocity_low == 64);
    CHECK(grid->defaults == core::NamedValues{{"release", 0.2F}});
    REQUIRE(grid->presets.size() == 1U);
    CHECK(grid->presets[0].first == "Dark");

    // The instrument's own credits replace the pack's; no root and no loop leave both to the file.
    const auto plain = core::read_pack_instrument(dir.path, "plain", &error);
    REQUIRE(plain);
    CHECK(plain->zones[0].credit.author == "Bo Other");
    CHECK(plain->reference.authors == std::vector<std::string>{"Bo Other"});
    CHECK(plain->zones[0].root_from_file);
    CHECK(plain->zones[0].loop_from_file);
    CHECK(plain->zones[0].zone.velocity_track == 1.0F);
    CHECK(plain->zones[0].zone.envelope.has_value());
    CHECK_FALSE(core::read_pack_instrument(dir.path, "none", &error));
    CHECK(error.find("none") != std::string::npos);
}

TEST_CASE("A pack without author, source, version or licence for every sample is refused", "[core][player][pack]") {
    TempDir dir("pack-refused");
    test::write_grid_pack(dir.path);
    const auto refused = [&](const std::function<void(json&)>& change, const std::string& word) {
        json manifest = test::grid_manifest();
        change(manifest);
        test::write_text(dir.path / "pack.json", manifest.dump());
        std::string error;
        const bool read = core::read_pack_info(dir.path, &error).has_value();
        INFO(word << " / " << error);
        CHECK_FALSE(read);
        CHECK(error.find(word) != std::string::npos);
        // The whole pack, whichever instrument is asked for.
        CHECK_FALSE(core::read_pack_instrument(dir.path, "plain", &error));
    };
    for (const char* field : {"authors", "source", "version", "licence"}) {
        refused([field](json& m) { m["credits"].erase(field); }, field);
        refused([field](json& m) { m["sources"]["other"][field] = ""; }, field);
        refused([field](json& m) { // one sample alone
            m["instruments"][0]["zones"][2]["credits"] = test::test_credits();
            m["instruments"][0]["zones"][2]["credits"].erase(field);
        }, field);
    }
    refused([](json& m) { m.erase("credits"); }, "credits");
    refused([](json& m) { m["instruments"][1]["credits"] = "nobody"; }, "nobody");
    refused([](json& m) { m["credits"]["authors"] = json::array({"  "}); }, "authors");
}

TEST_CASE("A damaged or unsafe pack is refused without reading outside its folder", "[core][player][pack]") {
    TempDir outside("pack-outside");
    test::write_level(outside.path / "secret.wav", 0.5F, 100);
    TempDir dir("pack-unsafe");
    const auto folder = dir.path / "pack";
    test::write_grid_pack(folder);
    const auto refused = [&](const std::string& text, const std::string& word) {
        test::write_text(folder / "pack.json", text);
        std::string error;
        const bool read = core::read_pack_info(folder, &error).has_value();
        INFO(word << " / " << error);
        CHECK_FALSE(read);
        CHECK(error.find(word) != std::string::npos);
    };
    const auto with = [](const std::function<void(json&)>& change) {
        json m = test::grid_manifest();
        change(m);
        return m.dump();
    };
    const auto sample = [&with](const std::string& path) {
        return with([&path](json& m) { m["instruments"][0]["zones"][0]["sample"] = path; });
    };
    refused(sample((outside.path / "secret.wav").string()), "not a path inside");
    refused(sample("../../" + outside.path.filename().string() + "/secret.wav"), "not a path inside");
    std::filesystem::create_symlink(outside.path / "secret.wav", folder / "samples" / "link.wav");
    refused(sample("samples/link.wav"), "outside");
    std::filesystem::create_directory_symlink(outside.path, folder / "elsewhere");
    refused(sample("elsewhere/secret.wav"), "outside");
    refused(sample("samples/none.wav"), "missing");
    refused(with([](json& m) { m["instruments"][0]["file"] = "../x.json"; }), "not a path inside");
    refused(with([](json& m) { m["instruments"][0]["zones"][0]["volume"] = 1; }), "volume");
    refused(with([](json& m) { m["instruments"][0]["zones"][0]["key_low"] = "c4"; }), "key_low");
    refused(with([](json& m) { m["instruments"][0]["zones"][0]["loop"] = "ping_pong"; }), "loop");
    refused(with([](json& m) { m["instruments"][1]["id"] = "grid"; }), "grid");
    refused(with([](json& m) { m["instruments"] = json::array(); }), "no instruments");
    refused(with([](json& m) { m["format"] = 2; }), "format");
    refused(with([](json& m) { m["instruments"][0]["zones"] = 3; }), "zones");
    refused(with([](json& m) { m["instruments"][0]["defaults"] = {{"tone", "dark"}}; }), "tone");
    refused("{ not json", "JSON");
    refused(std::string(100000, '['), "JSON");
    std::string error;
    CHECK_FALSE(core::read_pack_info(dir.path / "nowhere", &error));

    // An instrument may live in its own file inside the pack.
    json m = test::grid_manifest();
    json body{{"name", "From a file"}, {"zones", m["instruments"][1]["zones"]}};
    test::write_text(folder / "instruments" / "file.json", body.dump());
    m["instruments"].push_back({{"id", "file"}, {"file", "instruments/file.json"}});
    test::write_text(folder / "pack.json", m.dump());
    const auto read = core::read_pack_instrument(folder, "file", &error);
    INFO(error);
    REQUIRE(read);
    CHECK(read->reference.instrument_name == "From a file");
}

TEST_CASE("A pack's credits cost the same however many zones share them (AUDIT_2 H5)", "[core][player][pack]") {
    TempDir dir("pack-authors");
    test::write_grid_pack(dir.path);
    json manifest = test::grid_manifest();
    json authors = json::array();
    for (int i = 0; i < 60000; ++i) {
        authors.push_back("Author " + std::to_string(i));
    }
    manifest["credits"]["authors"] = authors;
    test::write_text(dir.path / "pack.json", manifest.dump());
    const auto start = std::chrono::steady_clock::now();
    std::string error;
    const auto grid = core::read_pack_instrument(dir.path, "grid", &error);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    INFO(error);
    REQUIRE(grid);
    CHECK(grid->reference.authors.size() == 60000U); // all kept once, in order (trimmed when stored)
    CHECK(grid->reference.authors[59999] == "Author 59999");
    CHECK(seconds < 2.0); // it was quadratic in the number of authors: about 10 s here
}

TEST_CASE("A pack's instrument files are read within one manifest's size (AUDIT_2 H5)", "[core][player][pack]") {
    TempDir dir("pack-files");
    test::write_grid_pack(dir.path);
    json instrument = test::grid_manifest()["instruments"][1];
    instrument.erase("id");
    instrument["name"] = std::string(1U << 20U, 'n'); // 1 MB, named by 40 instruments
    test::write_text(dir.path / "plain.json", instrument.dump());
    json manifest = test::grid_manifest();
    manifest["instruments"] = json::array();
    for (int i = 0; i < 40; ++i) {
        manifest["instruments"].push_back({{"id", "plain" + std::to_string(i)}, {"file", "plain.json"}});
    }
    test::write_text(dir.path / "pack.json", manifest.dump());
    std::string error;
    CHECK_FALSE(core::read_pack_info(dir.path, &error));
    CHECK(error == "the pack's instrument files are too large together");
    // Twenty of them still fit.
    manifest["instruments"].get_ref<json::array_t&>().resize(20);
    test::write_text(dir.path / "pack.json", manifest.dump());
    CHECK(core::read_pack_info(dir.path, &error));
}

// The sound catalogue: names, categories and presets laid over SFZ libraries (docs/PLAYER.md).

#include "../player_test_utils.hpp"

#include "audio/player_service.hpp"
#include "core/command_bus.hpp"
#include "core/param_text.hpp"
#include "core/project_session.hpp"
#include "core/sound_catalog.hpp"
#include "core/sound_library.hpp"

#include <baccan_sampler/player_parameters.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <set>
#include <string>

using Catch::Approx;
namespace core = baccan::core;
namespace player = baccan::audio::player;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

json test_catalog() {
    return {{"format", 1},
            {"categories",
             {{{"name", "Piano"},
               {"presets",
                {{{"name", "Felt"}, {"params", {{"tone", 0.5}}}},
                 {{"name", "Dirty"}, {"params", {{"drive", 0.6}}}, {"gain_db", -6.0}}}}},
              {{"name", "Bass"}, {"presets", json::array()}}}},
            {"libraries",
             {{{"folder", "Tones"},
               {"version", "v1"},
               {"programs",
                {{{"file", "Programs/soft.sfz"},
                  {"name", "Soft Piano"},
                  {"category", "Piano"},
                  {"defaults", {{"volume", 0.6}}}},
                 {{"file", "Programs/soft-ks.sfz"}, {"hidden", true}, {"reason", "keyswitch program"}}}}}}}};
}

core::SoundCatalog parsed(const json& doc) {
    std::string why;
    auto catalog = core::SoundCatalog::parse(doc.dump(), &why);
    INFO(why);
    REQUIRE(catalog.has_value());
    return *catalog;
}

/// A library "Tones" at version v1 with two programs the catalogue knows and one it does not.
void write_library(const fs::path& root, const std::string& version = "v1") {
    const fs::path library = root / "Tones";
    baccan::test::write_level(library / "Samples" / "a.wav", 0.5F, 4000);
    baccan::test::write_text(library / "SOURCE.json", json{{"commit", version}}.dump());
    for (const char* name : {"soft", "soft-ks", "unlisted"}) {
        baccan::test::write_text(library / "Programs" / (std::string(name) + ".sfz"),
                                 "<region> sample=../Samples/a.wav\n");
    }
}

const core::LibraryItem* item_of(const core::LibraryScan& scan, const std::string& file) {
    const auto it = std::ranges::find(scan.items, file, &core::LibraryItem::file_name);
    return it == scan.items.end() ? nullptr : &*it;
}

float value_of(const std::vector<std::pair<std::uint32_t, float>>& params, std::uint32_t id) {
    for (const auto& [param, value] : params) {
        if (param == id) {
            return value;
        }
    }
    FAIL("no parameter " << id);
    return 0.0F;
}

} // namespace

TEST_CASE("A catalogue that does not hold together is refused", "[catalog]") {
    const auto refused = [](const auto& change) {
        json doc = test_catalog();
        change(doc);
        std::string why;
        const bool parsed_it = core::SoundCatalog::parse(doc.dump(), &why).has_value();
        return !parsed_it && !why.empty();
    };
    CHECK(refused([](json& d) { d["format"] = 2; }));
    CHECK(refused([](json& d) { d["categories"][1]["name"] = "Piano"; }));
    CHECK(refused([](json& d) { d["libraries"][0].erase("version"); }));
    CHECK(refused([](json& d) { d["libraries"][0]["programs"][0]["category"] = "Nowhere"; }));
    CHECK(refused([](json& d) { d["libraries"][0]["programs"][0].erase("name"); }));
    CHECK(refused([](json& d) { d["libraries"][0]["programs"][1].erase("reason"); }));
    CHECK(refused([](json& d) { d["libraries"][0]["programs"][1]["file"] = "Programs/soft.sfz"; }));
    CHECK(refused([](json& d) { d["libraries"][0]["programs"][0]["defaults"]["volume"] = 1.5; }));
    CHECK(refused([](json& d) { d["categories"][0]["presets"][0]["params"]["tone"] = "dark"; }));
    CHECK(refused([](json& d) { d["categories"][0]["presets"][1]["gain_db"] = 200; }));
    CHECK_FALSE(core::SoundCatalog::parse("[]").has_value());
    CHECK_FALSE(core::SoundCatalog::parse("{").has_value());
}

TEST_CASE("Folders are listed as the catalogue says, for the version it was written for", "[catalog]") {
    const baccan::test::TempDir dir{"catalog-scan"};
    write_library(dir.path / "Libraries");
    const core::SoundCatalog catalog = parsed(test_catalog());

    const core::LibraryScan scan = core::scan_sound_folders({dir.path / "Libraries"}, nullptr, catalog);
    REQUIRE(scan.items.size() == 2);
    CHECK(scan.hidden == 1);
    const core::LibraryItem* soft = item_of(scan, "soft");
    REQUIRE(soft != nullptr);
    CHECK(soft->catalogued);
    CHECK(soft->name == "Soft Piano");
    CHECK(soft->category == "Piano");
    CHECK(soft->library == "Tones");
    const core::LibraryItem* other = item_of(scan, "unlisted");
    REQUIRE(other != nullptr);
    CHECK_FALSE(other->catalogued);
    CHECK(other->name == "unlisted");

    // The library folder added on its own is known too.
    CHECK(core::scan_sound_folders({dir.path / "Libraries" / "Tones"}, nullptr, catalog).hidden == 1);

    // Another version of the library: nothing is renamed or hidden.
    write_library(dir.path / "Libraries", "v2");
    const core::LibraryScan newer = core::scan_sound_folders({dir.path / "Libraries"}, nullptr, catalog);
    CHECK(newer.items.size() == 3);
    CHECK(newer.hidden == 0);
    CHECK(std::ranges::none_of(newer.items, &core::LibraryItem::catalogued));
}

TEST_CASE("A catalogued program loads with its name, level and category presets", "[catalog]") {
    namespace pp = baccan::sampler::player;
    const baccan::test::TempDir dir{"catalog-load"};
    write_library(dir.path);
    const core::SoundCatalog catalog = parsed(test_catalog());
    player::Prepared prepared;
    std::string error;
    REQUIRE(player::prepare({dir.path / "Tones" / "Programs" / "soft.sfz", {}}, prepared, error, nullptr, catalog));
    CHECK(prepared.sound.instrument_name == "Soft Piano");
    CHECK(prepared.sound.category == "Piano");
    CHECK(value_of(prepared.params, pp::kVolume) == Approx(0.6F));
    REQUIRE(prepared.sound.presets.size() == 3);
    CHECK(prepared.sound.presets[1].name == "Felt");
    CHECK(value_of(prepared.sound.presets[1].params, pp::kTone) == Approx(0.5F));
    CHECK(value_of(prepared.sound.presets[1].params, pp::kVolume) == Approx(0.6F)); // the instrument's level
    // gain_db is against that level (the volume follows a cubic law).
    CHECK(value_of(prepared.sound.presets[2].params, pp::kVolume) ==
          Approx(0.6F * std::pow(10.0F, -6.0F / 60.0F)));

    // A program the catalogue does not list keeps the file's name and only its default.
    player::Prepared plain;
    REQUIRE(player::prepare({dir.path / "Tones" / "Programs" / "unlisted.sfz", {}}, plain, error, nullptr, catalog));
    CHECK(plain.sound.instrument_name == "unlisted");
    CHECK(plain.sound.presets.size() == 1);
}

TEST_CASE("The catalogue shipped with the application is sound", "[catalog]") {
    const core::SoundCatalog& catalog = core::SoundCatalog::builtin();
    REQUIRE_FALSE(catalog.empty());
    std::set<std::string> parameters;
    for (const auto& p : baccan::sampler::player::kParams) {
        parameters.insert(core::param_slug(p.name));
    }
    std::set<std::string> factory;
    for (const auto& p : baccan::sampler::player::kPresets) {
        factory.insert(p.name);
    }
    for (const core::CatalogCategory& c : catalog.categories()) {
        INFO(c.name);
        std::set<std::string> names;
        CHECK_FALSE(c.presets.empty());
        for (const core::CatalogPreset& p : c.presets) {
            INFO(p.name);
            CHECK(names.insert(p.name).second);
            CHECK_FALSE(factory.contains(p.name));
            for (const auto& [slug, value] : p.params) {
                INFO(slug);
                CHECK(parameters.contains(slug));
                CHECK(slug != "volume"); // each instrument has its own level
            }
        }
    }
    std::set<std::string> names;
    std::size_t shown = 0;
    std::size_t pianos = 0;
    for (const core::CatalogLibrary& library : catalog.libraries()) {
        for (const auto& [file, entry] : library.programs) {
            INFO(library.folder << "/" << file);
            if (entry.hidden) {
                continue;
            }
            ++shown;
            pianos += entry.category == "Piano" ? 1U : 0U;
            CHECK(names.insert(entry.name).second);
        }
    }
    CHECK(shown >= 200);
    CHECK(pianos >= 5);
}

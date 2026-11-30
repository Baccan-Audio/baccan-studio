// What a received project may cost when it opens (AUDIT_2 M7): a player holds no more audio than
// from a pack, and extracting the embedded audio never fills the disk.

#include "pad_sample_test_utils.hpp"
#include "player_test_utils.hpp"

#include "core/asset_cache.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/sampler_zones.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

using namespace baccan;
using baccan::test::TempDir;

TEST_CASE("Project: a player keeps no more audio than an instrument may hold", "[core][player][container]") {
    TempDir dir("project-zones");
    std::vector<core::SampleSlotModel> zones;
    for (int i = 0; i < 3; ++i) { // three files of 1 MiB once decoded
        const auto wav = dir.path / ("z" + std::to_string(i) + ".wav");
        test::write_level(wav, 0.2F, 131072);
        core::SampleSlotModel z = core::make_sampler_zone(wav);
        z.slot = static_cast<std::uint32_t>(i);
        z.zone.key_low = z.zone.key_high = static_cast<std::uint8_t>(60 + i);
        zones.push_back(std::move(z));
    }
    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t track = bus.create_player_track("Three", zones, core::SoundReference{}, {});
    REQUIRE(track != 0U);
    const std::string text = core::project_to_json_string(bus.model());

    struct Budget {
        Budget() { core::set_instrument_audio_budget_for_tests((3U << 20U) / 2U); } // 1.5 MiB
        ~Budget() { core::set_instrument_audio_budget_for_tests(core::kMaxInstrumentAudioBytes); }
    } budget;
    const auto loaded = core::project_from_json_string(text, dir.path);
    REQUIRE(loaded);
    const core::TrackModel* t = loaded->find_track(track);
    REQUIRE(t != nullptr);
    REQUIRE(t->instrument.has_value());
    const auto& slots = t->instrument->slots();
    REQUIRE(slots.size() == 3U); // every zone keeps its reference
    CHECK(std::ranges::count_if(slots, [](const core::SampleSlotModel& s) { return s.buffer != nullptr; }) == 2);
    REQUIRE(t->instrument->sound.has_value());
    const auto& notes = t->instrument->sound->notes;
    CHECK(std::ranges::any_of(notes, [](const std::string& n) { return n.starts_with("Left out when the project opened: 1 zones"); }));
}

TEST_CASE("Project: its audio is not extracted onto a full disk", "[core][container]") {
    TempDir dir("project-disk");
    REQUIRE(::setenv("BACCAN_CACHE_DIR", (dir.path / "cache").c_str(), 1) == 0);
    struct Restore {
        ~Restore() {
            core::set_asset_disk_reserve_for_tests(core::kAssetDiskReserveBytes);
            (void)::unsetenv("BACCAN_CACHE_DIR");
        }
    } restore;
    const auto wav = dir.path / "take.wav";
    test::write_level(wav, 0.3F, 48000);
    core::CommandBus bus{core::make_empty_project()};
    const std::uint32_t track = bus.create_track(core::TrackCategory::Audio, "Audio");
    REQUIRE(bus.create_audio_clip(track, "take", 0.0, 2.0, wav.string(), core::load_audio_file(wav)) != 0U);
    const auto file = dir.path / "song.baccan";
    std::string error;
    REQUIRE(core::save_project_file(bus.model(), file, &error));

    core::set_asset_disk_reserve_for_tests(1ULL << 62U); // more than any disk has free
    CHECK_FALSE(core::load_project_file(file, &error));
    CHECK(error.starts_with("Not enough free disk space"));
    core::set_asset_disk_reserve_for_tests(core::kAssetDiskReserveBytes);
    CHECK(core::load_project_file(file, &error));
}

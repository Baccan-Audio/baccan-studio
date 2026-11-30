// The preset player (docs/PLAYER.md): instruments from packs and SFZ files, loaded through the
// CommandBus, played by the device and the engine, saved with the project.

#include "player_test_utils.hpp"

#include "audio/audio_engine.hpp"
#include "audio/devices/builtin_reverb.hpp"
#include "audio/player_service.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "baccan_sampler/player_device.hpp"
#include "core/command_bus.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/sampler_zones.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace baccan;
using baccan::test::TempDir;
using Catch::Approx;
using nlohmann::json;
using namespace std::chrono_literals;
namespace player = baccan::audio::player;

namespace {

constexpr std::uint32_t kBlock = 256;

player::Prepared prepared(const std::filesystem::path& path, const std::string& instrument = {}) {
    player::Prepared out;
    std::string error;
    const bool ok = player::prepare({path, instrument}, out, error);
    INFO(error);
    REQUIRE(ok);
    return out;
}

/// The player device playing a set of zones.
struct Device {
    sampler::BaccanPlayer device;
    std::array<float, kBlock> l{};
    std::array<float, kBlock> r{};

    explicit Device(const player::Prepared& instrument) {
        device.activate(48000.0, kBlock);
        for (const auto& [id, value] : instrument.params) {
            device.set_param_normalized(id, value);
        }
        device.set_sample_zones(instrument.zones);
    }
    void block(const std::vector<audio::NoteEvent>& events = {}) {
        audio::reset_rt_alloc_violations();
        {
            const audio::ScopedRtAudioGuard guard;
            audio::ProcessContext ctx;
            ctx.out_l = l.data();
            ctx.out_r = r.data();
            ctx.nframes = kBlock;
            ctx.note_events = events.data();
            ctx.note_event_count = static_cast<std::uint32_t>(events.size());
            device.process(ctx);
        }
        CHECK(audio::rt_alloc_violations() == 0);
    }
    static audio::NoteEvent on(int key, int velocity) {
        return {audio::NoteEventType::NoteOn, 0, static_cast<std::uint8_t>(key), 0,
                static_cast<float>(velocity) / 127.0F};
    }
};

/// What an engine renders for a track playing notes, `blocks` per note.
std::vector<float> render(const core::ProjectModel& project, std::uint32_t track,
                          const std::vector<std::pair<int, float>>& notes, int blocks = 40) {
    audio::AudioEngine engine;
    engine.graph().prepare(48000.0, kBlock);
    engine.sync_from_project(project);
    std::vector<float> out;
    std::array<float, kBlock> l{};
    std::array<float, kBlock> r{};
    const auto run = [&](int n) {
        for (int b = 0; b < n; ++b) {
            engine.process_block_inputs(l.data(), r.data(), kBlock, nullptr, 0U);
            out.insert(out.end(), l.begin(), l.end());
        }
    };
    run(2);
    for (const auto& [key, velocity] : notes) {
        engine.submit_command(audio::EngineCommand::make_note_on(track, static_cast<std::uint8_t>(key), velocity));
        run(blocks);
        engine.submit_command(audio::EngineCommand::make_note_off(track, static_cast<std::uint8_t>(key)));
        run(blocks);
    }
    return out;
}

const core::DeviceInstanceModel& device_of(const core::ProjectModel& project, std::uint32_t track) {
    return *project.find_track(track)->instrument;
}

} // namespace

TEST_CASE("Player: a pack plays the right zone for every key and velocity", "[audio][player]") {
    TempDir dir("player-grid");
    test::write_grid_pack(dir.path);
    const player::Prepared grid = prepared(dir.path, "grid");
    REQUIRE(grid.zones.size() == 4U);
    CHECK(grid.files == 4U);
    Device device(grid);
    device.block();
    std::size_t wrong = 0;
    for (int key = 0; key < 128; ++key) {
        for (int velocity = 1; velocity < 128; ++velocity) {
            device.device.reset();
            device.block({Device::on(key, velocity)});
            const bool inside = key >= 36 && key <= 83;
            const int expected = (key >= 60 ? 2 : 0) + (velocity >= 64 ? 1 : 0);
            std::uint32_t zone = 99;
            double frame = 0.0;
            const bool sounds = device.device.engine().newest_voice(zone, frame);
            const bool right = inside ? sounds && static_cast<int>(zone) == expected &&
                                            device.device.engine().active_voice_count() == 1 &&
                                            std::abs(device.l[200] - 0.1F * static_cast<float>(expected + 1)) < 1e-4F
                                      : !sounds && device.l[200] == 0.0F;
            wrong += right ? 0U : 1U;
        }
    }
    CHECK(wrong == 0U);
}

TEST_CASE("Player: loading is one undo step and brings parameters, presets and credits", "[audio][player]") {
    TempDir dir("player-load");
    test::write_grid_pack(dir.path);
    core::CommandBus bus(core::make_empty_project());
    const auto made = player::apply(bus, 0, prepared(dir.path, "grid"));
    REQUIRE(made.state == player::State::Done);
    const std::uint32_t track = made.track_id;
    CHECK(bus.undo_count() == 1U);
    {
        const core::DeviceInstanceModel& d = device_of(bus.model(), track);
        CHECK(d.plugin_id == core::kPlayerId);
        CHECK(d.samples.empty());
        REQUIRE(d.slots().size() == 4U);
        REQUIRE(d.sound);
        CHECK(d.sound->instrument_name == "Grid");
        CHECK(d.params.size() == sampler::player::kParamCount);
        CHECK(d.params[sampler::player::kRelease].second == Approx(0.2F)); // the instrument's own
        CHECK(d.params[sampler::player::kTone].second == 1.0F);
        REQUIRE(d.sound->presets.size() == 2U);
        CHECK(d.sound->presets[0].name == "Instrument default");
        CHECK(d.sound->presets[0].params == d.params);
        const auto& dark = d.sound->presets[1].params;
        CHECK(dark[sampler::player::kTone].second == Approx(0.4F));
        CHECK(dark[sampler::player::kRelease].second == Approx(0.2F));
        CHECK(core::credit_of_file(bus.model(), d.slots()[0].audio_path).author == "Ada Example");
        // A resample of the player's track carries the credits on.
        const core::SampleCredit mixed = core::combined_credit(bus.model(), {track}, "Resampled");
        CHECK(mixed.author == "Ada Example");
        CHECK(mixed.licence == "CC0-1.0");
        // Other edits share the zones instead of copying them.
        const core::SoundBank bank = d.bank;
        REQUIRE(bus.set_device_param(track, -1, sampler::player::kDrive, 0.5F));
        CHECK(device_of(bus.model(), track).bank == bank);
    }
    // Another instrument replaces zones and parameters; undo brings the first back whole.
    REQUIRE(player::apply(bus, track, prepared(dir.path, "plain")).state == player::State::Done);
    CHECK(device_of(bus.model(), track).slots().size() == 1U);
    CHECK(device_of(bus.model(), track).params[sampler::player::kDrive].second == 0.0F);
    REQUIRE(bus.undo());
    CHECK(device_of(bus.model(), track).slots().size() == 4U);
    CHECK(device_of(bus.model(), track).params[sampler::player::kDrive].second == Approx(0.5F));

    // Only a player takes one, and a frozen one does not.
    const std::uint32_t other = bus.create_track(core::TrackCategory::Instrument, "Synth", 0, "baccan.synth");
    CHECK(player::apply(bus, other, prepared(dir.path, "grid")).state == player::State::Failed);
    CHECK(player::apply(bus, 999, prepared(dir.path, "grid")).state == player::State::Failed);
    CHECK_FALSE(bus.set_player_instrument(track, {}, {}, {}));
    CHECK(player::apply(bus, track, prepared(dir.path, "grid")).state == player::State::Done);
}

TEST_CASE("Player: trying sounds in a row is one undo step and keeps no passed-over audio", "[audio][player]") {
    TempDir dir("player-browse");
    test::write_grid_pack(dir.path);
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t track = player::apply(bus, 0, prepared(dir.path, "grid")).track_id;
    const auto load = [&](const char* id) {
        REQUIRE(player::apply(bus, track, prepared(dir.path, id)).state == player::State::Done);
    };
    load("plain");
    std::weak_ptr<const std::vector<core::SampleSlotModel>> passed = device_of(bus.model(), track).bank;
    load("grid");
    load("plain");
    CHECK(bus.undo_count() == 2U); // the new track, and the run of picks
    CHECK(passed.expired());       // nothing holds the sounds in between
    REQUIRE(bus.undo());
    CHECK(device_of(bus.model(), track).slots().size() == 4U);
    REQUIRE(bus.redo());
    CHECK(device_of(bus.model(), track).slots().size() == 1U);
    // An edit ends the run: the sound that was edited can be brought back.
    load("grid");
    REQUIRE(bus.set_device_param(track, -1, sampler::player::kDrive, 0.5F));
    const std::size_t steps = bus.undo_count();
    load("plain");
    load("grid");
    CHECK(bus.undo_count() == steps + 1);
    REQUIRE(bus.undo());
    CHECK(device_of(bus.model(), track).params[sampler::player::kDrive].second == 0.5F);
    // Another track's picks are a run of their own.
    const std::uint32_t second = player::apply(bus, 0, prepared(dir.path, "grid")).track_id;
    load("plain");
    const std::size_t two = bus.undo_count();
    REQUIRE(player::apply(bus, second, prepared(dir.path, "plain")).state == player::State::Done);
    CHECK(bus.undo_count() == two + 1);
}

TEST_CASE("Player: a project keeps its instrument when the pack is gone", "[audio][player][container]") {
    TempDir dir("player-save");
    const auto pack = dir.path / "pack";
    test::write_grid_pack(pack);
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t track = player::apply(bus, 0, prepared(pack, "grid")).track_id;
    REQUIRE(track != 0U);
    const std::vector<std::pair<int, float>> notes{{40, 0.3F}, {40, 0.9F}, {70, 0.3F}, {70, 0.9F}};
    const std::vector<float> before = render(bus.model(), track, notes);
    const core::DeviceInstanceModel saved = device_of(bus.model(), track);

    const auto file = dir.path / "song.baccan";
    std::string error;
    REQUIRE(core::save_project_file(bus.model(), file, &error));
    std::filesystem::remove_all(pack);
    const auto loaded = core::load_project_file(file, &error);
    INFO(error);
    REQUIRE(loaded);
    const core::DeviceInstanceModel& after = device_of(*loaded, track);
    CHECK(after.samples.empty());
    REQUIRE(after.slots().size() == 4U);
    CHECK(after.sound == saved.sound); // credits, requests and presets included
    CHECK(after.params == saved.params);
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(after.slots()[i].zone == saved.slots()[i].zone);
        CHECK(after.slots()[i].credit == saved.slots()[i].credit);
        REQUIRE_FALSE(after.slots()[i].missing());
    }
    CHECK(render(*loaded, track, notes) == before);
    CHECK(before[2 * kBlock + 2000] != 0.0F);
}

TEST_CASE("Player: an SFZ program plays like the equivalent pack", "[audio][player][sfz]") {
    TempDir dir("player-sfz");
    const auto pack = dir.path / "pack";
    for (const auto& [name, hz] : {std::pair{"low", 110.0}, std::pair{"high", 523.0}, std::pair{"hat", 1700.0}}) {
        std::filesystem::create_directories(pack / "samples");
        (void)test::write_float_wav(pack / "samples" / (std::string(name) + ".wav"),
                                    *test::sine_sample(24000, 0.4F, hz));
    }
    test::write_text(pack / "same.sfz", R"(<control> default_path=samples/
<global> ampeg_release=0.2 amp_veltrack=60
<region> sample=low.wav lokey=0 hikey=59 pitch_keycenter=45 volume=-3 pan=-30 tune=7
         ampeg_attack=0.01 ampeg_hold=0.02 ampeg_decay=0.1 ampeg_sustain=50
         loop_mode=loop_continuous loop_start=1000 loop_end=8999
<region> sample=high.wav lokey=60 hikey=127 pitch_keycenter=72 offset=500 end=19999 seq_length=2 seq_position=1
         group=1 off_by=2
<region> sample=hat.wav lokey=60 hikey=127 pitch_keycenter=72 seq_length=2 seq_position=2 group=2
         loop_mode=one_shot transpose=1
)");
    const auto zone = [](const std::string& sample) { return json{{"sample", "samples/" + sample}}; };
    json low = zone("low.wav");
    low.update({{"key_high", 59}, {"root_key", 45}, {"gain_db", -3.0}, {"pan", -0.3}, {"tune_cents", 7.0},
                {"loop", "forward"}, {"loop_start", 1000}, {"loop_end", 9000}, {"velocity_track", 0.6},
                {"envelope", {{"attack", 0.01}, {"hold", 0.02}, {"decay", 0.1}, {"sustain", 0.5}, {"release", 0.2}}}});
    const json release{{"attack", 0.0}, {"hold", 0.0}, {"decay", 0.0}, {"sustain", 1.0}, {"release", 0.2}};
    json high = zone("high.wav");
    high.update({{"key_low", 60}, {"root_key", 72}, {"start", 500}, {"end", 20000}, {"sequence_length", 2},
                 {"sequence_position", 1}, {"group", 1}, {"off_by", 2}, {"loop", "off"}, {"velocity_track", 0.6},
                 {"envelope", release}});
    json hat = zone("hat.wav");
    hat.update({{"key_low", 60}, {"root_key", 72}, {"sequence_length", 2}, {"sequence_position", 2}, {"group", 2},
                {"one_shot", true}, {"loop", "off"}, {"tune_cents", 100.0}, {"velocity_track", 0.6},
                {"envelope", release}});
    json manifest{{"format", 1}, {"id", "same"}, {"name", "Same"}, {"version", "1"},
                  {"credits", test::test_credits()},
                  {"instruments", {{{"id", "same"}, {"name", "Same"}, {"zones", {low, high, hat}}}}}};
    test::write_text(pack / "pack.json", manifest.dump());

    const player::Prepared from_sfz = prepared(pack / "same.sfz");
    const player::Prepared from_pack = prepared(pack, "same");
    REQUIRE(from_sfz.zones.size() == 3U);
    for (std::size_t i = 0; i < 3; ++i) {
        INFO(i);
        CHECK(from_sfz.zones[i].zone == from_pack.zones[i].zone);
    }
    CHECK(from_sfz.sound.notes.empty());

    const std::vector<std::pair<int, float>> notes{{45, 1.0F}, {52, 0.5F}, {72, 0.8F}, {72, 0.8F}, {67, 0.4F}};
    core::CommandBus bus(core::make_empty_project());
    const std::uint32_t a = player::apply(bus, 0, from_sfz).track_id;
    const std::vector<float> sfz = render(bus.model(), a, notes);
    core::CommandBus second(core::make_empty_project());
    const std::uint32_t b = player::apply(second, 0, from_pack).track_id;
    CHECK(render(second.model(), b, notes) == sfz);
    CHECK(std::ranges::any_of(sfz, [](float v) { return std::abs(v) > 0.05F; }));

    // What it cannot reproduce stays listed with the loaded instrument.
    test::write_text(pack / "more.sfz", "<region> sample=samples/low.wav cutoff=500 amp_velcurve_64=0.2\n");
    const player::Prepared more = prepared(pack / "more.sfz");
    REQUIRE(more.sound.notes.size() == 2U);
    CHECK(more.sound.notes[0].find("amp_velcurve_N") != std::string::npos);
    CHECK(more.sound.notes[1].find("cutoff") != std::string::npos);
}

TEST_CASE("Player: roots and loops the instrument leaves open come from the files", "[audio][player]") {
    TempDir dir("player-file");
    std::filesystem::create_directories(dir.path);
    const auto wav = test::write_float_wav(dir.path / "s.wav", *test::sine_sample(4000));
    { // unity note 60 and a loop from frame 100 to 899
        std::string chunk(36 + 24, '\0');
        const auto put = [&chunk](std::size_t at, std::uint32_t v) {
            for (int i = 0; i < 4; ++i) {
                chunk[at + static_cast<std::size_t>(i)] = static_cast<char>((v >> (8 * i)) & 0xFFU);
            }
        };
        put(12, 52);
        put(28, 1);
        put(36 + 8, 100);
        put(36 + 12, 899);
        std::ofstream out(wav, std::ios::binary | std::ios::app);
        const std::uint32_t size = 60;
        out.write("smpl", 4);
        out.write(reinterpret_cast<const char*>(&size), 4);
        out.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    }
    test::write_text(dir.path / "a.sfz", "<region> sample=s.wav pitch_keycenter=sample\n"
                                         "<region> sample=s.wav loop_mode=no_loop\n");
    const player::Prepared a = prepared(dir.path / "a.sfz");
    CHECK(a.zones[0].zone.root_key == 52);
    CHECK(a.zones[0].zone.loop == core::ZoneLoop::Forward);
    CHECK(a.zones[0].zone.loop_start == 100U);
    CHECK(a.zones[0].zone.loop_end == 900U);
    CHECK(a.zones[1].zone.loop == core::ZoneLoop::Off);
    CHECK(a.zones[1].zone.root_key == 60);
    CHECK(a.zones[0].buffer == a.zones[1].buffer);
    CHECK(a.files == 1U);
}

TEST_CASE("Player: loading in the background applies on the main thread and can fail or be given up",
          "[audio][player][service]") {
    TempDir dir("player-service");
    test::write_grid_pack(dir.path);
    core::CommandBus bus(core::make_empty_project());
    player::PlayerService service(bus);
    std::atomic<int> woken{0};
    service.set_wake_callback([&woken] { ++woken; });
    auto status = service.start(0, {dir.path, "grid"});
    CHECK(status.state == player::State::Loading);
    REQUIRE(service.wait(30s));
    CHECK(service.status().state == player::State::Done);
    CHECK(service.status().zones == 4U);
    CHECK(service.progress() == 1.0F);
    const std::uint32_t track = service.status().track_id;
    REQUIRE(track != 0U);
    CHECK(woken == 1);

    const std::size_t steps = bus.undo_count();
    service.start(track, {dir.path, "nothing"});
    REQUIRE(service.wait(30s));
    CHECK(service.status().state == player::State::Failed);
    service.start(track, {dir.path / "none.sfz", {}});
    REQUIRE(service.wait(30s));
    CHECK(service.status().state == player::State::Failed);
    service.start(track, {dir.path, "plain"});
    service.cancel();
    CHECK(service.status().state == player::State::Failed);
    CHECK(bus.undo_count() == steps);

    service.start(track, {dir.path, "plain"});
    bus.reset_model(core::make_empty_project()); // the load belongs to the project that is gone
    REQUIRE(service.wait(30s));
    CHECK(service.status().state == player::State::Failed);
    CHECK(bus.model().tracks.size() == core::make_empty_project().tracks.size());
}

/// Developer measurement (hidden): load time and memory of a real instrument or pack.
///   BACCAN_PLAYER_MEASURE=/path/to/program.sfz baccan_tests "[.player-measure]" -s
TEST_CASE("Player: measure loading", "[.player-measure]") {
    const char* path = std::getenv("BACCAN_PLAYER_MEASURE");
    if (path == nullptr) {
        SKIP("set BACCAN_PLAYER_MEASURE to a pack folder or an .sfz file");
    }
    const char* id = std::getenv("BACCAN_PLAYER_INSTRUMENT");
    const auto rss = [] {
        std::ifstream status("/proc/self/status");
        std::string line;
        while (std::getline(status, line)) {
            if (line.starts_with("VmRSS:")) {
                return std::stol(line.substr(6)) / 1024;
            }
        }
        return 0L;
    };
    const long before = rss();
    player::Prepared out = prepared(path, id != nullptr ? id : "");
    std::printf("[player] %zu zones, %zu files, %.0f MB decoded, %.2f s, process +%ld MB\n", out.zones.size(),
                out.files, static_cast<double>(out.memory_bytes) / 1e6, out.seconds, rss() - before);
    Device device(out);
    device.block();
    double worst = 0.0;
    double total = 0.0;
    int notes = 0;
    for (int key = 0; key < 128; ++key) {
        const auto t0 = std::chrono::steady_clock::now();
        device.block({Device::on(key, 100)});
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        worst = std::max(worst, us);
        total += us;
        ++notes;
    }
    std::printf("[player] a block with a note-on: mean %.0f us, worst %.0f us (block of %.0f us)\n", total / notes,
                worst, 1e6 * kBlock / 48000.0);
    core::CommandBus bus(core::make_empty_project());
    const auto t0 = std::chrono::steady_clock::now();
    const std::uint32_t track = player::apply(bus, 0, std::move(out)).track_id;
    (void)bus.set_device_param(track, -1, 0, 0.5F);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("[player] apply and one edit: %.1f ms\n", ms);
    TempDir dir("player-measure");
    const auto s0 = std::chrono::steady_clock::now();
    std::string error;
    REQUIRE(core::save_project_file(bus.model(), dir.path / "m.baccan", &error));
    const auto s1 = std::chrono::steady_clock::now();
    REQUIRE(core::load_project_file(dir.path / "m.baccan", &error));
    const auto s2 = std::chrono::steady_clock::now();
    std::printf("[player] save %.2f s (%.0f MB file), reopen %.2f s\n",
                std::chrono::duration<double>(s1 - s0).count(),
                static_cast<double>(std::filesystem::file_size(dir.path / "m.baccan")) / 1e6,
                std::chrono::duration<double>(s2 - s1).count());
}

namespace {

std::size_t threads_now() {
    std::size_t n = 0;
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/proc/self/task", ec), end; !ec && it != end; it.increment(ec)) {
        ++n;
    }
    return n;
}

} // namespace

TEST_CASE("Player: quick picks never read many instruments at once (AUDIT_2 M3)", "[audio][player]") {
    TempDir dir("player-picks");
    std::string sfz;
    for (int i = 0; i < 200; ++i) {
        const std::string name = "t" + std::to_string(i) + ".wav";
        test::write_level(dir.path / name, 0.1F, 24000);
        sfz += "<region> sample=" + name + " key=" + std::to_string(36 + i % 48) + "\n";
    }
    const auto file = test::write_text(dir.path / "many.sfz", sfz);
    core::CommandBus bus{core::make_empty_project()};
    audio::player::PlayerService service{bus};
    const std::size_t before = threads_now();
    std::size_t most = 0;
    for (int pick = 0; pick < 8; ++pick) { // eight clicks in a row, each giving up the one before
        (void)service.start(0, {file, {}});
        most = std::max(most, threads_now() - before);
    }
    INFO(most << " threads more at the most");
    CHECK(most <= 2U); // one load at a time (its decoders start later, inside it)
    REQUIRE(service.wait(std::chrono::seconds(60)));
    CHECK(service.status().state == audio::player::State::Done);
    CHECK(bus.undo_count() == 1U); // only the last pick was loaded
}

TEST_CASE("Player: many default values and presets cost one pass each (AUDIT_2 M4)", "[audio][player]") {
    TempDir dir("player-presets");
    json manifest = test::grid_manifest();
    json& grid = manifest["instruments"][0];
    for (int i = 0; i < 20000; ++i) {
        grid["defaults"]["unknown_" + std::to_string(i)] = 0.5;
    }
    grid["presets"] = json::array();
    for (int p = 0; p < 200; ++p) {
        grid["presets"].push_back({{"name", "Preset " + std::to_string(p)}, {"params", {{"tone", 0.1}}}});
    }
    test::write_grid_pack(dir.path, manifest);
    const auto start = std::chrono::steady_clock::now();
    player::Prepared out;
    std::string error;
    REQUIRE(player::prepare({dir.path, "grid"}, out, error));
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(seconds < 3.0); // about 40 s when every preset noted every default again
    CHECK(out.sound.presets.size() == 64U); // the instrument's default and the first 63
    CHECK(out.sound.notes.size() <= core::kSoundMaxNotes);
    CHECK(std::ranges::find(out.sound.notes, std::string("Left out: 137 presets beyond 63")) != out.sound.notes.end());
}

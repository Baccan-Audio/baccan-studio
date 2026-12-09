// The preset player's window driven headless (a Dear ImGui context with no window or renderer,
// synthetic input events) against the real view, service, project and engine.
#include "ui/instrument_windows.hpp"
#include "ui/panel_host.hpp"
#include "ui/panels/player_view.hpp"
#include "ui/panels/sampler_view.hpp"

#include "../player_test_utils.hpp"

#include "audio/audio_engine.hpp"
#include "core/app_settings.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/sound_setup.hpp"

#include <baccan_sampler/player_parameters.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

using Catch::Approx;
namespace core = baccan::core;
namespace fs = std::filesystem;
using Tab = baccan::ui::PlayerView::Tab;

namespace {

constexpr std::uint32_t kBlock = 256;

class Harness {
public:
    baccan::test::TempDir dir{"player-ui"};
    baccan::audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    baccan::audio::player::PlayerService service{bus};
    baccan::ui::PlayerView view{engine, bus, service};
    std::vector<fs::path> added;
    std::array<float, kBlock> out_l{};
    std::array<float, kBlock> out_r{};
    float peak = 0.0F;

    explicit Harness(ImVec2 size = {1200.0F, 820.0F}) {
        baccan::test::write_grid_pack(dir.path / "tones");
        baccan::test::write_level(dir.path / "Library" / "a.wav", 0.5F, 4000);
        baccan::test::write_text(dir.path / "Library" / "Soft Tone.sfz",
                                 "<region> sample=a.wav cutoff=300 ampeg_release=0.5\n");
        engine.graph().prepare(48000.0, kBlock);
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        engine.sync_from_project(bus.model());
        view.set_folders([this] { return std::vector<fs::path>{dir.path}; },
                         [this](const fs::path& f) { added.push_back(f); });
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = size;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.Fonts->AddFontDefault();
    }
    Harness(const Harness&) = delete;
    Harness& operator=(const Harness&) = delete;
    ~Harness() { ImGui::DestroyContext(); }

    void frame() {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        service.poll();
        view.update();
        engine.process_block(out_l.data(), out_r.data(), kBlock, nullptr, nullptr);
        for (const float v : out_l) {
            peak = std::max(peak, std::abs(v));
        }
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("Player", nullptr, ImGuiWindowFlags_NoSavedSettings);
        view.draw_toolbar();
        view.draw();
        ImGui::End();
        ImGui::Render();
        for (ImTextureData* tex : ImGui::GetPlatformIO().Textures) {
            if (tex->Status == ImTextureStatus_WantDestroy) {
                tex->SetStatus(ImTextureStatus_Destroyed);
            } else if (tex->Status != ImTextureStatus_OK) {
                tex->SetTexID(static_cast<ImTextureID>(1));
                tex->SetStatus(ImTextureStatus_OK);
            }
        }
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            frame();
        }
        // The folders are looked through on a worker thread: wait for the list.
        const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (view.scanning() && std::chrono::steady_clock::now() < give_up) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            frame();
        }
    }
    void move(ImVec2 p) {
        ImGui::GetIO().AddMousePosEvent(p.x, p.y);
        frames(2);
    }
    void button(bool down) {
        ImGui::GetIO().AddMouseButtonEvent(0, down);
        frames(2);
    }
    void click(ImVec2 p) {
        move(p);
        button(true);
        button(false);
    }
    void drag(ImVec2 from, ImVec2 to) {
        move(from);
        button(true);
        for (int i = 1; i <= 5; ++i) {
            move({from.x + (to.x - from.x) * static_cast<float>(i) / 5.0F,
                  from.y + (to.y - from.y) * static_cast<float>(i) / 5.0F});
        }
        button(false);
    }
    std::size_t item(const std::string& name) const {
        const auto& items = view.library().items;
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (items[i].name == name) {
                return i;
            }
        }
        FAIL("no item " << name);
        return 0;
    }
    /// Clicks the browser row of an instrument and waits for it to load.
    void pick(const std::string& name) {
        view.set_search(name);
        frames(3);
        const auto rect = view.item_rect(item(name));
        REQUIRE(rect);
        click({rect->x + 10.0F, 0.5F * (rect->y + rect->w)});
        REQUIRE(service.wait(std::chrono::seconds(30)));
        frames(4);
    }
    [[nodiscard]] const core::DeviceInstanceModel& player() const {
        const core::TrackModel* t = bus.model().find_track(view.track_id());
        REQUIRE(t != nullptr);
        return *t->instrument;
    }
};

} // namespace

TEST_CASE("Player window: one click loads, keys play, one drag is one undo step", "[ui][player]") {
    for (const ImVec2 size : {ImVec2(1200.0F, 820.0F), ImVec2(640.0F, 560.0F)}) {
        CAPTURE(size.x);
        Harness h(size);
        h.frames(3);
        CHECK(h.view.wide_layout() == (size.x >= 760.0F));
        REQUIRE(h.view.library().items.size() == 3U);
        h.pick("Grid");
        REQUIRE(h.view.track_id() != 0U);
        CHECK(h.player().slots().size() == 4U);
        CHECK(h.bus.undo_count() == 1U);
        // A second pick goes to the same player.
        const std::uint32_t track = h.view.track_id();
        h.pick("Soft Tone");
        CHECK(h.view.track_id() == track);
        CHECK(h.player().slots().size() == 1U);
        CHECK(h.bus.undo_count() == 2U);

        const auto key = h.view.key_rect(60);
        REQUIRE(key);
        h.peak = 0.0F;
        h.move({key->x + 2.0F, key->w - 3.0F});
        h.button(true);
        h.frames(4);
        CHECK(h.peak > 0.1F);
        h.button(false);

        // The release node of the envelope: one drag, one step.
        const ImVec4 env = h.view.envelope_rect();
        REQUIRE(env.z > env.x);
        const float width = env.z - env.x - 14.0F;
        const auto span = [width](float s) { return 0.29F * width * std::sqrt(s / 10.0F); };
        const float release_x = env.x + 7.0F + span(0.0F) + 0.10F * width + span(0.5F);
        const std::size_t steps = h.bus.undo_count();
        const float before = h.player().params[6].second;
        h.drag({release_x, env.w - 8.0F}, {release_x + 0.1F * width, env.w - 8.0F});
        CHECK(h.player().params[6].second > before + 0.05F);
        CHECK(h.bus.undo_count() == steps + 1);
        REQUIRE(h.bus.undo());
        CHECK(h.player().params[6].second == before);

        h.frames(3);
        const ImVec4 tone = h.view.tone_rect();
        if (tone.w < ImGui::GetIO().DisplaySize.y - 40.0F) { // in view
            h.drag({tone.x + 0.9F * (tone.z - tone.x), 0.5F * (tone.y + tone.w)},
                   {tone.x + 0.5F * (tone.z - tone.x), 0.5F * (tone.y + tone.w)});
            CHECK(h.player().params[7].second == Approx(0.5F).margin(0.05F));
            CHECK(h.bus.undo_count() == steps + 1);
        }

        h.view.show_tab(Tab::Map);
        h.frames(4);
        const ImVec4 map = h.view.map_screen_rect();
        REQUIRE(map.z > map.x);
        h.peak = 0.0F;
        h.move({0.5F * (map.x + map.z), 0.5F * (map.y + map.w)});
        h.button(true);
        h.frames(4);
        CHECK(h.peak > 0.0F);
        h.button(false);
        for (const char* view : {"about", "sound", "nonsense"}) {
            h.view.show(view);
            h.frames(3);
        }
        // Undo of the loads leaves a window that still draws.
        while (h.bus.undo()) {
            h.frames(2);
        }
        h.frames(3);
    }
}

TEST_CASE("Player window: a frozen track and a closed project are left alone", "[ui][player]") {
    Harness h;
    h.frames(3);
    h.pick("Grid");
    const std::uint32_t track = h.view.track_id();
    REQUIRE(h.bus.create_midi_clip(track, "line", 0.0, 1.0) != 0U);
    REQUIRE(h.bus.freeze_track(track, {}));
    const std::size_t steps = h.bus.undo_count();
    h.pick("Soft Tone");
    CHECK(h.service.status().state == baccan::audio::player::State::Failed);
    CHECK(h.bus.undo_count() == steps);
    CHECK_FALSE(h.view.message().empty());
    h.bus.reset_model(core::make_empty_project());
    h.frames(4);
    CHECK(h.view.track_id() == 0U);
}

TEST_CASE("Player window: looking through the folders does not hold up the window (AUDIT_2 H5)", "[ui][player]") {
    Harness h;
    // A large pack: reading its manifest and checking 48000 zones takes a good part of a second.
    nlohmann::json manifest = baccan::test::grid_manifest();
    manifest["instruments"] = nlohmann::json::array();
    for (int i = 0; i < 3; ++i) {
        manifest["instruments"].push_back({{"id", "big" + std::to_string(i)},
                                           {"name", "Big " + std::to_string(i)},
                                           {"zones", nlohmann::json::array()}});
        for (int z = 0; z < 16000; ++z) {
            manifest["instruments"][static_cast<std::size_t>(i)]["zones"].push_back({{"sample", "samples/a.wav"}});
        }
    }
    baccan::test::write_grid_pack(h.dir.path / "big", manifest);
    const auto start = std::chrono::steady_clock::now();
    h.frame(); // the first draw starts the scan
    const double first = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const auto give_up = start + std::chrono::seconds(60);
    while (h.view.library().items.size() < 6U && std::chrono::steady_clock::now() < give_up) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        h.frame();
    }
    const double whole = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    INFO("first frame " << first << " s, scan " << whole << " s");
    REQUIRE(h.view.library().items.size() == 6U); // grid, plain, the three big ones and Soft Tone
    CHECK(first < 0.25 * whole);
}

TEST_CASE("Player window: a pack opened as a file is read on the loading thread (AUDIT_2 H5)", "[ui][player]") {
    Harness h;
    h.frames(3);
    // A large pack outside the sound folders, opened through its pack.json.
    nlohmann::json manifest = baccan::test::grid_manifest();
    for (int i = 0; i < 3; ++i) {
        nlohmann::json big = {{"id", "big" + std::to_string(i)}, {"name", "Big"}, {"zones", nlohmann::json::array()}};
        for (int z = 0; z < 16000; ++z) {
            big["zones"].push_back({{"sample", "samples/a.wav"}});
        }
        manifest["instruments"].push_back(std::move(big));
    }
    const auto folder = h.dir.path.parent_path() / (h.dir.path.filename().string() + "-elsewhere");
    baccan::test::write_grid_pack(folder, manifest);
    h.view.open_file(folder / "pack.json");
    const auto start = std::chrono::steady_clock::now();
    h.frame(); // takes the file
    const double first = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    REQUIRE(h.service.wait(std::chrono::seconds(60)));
    h.frames(3);
    const double whole = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    INFO("frame " << first << " s, load " << whole << " s");
    CHECK(first < 0.25 * whole);
    CHECK(h.player().slots().size() == 4U); // its first instrument, "grid"
    CHECK(h.added == std::vector<fs::path>{folder}); // and its folder joins the list
    std::error_code ec;
    fs::remove_all(folder, ec);
}

TEST_CASE("Swapping Sampler and Player on a track swaps their windows", "[ui][player]") {
    Harness h;
    baccan::audio::sampler::Recorder recorder{h.engine};
    core::AppSettings settings;
    baccan::ui::PanelHost panels{settings};
    auto sampler_panel = std::make_unique<baccan::ui::SamplerView>(h.engine, h.bus, recorder);
    baccan::ui::SamplerView& sampler = *sampler_panel;
    auto player_panel = std::make_unique<baccan::ui::PlayerView>(h.engine, h.bus, h.service);
    baccan::ui::PlayerView& player = *player_panel;
    panels.add(std::move(sampler_panel));
    panels.add(std::move(player_panel));
    panels.hide(player.id());

    const std::uint32_t other = h.bus.create_track(core::TrackCategory::Instrument, "Other sampler", 0xE0A030FFU,
                                                   core::kSamplerId);
    const std::uint32_t track = h.bus.create_track(core::TrackCategory::Instrument, "Keys", 0xE0A030FFU,
                                                   core::kSamplerId);
    panels.show(sampler.id());
    sampler.open_track(track);
    const auto frame = [&](baccan::ui::Panel& shown) {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        sampler.update();
        player.update();
        baccan::ui::follow_instrument_swaps(panels, sampler, player);
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("Instrument", nullptr, ImGuiWindowFlags_NoSavedSettings);
        shown.draw();
        ImGui::End();
        ImGui::Render();
        for (ImTextureData* tex : ImGui::GetPlatformIO().Textures) {
            if (tex->Status == ImTextureStatus_WantDestroy) {
                tex->SetStatus(ImTextureStatus_Destroyed);
            } else if (tex->Status != ImTextureStatus_OK) {
                tex->SetTexID(static_cast<ImTextureID>(1));
                tex->SetStatus(ImTextureStatus_OK);
            }
        }
    };
    frame(sampler);
    REQUIRE(sampler.track_id() == track);

    // The instrument is swapped while the sampler window is the one being drawn.
    REQUIRE(h.bus.load_device(track, -1, core::kPlayerId));
    frame(sampler);
    frame(sampler);
    CHECK_FALSE(panels.is_visible(sampler.id()));
    CHECK(panels.is_visible(player.id()));
    CHECK(player.track_id() == track);
    CHECK(player.track_id() != other);

    // And back, for example by undo.
    frame(player);
    REQUIRE(h.bus.undo());
    frame(player);
    frame(player);
    CHECK(panels.is_visible(sampler.id()));
    CHECK_FALSE(panels.is_visible(player.id()));
    CHECK(sampler.track_id() == track);

    // A closed window stays closed.
    frame(sampler);
    panels.hide(sampler.id());
    REQUIRE(h.bus.load_device(track, -1, core::kPlayerId));
    frame(player);
    frame(player);
    CHECK_FALSE(panels.is_visible(sampler.id()));
    CHECK_FALSE(panels.is_visible(player.id()));
}

TEST_CASE("Player window: categories first, then instruments, then their presets", "[ui][player]") {
    namespace pp = baccan::sampler::player;
    const std::string doc = R"({"format":1,
        "categories":[{"name":"Piano","presets":[{"name":"Felt","params":{"tone":0.5}}]},
                      {"name":"Bass","presets":[]}],
        "libraries":[{"folder":"Tones","version":"v1","programs":[
            {"file":"soft.sfz","name":"Soft Piano","category":"Piano"},
            {"file":"low.sfz","name":"Low Bass","category":"Bass"}]}]})";
    const auto catalog = core::SoundCatalog::parse(doc);
    REQUIRE(catalog);
    Harness h({760.0F, 420.0F}); // a small docked window
    baccan::test::write_level(h.dir.path / "Tones" / "a.wav", 0.5F, 4000);
    baccan::test::write_text(h.dir.path / "Tones" / "SOURCE.json", R"({"commit":"v1"})");
    for (const char* name : {"soft.sfz", "low.sfz"}) {
        baccan::test::write_text(h.dir.path / "Tones" / name, "<region> sample=a.wav\n");
    }
    h.view.set_catalog(*catalog);
    h.service.set_catalog(*catalog);
    h.frames(4);
    // Only categories at first: the catalogue's, and the rest together.
    CHECK(h.view.category().empty());
    const auto piano = h.view.category_rect("Piano");
    REQUIRE(piano);
    CHECK(h.view.category_rect("Bass"));
    CHECK(h.view.category_rect("Other sounds"));
    CHECK_FALSE(h.view.item_rect(h.item("Soft Piano")));

    h.click({piano->x + 10.0F, 0.5F * (piano->y + piano->w)});
    CHECK(h.view.category() == "Piano");
    CHECK_FALSE(h.view.item_rect(h.item("Low Bass")));
    const auto row = h.view.item_rect(h.item("Soft Piano"));
    REQUIRE(row);
    h.click({row->x + 10.0F, 0.5F * (row->y + row->w)});
    REQUIRE(h.service.wait(std::chrono::seconds(30)));
    h.frames(4);
    CHECK(h.player().sound->instrument_name == "Soft Piano");

    // The category's preset is a button; one click, one undo step.
    const auto felt = h.view.preset_rect(1);
    REQUIRE(felt);
    h.click({felt->x + 6.0F, 0.5F * (felt->y + felt->w)});
    const auto tone = [&] {
        for (const auto& [id, v] : h.player().params) {
            if (id == pp::kTone) {
                return v;
            }
        }
        return -1.0F;
    };
    CHECK(tone() == Approx(0.5F));
    REQUIRE(h.bus.undo());
    CHECK(tone() == Approx(1.0F));

    // Back to the categories; searching still reaches everything by file name too.
    const auto back = h.view.category_rect("");
    REQUIRE(back);
    h.click({back->x + 6.0F, 0.5F * (back->y + back->w)});
    CHECK(h.view.category().empty());
    h.view.set_search("low");
    h.frames(3);
    CHECK(h.view.item_rect(h.item("Low Bass")));
}


TEST_CASE("Player window: Get sounds lists verified libraries, and an installed one joins the browser",
          "[ui][player][setup]") {
    baccan::test::TempDir source{"player-ui-download"};
    const auto fixture = baccan::test::write_sound_download_fixture(source.path);
    const fs::path manifest = baccan::test::write_text(
        source.path / "downloads.json", nlohmann::json{{"format", 1}, {"libraries", {fixture.library}}}.dump());
    core::SoundSetup setup; // outlives the view
    Harness h;
    setup.set_files(fs::path(BACCAN_SOURCE_DIR) / "tools" / "setup_baciccia.py", manifest);
    setup.set_packs_dir(h.dir.path / "packs");
    h.view.set_sound_setup(&setup);
    h.frames(3);
    const std::size_t before = h.view.library().items.size();

    h.view.open_downloads();
    h.frames(2);
    const ImGuiWindow* popup = ImGui::FindWindowByName("Get sounds");
    REQUIRE(popup != nullptr);
    CHECK(popup->Active);

    REQUIRE(setup.start("fixture", fixture.zip).empty());
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while ((setup.busy() || h.view.scanning() || h.view.library().items.size() == before) &&
           std::chrono::steady_clock::now() < give_up) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        h.frame();
    }
    INFO(h.view.message());
    CHECK(h.view.library().items.size() == before + 1U);
    CHECK(h.view.message().find("Installed") != std::string::npos);
}

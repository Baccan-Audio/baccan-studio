// The sampler window driven headless (a Dear ImGui context with no window or renderer, synthetic
// input events) against the real view, project and engine: dragging points, slicing, the zone map
// and the keyboard.
#include "ui/panels/sampler_view.hpp"

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/sampler_zones.hpp"
#include "core/wav_io.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <imgui.h>

#include <unistd.h>

#include <array>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

using Catch::Approx;
namespace core = baccan::core;
namespace fs = std::filesystem;
using Mode = baccan::ui::SamplerView::Mode;

namespace {

constexpr std::uint32_t kRate = 48000;
constexpr std::uint32_t kBlock = 256;

class Harness {
public:
    fs::path dir = fs::temp_directory_path() / ("baccan-sampler-ui-" + std::to_string(::getpid()));
    baccan::audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    baccan::audio::sampler::Recorder recorder{engine};
    baccan::ui::SamplerView view{engine, bus, recorder};
    std::uint32_t edit_track = 0;
    std::uint32_t edit_zone = 999;
    std::array<float, kBlock> out_l{};
    std::array<float, kBlock> out_r{};

    explicit Harness(ImVec2 size = {1200.0F, 820.0F}) {
        fs::remove_all(dir);
        fs::create_directories(dir);
        engine.graph().prepare(48000.0, kBlock);
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        engine.sync_from_project(bus.model());
        view.set_directory([this] { return dir / "rec"; });
        view.set_audio_editor_opener([this](std::uint32_t t, std::uint32_t z) {
            edit_track = t;
            edit_zone = z;
        });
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
    ~Harness() {
        ImGui::DestroyContext();
        fs::remove_all(dir);
    }

    void frame() {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        view.update();
        engine.process_block(out_l.data(), out_r.data(), kBlock, nullptr, nullptr);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("Sampler", nullptr, ImGuiWindowFlags_NoSavedSettings);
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

    fs::path wav(const std::string& name, std::size_t frames_wanted, double hz = 220.0) {
        std::vector<float> l(frames_wanted);
        for (std::size_t i = 0; i < l.size(); ++i) {
            l[i] = static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / kRate));
        }
        const fs::path file = dir / name;
        REQUIRE(core::write_wav_file(file, l.data(), l.data(), l.size(), kRate, core::WavBitDepth::Float32));
        return file;
    }
    [[nodiscard]] const core::DeviceInstanceModel& sampler() const {
        const core::TrackModel* t = bus.model().find_track(view.track_id());
        REQUIRE(t != nullptr);
        return *t->instrument;
    }
    [[nodiscard]] float wave_y(float part) const {
        const ImVec4 r = view.wave_screen_rect();
        return r.y + part * (r.w - r.y);
    }
};

} // namespace

TEST_CASE("Sampler window: loading a file makes a track, dragging the start is one undo step", "[ui][sampler]") {
    Harness h;
    h.frames(3); // no sampler yet
    h.view.load_files({h.wav("tone.wav", 48000)});
    h.frames(3);
    REQUIRE_FALSE(h.view.message_is_error());
    REQUIRE(h.sampler().samples.size() == 1U);
    CHECK(h.view.mode() == Mode::Classic);

    const std::size_t steps = h.bus.undo_count();
    const float width = h.view.wave_screen_rect().z - h.view.wave_screen_rect().x;
    h.drag({h.view.x_of_frame(0.0) + 1.0F, h.wave_y(0.8F)}, {h.view.x_of_frame(12000.0), h.wave_y(0.8F)});
    const double per_pixel = 48000.0 / width;
    const std::uint64_t start = h.sampler().samples[0].zone.start;
    CHECK(static_cast<double>(start) == Approx(12000.0).margin(per_pixel + 250.0)); // snapped to a crossing
    CHECK(h.sampler().samples[0].zone.end == 0U);
    CHECK(h.bus.undo_count() == steps + 1);

    h.drag({h.view.x_of_frame(48000.0) - 1.0F, h.wave_y(0.8F)}, {h.view.x_of_frame(36000.0), h.wave_y(0.8F)});
    CHECK(static_cast<double>(h.sampler().samples[0].zone.end) == Approx(36000.0).margin(per_pixel + 250.0));
    CHECK(h.bus.undo_count() == steps + 2);
    REQUIRE(h.bus.undo());
    REQUIRE(h.bus.undo());
    CHECK(h.sampler().samples[0].zone.start == 0U);
    CHECK(h.sampler().samples[0].zone.end == 0U);
}

TEST_CASE("Sampler window: loop points are grabbed in the upper half", "[ui][sampler]") {
    Harness h;
    h.view.load_files({h.wav("tone.wav", 48000)});
    core::SampleSlotModel zone = h.sampler().samples[0];
    zone.zone.loop = core::ZoneLoop::Forward;
    REQUIRE(h.bus.set_sampler_zone(h.view.track_id(), zone));
    h.frames(3);
    // Loop start and sample start coincide: the upper half takes the loop point.
    h.drag({h.view.x_of_frame(0.0) + 1.0F, h.wave_y(0.2F)}, {h.view.x_of_frame(24000.0), h.wave_y(0.2F)});
    CHECK(h.sampler().samples[0].zone.start == 0U);
    CHECK(static_cast<double>(h.sampler().samples[0].zone.loop_start) == Approx(24000.0).margin(400.0));
}

TEST_CASE("Sampler window: the Slice view cuts, and a boundary can be dragged", "[ui][sampler][slice]") {
    Harness h;
    h.view.load_files({h.wav("loop.wav", 96000)});
    h.view.set_mode(Mode::Slice);
    h.view.slice_settings().slicing.method = core::SliceMethod::Equal;
    h.view.slice_settings().slicing.count = 4;
    h.view.slice_settings().write_midi = true;
    h.frames(3);
    const ImVec4 button = h.view.slice_button_rect();
    REQUIRE(button.z > button.x);
    const std::size_t steps = h.bus.undo_count();
    h.click({0.5F * (button.x + button.z), 0.5F * (button.y + button.w)});
    REQUIRE(h.sampler().samples.size() == 4U);
    CHECK(h.bus.undo_count() == steps + 1);
    CHECK(h.bus.model().find_track(h.view.track_id())->clips.size() == 1U);
    h.frames(3);

    h.drag({h.view.x_of_frame(24000.0), h.wave_y(0.5F)}, {h.view.x_of_frame(30000.0), h.wave_y(0.5F)});
    const auto& zones = h.sampler().samples;
    CHECK(static_cast<double>(zones[1].zone.start) == Approx(30000.0).margin(400.0));
    CHECK(zones[0].zone.end == zones[1].zone.start);
    CHECK(zones[1].zone.end == 48000U);
    CHECK(h.bus.undo_count() == steps + 2);
}

TEST_CASE("Sampler window: a drag stops when the zones change under it (AUDIT_2 M5)", "[ui][sampler][slice]") {
    Harness h;
    h.view.load_files({h.wav("loop.wav", 96000)});
    h.view.set_mode(Mode::Slice);
    h.view.slice_settings().slicing.method = core::SliceMethod::Equal;
    h.view.slice_settings().slicing.count = 4;
    h.frames(3);
    const ImVec4 button = h.view.slice_button_rect();
    h.click({0.5F * (button.x + button.z), 0.5F * (button.y + button.w)});
    REQUIRE(h.sampler().samples.size() == 4U);
    h.frames(3);

    const float y = h.wave_y(0.5F);
    h.move({h.view.x_of_frame(24000.0), y});
    h.button(true);
    h.move({h.view.x_of_frame(26000.0), y}); // the boundary moves
    // Meanwhile (an MCP call, an Audio Editor edit) the last slice is turned down.
    core::SampleSlotModel last = h.sampler().samples[3];
    last.zone.gain_db = -6.0F;
    REQUIRE(h.bus.set_sampler_zone(h.view.track_id(), last).has_value());
    h.move({h.view.x_of_frame(30000.0), y});
    h.button(false);
    CHECK(h.sampler().samples[3].zone.gain_db == Approx(-6.0F)); // not overwritten by the drag
    CHECK(h.view.message_is_error());
}

TEST_CASE("Sampler window: zones can be dragged on the map", "[ui][sampler][zones]") {
    Harness h;
    h.view.load_files({h.wav("low.wav", 24000, 130.81), h.wav("high.wav", 24000, 523.25)});
    h.frames(3);
    CHECK(h.view.mode() == Mode::Zones);
    REQUIRE(h.sampler().samples.size() == 2U);
    const ImVec4 map = h.view.map_screen_rect();
    REQUIRE(map.z > map.x);
    const float key = (map.z - map.x) / 128.0F;
    const core::SampleZone before = h.sampler().samples[0].zone; // the low file: C3, the lower keys
    REQUIRE(static_cast<int>(before.root_key) == 48);
    const std::size_t steps = h.bus.undo_count();
    const float y = 0.5F * (map.y + map.w);
    // Drag its high edge down to key 40.
    h.drag({map.x + (before.key_high + 1) * key - 2.0F, y}, {map.x + 41.0F * key - 1.0F, y});
    CHECK(static_cast<int>(h.sampler().samples[0].zone.key_high) == Approx(40).margin(2));
    CHECK(h.sampler().samples[0].zone.key_low == before.key_low);
    CHECK(h.view.selected_zone() == 0U);
    CHECK(h.bus.undo_count() == steps + 1);
}

TEST_CASE("Sampler window: a key press plays the sampler", "[ui][sampler]") {
    Harness h;
    h.view.load_files({h.wav("tone.wav", 96000)});
    h.frames(3);
    const auto rect = h.view.key_rect(h.sampler().samples[0].zone.root_key);
    REQUIRE(rect);
    h.move({0.5F * (rect->x + rect->z), rect->y + 0.85F * (rect->w - rect->y)});
    h.button(true);
    h.frames(4);
    float peak = 0.0F;
    for (const float v : h.out_l) {
        peak = std::max(peak, std::fabs(v));
    }
    CHECK(peak > 0.05F);
    h.button(false);
    h.frames(40);
    peak = 0.0F;
    for (const float v : h.out_l) {
        peak = std::max(peak, std::fabs(v));
    }
    CHECK(peak < 1e-3F);
}

TEST_CASE("Sampler window: draws at a small size, with a missing sample and while recording", "[ui][sampler]") {
    Harness h({420.0F, 320.0F});
    h.view.load_files({h.wav("tone.wav", 4800)});
    for (const Mode mode : {Mode::Classic, Mode::Slice, Mode::Zones}) {
        h.view.set_mode(mode);
        h.frames(3);
    }
    core::SampleSlotModel missing = h.sampler().samples[0];
    missing.buffer.reset();
    missing.source.reset();
    missing.audio_path = "/nonexistent.wav";
    REQUIRE(h.bus.set_sampler_zone(h.view.track_id(), missing));
    h.frames(3);
    h.view.start_recording();
    CHECK(h.recorder.recording());
    h.frames(10);
    h.view.stop_recording(); // silence: refused, the zones stay
    CHECK(h.view.message_is_error());
    CHECK(h.sampler().samples.size() == 1U);
    h.view.start_recording();
    h.bus.reset_model(core::make_empty_project());
    h.frames(3);
    CHECK_FALSE(h.recorder.recording()); // another project: the take is dropped
}

TEST_CASE("Sampler window: envelope and filter nodes are dragged, one undo step per drag", "[ui][sampler][sound]") {
    for (const ImVec2 size : {ImVec2(1200.0F, 820.0F), ImVec2(640.0F, 620.0F)}) {
        CAPTURE(size.x);
        Harness h(size);
        h.view.load_files({h.wav("tone.wav", 48000)});
        h.view.show_tab(baccan::ui::SamplerView::Tab::Envelopes);
        h.frames(4);
        CHECK(h.view.wide_layout() == (size.x > 900.0F));
        const auto value = [&](std::uint32_t id) {
            for (const auto& [param, v] : h.sampler().params) {
                if (param == id) {
                    return v;
                }
            }
            return -1.0F;
        };
        const ImVec4 env = h.view.envelope_rect(0);
        REQUIRE(env.z > env.x);
        const std::size_t steps = h.bus.undo_count();
        // The release node sits at the bottom, right of the plateau: pull it further right.
        const float w = env.z - env.x - 14.0F;
        const float start_x = env.x + 7.0F + (0.5F * 0.28F + 0.14F + 0.1442F * 0.28F) * w;
        h.drag({start_x, env.w - 8.0F}, {start_x + 0.14F * w, env.w - 8.0F});
        CHECK(value(11) > 0.4F); // release
        CHECK(h.bus.undo_count() == steps + 1);
        REQUIRE(h.bus.undo());

        h.view.show_tab(baccan::ui::SamplerView::Tab::Filter);
        h.frames(4);
        const ImVec4 filter = h.view.filter_rect();
        REQUIRE(filter.z > filter.x);
        const std::size_t before = h.bus.undo_count();
        h.drag({filter.x + 0.8F * (filter.z - filter.x), filter.y + 0.5F * (filter.w - filter.y)},
               {filter.x + 0.5F * (filter.z - filter.x), filter.y + 0.25F * (filter.w - filter.y)});
        CHECK(value(13) == Approx(0.5F).margin(0.03));  // cutoff
        CHECK(value(14) == Approx(0.75F).margin(0.05)); // resonance
        CHECK(value(12) == Approx(0.2F));               // the filter switched on
        CHECK(h.bus.undo_count() == before + 1);
        for (const auto tab : {baccan::ui::SamplerView::Tab::Modulation, baccan::ui::SamplerView::Tab::Effects,
                               baccan::ui::SamplerView::Tab::About, baccan::ui::SamplerView::Tab::Zone}) {
            h.view.show_tab(tab);
            h.frames(3);
        }
        // An effect loaded from the sampler's tab is the track's insert.
        REQUIRE(h.bus.load_device(h.view.track_id(), 0, "baccan.delay"));
        h.view.show_tab(baccan::ui::SamplerView::Tab::Effects);
        h.frames(4);
    }
}

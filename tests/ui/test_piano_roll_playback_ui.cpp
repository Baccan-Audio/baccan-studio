// The Piano Roll with synthetic mouse input: a click in the grid previews the note, a click on the
// ruler moves the playhead, and nothing keeps sounding when the panel goes away.
#include "ui/panels/piano_roll_view.hpp"

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_test_macros.hpp>
#include <imgui.h>

#include <array>
#include <vector>

namespace audio = baccan::audio;
namespace core = baccan::core;

namespace {

struct RollHarness {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    baccan::ui::PianoRollView roll{engine, bus};
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    ImVec2 canvas{}; ///< top left of the drawing area, under the toolbar
    std::vector<double> seeks;

    RollHarness() {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1200.0F, 700.0F);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.Fonts->AddFontDefault();
        engine.graph().prepare(48000.0, 256);
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        track = bus.create_track(core::TrackCategory::Instrument, "Keys");
        clip = bus.create_midi_clip(track, "Verse", 8.0, 8.0);
        engine.sync_from_project(bus.model());
        roll.set_seek_listener([this](double beat) { seeks.push_back(beat); });
        roll.open_clip(track, clip);
        frames(4);
    }
    RollHarness(const RollHarness&) = delete;
    RollHarness& operator=(const RollHarness&) = delete;
    ~RollHarness() { ImGui::DestroyContext(); }

    void frame(bool drawn = true) {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        ImGui::NewFrame();
        if (drawn) {
            ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
            ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
            ImGui::Begin("Piano Roll", nullptr, roll.window_flags() | ImGuiWindowFlags_NoSavedSettings);
            roll.draw_toolbar();
            canvas = ImGui::GetCursorScreenPos();
            roll.draw();
            ImGui::End();
        }
        roll.end_frame();
        ImGui::Render();
        for (ImTextureData* tex : ImGui::GetPlatformIO().Textures) {
            if (tex->Status == ImTextureStatus_WantDestroy) {
                tex->SetStatus(ImTextureStatus_Destroyed);
            } else if (tex->Status != ImTextureStatus_OK) {
                tex->SetTexID(static_cast<ImTextureID>(1));
                tex->SetStatus(ImTextureStatus_OK);
            }
        }
        std::array<float, 256> l{};
        std::array<float, 256> r{};
        engine.process_block(l.data(), r.data(), 256); // applies what the panel sent to the engine
    }
    void frames(int n, bool drawn = true) {
        for (int i = 0; i < n; ++i) {
            frame(drawn);
        }
    }
    void mouse(float x, float y) {
        ImGui::GetIO().AddMousePosEvent(x, y);
        frames(2);
    }
    void button(bool down) {
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        frames(2);
    }
    // The keyboard is 52 px wide and the ruler 20 px high; a beat is 64 px.
    [[nodiscard]] float beat_x(float beat) const { return canvas.x + 52.0F + beat * 64.0F; }
    [[nodiscard]] float grid_y() const { return canvas.y + 20.0F + 100.0F; }
    [[nodiscard]] float ruler_y() const { return canvas.y + 10.0F; }
    [[nodiscard]] std::size_t notes() const { return bus.model().find_clip(track, clip)->notes.size(); }
};

} // namespace

TEST_CASE("Piano Roll: a click in the grid previews the note until it is let go", "[ui][pianoroll]") {
    RollHarness h;
    h.mouse(h.beat_x(1.1F), h.grid_y());
    CHECK(h.roll.previewed_pitch() == -1);
    h.button(true);
    REQUIRE(h.notes() == 1U);
    const int pitch = h.roll.previewed_pitch();
    CHECK(pitch == h.bus.model().find_clip(h.track, h.clip)->notes.front().pitch);
    h.frames(30);
    CHECK(h.roll.previewed_pitch() == pitch); // as long as the button is held
    h.mouse(h.beat_x(1.1F), h.grid_y() + 45.0F);
    h.button(false);
    CHECK(h.roll.previewed_pitch() == -1);

    // A quick click on the note still lets it sound a moment.
    h.mouse(h.beat_x(1.05F), h.grid_y());
    h.button(true);
    h.button(false);
    CHECK(h.roll.previewed_pitch() >= 0);
    h.frames(30);
    CHECK(h.roll.previewed_pitch() == -1);

    // The panel disappears while the button is down: released at once.
    h.mouse(h.beat_x(2.1F), h.grid_y());
    h.button(true);
    REQUIRE(h.roll.previewed_pitch() >= 0);
    h.frames(1, false);
    CHECK(h.roll.previewed_pitch() == -1);
    h.button(false);
}

TEST_CASE("Piano Roll: the ruler moves the playhead, inside the clip when it plays alone", "[ui][pianoroll]") {
    RollHarness h;
    h.mouse(h.beat_x(3.0F), h.ruler_y());
    h.button(true);
    h.button(false);
    CHECK(h.notes() == 0U); // the ruler inserts nothing
    CHECK(std::fabs(h.engine.transport().beat_position() - 11.0) < 0.05); // the clip starts at beat 8
    REQUIRE_FALSE(h.seeks.empty());
    CHECK(std::fabs(h.seeks.back() - 11.0) < 0.05);

    // Dragging scrubs.
    h.button(true);
    h.mouse(h.beat_x(5.0F), h.ruler_y() + 200.0F);
    h.button(false);
    CHECK(std::fabs(h.engine.transport().beat_position() - 13.0) < 0.05);

    REQUIRE(h.engine.set_clip_playback(h.bus.model(), h.track, h.clip));
    h.mouse(h.beat_x(12.0F), h.ruler_y()); // past the clip's end (8 beats long)
    h.button(true);
    h.button(false);
    CHECK(h.engine.transport().beat_position() < 16.0);
    CHECK(h.engine.transport().beat_position() > 15.9);
}

TEST_CASE("Piano Roll: while a clip plays alone it is the one shown", "[ui][pianoroll]") {
    RollHarness h;
    const std::uint32_t other = h.bus.create_midi_clip(h.track, "Chorus", 24.0, 4.0);
    h.frames(2);
    REQUIRE(h.engine.set_clip_playback(h.bus.model(), h.track, other)); // chosen elsewhere
    h.frames(3);
    CHECK(h.engine.clip_playback()->clip_id == other); // the panel does not take it back
    REQUIRE(h.engine.set_clip_playback(h.bus.model(), h.track, h.clip));
    h.roll.open_clip(h.track, other);
    h.frames(3);
    CHECK(h.engine.clip_playback()->clip_id == other);
}

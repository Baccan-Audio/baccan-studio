// Timeline context menus: a Dear ImGui context with no window or renderer, synthetic right clicks on
// the real TimelineView. A clip must open the clip menu, the header and empty lane space the track menu.
#include "ui/panels/piano_roll_view.hpp"
#include "ui/panels/timeline_view.hpp"

#include "audio/audio_engine.hpp"
#include "core/clip_channels.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_test_macros.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <unistd.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace core = baccan::core;

namespace {

class TimelineHarness {
public:
    static constexpr float kHeaderX = 60.0F;  ///< track header
    static constexpr float kClipX = 300.0F;   ///< about beat 2, inside both clips
    static constexpr float kEmptyX = 1300.0F; ///< far right of both clips

    baccan::audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    baccan::ui::PianoRollView roll{engine, bus};
    baccan::ui::TimelineView view{engine, bus, roll};
    std::uint32_t audio_track = 0;
    std::uint32_t audio_clip = 0;
    std::uint32_t midi_track = 0;
    std::uint32_t pitch_track = 0; ///< what the "Edit pitch..." opener was called with
    std::uint32_t pitch_clip = 0;
    float first_lane_y = 0.0F;

    TimelineHarness() {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1400.0F, 700.0F);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.Fonts->AddFontDefault();

        // After the empty project's own track: one track with an audio clip, one with a MIDI clip.
        audio_track = bus.create_track(core::TrackCategory::Audio, "Voice");
        auto buffer = std::make_shared<core::AudioClipBuffer>();
        buffer->sample_rate = 48000;
        buffer->samples_l.assign(48000, 0.1F);
        buffer->samples_r = buffer->samples_l;
        audio_clip = bus.create_audio_clip(audio_track, "take", 0.0, 8.0, "", buffer);
        midi_track = bus.create_track(core::TrackCategory::Instrument, "Keys");
        REQUIRE(bus.create_midi_clip(midi_track, "notes", 0.0, 8.0) != 0U);
        view.set_pitch_editor_opener([this](std::uint32_t track, std::uint32_t clip) {
            pitch_track = track;
            pitch_clip = clip;
        });
        frames(4);

        // The lanes start where a right click on the header first finds a track.
        for (float y = 20.0F; y < 300.0F && first_lane_y == 0.0F; y += 4.0F) {
            if (menu_at(kHeaderX, y) == "track") {
                first_lane_y = y;
            }
        }
        REQUIRE(first_lane_y > 0.0F);
        // Leave no menu open: the next click must reach the timeline.
        ImGui::GetCurrentContext()->OpenPopupStack.resize(0);
        frames(2);
    }
    TimelineHarness(const TimelineHarness&) = delete;
    TimelineHarness& operator=(const TimelineHarness&) = delete;
    ~TimelineHarness() { ImGui::DestroyContext(); }

    /// A point in the middle of the lane of `track` (lanes are 62 px high, in project order).
    [[nodiscard]] float lane_y(std::uint32_t track) const {
        float y = first_lane_y + 28.0F;
        for (const core::TrackModel& t : bus.model().tracks) {
            if (t.track_id == track) {
                return y;
            }
            y += 62.0F;
        }
        FAIL("no such track");
        return y;
    }

    void frame() {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("Timeline", nullptr, view.window_flags() | ImGuiWindowFlags_NoSavedSettings);
        view.draw_toolbar();
        view.draw();
        ImGui::End();
        ImGui::Render();
        // Pretend a renderer uploaded the font textures.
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

    void click(float x, float y, ImGuiMouseButton which) {
        ImGuiIO& io = ImGui::GetIO();
        frames(30); // not a double click with the previous one
        io.AddMousePosEvent(x, y);
        frames(2);
        io.AddMouseButtonEvent(which, true);
        frames(2);
        io.AddMouseButtonEvent(which, false);
        frames(3);
    }

    /// The popup left open by a right click at (x, y): "clip", "track", "other" or "none".
    std::string menu_at(float x, float y) {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        g.OpenPopupStack.resize(0);
        frames(2);
        click(x, y, ImGuiMouseButton_Right);
        if (g.OpenPopupStack.Size == 0) {
            return "none";
        }
        ImGuiWindow* host = ImGui::FindWindowByName("Timeline");
        const ImGuiID open = g.OpenPopupStack[0].PopupId;
        if (open == host->GetID("##clip_ctx_menu")) {
            return "clip";
        }
        return open == host->GetID("##track_ctx_menu") ? "track" : "other";
    }
};

/// Hovers down the open clip menu until the submenu `label` appears; returns whether it did.
bool open_submenu(TimelineHarness& h, const char* label = "Convert to mono") {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    const ImVec2 menu = g.OpenPopupStack[0].Window->Pos;
    const float bottom = menu.y + g.OpenPopupStack[0].Window->Size.y;
    const ImGuiID wanted = g.OpenPopupStack[0].Window->GetID(label);
    const auto found = [&] { return g.OpenPopupStack.Size >= 2 && g.OpenPopupStack[1].PopupId == wanted; };
    for (float y = menu.y + 12.0F; y < bottom && !found(); y += 6.0F) {
        ImGui::GetIO().AddMousePosEvent(menu.x + 40.0F, y);
        h.frames(30);
    }
    return found();
}

} // namespace

TEST_CASE("Convert to mono is offered for a stereo clip and converts it", "[ui][timeline][mono]") {
    TimelineHarness h;
    const auto directory = std::filesystem::temp_directory_path() /
                           ("baccan-ui-mono-" + std::to_string(::getpid()));
    std::filesystem::remove_all(directory);
    h.view.set_render_directory([directory]() { return directory; });
    std::string said;
    h.view.set_notifier([&said](const std::string& message) { said = message; });

    // The harness clip is mono already: the entry stays closed.
    REQUIRE(h.menu_at(TimelineHarness::kClipX, h.lane_y(h.audio_track)) == "clip");
    CHECK_FALSE(open_submenu(h));

    auto stereo = std::make_shared<core::AudioClipBuffer>();
    stereo->sample_rate = 48000;
    stereo->samples_l.assign(48000, 0.0F);
    stereo->samples_r.assign(48000, 0.5F);
    REQUIRE(h.bus.replace_clip_audio("Stereo test audio", {{h.audio_track, h.audio_clip, "", stereo}}));
    h.frames(2);
    REQUIRE(h.menu_at(TimelineHarness::kClipX, h.lane_y(h.audio_track)) == "clip");
    REQUIRE(open_submenu(h));
    const auto converted = [&h]() {
        return core::is_dual_mono(*h.bus.model().find_clip(h.audio_track, h.audio_clip)->audio_buffer);
    };
    const ImVec2 sub = ImGui::GetCurrentContext()->OpenPopupStack[1].Window->Pos;
    for (float dy = 8.0F; dy < 80.0F && !converted(); dy += 6.0F) {
        h.click(sub.x + 40.0F, sub.y + dy, ImGuiMouseButton_Left);
    }
    CHECK(converted());
    CHECK(said.find("mono") != std::string::npos);
    std::filesystem::remove_all(directory);
}

TEST_CASE("A double click on an audio clip and Edit audio... open the Audio Editor", "[ui][timeline][audio-edit]") {
    TimelineHarness h;
    std::uint32_t opened_track = 0;
    std::uint32_t opened_clip = 0;
    int opened = 0;
    h.view.set_audio_editor_opener([&](std::uint32_t track, std::uint32_t clip) {
        opened_track = track;
        opened_clip = clip;
        ++opened;
    });
    const auto double_click = [&h](float x, float y) {
        ImGuiIO& io = ImGui::GetIO();
        ImGui::GetCurrentContext()->OpenPopupStack.resize(0);
        h.frames(30);
        io.AddMousePosEvent(x, y);
        h.frames(2);
        for (int i = 0; i < 2; ++i) {
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            h.frames(2);
            io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            h.frames(2);
        }
    };
    double_click(TimelineHarness::kClipX, h.lane_y(h.audio_track));
    CHECK(opened == 1);
    CHECK(opened_track == h.audio_track);
    CHECK(opened_clip == h.audio_clip);
    double_click(TimelineHarness::kClipX, h.lane_y(h.midi_track)); // MIDI goes to the Piano Roll
    CHECK(opened == 1);

    // The first entry of the clip menu.
    REQUIRE(h.menu_at(TimelineHarness::kClipX, h.lane_y(h.audio_track)) == "clip");
    const ImVec2 menu = ImGui::GetCurrentContext()->OpenPopupStack[0].Window->Pos;
    for (float dy = 8.0F; dy < 90.0F && opened == 1; dy += 5.0F) {
        h.click(menu.x + 40.0F, menu.y + dy, ImGuiMouseButton_Left);
    }
    CHECK(opened == 2);
    CHECK(h.pitch_clip == 0U);
}

TEST_CASE("Right click on a clip opens the clip menu, elsewhere the track menu", "[ui][timeline]") {
    TimelineHarness h;
    CHECK(h.menu_at(TimelineHarness::kClipX, h.lane_y(h.audio_track)) == "clip");
    CHECK(h.menu_at(TimelineHarness::kClipX, h.lane_y(h.midi_track)) == "clip");
    CHECK(h.menu_at(TimelineHarness::kEmptyX, h.lane_y(h.audio_track)) == "track");
    CHECK(h.menu_at(TimelineHarness::kHeaderX, h.lane_y(h.midi_track)) == "track");
}

TEST_CASE("The clip menu of an audio clip opens the pitch editor", "[ui][timeline]") {
    TimelineHarness h;
    REQUIRE(h.menu_at(TimelineHarness::kClipX, h.lane_y(h.audio_track)) == "clip");
    const ImVec2 menu = ImGui::GetCurrentContext()->OpenPopupStack[0].Window->Pos;
    // "Edit pitch..." is the first item, under the clip's name (which ignores clicks).
    for (float dy = 12.0F; dy < 60.0F && h.pitch_clip == 0U; dy += 6.0F) {
        h.click(menu.x + 40.0F, menu.y + dy, ImGuiMouseButton_Left);
    }
    CHECK(h.pitch_track == h.audio_track);
    CHECK(h.pitch_clip == h.audio_clip);
}

namespace {

/// `count` automation lanes on `track` (instrument parameters, each with two points).
void add_lanes(TimelineHarness& h, std::uint32_t track, std::uint32_t count) {
    for (std::uint32_t i = 0; i < count; ++i) {
        REQUIRE(h.bus.set_automation_lane_points(track, core::AutomationTargetKind::DeviceParam, -1, i,
                                                 {{0.0, 0.5F}, {2.0, 0.5F}}, true) != 0U);
    }
    h.frames(2);
}

std::vector<std::uint32_t> lane_params(const TimelineHarness& h, std::uint32_t track) {
    std::vector<std::uint32_t> params;
    for (const core::AutomationLane& lane : h.bus.model().find_track(track)->automation_lanes) {
        params.push_back(lane.param_id);
    }
    return params;
}

// Positions relative to the track's row: the A button, then the header strip and one 52 px row per lane.
constexpr float kAutoButtonX = 159.0F;
constexpr float kDeleteAllX = 202.0F;
constexpr float kDeleteLaneX = 92.0F;
float delete_lane_y(const TimelineHarness& h, std::uint32_t track, int row) {
    return h.lane_y(track) + 92.0F + 52.0F * static_cast<float>(row);
}

} // namespace

TEST_CASE("The open automation area shows every lane, each with Delete, and Delete all", "[ui][timeline][automation]") {
    TimelineHarness h;
    add_lanes(h, h.midi_track, 3); // the last track, so that nothing above it moves
    std::string said;
    h.view.set_notifier([&said](const std::string& message) { said = message; });
    h.click(kAutoButtonX, h.lane_y(h.midi_track), ImGuiMouseButton_Left);
    CHECK(lane_params(h, h.midi_track) == std::vector<std::uint32_t>{0, 1, 2});

    // The second row's own button removes that lane only.
    h.click(kDeleteLaneX, delete_lane_y(h, h.midi_track, 1), ImGuiMouseButton_Left);
    CHECK(lane_params(h, h.midi_track) == std::vector<std::uint32_t>{0, 2});

    h.click(kDeleteAllX, h.lane_y(h.midi_track) + 44.0F, ImGuiMouseButton_Left);
    CHECK(lane_params(h, h.midi_track).empty());
    CHECK(said.find("Deleted 2 automation lanes") != std::string::npos);
    // Closing and opening the area again adds nothing, so one undo step brings them all back.
    h.click(kAutoButtonX, h.lane_y(h.midi_track), ImGuiMouseButton_Left);
    h.click(kAutoButtonX, h.lane_y(h.midi_track), ImGuiMouseButton_Left);
    CHECK(lane_params(h, h.midi_track).empty());
    REQUIRE(h.bus.undo());
    CHECK(lane_params(h, h.midi_track) == std::vector<std::uint32_t>{0, 2});
}

TEST_CASE("Right click on an automation lane opens its menu", "[ui][timeline][automation]") {
    TimelineHarness h;
    add_lanes(h, h.midi_track, 2);
    h.click(kAutoButtonX, h.lane_y(h.midi_track), ImGuiMouseButton_Left);
    for (const float x : {kDeleteLaneX, TimelineHarness::kEmptyX}) { // header column and curve area
        CHECK(h.menu_at(x, delete_lane_y(h, h.midi_track, 0) - 20.0F) == "other");
        ImGuiContext& g = *ImGui::GetCurrentContext();
        REQUIRE(g.OpenPopupStack.Size == 1);
        CHECK(g.OpenPopupStack[0].PopupId == ImGui::FindWindowByName("Timeline")->GetID("##auto_ctx_menu"));
    }
    CHECK(lane_params(h, h.midi_track).size() == 2U);
}

TEST_CASE("Many automation lanes can be scrolled to and deleted", "[ui][timeline][automation]") {
    TimelineHarness h;
    add_lanes(h, h.midi_track, 30);
    h.click(kAutoButtonX, h.lane_y(h.midi_track), ImGuiMouseButton_Left);

    // Wheel over the track headers, down to the end.
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(TimelineHarness::kHeaderX, 400.0F);
    h.frames(2);
    for (int i = 0; i < 60; ++i) {
        io.AddMouseWheelEvent(0.0F, -1.0F);
        h.frames(2);
    }
    // The last row now ends at the bottom of the window (8 px padding).
    h.click(kDeleteLaneX, io.DisplaySize.y - 8.0F - 52.0F + 36.0F, ImGuiMouseButton_Left);
    const std::vector<std::uint32_t> left = lane_params(h, h.midi_track);
    REQUIRE(left.size() == 29U);
    CHECK(left.back() == 28U);
}

namespace {

/// Clicks the entry `label` of the open popup: finds it by hovering down the menu.
bool click_menu_item(TimelineHarness& h, const char* label) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.OpenPopupStack.Size == 0) {
        return false;
    }
    ImGuiWindow* menu = g.OpenPopupStack[0].Window;
    const ImGuiID pushed = ImHashStr(label, 0, menu->IDStack.back());
    const ImGuiID wanted[] = {ImHashStr("", 0, pushed), ImHashStr(label, 0, menu->IDStack.back())};
    const ImVec2 at = menu->Pos;
    const float bottom = at.y + menu->Size.y;
    for (float y = at.y + 6.0F; y < bottom; y += 4.0F) {
        ImGui::GetIO().AddMousePosEvent(at.x + 40.0F, y);
        h.frames(3);
        if (g.HoveredId == wanted[0] || g.HoveredId == wanted[1]) {
            h.click(at.x + 40.0F, y, ImGuiMouseButton_Left);
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("The clip menu mutes a clip and renders it in place", "[ui][timeline][render-in-place]") {
    TimelineHarness h;
    const auto directory = std::filesystem::temp_directory_path() /
                           ("baccan-ui-render-" + std::to_string(::getpid()));
    std::filesystem::remove_all(directory);
    h.view.set_render_directory([directory]() { return directory; });
    const auto clip = [&h]() -> const core::ClipModel& { return *h.bus.model().find_clip(h.audio_track, h.audio_clip); };

    REQUIRE(h.menu_at(TimelineHarness::kClipX, h.lane_y(h.audio_track)) == "clip");
    REQUIRE(click_menu_item(h, "Mute clip"));
    CHECK(clip().muted);
    REQUIRE(h.menu_at(TimelineHarness::kClipX, h.lane_y(h.audio_track)) == "clip");
    REQUIRE(click_menu_item(h, "Unmute clip"));
    CHECK_FALSE(clip().muted);

    const std::size_t tracks = h.bus.model().tracks.size();
    REQUIRE(h.menu_at(TimelineHarness::kClipX, h.lane_y(h.audio_track)) == "clip");
    REQUIRE(click_menu_item(h, "Render in place"));
    REQUIRE(h.bus.model().tracks.size() == tracks + 1);
    CHECK(clip().muted);
    CHECK_FALSE(h.bus.model().find_track(h.audio_track)->strip.mute);
    std::filesystem::remove_all(directory);
}

// The Audio Editor panel: selection, zoom, buttons, keys and playback, driven headless (a Dear ImGui
// context with no window or renderer, synthetic input events) against the real view and service.
#include "ui/panels/audio_editor_view.hpp"

#include "audio/audio_edit_service.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <unistd.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using Catch::Approx;
using namespace std::chrono_literals;
namespace core = baccan::core;
namespace fs = std::filesystem;
using Op = core::AudioEditOp;

namespace {

constexpr std::uint32_t kRate = 48000;

/// Two seconds, stereo, a different slow saw on each side with a little DC.
std::shared_ptr<core::AudioClipBuffer> audio_clip() {
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = kRate;
    for (std::size_t i = 0; i < 2 * kRate; ++i) {
        b->samples_l.push_back(static_cast<float>(i % 480U) / 1000.0F - 0.1F);
        b->samples_r.push_back(static_cast<float>(i % 300U) / 2000.0F);
    }
    return b;
}

class Harness {
public:
    fs::path dir = fs::temp_directory_path() / ("baccan-audio-editor-ui-" + std::to_string(::getpid()));
    baccan::audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    baccan::audio::AudioEditService service{bus};
    baccan::ui::AudioEditorView view{engine, bus, service};
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    std::shared_ptr<const core::AudioClipBuffer> original;

    Harness() {
        fs::remove_all(dir);
        service.set_output_directory([this] { return dir / "edits"; });
        service.set_sample_directory([this] { return dir / "samples"; }, [] {});
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1400.0F, 760.0F);
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.Fonts->AddFontDefault();
        track = bus.create_track(core::TrackCategory::Audio, "Voice");
        original = audio_clip();
        clip = bus.create_audio_clip(track, "take", 0.0, 4.0, "", original);
        view.open_clip(track, clip);
        settle();
        REQUIRE(view.length() == 2 * kRate);
    }
    Harness(const Harness&) = delete;
    Harness& operator=(const Harness&) = delete;
    ~Harness() {
        ImGui::DestroyContext();
        fs::remove_all(dir);
    }

    void frame() {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        service.poll(); // as the application's loop does
        view.update_playback();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("Audio Editor", nullptr, view.window_flags() | ImGuiWindowFlags_NoSavedSettings);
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
    /// Waits for the background work (edit, audio to draw, measurements) and shows the result.
    void settle() {
        for (int round = 0; round < 3; ++round) {
            REQUIRE(service.wait(30s));
            frames(2);
            REQUIRE(service.wait_analysis(30s));
            frames(2);
        }
    }

    [[nodiscard]] const core::ClipModel& model(std::uint32_t id = 0) const {
        const core::ClipModel* c = bus.model().find_clip(track, id == 0 ? clip : id);
        REQUIRE(c != nullptr);
        return *c;
    }
    [[nodiscard]] std::size_t clips() const { return bus.model().find_track(track)->clips.size(); }
    /// The sample the clip plays at `frame` of its audio, left channel.
    [[nodiscard]] float sample(std::size_t frame) const {
        const core::ClipModel& c = model(view.clip_id());
        const auto offset = static_cast<std::size_t>(std::llround(c.source_offset_beats * 24000.0));
        return c.audio_buffer->samples_l[offset + frame];
    }

    [[nodiscard]] float x_of(double frame) const {
        const ImVec4 r = view.wave_screen_rect();
        const auto [first, spp] = view.visible_range();
        return r.x + static_cast<float>((frame - first) / spp);
    }
    [[nodiscard]] float wave_y() const {
        const ImVec4 r = view.wave_screen_rect();
        return r.y + 0.3F * (r.w - r.y);
    }
    [[nodiscard]] double pixel() const { return view.visible_range().second; } ///< frames per pixel

    void move(ImVec2 p) {
        ImGui::GetIO().AddMousePosEvent(p.x, p.y);
        frames(2);
    }
    void button(bool down, int which = 0) {
        ImGui::GetIO().AddMouseButtonEvent(which, down);
        frames(2);
    }
    void click(ImVec2 p) {
        frames(30); // not a double click with the previous one
        move(p);
        button(true);
        button(false);
    }
    void drag(ImVec2 from, ImVec2 to) {
        frames(30);
        move(from);
        button(true);
        for (int i = 1; i <= 6; ++i) {
            const float t = static_cast<float>(i) / 6.0F;
            move({from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t});
        }
        button(false);
    }
    void select(std::size_t from, std::size_t to) {
        view.set_selection({from, to});
        frames(2);
    }
    void press(Op op) {
        frames(3);
        const auto r = view.button_rect(op);
        REQUIRE(r.has_value());
        click({0.5F * (r->x + r->z), 0.5F * (r->y + r->w)});
        settle();
    }
    void key(ImGuiKey k, ImGuiKey mod = ImGuiKey_None) {
        ImGuiIO& io = ImGui::GetIO();
        if (mod != ImGuiKey_None) {
            io.AddKeyEvent(mod, true);
            frame();
        }
        io.AddKeyEvent(k, true);
        frames(2);
        io.AddKeyEvent(k, false);
        if (mod != ImGuiKey_None) {
            io.AddKeyEvent(mod, false);
        }
        frames(3);
    }
    void modifier(ImGuiKey mod, bool down) {
        ImGui::GetIO().AddKeyEvent(mod, down);
        frames(2);
    }
    void wheel(ImVec2 at, float amount) {
        move(at);
        ImGui::GetIO().AddMouseWheelEvent(0.0F, amount);
        frames(3);
    }
};

} // namespace

TEST_CASE("audio editor selects with the mouse and the keyboard", "[audio-edit][ui]") {
    Harness h;
    const ImVec4 wave = h.view.wave_screen_rect();
    REQUIRE(wave.z - wave.x > 800.0F);
    CHECK(h.view.visible_range().first == 0.0);
    CHECK(h.pixel() == Approx(2.0 * kRate / (wave.z - wave.x)));
    const double px = h.pixel();
    const auto revision = h.bus.revision();

    h.click({h.x_of(20000), h.wave_y()});
    CHECK(h.view.selection().empty());
    CHECK(static_cast<double>(h.view.selection().begin) == Approx(20000).margin(2 * px));

    h.drag({h.x_of(10000), h.wave_y()}, {h.x_of(30000), h.wave_y()});
    CHECK(static_cast<double>(h.view.selection().begin) == Approx(10000).margin(2 * px));
    CHECK(static_cast<double>(h.view.selection().end) == Approx(30000).margin(2 * px));

    // Dragging backwards selects the same way; grabbing an edge moves just that edge.
    h.drag({h.x_of(60000), h.wave_y()}, {h.x_of(40000), h.wave_y()});
    const core::FrameRange back = h.view.selection();
    CHECK(static_cast<double>(back.begin) == Approx(40000).margin(2 * px));
    h.drag({h.x_of(static_cast<double>(back.end)) + 2.0F, h.wave_y()}, {h.x_of(70000), h.wave_y()});
    CHECK(h.view.selection().begin == back.begin);
    CHECK(static_cast<double>(h.view.selection().end) == Approx(70000).margin(2 * px));

    // Shift+click extends from the other end.
    h.modifier(ImGuiMod_Shift, true);
    h.click({h.x_of(80000), h.wave_y()});
    h.modifier(ImGuiMod_Shift, false);
    CHECK(h.view.selection().begin == back.begin);
    CHECK(static_cast<double>(h.view.selection().end) == Approx(80000).margin(2 * px));

    // Double click: everything. Escape: nothing. Ctrl+A: everything again.
    h.frames(30);
    h.move({h.x_of(5000), h.wave_y()});
    h.button(true);
    h.button(false);
    h.button(true);
    h.button(false);
    CHECK(h.view.selection() == core::FrameRange{0, 2 * kRate});
    h.key(ImGuiKey_Escape);
    CHECK(h.view.selection().empty());
    h.key(ImGuiKey_A, ImGuiMod_Ctrl);
    CHECK(h.view.selection() == core::FrameRange{0, 2 * kRate});

    // Cursor keys: one pixel's worth, Shift extends, Home and End.
    h.key(ImGuiKey_Home);
    CHECK(h.view.selection() == core::FrameRange{0, 0});
    h.key(ImGuiKey_RightArrow);
    const auto step = h.view.selection().begin;
    CHECK(static_cast<double>(step) == Approx(std::round(px)).margin(1.0));
    h.key(ImGuiKey_RightArrow, ImGuiMod_Shift);
    CHECK(h.view.selection() == core::FrameRange{step, 2 * step});
    h.key(ImGuiKey_End, ImGuiMod_Shift);
    CHECK(h.view.selection() == core::FrameRange{step, 2 * kRate});
    CHECK(h.bus.revision() == revision); // looking and selecting change nothing
}

TEST_CASE("audio editor zooms to single samples, scrolls and finds the selection", "[audio-edit][ui]") {
    Harness h;
    const ImVec4 wave = h.view.wave_screen_rect();
    const float at = wave.x + 0.25F * (wave.z - wave.x);
    const double fit = h.pixel();
    const double under = (at - wave.x) * fit;
    h.wheel({at, h.wave_y()}, 3.0F);
    CHECK(h.pixel() < fit * 0.6);
    CHECK(h.view.visible_range().first + (at - wave.x) * h.pixel() == Approx(under).margin(fit));

    // All the way in: many pixels per sample, and a click lands on one sample.
    for (int i = 0; i < 40; ++i) {
        h.wheel({at, h.wave_y()}, 3.0F);
    }
    CHECK(h.pixel() == Approx(1.0 / 32.0));
    h.settle();
    const auto sample = static_cast<std::size_t>(h.view.visible_range().first) + 10U;
    h.click({h.x_of(static_cast<double>(sample)) + 3.0F, h.wave_y()});
    CHECK(h.view.selection().begin == sample);
    h.drag({h.x_of(static_cast<double>(sample)), h.wave_y()},
           {h.x_of(static_cast<double>(sample + 7U)), h.wave_y()});
    CHECK(h.view.selection() == core::FrameRange{sample, sample + 7U});

    // Shift+wheel scrolls, Ctrl+0 shows everything.
    const double first = h.view.visible_range().first;
    h.modifier(ImGuiMod_Shift, true);
    h.wheel({at, h.wave_y()}, -2.0F);
    h.modifier(ImGuiMod_Shift, false);
    CHECK(h.view.visible_range().first > first);
    h.key(ImGuiKey_0, ImGuiMod_Ctrl);
    CHECK(h.pixel() == Approx(fit));
    CHECK(h.view.visible_range().first == 0.0);

    // Ctrl+E zooms to the selection.
    h.select(24000, 28800);
    h.key(ImGuiKey_E, ImGuiMod_Ctrl);
    CHECK(h.pixel() == Approx(4800.0 * 1.1 / (wave.z - wave.x)));
    CHECK(h.view.visible_range().first == Approx(24000 - 240).margin(1.0));

    // The overview moves the view.
    const ImVec4 over = h.view.overview_screen_rect();
    h.click({over.x + 0.75F * (over.z - over.x), 0.5F * (over.y + over.w)});
    const double centre = h.view.visible_range().first + 0.5 * (wave.z - wave.x) * h.pixel();
    CHECK(centre == Approx(1.5 * kRate).margin(500.0));
}

TEST_CASE("audio editor in a small panel keeps the waveform large and offers menus", "[audio-edit][ui]") {
    Harness h;
    CHECK_FALSE(h.view.compact());
    ImGui::GetIO().DisplaySize = ImVec2(520.0F, 430.0F); // as docked over the Timeline on a small screen
    h.frames(4);
    REQUIRE(h.view.compact());
    const ImVec4 wave = h.view.wave_screen_rect();
    CHECK(wave.w - wave.y > 150.0F);
    CHECK(h.view.overview_screen_rect().w < 430.0F); // nothing is pushed out of the window
    CHECK(h.view.clip_gain_rect().w <= 430.0F);

    const auto centre = [](const ImVec4& r) { return ImVec2(0.5F * (r.x + r.z), 0.5F * (r.y + r.w)); };
    const std::size_t base = h.bus.undo_count();
    h.key(ImGuiKey_0, ImGuiMod_Ctrl);
    h.select(1000, 2000);
    h.click(centre(h.view.menu_rect(1))); // Process
    h.press(Op::Silence);
    CHECK(h.bus.undo_count() == base + 1);
    CHECK(h.sample(1500) == 0.0F);

    h.click(centre(h.view.menu_rect(0))); // Edit
    h.select(1000, 2000);
    h.press(Op::Delete);
    CHECK(h.view.length() == 2 * kRate - 1000);

    h.click(centre(h.view.menu_rect(2))); // Level: the same fields and buttons, stacked
    h.press(Op::Gain);
    CHECK(h.bus.undo_count() == base + 3);
    ImGui::GetCurrentContext()->OpenPopupStack.resize(0);
    h.frames(3);

    // Right click on the wave: outside the selection the cursor moves there, and the menu opens.
    h.select(0, 0);
    h.click({h.x_of(40000), h.wave_y()});
    h.frames(30);
    h.move({h.x_of(60000), h.wave_y()});
    h.button(true, 1);
    h.button(false, 1);
    CHECK(static_cast<double>(h.view.selection().begin) == Approx(60000).margin(2 * h.pixel()));
    CHECK(ImGui::GetCurrentContext()->OpenPopupStack.Size == 1);
    h.press(Op::Split);
    CHECK(h.clips() == 2);

    // A zoom asked for from outside.
    ImGui::GetCurrentContext()->OpenPopupStack.resize(0);
    h.view.set_selection({100, 200});
    h.view.zoom_to_selection_soon();
    h.frames(3);
    CHECK(h.pixel() < 1.0);
}

TEST_CASE("audio editor buttons and keys edit the clip, one undo step each", "[audio-edit][ui]") {
    Harness h;
    const std::size_t base = h.bus.undo_count();

    h.select(1000, 2000);
    h.press(Op::Silence);
    CHECK(h.bus.undo_count() == base + 1);
    CHECK(h.sample(1500) == 0.0F);
    CHECK(h.sample(2000) == h.original->samples_l[2000]);
    CHECK(h.view.selection() == core::FrameRange{1000, 2000});
    CHECK_FALSE(h.view.message_is_error());

    for (const Op op : {Op::FadeIn, Op::FadeOut, Op::Reverse, Op::RemoveDc, Op::Gain, Op::NormalizePeak}) {
        h.select(30000, 60000);
        const std::size_t steps = h.bus.undo_count();
        h.press(op);
        INFO(core::audio_edit_op_slug(op) << ": " << h.view.message());
        CHECK(h.bus.undo_count() == steps + 1);
    }
    h.select(0, 0);
    {
        const std::size_t steps = h.bus.undo_count();
        h.press(Op::NormalizeLoudness);
        INFO(h.view.message());
        CHECK(h.bus.undo_count() == steps + 1);
    }
    while (h.bus.undo_count() > base) {
        REQUIRE(h.bus.undo());
    }
    h.settle();
    CHECK(h.model().audio_buffer == h.original);

    // Delete key, Ctrl+C and Ctrl+V.
    h.click({h.x_of(50000), h.wave_y()}); // gives the panel the focus
    h.select(10000, 20000);
    h.key(ImGuiKey_Delete);
    h.settle();
    CHECK(h.view.length() == 2 * kRate - 10000);
    CHECK(h.view.selection() == core::FrameRange{10000, 10000});
    CHECK(h.sample(10000) == h.original->samples_l[20000]);
    h.select(0, 500);
    h.key(ImGuiKey_C, ImGuiMod_Ctrl);
    h.settle();
    h.select(10000, 10000);
    h.key(ImGuiKey_V, ImGuiMod_Ctrl);
    h.settle();
    CHECK(h.view.length() == 2 * kRate - 9500);
    CHECK(h.view.selection() == core::FrameRange{10000, 10500});
    CHECK(h.sample(10001) == h.original->samples_l[1]);
    h.select(0, 100);
    h.key(ImGuiKey_X, ImGuiMod_Ctrl);
    h.settle();
    CHECK(h.view.length() == 2 * kRate - 9600);
    while (h.bus.undo_count() > base) {
        REQUIRE(h.bus.undo());
    }
    h.settle();

    // Split at the cursor: the editor shows the right piece. Undo, then the other geometry buttons.
    h.select(30000, 30000);
    h.key(ImGuiKey_B, ImGuiMod_Ctrl);
    h.settle();
    REQUIRE(h.clips() == 2);
    CHECK(h.view.clip_id() != h.clip);
    CHECK(h.view.length() == 2 * kRate - 30000);
    REQUIRE(h.bus.undo());
    h.view.open_clip(h.track, h.clip);
    h.settle();

    h.select(24000, 48000);
    h.press(Op::ToNewClip);
    CHECK(h.clips() == 3);
    CHECK(h.view.clip_id() != h.clip);
    CHECK(h.view.length() == 24000);
    CHECK(h.view.selection() == core::FrameRange{0, 24000});
    REQUIRE(h.bus.undo());
    h.view.open_clip(h.track, h.clip);
    h.settle();

    h.select(24000, 48000);
    h.press(Op::Trim);
    CHECK(h.clips() == 1);
    CHECK(h.view.length() == 24000);
    CHECK(h.model().start_beat == Approx(1.0));
    CHECK(h.model().audio_buffer == h.original); // nothing written
    REQUIRE(h.bus.undo());
    h.settle();
    CHECK(h.view.length() == 2 * kRate);

    // Buttons that cannot work are disabled and do nothing.
    const std::size_t steps = h.bus.undo_count();
    h.select(0, 0);
    h.press(Op::Trim);
    h.press(Op::Delete);
    h.press(Op::Split);
    CHECK(h.bus.undo_count() == steps);
    CHECK(h.clips() == 1);

    // Save as sample.
    h.select(0, 4800);
    const ImVec4 save = h.view.save_sample_rect();
    h.click({0.5F * (save.x + save.z), 0.5F * (save.y + save.w)});
    h.settle();
    CHECK(fs::exists(h.dir / "samples" / "take.wav"));
    CHECK(h.view.message().find("Saved") != std::string::npos);

    // Mono, from its little menu.
    h.press(Op::Mono);
    ImGuiContext& g = *ImGui::GetCurrentContext();
    REQUIRE(g.OpenPopupStack.Size == 1);
    const ImVec2 menu = g.OpenPopupStack[0].Window->Pos;
    h.click({menu.x + 40.0F, menu.y + 16.0F});
    h.settle();
    CHECK(h.model().audio_buffer->samples_l == h.model().audio_buffer->samples_r);
}

TEST_CASE("audio editor plays the selection, loops it and stops", "[audio-edit][ui]") {
    Harness h;
    h.click({h.x_of(50000), h.wave_y()});
    h.select(10000, 20000);
    CHECK_FALSE(h.view.playing());
    h.key(ImGuiKey_Enter);
    CHECK(h.view.playing());
    CHECK(h.engine.is_auditioning());
    h.key(ImGuiKey_Escape);
    CHECK_FALSE(h.view.playing());
    CHECK(h.view.selection() == core::FrameRange{10000, 20000}); // the first Escape only stops
    h.key(ImGuiKey_L, ImGuiMod_Ctrl);
    CHECK(h.view.loop());
    h.key(ImGuiKey_Enter);
    CHECK(h.view.playing());

    // The engine plays it round and round; the panel keeps drawing the position.
    std::vector<float> l(512);
    std::vector<float> r(512);
    for (int i = 0; i < 100; ++i) {
        h.engine.process_block(l.data(), r.data(), 512);
        h.frame();
    }
    CHECK(h.view.playing());

    // The transport taking over ends the preview.
    h.engine.submit_command(baccan::audio::EngineCommand::make_play(true));
    h.engine.process_block(l.data(), r.data(), 512);
    h.frames(2);
    CHECK_FALSE(h.view.playing());
    h.engine.submit_command(baccan::audio::EngineCommand::make_play(false));
    h.engine.process_block(l.data(), r.data(), 512);

    // An edit stops it too, so that old audio is not heard.
    h.key(ImGuiKey_Enter);
    REQUIRE(h.view.playing());
    h.press(Op::Silence);
    CHECK_FALSE(h.view.playing());

    // After a click on a button, Enter and Space play: they do not press that button again.
    h.select(100, 200);
    h.press(Op::Reverse);
    const std::size_t steps = h.bus.undo_count();
    h.key(ImGuiKey_Enter);
    h.settle();
    CHECK(h.view.playing());
    h.key(ImGuiKey_Space);
    h.settle();
    CHECK(h.bus.undo_count() == steps);
}

TEST_CASE("audio editor previews a followed clip at the take's speed", "[audio-edit][ui][tempo-follow]") {
    Harness h;
    REQUIRE(h.bus.set_transport_bpm(150.0));
    const bool keeps_pitch = GENERATE(true, false);
    REQUIRE(h.bus.delete_clip(h.track, h.clip));
    // A 120 BPM take in a 150 BPM project: the timeline plays it 1.25 times as fast.
    h.clip = h.bus.create_audio_clip(h.track, "take", 0.0, 4.0, "", h.original, 0.0, 1.0, keeps_pitch,
                                     core::SourceTempo{120.0, {}}, true);
    REQUIRE(h.clip != 0U);
    h.view.open_clip(h.track, h.clip);
    h.settle();
    CHECK(h.view.length() == 2 * kRate); // the audio at its own speed

    h.click({h.x_of(50000), h.wave_y()});
    h.select(0, 24000);
    h.key(ImGuiKey_Enter);
    REQUIRE(h.view.playing());
    std::vector<float> l(512);
    std::vector<float> r(512);
    const auto run = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
            h.engine.process_block(l.data(), r.data(), 512);
        }
        h.frames(2);
    };
    run(35); // 17920 samples: neither has ended
    CHECK(h.view.playing());
    run(7); // 21504: a preview at 1.25 times has run out of its 24000 samples
    CHECK(h.view.playing() == keeps_pitch);
    run(10);
    CHECK_FALSE(h.view.playing());
}

TEST_CASE("audio editor is read only on frozen tracks and follows the project", "[audio-edit][ui]") {
    Harness h;
    REQUIRE(h.bus.freeze_track(h.track, {h.model()}));
    h.settle();
    const std::size_t steps = h.bus.undo_count();
    h.click({h.x_of(50000), h.wave_y()});
    h.select(100, 5000);
    for (const Op op : {Op::Trim, Op::Silence, Op::Delete, Op::Reverse, Op::Gain}) {
        h.press(op);
    }
    CHECK(h.bus.undo_count() == steps);
    h.key(ImGuiKey_Delete);
    CHECK(h.view.message().find("frozen") != std::string::npos);
    CHECK(h.view.message_is_error());
    h.key(ImGuiKey_Enter);
    CHECK(h.view.playing()); // listening is allowed
    h.view.stop();
    REQUIRE(h.bus.undo()); // unfrozen again
    h.settle();

    // The clip gain slider changes the clip, not its audio, in one undo step.
    const ImVec4 gain = h.view.clip_gain_rect();
    h.drag({0.5F * (gain.x + gain.z), 0.5F * (gain.y + gain.w)},
           {gain.x + 0.25F * (gain.z - gain.x), 0.5F * (gain.y + gain.w)});
    CHECK(h.model().gain_db == Approx(-12.0).margin(2.0)); // the grab has a width
    CHECK(h.model().audio_buffer == h.original);
    CHECK(h.bus.undo_count() == steps);
    REQUIRE(h.bus.undo());
    CHECK(h.model().gain_db == 0.0F);

    // A deleted clip leaves a note; undo brings the waveform back. Another project closes it.
    REQUIRE(h.bus.delete_clip(h.track, h.clip));
    h.frames(3);
    CHECK(h.view.wave_screen_rect().z == 0.0F);
    REQUIRE(h.bus.undo());
    h.settle();
    CHECK(h.view.length() == 2 * kRate);
    h.bus.reset_model(core::make_empty_project());
    h.frames(3);
    CHECK(h.view.wave_screen_rect().z == 0.0F);
}

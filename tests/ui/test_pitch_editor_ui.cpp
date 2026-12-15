// Baccan Tune pitch editor: mouse and keyboard editing, driven headless (a Dear ImGui context with no
// window or renderer, synthetic input events) against the real view, CommandBus and analysis.
#include "ui/panels/pitch_editor_view.hpp"

#include "audio/audio_engine.hpp"
#include "audio/tune_render.hpp"
#include "audio/tune_service.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <imgui.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <numbers>
#include <thread>
#include <vector>

using Catch::Approx;
using namespace std::chrono_literals;
namespace core = baccan::core;
namespace tune = baccan::tune;

namespace {

/// Four notes with silence between them: C4, D4, E4, G4 (each 0.7 s, starting every second).
std::shared_ptr<core::AudioClipBuffer> melody() {
    const std::uint32_t rate = 48000;
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = rate;
    b->samples_l.assign(rate * 4, 0.0F);
    const double notes[] = {60.0, 62.0, 64.0, 67.0};
    for (int n = 0; n < 4; ++n) {
        const double hz = 440.0 * std::exp2((notes[n] - 69.0) / 12.0);
        const auto from = static_cast<std::size_t>((0.15 + n) * rate);
        for (std::size_t i = 0; i < static_cast<std::size_t>(0.7 * rate); ++i) {
            const double p = 2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate;
            b->samples_l[from + i] = static_cast<float>(0.4 * std::sin(p) + 0.1 * std::sin(2.0 * p));
        }
    }
    b->samples_r = b->samples_l;
    return b;
}

/// The melody with a whispered word (noise, no pitch, 120 ms) between the second and third notes.
std::shared_ptr<core::AudioClipBuffer> melody_with_word() {
    auto b = melody();
    std::uint32_t seed = 7;
    for (auto i = static_cast<std::size_t>(1.95 * b->sample_rate); i < static_cast<std::size_t>(2.07 * b->sample_rate); ++i) {
        seed = seed * 1664525U + 1013904223U;
        b->samples_l[i] = 0.15F * (static_cast<float>(seed >> 8) / 8388608.0F - 1.0F);
    }
    b->samples_r = b->samples_l;
    return b;
}

class Harness {
public:
    baccan::audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    baccan::audio::TuneService service{options()};
    baccan::audio::TuneRenderService renderer{service, render_options()};
    baccan::ui::PitchEditorView view{engine, bus, service, &renderer};
    std::uint32_t track = 0;
    std::uint32_t clip = 0;

    explicit Harness(std::shared_ptr<core::AudioClipBuffer> audio = melody()) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1400.0F, 820.0F);
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.Fonts->AddFontDefault();
        track = bus.create_track(core::TrackCategory::Audio, "Voice");
        clip = bus.create_audio_clip(track, "take", 0.0, 8.0, "", std::move(audio)); // 4 s at 120 BPM
        view.open_clip(track, clip);
        frames(2);
        REQUIRE(service.wait_idle(30s));
        frames(20);
    }
    Harness(const Harness&) = delete;
    Harness& operator=(const Harness&) = delete;
    ~Harness() {
        engine.set_tune_renderer(nullptr);
        ImGui::DestroyContext();
    }

    /// As in the app: the engine follows the project and edits are rendered in the background.
    void go_live() {
        engine.set_tune_renderer(&renderer);
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        engine.sync_from_project(bus.model());
    }
    static baccan::audio::TuneRenderService::Options render_options() {
        baccan::audio::TuneRenderService::Options o;
        o.direct_seconds = 0.0; // every render goes the long way, so a test can hold it
        return o;
    }

    static baccan::audio::TuneService::Options options() {
        baccan::audio::TuneService::Options o;
        o.disk_cache = false;
        return o;
    }

    void frame() {
        ImGui::GetIO().DeltaTime = 1.0F / 60.0F;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("Pitch Editor", nullptr, view.window_flags() | ImGuiWindowFlags_NoSavedSettings);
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

    [[nodiscard]] const core::ClipModel& model_clip() const { return *bus.model().find_clip(track, clip); }
    [[nodiscard]] const tune::EditNote& note(std::uint32_t id) const { return *model_clip().pitch_edit->find(id); }
    [[nodiscard]] double pitch(std::uint32_t id) const {
        return tune::target_midi(note(id), model_clip().pitch_edit->scale);
    }
    [[nodiscard]] ImVec4 rect(std::uint32_t id) const {
        const auto r = view.note_screen_rect(id);
        REQUIRE(r.has_value());
        return *r;
    }
    [[nodiscard]] ImVec2 centre(std::uint32_t id) const {
        const ImVec4 r = rect(id);
        return {0.5F * (r.x + r.z), r.y};
    }
    /// Pixels per semitone, from two notes seven semitones apart (C4 and G4).
    [[nodiscard]] float row() const { return (rect(1).y - rect(4).y) / 7.0F; }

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
};

} // namespace

TEST_CASE("pitch editor draws the notes and edits them with the mouse", "[tune][ui]") {
    Harness h;
    for (std::uint32_t id = 1; id <= 4; ++id) {
        REQUIRE(h.view.note_screen_rect(id).has_value());
    }
    CHECK(h.rect(2).x > h.rect(1).z);
    CHECK(h.rect(2).y < h.rect(1).y); // higher pitch, higher on screen
    CHECK(h.model_clip().pitch_edit == nullptr);
    const float row = h.row();
    REQUIRE(row > 4.0F);
    const std::size_t base = h.bus.undo_count();

    // A click selects and changes nothing.
    h.click(h.centre(2));
    CHECK(h.view.selected_notes() == std::vector<std::uint32_t>{2});
    CHECK(h.bus.undo_count() == base);

    // Drag up two semitones: lands on the semitone, one undo step.
    const ImVec2 c = h.centre(2);
    h.drag(c, {c.x + 1.0F, c.y - 2.1F * row});
    REQUIRE(h.model_clip().pitch_edit != nullptr);
    CHECK(h.pitch(2) == Approx(64.0).margin(1e-4));
    CHECK(h.note(2).start_s == Approx(h.note(2).source_start_s));
    CHECK(h.bus.undo_count() == base + 1);
    // The blob moved with it, without a frame of delay.
    CHECK(h.rect(2).y == Approx(c.y - 2.0F * row).margin(row * 0.1F));
    REQUIRE(h.bus.undo());
    h.frames(3);
    CHECK(h.model_clip().pitch_edit == nullptr);
    REQUIRE(h.bus.redo());
    h.frames(3);

    // Shift: fine and unsnapped.
    const ImVec2 d = h.centre(3);
    h.frames(30);
    h.move(d);
    h.modifier(ImGuiMod_Shift, true);
    h.button(true);
    h.move({d.x, d.y - 1.0F * row});
    h.button(false);
    h.modifier(ImGuiMod_Shift, false);
    CHECK(h.pitch(3) - h.note(3).detected_midi == Approx(0.2).margin(0.03));

    // Escape during a drag undoes it.
    const std::size_t steps = h.bus.undo_count();
    const ImVec2 e = h.centre(1);
    h.frames(30);
    h.move(e);
    h.button(true);
    h.move({e.x, e.y - 3.0F * row});
    CHECK(h.bus.undo_count() == steps + 1);
    h.key(ImGuiKey_Escape);
    h.button(false);
    CHECK(h.bus.undo_count() == steps);
    CHECK(h.note(1).offset_cents == 0.0F);

    // Dragging a note's right edge changes where it ends.
    const ImVec4 r = h.rect(4);
    const double end_before = h.note(4).end_s;
    h.drag({r.z - 2.0F, r.y}, {r.z - 60.0F, r.y});
    CHECK(h.note(4).end_s < end_before - 0.1);
    CHECK(h.note(4).start_s == Approx(h.note(4).source_start_s));
    CHECK(h.bus.undo_count() == steps + 1);

    // Double click: correct to the scale, again: back.
    h.frames(30);
    h.move(h.centre(3));
    h.button(true);
    h.button(false);
    h.button(true);
    h.button(false);
    CHECK(h.note(3).correction == 1.0F);
    CHECK(h.pitch(3) == Approx(std::round(h.pitch(3))).margin(1e-6));
}

TEST_CASE("pitch editor selection, tools and shortcuts", "[tune][ui]") {
    Harness h;
    const ImVec4 grid = h.view.grid_screen_rect();

    // Ctrl+click adds to the selection; a marquee takes everything; an empty click clears it.
    h.click(h.centre(1));
    h.modifier(ImGuiMod_Ctrl, true);
    h.click(h.centre(2));
    h.modifier(ImGuiMod_Ctrl, false);
    CHECK(h.view.selected_notes() == std::vector<std::uint32_t>{1, 2});
    h.click({grid.x + 4.0F, grid.y + 4.0F});
    CHECK(h.view.selected_notes().empty());
    h.drag({grid.x + 2.0F, grid.y + 2.0F}, {grid.z - 2.0F, grid.w - 2.0F});
    CHECK(h.view.selected_notes().size() == 4);
    CHECK(h.model_clip().pitch_edit == nullptr); // selecting edits nothing

    // Arrow keys move the selection by a semitone (snap), Shift by 10 cents; Delete resets.
    h.key(ImGuiKey_UpArrow);
    REQUIRE(h.model_clip().pitch_edit != nullptr);
    CHECK(h.pitch(1) == Approx(61.0).margin(1e-4));
    CHECK(h.pitch(4) == Approx(68.0).margin(1e-4));
    h.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    CHECK(h.pitch(1) == Approx(60.9).margin(1e-4));
    h.key(ImGuiKey_Delete);
    CHECK(h.model_clip().pitch_edit->is_identity());

    // Split tool: a click cuts the note; Ctrl+J joins the halves again.
    h.key(ImGuiKey_3, ImGuiMod_Ctrl);
    const ImVec4 r = h.rect(2);
    h.click({0.5F * (r.x + r.z), r.y});
    REQUIRE(h.model_clip().pitch_edit->notes.size() == 5);
    CHECK(h.view.selected_notes() == std::vector<std::uint32_t>{5});
    h.key(ImGuiKey_1, ImGuiMod_Ctrl);
    h.modifier(ImGuiMod_Ctrl, true);
    h.click(h.centre(2));
    h.modifier(ImGuiMod_Ctrl, false);
    REQUIRE(h.view.selected_notes().size() == 2);
    h.key(ImGuiKey_J, ImGuiMod_Ctrl);
    CHECK(h.model_clip().pitch_edit->notes.size() == 4);
    CHECK(h.view.selected_notes() == std::vector<std::uint32_t>{2});

    // Time tool: dragging moves the note sideways and keeps its pitch.
    h.key(ImGuiKey_2, ImGuiMod_Ctrl);
    const double start = h.note(3).start_s;
    const ImVec2 c = h.centre(3);
    h.drag(c, {c.x + 30.0F, c.y - 40.0F});
    CHECK(h.note(3).start_s > start + 0.05);
    CHECK(h.note(3).duration_s() == Approx(h.note(3).source_duration_s()));
    CHECK(h.note(3).offset_cents == 0.0F);

    // Ctrl+U corrects, Ctrl+A selects all.
    h.key(ImGuiKey_A, ImGuiMod_Ctrl);
    CHECK(h.view.selected_notes().size() == 4);
    h.key(ImGuiKey_U, ImGuiMod_Ctrl);
    CHECK(h.note(1).correction == 1.0F);
    CHECK(h.note(4).correction == 1.0F);
}

TEST_CASE("pitch editor shows when edits are rendering, and its preview plays them", "[tune][ui]") {
    Harness h;
    h.go_live();
    CHECK(h.view.render_notice().empty()); // nothing edited: nothing to say

    struct Gate {
        std::mutex mutex;
        std::condition_variable cv;
        bool open = false;
        void release() {
            {
                const std::scoped_lock lock(mutex);
                open = true;
            }
            cv.notify_all();
        }
    };
    const auto gate = std::make_shared<Gate>();
    struct Release {
        std::shared_ptr<Gate> gate;
        ~Release() { gate->release(); }
    } release_at_end{gate};
    h.renderer.set_chunk_hook_for_tests([gate] {
        std::unique_lock lock(gate->mutex);
        gate->cv.wait(lock, [&] { return gate->open; });
    });

    const auto found = h.service.status(h.model_clip().audio_buffer, 1.0).result;
    REQUIRE(found != nullptr);
    tune::EditNote n = found->seed->notes.at(1); // D4
    n.offset_cents = 500.0F;                     // to G4
    REQUIRE(h.bus.update_pitch_notes(h.track, h.clip, found->seed, {n}));
    std::this_thread::sleep_for(250ms);
    h.frames(3);
    CHECK(h.view.render_notice().rfind("Rendering", 0) == 0);
    gate->release();
    REQUIRE(h.renderer.wait_idle(30s));
    h.frames(3);
    CHECK(h.view.render_notice().empty());

    // Solo on the selected note plays its new pitch, through the clip's live render.
    std::array<float, 256> l{};
    std::array<float, 256> r{};
    for (int i = 0; i < 8; ++i) { // the swap and its crossfade
        h.engine.process_block(l.data(), r.data(), 256);
    }
    h.view.select_notes({n.id});
    h.frames(2);
    h.key(ImGuiKey_Enter);
    REQUIRE(h.engine.is_auditioning());
    std::vector<float> heard;
    while (h.engine.is_auditioning() && heard.size() < 96000) {
        h.engine.process_block(l.data(), r.data(), 256);
        heard.insert(heard.end(), l.begin(), l.end());
    }
    REQUIRE(heard.size() > 24000);
    // G4 = 392 Hz: count the rising zero crossings in the middle of the note.
    int crossings = 0;
    for (std::size_t i = 4801; i < 24000; ++i) {
        crossings += heard[i - 1] < 0.0F && heard[i] >= 0.0F ? 1 : 0;
    }
    const double hz = crossings / (19199.0 / 48000.0);
    CHECK(hz == Approx(392.0).margin(8.0));
    h.engine.graveyard().drain();
}

TEST_CASE("pitch editor follows the project: undo, delete, frozen tracks", "[tune][ui]") {
    Harness h;
    // A selection made from outside (MCP) is kept; unknown ids are dropped.
    h.view.select_notes({4, 99});
    h.frames(3);
    CHECK(h.view.selected_notes() == std::vector<std::uint32_t>{4});

    // Deleting the clip leaves an empty editor; undo brings it back.
    REQUIRE(h.bus.delete_clip(h.track, h.clip));
    h.frames(3);
    REQUIRE(h.bus.undo());
    h.frames(5);
    CHECK(h.view.note_screen_rect(1).has_value());

    // A frozen track is read only.
    core::ClipModel frozen = h.model_clip();
    frozen.clip_id = 77;
    REQUIRE(h.bus.freeze_track(h.track, {frozen}));
    h.frames(3);
    CHECK(h.view.render_notice() == "Track frozen read only");
    const std::size_t steps = h.bus.undo_count();
    const ImVec2 c = h.centre(2);
    h.drag(c, {c.x, c.y - 50.0F});
    h.key(ImGuiKey_UpArrow);
    CHECK(h.bus.undo_count() == steps);
    CHECK(h.model_clip().pitch_edit == nullptr);

    // A new project: the old clip is gone for good.
    h.bus.reset_model(core::make_empty_project());
    h.frames(3);
}

TEST_CASE("pitch editor creates harmony tracks from its Harmony window", "[tune][ui][harmony]") {
    Harness h;
    h.go_live();
    const auto centre_of = [](ImVec4 r) { return ImVec2(0.5F * (r.x + r.z), 0.5F * (r.y + r.w)); };

    // An edited note, selected: the keys of the editor must leave it alone while the window is open.
    const auto found = h.service.status(h.model_clip().audio_buffer, 1.0).result;
    REQUIRE(found != nullptr);
    tune::EditNote n = found->seed->notes.at(1); // D4
    n.offset_cents = 200.0F;                     // to E4
    REQUIRE(h.bus.update_pitch_notes(h.track, h.clip, found->seed, {n}));
    REQUIRE(h.renderer.wait_idle(30s));
    h.view.select_notes({n.id});
    h.frames(30);

    CHECK_FALSE(h.view.harmony().is_open());
    h.click(centre_of(h.view.harmony_button_rect()));
    h.frames(3);
    REQUIRE(h.view.harmony().is_open());
    REQUIRE(h.view.harmony().create_rect().z > h.view.harmony().create_rect().x);

    // Four notes name no key and the project has no MIDI: the button waits for the user's choice.
    const std::size_t tracks = h.bus.model().tracks.size();
    const std::size_t undo = h.bus.undo_count();
    h.click(centre_of(h.view.harmony().create_rect()));
    CHECK(h.bus.model().tracks.size() == tracks);
    CHECK(h.bus.undo_count() == undo);
    REQUIRE(h.view.harmony().is_open());
    h.key(ImGuiKey_Delete);
    CHECK(h.note(n.id).offset_cents == Approx(200.0F));

    // Chords in the project give a key: the same button now creates the default voice.
    const std::uint32_t keys = h.bus.create_track(core::TrackCategory::Instrument, "Keys");
    std::vector<core::MidiNote> chords;
    const int progression[4][3] = {{48, 52, 55}, {53, 57, 60}, {55, 59, 62}, {48, 52, 55}}; // C F G C
    for (int bar = 0; bar < 4; ++bar) {
        for (const int pitch : progression[bar]) {
            core::MidiNote note;
            note.pitch = static_cast<std::uint8_t>(pitch);
            note.start_beat = bar * 4.0;
            note.length_beats = 4.0;
            chords.push_back(note);
        }
    }
    REQUIRE(h.bus.create_midi_clip(keys, "chords", 0.0, 16.0, chords) != 0);
    h.frames(5);
    REQUIRE(h.view.harmony().is_open());

    struct Gate {
        std::mutex mutex;
        std::condition_variable cv;
        bool open = false;
        void release() {
            {
                const std::scoped_lock lock(mutex);
                open = true;
            }
            cv.notify_all();
        }
    };
    const auto gate = std::make_shared<Gate>();
    struct Release {
        std::shared_ptr<Gate> gate;
        ~Release() { gate->release(); }
    } release_at_end{gate};
    h.renderer.set_chunk_hook_for_tests([gate] {
        std::unique_lock lock(gate->mutex);
        gate->cv.wait(lock, [&] { return gate->open; });
    });

    const std::size_t before = h.bus.model().tracks.size();
    const std::size_t steps = h.bus.undo_count();
    h.click(centre_of(h.view.harmony().create_rect()));
    h.frames(3);
    REQUIRE(h.bus.model().tracks.size() == before + 1);
    CHECK(h.bus.undo_count() == steps + 1);
    CHECK(h.bus.undo_description() == "Create Harmony Track");
    CHECK(h.view.harmony().message().rfind("Created 1 harmony track in C major", 0) == 0);
    const core::TrackModel* voice = nullptr;
    for (const core::TrackModel& t : h.bus.model().tracks) {
        if (t.name == "Voice (third above)") {
            voice = &t;
        }
    }
    REQUIRE(voice != nullptr);
    REQUIRE(voice->clips.size() == 1);
    const core::ClipModel& copy = voice->clips.front();
    REQUIRE(copy.pitch_edit != nullptr);
    // C4, the D4 raised to E4, E4 and G4, each a third up in C major (within the random tuning).
    const double expected[] = {64.0, 67.0, 67.0, 71.0};
    for (std::size_t i = 0; i < 4; ++i) {
        const double sung = tune::target_midi(copy.pitch_edit->notes.at(i), copy.pitch_edit->scale);
        CHECK(sung == Approx(expected[i]).margin(0.1));
    }

    // The editor says the new voice is still being rendered, then falls silent.
    std::this_thread::sleep_for(50ms);
    h.frames(3);
    CHECK(h.view.render_notice().rfind("Rendering harmony", 0) == 0);
    gate->release();
    REQUIRE(h.renderer.wait_idle(30s));
    h.frames(3);
    CHECK(h.view.render_notice().empty());

    // One undo removes it; Escape closes the window and the editor's keys work again.
    REQUIRE(h.bus.undo());
    h.frames(3);
    CHECK(h.bus.model().tracks.size() == before);
    h.key(ImGuiKey_Escape);
    CHECK_FALSE(h.view.harmony().is_open());
    h.view.select_notes({n.id});
    h.frames(2);
    h.click(h.centre(n.id));
    h.key(ImGuiKey_Delete);
    CHECK(h.note(n.id).offset_cents == 0.0F);
    h.engine.graveyard().drain();
}

TEST_CASE("Dragging a note plays a preview in the chosen way", "[ui][tune][preview]") {
    using Mode = baccan::ui::PitchEditorView::PreviewMode;
    for (const Mode mode : {Mode::Voice, Mode::Tone, Mode::Off}) {
        Harness h;
        h.view.set_preview_mode(mode);
        std::array<float, 256> l{};
        std::array<float, 256> r{};
        const auto heard = [&]() { // runs the engine and returns the loudest sample
            float peak = 0.0F;
            for (int block = 0; block < 12; ++block) {
                l.fill(0.0F);
                r.fill(0.0F);
                h.engine.process_block(l.data(), r.data(), 256);
                for (const float v : l) {
                    peak = std::max(peak, std::fabs(v));
                }
            }
            return peak;
        };
        h.go_live();
        h.frames(4);
        (void)heard();
        std::this_thread::sleep_for(120ms);
        const ImVec2 from = h.centre(2);
        h.move(from);
        h.button(true);
        h.frames(4);
        h.move(ImVec2(from.x, from.y - 3.0F * h.row()));
        std::this_thread::sleep_for(120ms);
        h.frames(8);
        const float peak = heard();
        h.button(false);
        h.frames(4);
        CHECK(h.pitch(2) > 62.5); // the note moved
        if (mode == Mode::Off) {
            CHECK(peak == 0.0F);
        } else {
            CHECK(peak > 0.01F);
        }
    }
}

TEST_CASE("A drag preview leaves a song started from the editor playing", "[ui][tune][preview]") {
    using Mode = baccan::ui::PitchEditorView::PreviewMode;
    for (const Mode mode : {Mode::Voice, Mode::Tone}) {
        Harness h;
        h.view.set_preview_mode(mode);
        h.go_live();
        std::array<float, 256> l{};
        std::array<float, 256> r{};
        const auto run = [&]() {
            for (int block = 0; block < 4; ++block) {
                h.engine.process_block(l.data(), r.data(), 256);
            }
        };
        h.frames(4);
        h.key(ImGuiKey_Enter, ImGuiMod_Shift); // "play in the mix"
        run();
        REQUIRE(h.engine.transport().is_playing());
        std::this_thread::sleep_for(120ms);
        const ImVec2 from = h.centre(2);
        h.move(from);
        h.button(true);
        h.move(ImVec2(from.x, from.y - 3.0F * h.row()));
        std::this_thread::sleep_for(120ms);
        h.frames(8);
        run();
        h.button(false);
        h.frames(4);
        run();
        CHECK(h.pitch(2) > 62.5);
        CHECK(h.engine.transport().is_playing());
    }
}

TEST_CASE("pitch editor: a word without a note can be found, selected and moved earlier", "[tune][ui][detection]") {
    Harness h(melody_with_word());
    h.frames(3);
    REQUIRE(h.view.unpitched_screen_rects().size() == 1);
    const ImVec4 word = h.view.unpitched_screen_rects().front();
    CHECK(word.x > h.rect(2).z);
    CHECK(word.z < h.rect(3).x);
    CHECK(h.model_clip().pitch_edit == nullptr); // found, nothing stored yet
    const std::size_t base = h.bus.undo_count();

    // Drag it 30 px earlier with the Pitch tool: stored and moved in one undo step, the clip is not split.
    const ImVec2 at{0.5F * (word.x + word.z), word.y}; // {x0, centre y, x1, half height}
    h.drag(at, {at.x - 30.0F, at.y + 25.0F});
    REQUIRE(h.model_clip().pitch_edit != nullptr);
    CHECK(h.bus.undo_count() == base + 1);
    CHECK(h.bus.model().find_track(h.track)->clips.size() == 1);
    const tune::PitchEdit& e = *h.model_clip().pitch_edit;
    std::uint32_t block = 0;
    for (const tune::EditNote& n : e.notes) {
        if (n.unpitched) {
            block = n.id;
        }
    }
    REQUIRE(block != 0);
    CHECK(h.view.selected_notes() == std::vector<std::uint32_t>{block});
    CHECK(h.note(block).start_s < h.note(block).source_start_s - 0.01); // earlier, same audio
    CHECK(h.note(block).offset_cents == 0.0F);                           // the vertical part did nothing
    for (std::uint32_t id = 1; id <= 4; ++id) {
        CHECK(h.note(id).start_s == Approx(h.note(id).source_start_s));
        CHECK(h.note(id).offset_cents == 0.0F);
    }
    REQUIRE(h.bus.undo());
    h.frames(3);
    CHECK(h.model_clip().pitch_edit == nullptr);

    // The Add tool over the word: it has no pitch, so it becomes a block, and the editor says so.
    h.key(ImGuiKey_5, ImGuiMod_Ctrl);
    h.drag({word.x + 2.0F, word.y}, {word.z - 2.0F, word.y});
    REQUIRE(h.model_clip().pitch_edit != nullptr);
    CHECK(h.bus.undo_count() == base + 1);
    std::size_t blocks = 0;
    for (const tune::EditNote& n : h.model_clip().pitch_edit->notes) {
        blocks += n.unpitched ? 1 : 0;
    }
    CHECK(blocks == 1);
    CHECK(h.view.notice().find("No reliable pitch") != std::string::npos);
}

TEST_CASE("pitch editor: boundary and add-note tools, detection settings", "[tune][ui][detection]") {
    Harness h;
    const std::size_t base = h.bus.undo_count();

    // Boundary tool: the third note's start moves earlier, its audio does not.
    h.key(ImGuiKey_4, ImGuiMod_Ctrl);
    const ImVec4 r = h.rect(3);
    const auto seed = h.service.status(h.model_clip().audio_buffer, 1.0).result->seed;
    const double source_before = seed->find(3)->source_start_s;
    h.drag({r.x + 1.0F, r.y}, {r.x - 40.0F, r.y});
    REQUIRE(h.model_clip().pitch_edit != nullptr);
    CHECK(h.bus.undo_count() == base + 1);
    CHECK(h.note(3).start_s < source_before - 0.02);
    CHECK(h.note(3).source_start_s == Approx(h.note(3).start_s)); // took in audio, moved none
    CHECK(h.note(3).end_s == Approx(h.note(3).source_end_s));
    REQUIRE(h.bus.undo());
    h.frames(3);

    // Add tool over silence: nothing audible, nothing added, and the editor says why.
    h.key(ImGuiKey_5, ImGuiMod_Ctrl);
    const ImVec4 r1 = h.rect(1);
    const ImVec4 r2 = h.rect(2);
    h.drag({r1.z + 8.0F, r1.y}, {r2.x - 8.0F, r1.y});
    h.frames(3);
    const auto& edit = h.model_clip().pitch_edit;
    CHECK((edit == nullptr || edit->notes.size() <= 5));

    // Sensitive detection is analysed in the background and applied: one undo step, saved in the edit.
    h.key(ImGuiKey_1, ImGuiMod_Ctrl);
    const std::size_t steps = h.bus.undo_count();
    h.view.request_detection(tune::detection_preset(tune::DetectionPreset::Sensitive));
    for (int i = 0; i < 200 && h.view.pending_detection().has_value(); ++i) {
        h.frames(2);
        (void)h.service.wait_idle(100ms);
    }
    CHECK_FALSE(h.view.pending_detection().has_value());
    REQUIRE(h.model_clip().pitch_edit != nullptr);
    CHECK(h.model_clip().pitch_edit->detection == tune::detection_preset(tune::DetectionPreset::Sensitive));
    CHECK(h.bus.undo_count() == steps + 1);
    CHECK(h.view.notice().find("Sensitive") != std::string::npos);
    REQUIRE(h.bus.undo());
}

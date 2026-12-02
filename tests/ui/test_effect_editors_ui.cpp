// The equalizer and voice editors driven headless (a Dear ImGui context with no window or renderer,
// synthetic mouse input): they fit from the smallest window to a large one, the mouse gestures write
// the parameters they should, and through the real host (PluginEditors + CommandBus) a whole drag
// is one undo step.
#include "audio/audio_engine.hpp"
#include "baccan_fx/analyzer_ui.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "audio/channel_strip.hpp"
#include "baccan_fx/fx_suite_dsp.hpp"
#include "ui/panels/editor_frame.hpp"
#include "ui/panels/plugin_editors.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

using namespace baccan;
using Catch::Approx;
using Eq = fx::BaccanEq3;
using Voice = fx::BaccanVoice;

namespace {

constexpr double kRate = 48000.0;

void feed(audio::AudioDevice& dev, std::size_t frames) {
    std::vector<float> l(512);
    std::vector<float> r(512);
    std::uint32_t seed = 12345U;
    static std::size_t t = 0;
    for (std::size_t done = 0; done < frames; done += 512) {
        for (std::size_t i = 0; i < 512; ++i, ++t) {
            seed = seed * 1664525U + 1013904223U;
            const double s = static_cast<double>(t) / kRate;
            const double hiss = (t / 9600) % 2 == 0 ? 0.2 * (static_cast<double>(seed >> 8U) / 8388608.0 - 1.0) : 0.0;
            l[i] = r[i] = static_cast<float>(0.3 * std::sin(2.0 * std::numbers::pi * 150.0 * s) + hiss);
        }
        audio::ProcessContext ctx{};
        ctx.nframes = 512;
        ctx.sample_rate = kRate;
        ctx.in_l = ctx.out_l = l.data();
        ctx.in_r = ctx.out_r = r.data();
        dev.process(ctx);
    }
}

struct Change {
    std::uint32_t id;
    float value;
    bool grouped;
    bool gesture;
};

/// One ImGui context; `body` draws the frame.
class Ui {
public:
    Ui() {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1700.0F, 1000.0F);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.Fonts->AddFontDefault();
    }
    Ui(const Ui&) = delete;
    Ui& operator=(const Ui&) = delete;
    ~Ui() { ImGui::DestroyContext(); }

    std::function<void()> body;

    void frame(float dt = 1.0F / 60.0F) {
        ImGui::GetIO().DeltaTime = dt;
        ImGui::NewFrame();
        body();
        ImGui::Render();
        vertices = ImGui::GetDrawData()->TotalVtxCount;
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
    void button(int which, bool down) {
        ImGui::GetIO().AddMouseButtonEvent(which, down);
        frame();
    }
    void click(ImVec2 p, int which = 0) {
        move(p);
        button(which, true);
        button(which, false);
        frames(2);
    }
    void double_click(ImVec2 p) {
        move(p);
        // Far enough from an earlier click not to count as a triple click.
        frame(1.0F);
        button(0, true);
        button(0, false);
        button(0, true);
        button(0, false);
        frames(2);
    }
    /// Presses at `from`, moves to `to` in `steps` frames and releases.
    void drag(ImVec2 from, ImVec2 to, int steps = 12) {
        move(from);
        frame(1.0F);
        button(0, true);
        for (int i = 1; i <= steps; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(steps);
            ImGui::GetIO().AddMousePosEvent(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t);
            frame();
        }
        button(0, false);
        frames(2);
    }
    void wheel(ImVec2 p, float ticks) {
        move(p);
        ImGui::GetIO().AddMouseWheelEvent(0.0F, ticks);
        frames(3);
    }
    /// A point of the item with this id, found by moving the mouse over `area`.
    ImVec2 locate(ImGuiID id, ImRect area) {
        for (float y = area.Min.y + 3.0F; y < area.Max.y; y += 6.0F) {
            for (float x = area.Min.x + 3.0F; x < area.Max.x; x += 9.0F) {
                ImGui::GetIO().AddMousePosEvent(x, y);
                frames(2);
                if (ImGui::GetCurrentContext()->HoveredIdPreviousFrame == id) {
                    return {x + 2.0F, y + 2.0F};
                }
            }
        }
        return {-1.0F, -1.0F};
    }
    /// The rectangle of a large item (a plot), from its id.
    ImRect rect_of(ImGuiID id, ImRect area) {
        const auto over = [&](float x, float y) {
            ImGui::GetIO().AddMousePosEvent(x, y);
            frames(2);
            return ImGui::GetCurrentContext()->HoveredIdPreviousFrame == id;
        };
        const float cx = area.Min.x + 0.45F * area.GetWidth();
        float top = area.Min.y;
        while (top < area.Max.y && !over(cx, top)) {
            top += 1.0F;
        }
        float bottom = top;
        while (bottom < area.Max.y && over(cx, bottom + 8.0F)) {
            bottom += 8.0F;
        }
        while (bottom < area.Max.y && over(cx, bottom + 1.0F)) {
            bottom += 1.0F;
        }
        const float cy = 0.5F * (top + bottom);
        float left = cx;
        while (left - 8.0F > area.Min.x && over(left - 8.0F, cy)) {
            left -= 8.0F;
        }
        while (left - 1.0F >= area.Min.x && over(left - 1.0F, cy)) {
            left -= 1.0F;
        }
        float right = cx;
        while (right + 8.0F < area.Max.x && over(right + 8.0F, cy)) {
            right += 8.0F;
        }
        while (right + 1.0F < area.Max.x && over(right + 1.0F, cy)) {
            right += 1.0F;
        }
        return {left, top, right + 1.0F, bottom + 1.0F};
    }

    int vertices = 0;
};

/// A device editor filling a window of its own, with the changes it makes recorded and applied.
class Editor {
public:
    explicit Editor(audio::AudioDevice& dev, ImVec2 size = {1040.0F, 600.0F}) : dev_(dev), size_(size) {
        ui.body = [this] {
            ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
            ImGui::SetNextWindowSize(size_);
            ImGui::Begin("editor", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            const bool known = fx::draw_analyzer_editor(
                dev_, ImGui::GetContentRegionAvail(),
                [this](std::uint32_t id, float v) {
                    changes.push_back({id, v, false, false});
                    dev_.set_param_normalized(id, v);
                },
                [this](std::span<const std::pair<std::uint32_t, float>> values, const char* label, bool gesture) {
                    labels.emplace_back(label);
                    for (const auto& [id, v] : values) {
                        changes.push_back({id, v, true, gesture});
                        dev_.set_param_normalized(id, v);
                    }
                });
            CHECK(known);
            const ImGuiWindow* window = ImGui::GetCurrentWindow();
            overflow_x = window->DC.CursorMaxPos.x - window->InnerRect.Max.x;
            overflow_y = window->DC.CursorMaxPos.y - window->InnerRect.Max.y;
            window_id = window->ID;
            ImGui::End();
        };
        ui.frames(4);
    }
    [[nodiscard]] bool fits() const { return overflow_x <= 0.5F && overflow_y <= 0.5F; }
    [[nodiscard]] ImRect area() const { return {0.0F, 0.0F, size_.x, size_.y}; }
    ImRect plot(const char* label) { return ui.rect_of(ImHashStr(label, 0, window_id), area()); }

    Ui ui;
    std::vector<Change> changes;
    std::vector<std::string> labels;
    float overflow_x = 0.0F;
    float overflow_y = 0.0F;
    ImGuiID window_id = 0;

private:
    audio::AudioDevice& dev_;
    ImVec2 size_;
};

/// Screen position of (frequency, gain) in a plot with the given gain axis.
ImVec2 at(const ImRect& r, float hz, float db, float top, float bottom) {
    return {r.Min.x + r.GetWidth() * std::log(hz / 20.0F) / std::log(1000.0F),
            r.Min.y + r.GetHeight() * (top - db) / (top - bottom)};
}

float band(const Eq& eq, std::uint32_t b, Eq::BandField field) {
    return eq.get_param_normalized(Eq::band_param(b, field));
}

} // namespace

TEST_CASE("Equalizer and voice editors fit every window size, with and without audio", "[eq][voice][ui]") {
    const std::vector<ImVec2> sizes{{400.0F, 280.0F}, {600.0F, 360.0F},  {540.0F, 620.0F},
                                    {900.0F, 300.0F}, {1040.0F, 600.0F}, {1600.0F, 940.0F}};
    for (const char* id : {"baccan.eq3", "baccan.voice"}) {
        for (const std::uint32_t preset : {0U, 4U, 6U}) {
            for (const ImVec2 size : sizes) {
                const auto dev = audio::create_builtin_device(id);
                REQUIRE(dev != nullptr);
                dev->activate(kRate, 512);
                REQUIRE(dev->load_preset(preset));
                INFO(id << " preset " << preset << " " << size.x << "x" << size.y);
                Editor editor(*dev, size);
                const int silent = editor.ui.vertices;
                CHECK(editor.fits());
                for (int i = 0; i < 12; ++i) {
                    feed(*dev, 4096);
                    editor.ui.frame();
                }
                INFO("overflow " << editor.overflow_x << " x " << editor.overflow_y);
                CHECK(editor.fits());
                CHECK(editor.ui.vertices > silent); // the audio is drawn
                CHECK(editor.changes.empty());      // drawing alone changes nothing
            }
        }
    }
}

TEST_CASE("Equalizer editor: drag, wheel, double-click and right-click on the curve", "[eq][ui]") {
    Eq eq;
    eq.activate(kRate, 512);
    eq.set_param_normalized(Eq::band_param(2, Eq::BandOn), 1.0F); // band 3: bell at 350 Hz
    Editor editor(eq);
    const ImRect plot = editor.plot("##eq_plot");
    REQUIRE(plot.GetWidth() > 900.0F);
    REQUIRE(plot.GetHeight() > 250.0F);
    editor.changes.clear();
    const auto pos = [&](float hz, float db) { return at(plot, hz, db, 12.0F, -12.0F); };

    // A click only selects.
    editor.ui.click(pos(350.0F, 0.0F));
    CHECK(editor.changes.empty());

    // Drag: frequency and gain, as grouped gesture changes.
    editor.ui.drag(pos(350.0F, 0.0F), pos(1200.0F, 6.0F));
    REQUIRE_FALSE(editor.changes.empty());
    for (const Change& c : editor.changes) {
        CHECK(c.grouped);
        CHECK(c.gesture);
    }
    CHECK(Eq::band_hz(band(eq, 2, Eq::BandFreq)) == Approx(1200.0F).epsilon(0.03));
    CHECK(Eq::band_gain_db(band(eq, 2, Eq::BandGain)) == Approx(6.0F).margin(0.3F));

    // Wheel over the node: Q.
    const float q = band(eq, 2, Eq::BandQ);
    editor.changes.clear();
    editor.ui.wheel(pos(1200.0F, 6.0F), 3.0F);
    CHECK(band(eq, 2, Eq::BandQ) == Approx(q + 3.0F * 0.04F).margin(1e-4F));
    for (const Change& c : editor.changes) {
        CHECK(c.id == Eq::band_param(2, Eq::BandQ));
    }

    // Double-click on empty space adds the first free band there.
    editor.changes.clear();
    editor.ui.double_click(pos(4000.0F, -5.0F));
    CHECK(band(eq, 0, Eq::BandOn) == 1.0F);
    CHECK(Eq::band_shape(band(eq, 0, Eq::BandType)) == Eq::BandShape::Bell);
    CHECK(Eq::band_hz(band(eq, 0, Eq::BandFreq)) == Approx(4000.0F).epsilon(0.03));
    CHECK(Eq::band_gain_db(band(eq, 0, Eq::BandGain)) == Approx(-5.0F).margin(0.3F));
    REQUIRE_FALSE(editor.labels.empty());
    CHECK(editor.labels.back() == "Add EQ Band");

    // Double-click on a node switches it off.
    editor.ui.double_click(pos(4000.0F, -5.0F));
    CHECK(band(eq, 0, Eq::BandOn) == 0.0F);

    // Dragging a dimmed (off) node switches it on.
    editor.ui.drag(pos(140.0F, 0.0F), pos(200.0F, 4.0F));
    CHECK(band(eq, 1, Eq::BandOn) == 1.0F);
    CHECK(Eq::band_gain_db(band(eq, 1, Eq::BandGain)) == Approx(4.0F).margin(0.3F));

    // The original section: the Mid diamond moves frequency and gain, the Low one only its gain.
    editor.ui.drag(pos(1000.0F, 0.0F), pos(700.0F, -4.0F));
    CHECK(Eq::legacy_mid_hz(eq.get_param_normalized(Eq::MidFreq)) == Approx(700.0F).epsilon(0.03));
    CHECK(Eq::legacy_gain_db(eq.get_param_normalized(Eq::MidGainDb)) == Approx(-4.0F).margin(0.3F));
    editor.ui.drag(pos(70.0F, 0.0F), pos(300.0F, 5.0F));
    CHECK(Eq::legacy_gain_db(eq.get_param_normalized(Eq::LowGainDb)) == Approx(5.0F).margin(0.3F));

    // Delete switches the selected band off, but only while the editor has the keyboard focus.
    const auto press_delete = [&] {
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Delete, true);
        editor.ui.frame();
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Delete, false);
        editor.ui.frames(2);
    };
    editor.ui.click(pos(200.0F, 4.0F)); // select band 2
    const auto editor_only = editor.ui.body;
    editor.ui.body = [&] {
        editor_only();
        ImGui::SetNextWindowPos(ImVec2(1200.0F, 20.0F));
        ImGui::Begin("another panel");
        ImGui::TextUnformatted("focused");
        ImGui::End();
    };
    editor.ui.frames(2);
    editor.ui.click({1210.0F, 45.0F}); // focus the other window
    editor.ui.move(pos(200.0F, 4.0F)); // hovering the curve is not enough
    press_delete();
    CHECK(band(eq, 1, Eq::BandOn) == 1.0F);
    editor.ui.click(pos(200.0F, 4.0F));
    press_delete();
    CHECK(band(eq, 1, Eq::BandOn) == 0.0F);
    editor.ui.body = editor_only;
    editor.ui.drag(pos(140.0F, 0.0F), pos(200.0F, 4.0F)); // on again for the menu

    // Right-click opens the shape menu.
    editor.changes.clear();
    editor.ui.click(pos(200.0F, 4.0F), 1);
    CHECK(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
}

TEST_CASE("Voice editor: handles, stage switches and Listen", "[voice][ui]") {
    Voice voice;
    voice.activate(kRate, 512);
    Editor editor(voice, {1080.0F, 700.0F});
    const ImRect plot = editor.plot("##voice_plot");
    REQUIRE(plot.GetWidth() > 700.0F);
    const auto pos = [&](float hz, float db) { return at(plot, hz, db, 15.0F, -39.0F); };

    // The de-esser handle sits at (frequency, -range): drag it.
    editor.changes.clear();
    editor.ui.drag(pos(6000.0F, -12.0F), pos(7500.0F, -18.0F));
    CHECK(Voice::deess_hz(voice.get_param_normalized(Voice::DeEssFreq)) == Approx(7500.0F).epsilon(0.03));
    CHECK(Voice::deess_range_db(voice.get_param_normalized(Voice::DeEssRange)) == Approx(18.0F).margin(0.6F));
    for (const Change& c : editor.changes) {
        CHECK(c.gesture);
    }
    // Double-click on a handle switches its stage off.
    editor.ui.double_click(pos(7500.0F, -18.0F));
    CHECK(voice.get_param_normalized(Voice::DeEssOn) == 0.0F);

    // The Listen buttons.
    const int listen = Voice::Listen;
    const ImGuiID seed = ImHashData(&listen, sizeof(listen), editor.window_id);
    const ImVec2 sibilance = editor.ui.locate(ImHashStr("Sibilance", 0, seed), editor.area());
    REQUIRE(sibilance.x > 0.0F);
    editor.ui.click(sibilance);
    CHECK(voice.get_param_normalized(Voice::Listen) == 0.5F);

    // A stage button in the lower part toggles the stage.
    const ImGuiWindow* modules = nullptr;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        if (std::strstr(w->Name, "##voice_modules") != nullptr) {
            modules = w;
        }
    }
    REQUIRE(modules != nullptr);
    const ImGuiID gate = ImHashStr("Gate", 0, ImHashStr("Gate", 0, modules->ID));
    const ImVec2 button = editor.ui.locate(gate, modules->Rect());
    REQUIRE(button.x > 0.0F);
    editor.ui.click(button);
    CHECK(voice.get_param_normalized(Voice::GateOn) == 1.0F);
}

TEST_CASE("Through the host a whole drag is one undo step, and undo restores it", "[eq][voice][ui]") {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    const std::uint32_t track = bus.model().tracks.front().track_id;
    REQUIRE(bus.load_device(track, 0, "baccan.eq3"));
    REQUIRE(bus.set_device_param(track, 0, Eq::band_param(2, Eq::BandOn), 1.0F));
    bus.break_coalescing();

    ui::panels::PluginEditors editors(engine, bus);
    editors.open(track, 0);
    REQUIRE(editors.is_open(track, 0));
    Ui ui;
    ui.body = [&editors] { editors.draw(); };
    ui.frames(4);
    const std::string title = "###editor_" + std::to_string(track) + "_1";
    ImGuiWindow* frame_window = ImGui::FindWindowByName(title.c_str());
    REQUIRE(frame_window != nullptr);
    // Under the editor frame's header (presets, A/B, bypass), the editor is the window's body.
    ImGuiWindow* window = nullptr;
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        if (w->ParentWindow == frame_window && std::strstr(w->Name, "##editor_body") != nullptr) {
            window = w;
        }
    }
    REQUIRE(window != nullptr);
    const ImRect plot = ui.rect_of(ImHashStr("##eq_plot", 0, window->ID), window->Rect());
    REQUIRE(plot.GetWidth() > 600.0F);
    const auto pos = [&](float hz, float db) { return at(plot, hz, db, 12.0F, -12.0F); };
    const auto* device = dynamic_cast<const Eq*>(engine.graph().find_strip(track)->insert(0));
    REQUIRE(device != nullptr);

    const std::size_t before = bus.undo_count();
    ui.drag(pos(350.0F, 0.0F), pos(2000.0F, -8.0F), 100);
    CHECK(bus.undo_count() == before + 1); // 100 frames, two parameters: one step
    CHECK(std::string(bus.undo_description()) == "Move EQ Band");
    CHECK(Eq::band_hz(band(*device, 2, Eq::BandFreq)) == Approx(2000.0F).epsilon(0.03));
    CHECK(Eq::band_gain_db(band(*device, 2, Eq::BandGain)) == Approx(-8.0F).margin(0.3F));

    // A second drag is a second step.
    ui.drag(pos(2000.0F, -8.0F), pos(2000.0F, 3.0F), 10);
    CHECK(bus.undo_count() == before + 2);
    REQUIRE(bus.undo());
    CHECK(Eq::band_gain_db(band(*device, 2, Eq::BandGain)) == Approx(-8.0F).margin(0.3F));
    REQUIRE(bus.undo());
    CHECK(Eq::band_hz(band(*device, 2, Eq::BandFreq)) == Approx(350.0F).epsilon(0.01));
    CHECK(Eq::band_gain_db(band(*device, 2, Eq::BandGain)) == Approx(0.0F).margin(0.01F));

    // The editor closes when its device goes away.
    REQUIRE(bus.load_device(track, 0, ""));
    ui.frames(2);
    CHECK_FALSE(editors.is_open(track, 0));
}

TEST_CASE("Bus Compressor editor: fits from a narrow Inspector to a wide window, threshold drags on the curve",
          "[compressor][ui]") {
    using Comp = fx::BaccanCompressor;
    // windows (the cards fill the height) in three, two and one column
    for (const ImVec2 size : {ImVec2(1100.0F, 620.0F), ImVec2(700.0F, 640.0F), ImVec2(420.0F, 900.0F)}) {
        const auto dev = audio::create_builtin_device("baccan.compressor");
        REQUIRE(dev != nullptr);
        dev->activate(kRate, 512);
        INFO(size.x << "x" << size.y);
        Editor editor(*dev, size);
        for (int i = 0; i < 6; ++i) {
            feed(*dev, 4096);
            editor.ui.frame();
        }
        CHECK(editor.overflow_x <= 0.5F);
        const ImRect curve = editor.plot("##transfer");
        REQUIRE(curve.GetWidth() > 100.0F);
        CHECK(curve.Max.x <= size.x);
        CHECK(curve.Max.y <= size.y);
        const ImVec2 history = editor.ui.locate(ImHashStr("##history", 0, editor.window_id), editor.area());
        CHECK(history.x > 0.0F);

        // The knee sits at the threshold (no makeup: output = input there); drag it 12 dB to the right.
        const float thr = Comp::threshold_db_for(dev->get_param_normalized(Comp::ThresholdDb));
        const float side = curve.GetWidth();
        const auto px = [&](float db) { return curve.Min.x + (db + 60.0F) / 66.0F * side; };
        const auto py = [&](float db) { return curve.Max.y - (db + 60.0F) / 66.0F * side; };
        editor.changes.clear();
        editor.ui.drag(ImVec2(px(thr), py(thr)), ImVec2(px(thr + 12.0F), py(thr)), 10);
        REQUIRE_FALSE(editor.changes.empty());
        CHECK(editor.changes.back().id == Comp::ThresholdDb);
        CHECK(Comp::threshold_db_for(editor.changes.back().value) == Approx(thr + 12.0F).margin(1.0F));
        // A press away from the handles changes nothing.
        editor.changes.clear();
        editor.ui.drag(ImVec2(px(-50.0F), py(-10.0F)), ImVec2(px(-40.0F), py(-10.0F)), 5);
        CHECK(editor.changes.empty());
    }
}

namespace {

/// The id of a parameter slider (param_slider: PushID(param), "##v") in a window.
ImGuiID slider_id(ImGuiID window_id, std::uint32_t param) {
    const int key = static_cast<int>(param);
    return ImHashStr("##v", 0, ImHashData(&key, sizeof key, window_id));
}

} // namespace

TEST_CASE("Limiter editor: fits from a narrow Inspector to a wide window; the ceiling drags on the history",
          "[limiter][ui]") {
    using Lim = fx::BaccanLimiter;
    for (const ImVec2 size : {ImVec2(1100.0F, 620.0F), ImVec2(700.0F, 640.0F), ImVec2(420.0F, 900.0F)}) {
        const auto dev = audio::create_builtin_device("baccan.limiter");
        REQUIRE(dev != nullptr);
        dev->activate(kRate, 512);
        dev->set_param_normalized(Lim::InputGain, Lim::input_gain_normalized(12.0F)); // into the ceiling
        INFO(size.x << "x" << size.y);
        Editor editor(*dev, size);
        for (int i = 0; i < 6; ++i) {
            feed(*dev, 4096);
            editor.ui.frame();
        }
        CHECK(editor.overflow_x <= 0.5F);
        CHECK(editor.ui.vertices > 0);
        // the history is the leftmost card in every layout: look for it in the left part (its height
        // is what matters below)
        const ImRect history = editor.ui.rect_of(ImHashStr("##history", 0, editor.window_id),
                                                 ImRect(0.0F, 0.0F, 0.4F * size.x, size.y));
        REQUIRE(history.GetWidth() > 100.0F);
        CHECK(history.Max.x <= size.x);
        const ImGuiID closeup_id = ImHashStr("##closeup", 0, editor.window_id);
        const ImVec2 in_closeup = editor.ui.locate(closeup_id, editor.area());
        REQUIRE(in_closeup.x > 0.0F);
        const ImRect closeup = editor.ui.rect_of(
            closeup_id, ImRect(in_closeup.x - 0.45F * size.x, 0.0F, in_closeup.x + 0.55F * size.x, size.y));
        REQUIRE(closeup.GetWidth() > 100.0F);
        CHECK(closeup.Max.x <= size.x);
        CHECK(closeup.Max.y <= size.y);
        // the controls are in view: the ceiling slider and the over lamp
        const ImVec2 ceiling = editor.ui.locate(slider_id(editor.window_id, Lim::Ceiling), editor.area());
        CHECK(ceiling.x > 0.0F);
        const ImVec2 lamp = editor.ui.locate(ImHashStr("##over", 0, editor.window_id), editor.area());
        CHECK(lamp.x > 0.0F);
        CHECK(lamp.y < size.y);
        // the limiter really reduced, and the readings say the ceiling held
        dev->pump_analysis();
        const auto& r = static_cast<const Lim&>(*dev).analyzer().readings();
        CHECK(r.max_reduction_db < -3.0F);
        CHECK(r.overs == 0U);

        // Drag the ceiling line 6 dB down (the level lane spans +12..-36 dB under the reduction lane).
        const float h = history.GetHeight();
        const float gr_h = std::clamp(h * 0.28F, 20.0F, 64.0F);
        const float top = history.Min.y + gr_h + 5.0F;
        const float lane = history.Max.y - top;
        const auto y_of = [&](float db) { return top + (12.0F - db) / 48.0F * lane; };
        const float x = history.Min.x + 0.3F * history.GetWidth();
        editor.changes.clear();
        editor.ui.drag(ImVec2(x, y_of(-1.0F)), ImVec2(x, y_of(-7.0F)), 10);
        REQUIRE_FALSE(editor.changes.empty());
        CHECK(editor.changes.back().id == Lim::Ceiling);
        CHECK(Lim::ceiling_db_for(editor.changes.back().value) == Approx(-7.0F).margin(0.6F));
        // A press away from the line changes nothing.
        editor.changes.clear();
        editor.ui.drag(ImVec2(x, y_of(-30.0F)), ImVec2(x, y_of(-20.0F)), 5);
        CHECK(editor.changes.empty());
    }
}

TEST_CASE("Limiter editor: in an Inspector of any width the cards and the controls stay in view", "[limiter][ui]") {
    using Lim = fx::BaccanLimiter;
    for (const float width : {260.0F, 340.0F, 480.0F, 720.0F}) {
        INFO("width " << width);
        const auto dev = audio::create_builtin_device("baccan.limiter");
        dev->activate(kRate, 512);
        dev->set_param_normalized(Lim::InputGain, Lim::input_gain_normalized(9.0F));
        Ui ui;
        float overflow = 0.0F;
        ImGuiID window_id = 0;
        float bottom = 0.0F;
        ui.body = [&] {
            ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
            ImGui::SetNextWindowSize(ImVec2(width, 1000.0F));
            ImGui::Begin("inspector", nullptr, ImGuiWindowFlags_NoScrollbar);
            // as the Inspector draws it: a width, no height (device_panel.cpp)
            (void)fx::draw_analyzer_editor(*dev, ImVec2(ImGui::GetContentRegionAvail().x, 0.0F),
                                           [&](std::uint32_t id, float v) { dev->set_param_normalized(id, v); });
            overflow = ImGui::GetCurrentWindow()->DC.CursorMaxPos.x - ImGui::GetCurrentWindow()->InnerRect.Max.x;
            bottom = ImGui::GetCurrentWindow()->DC.CursorMaxPos.y;
            window_id = ImGui::GetCurrentWindow()->ID;
            ImGui::End();
        };
        for (int i = 0; i < 4; ++i) {
            feed(*dev, 4096);
            ui.frame();
        }
        CHECK(overflow <= 0.5F);
        CHECK(bottom < 1000.0F);
        const ImRect area(0.0F, 0.0F, width, 1000.0F);
        for (const std::uint32_t p : {Lim::InputGain, Lim::Ceiling, Lim::Lookahead}) {
            const ImVec2 at = ui.locate(slider_id(window_id, p), area);
            INFO("parameter " << p);
            CHECK(at.x > 0.0F);
            CHECK(at.x < width);
        }
        CHECK(ui.locate(ImHashStr("##closeup", 0, window_id), area).x > 0.0F);
        CHECK(ui.locate(ImHashStr("##over", 0, window_id), area).x > 0.0F);
    }
}

TEST_CASE("Editor frame: bypass and A/B stay in view and act through the CommandBus", "[frame][ui]") {
    audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    bus.set_change_listener([&engine](const core::ProjectModel& p) { engine.sync_from_project(p); });
    engine.sync_from_project(bus.model());
    const std::uint32_t track = bus.model().tracks.front().track_id;
    REQUIRE(bus.load_device(track, 0, "baccan.compressor"));
    ui::panels::EditorFrame frame(engine, bus);
    for (const float width : {260.0F, 420.0F, 900.0F}) {
        INFO("width " << width);
        Ui ui;
        ImGuiID bypass = 0;
        ImGuiID letter_b = 0;
        ImRect window_rect;
        float overflow = 0.0F;
        ui.body = [&] {
            ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
            ImGui::SetNextWindowSize(ImVec2(width, 200.0F));
            ImGui::Begin("inspector", nullptr, ImGuiWindowFlags_NoScrollbar);
            audio::AudioDevice* dev = engine.graph().find_strip(track)->insert(0);
            (void)frame.draw_header(track, 0, *dev, ui::panels::EditorFrame::Place::Inspector, false, true);
            ImGui::PushID("editor_frame");
            ImGui::PushID(static_cast<int>(track));
            ImGui::PushID(0);
            ImGui::PushID("bypass");
            bypass = ImGui::GetID("##icon");
            ImGui::PopID();
            ImGui::PushID("B");
            letter_b = ImGui::GetID("##pill");
            ImGui::PopID();
            ImGui::PopID();
            ImGui::PopID();
            ImGui::PopID();
            window_rect = ImGui::GetCurrentWindow()->Rect();
            overflow = ImGui::GetCurrentWindow()->DC.CursorMaxPos.x - ImGui::GetCurrentWindow()->InnerRect.Max.x;
            ImGui::End();
        };
        ui.frames(3);
        CHECK(overflow <= 0.5F);
        const bool was = bus.model().find_track(track)->inserts[0]->bypassed;
        const ImVec2 at = ui.locate(bypass, window_rect);
        REQUIRE(at.x > 0.0F);
        CHECK(at.x < width);
        ui.click(at);
        CHECK(bus.model().find_track(track)->inserts[0]->bypassed == !was);
        CHECK(engine.graph().find_strip(track)->is_insert_bypassed(0) == !was);
        const ImVec2 b = ui.locate(letter_b, window_rect);
        REQUIRE(b.x > 0.0F);
        const char before = bus.model().find_track(track)->inserts[0]->compare_slot;
        ui.click(b);
        if (before == 'A') {
            CHECK(bus.model().find_track(track)->inserts[0]->compare_slot == 'B');
        } else {
            CHECK(bus.model().find_track(track)->inserts[0]->compare_slot == 'B'); // B again: no switch
        }
    }
    REQUIRE(bus.undo()); // the last bypass click
}

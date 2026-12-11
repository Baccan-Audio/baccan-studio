// M26 analyzer editors driven headless (a Dear ImGui context with no window or renderer, synthetic
// input): every editor fits its window from the smallest size to a large one, and the mouse
// gestures (wheel zoom, pan, buttons) write the parameters they should.
#include "baccan_fx/analyzer_ui.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <cmath>
#include <numbers>
#include <string_view>
#include <vector>

using namespace baccan;
using Catch::Approx;

namespace {

constexpr double kRate = 48000.0;

void feed(audio::AudioDevice& dev, std::size_t frames, float amplitude = 0.6F) {
    std::vector<float> l(512);
    std::vector<float> r(512);
    std::vector<float> out_l(512);
    std::vector<float> out_r(512);
    static std::size_t t = 0;
    for (std::size_t done = 0; done < frames; done += 512) {
        for (std::size_t i = 0; i < 512; ++i, ++t) {
            const double s = static_cast<double>(t) / kRate;
            l[i] = amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * 220.0 * s));
            r[i] = amplitude * static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 220.0 * s + 0.8) +
                                                  0.3 * std::sin(2.0 * std::numbers::pi * 3100.0 * s));
        }
        audio::ProcessContext ctx{};
        ctx.nframes = 512;
        ctx.sample_rate = kRate;
        ctx.in_l = l.data();
        ctx.in_r = r.data();
        ctx.out_l = out_l.data();
        ctx.out_r = out_r.data();
        dev.process(ctx);
    }
}

struct Change {
    std::uint32_t id;
    float value;
};

class Editor {
public:
    explicit Editor(audio::AudioDevice& dev, ImVec2 size = {960.0F, 480.0F})
        : dev_(dev)
        , size_(size) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1700.0F, 1000.0F);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.Fonts->AddFontDefault();
        frames(3);
    }
    Editor(const Editor&) = delete;
    Editor& operator=(const Editor&) = delete;
    ~Editor() { ImGui::DestroyContext(); }

    void frame() {
        ImGuiIO& io = ImGui::GetIO();
        io.DeltaTime = 1.0F / 60.0F;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0F, 0.0F));
        ImGui::SetNextWindowSize(size_);
        ImGui::Begin("editor", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const bool known = fx::draw_analyzer_editor(dev_, ImGui::GetContentRegionAvail(), [this](std::uint32_t id, float v) {
            changes.push_back({id, v});
            dev_.set_param_normalized(id, v);
        });
        CHECK(known);
        const ImGuiWindow* window = ImGui::GetCurrentWindow();
        overflow_x_ = window->DC.CursorMaxPos.x - window->InnerRect.Max.x;
        overflow_y_ = window->DC.CursorMaxPos.y - window->InnerRect.Max.y;
        window_id_ = window->ID;
        ImGui::End();
        ImGui::Render();
        vertices = ImGui::GetDrawData()->TotalVtxCount;
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            frame();
        }
    }
    [[nodiscard]] bool fits() const { return overflow_x_ <= 0.5F && overflow_y_ <= 0.5F; }
    [[nodiscard]] float overflow_x() const { return overflow_x_; }
    [[nodiscard]] float overflow_y() const { return overflow_y_; }

    void move(ImVec2 p) {
        ImGui::GetIO().AddMousePosEvent(p.x, p.y);
        frames(2);
    }
    void click(ImVec2 p) {
        move(p);
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        frame();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        frames(2);
    }
    /// The id of a button `label`, optionally inside the PushID of a parameter.
    [[nodiscard]] ImGuiID id_of(const char* label, int param = -1) const {
        const ImGuiID seed = param < 0 ? window_id_ : ImHashData(&param, sizeof(param), window_id_);
        return ImHashStr(label, 0, seed);
    }
    /// Scans the window for the item with this id; its centre-ish point, or (-1, -1).
    ImVec2 locate(ImGuiID id) {
        for (float y = 20.0F; y < size_.y; y += 6.0F) {
            for (float x = 8.0F; x < size_.x; x += 9.0F) {
                ImGui::GetIO().AddMousePosEvent(x, y);
                frames(2);
                if (ImGui::GetCurrentContext()->HoveredIdPreviousFrame == id) {
                    return {x + 2.0F, y + 2.0F};
                }
            }
        }
        return {-1.0F, -1.0F};
    }

    std::vector<Change> changes;
    int vertices = 0;

private:
    audio::AudioDevice& dev_;
    ImVec2 size_;
    float overflow_x_ = 0.0F;
    float overflow_y_ = 0.0F;
    ImGuiID window_id_ = 0;
};

} // namespace

TEST_CASE("Analyzer editors fit every window size, with and without audio", "[m26][analyzer][ui]") {
    struct Variant {
        const char* device;
        std::vector<Change> params;
    };
    const std::vector<Variant> variants{
        {"baccan.spectrum", {}},
        {"baccan.spectrum", {{fx::BaccanSpectrum::View, 0.5F}}},
        {"baccan.spectrum", {{fx::BaccanSpectrum::View, 1.0F}}},
        {"baccan.scope", {}},
        {"baccan.scope", {{fx::BaccanScope::Mode, 0.5F}, {fx::BaccanScope::Freeze, 1.0F}}},
        {"baccan.scope", {{fx::BaccanScope::Mode, 1.0F}}},
        {"baccan.scope", {{fx::BaccanScope::Mode, 1.0F}, {fx::BaccanScope::Freeze, 1.0F}}},
        {"baccan.vectorscope", {}},
        {"baccan.vectorscope", {{fx::BaccanVectorscope::View, 1.0F}, {fx::BaccanVectorscope::AutoGain, 1.0F}}},
        {"baccan.meter", {}},
        {"baccan.visualizer", {}},
        {"baccan.visualizer", {{fx::BaccanVisualizer::Style, 1.0F / 3.0F}, {fx::BaccanVisualizer::Background, 2.0F / 3.0F}}},
        {"baccan.visualizer", {{fx::BaccanVisualizer::Style, 2.0F / 3.0F}, {fx::BaccanVisualizer::Background, 1.0F}}},
        {"baccan.visualizer", {{fx::BaccanVisualizer::Style, 1.0F}}},
    };
    const std::vector<ImVec2> sizes{{400.0F, 280.0F}, {600.0F, 360.0F}, {540.0F, 620.0F}, {900.0F, 300.0F},
                                    {1600.0F, 940.0F}};
    for (const Variant& variant : variants) {
        for (const ImVec2 size : sizes) {
            const auto dev = audio::create_builtin_device(variant.device);
            REQUIRE(dev != nullptr);
            dev->activate(kRate, 512);
            for (const Change& c : variant.params) {
                dev->set_param_normalized(c.id, c.value);
            }
            INFO(variant.device << " " << size.x << "x" << size.y << " variant " << (&variant - variants.data()));
            Editor editor(*dev, size);
            editor.frames(2);
            const int silent = editor.vertices;
            CHECK(editor.fits());
            for (int i = 0; i < 12; ++i) {
                feed(*dev, 4096);
                dev->pump_analysis();
                editor.frame();
            }
            INFO("overflow " << editor.overflow_x() << " x " << editor.overflow_y());
            CHECK(editor.fits());
            if (std::string_view(variant.device) != "baccan.visualizer") {
                CHECK(editor.vertices > silent); // the audio is drawn
            } else {
                CHECK(silent > 100); // the visualizer draws the same shapes, still, in silence
            }
            CHECK(editor.changes.empty());   // drawing alone changes nothing
        }
    }
}

TEST_CASE("Scope editor: the wheel zooms, dragging pans a frozen signal", "[m26][analyzer][ui]") {
    fx::BaccanScope scope;
    scope.activate(kRate, 512);
    feed(scope, 96000);
    Editor editor(scope, {960.0F, 520.0F});
    const ImVec2 plot{480.0F, 260.0F};
    editor.move(plot);
    REQUIRE(editor.changes.empty());
    const float time = scope.get_param_normalized(fx::BaccanScope::Time);
    ImGui::GetIO().AddMouseWheelEvent(0.0F, 1.0F); // up: zoom in
    editor.frames(2);
    CHECK(fx::BaccanScope::time_ms_for(scope.get_param_normalized(fx::BaccanScope::Time)) ==
          Approx(fx::BaccanScope::time_ms_for(time) * 0.8F).margin(0.01F));
    ImGui::GetIO().AddMouseWheelEvent(0.0F, -1.0F);
    editor.frames(2);
    CHECK(scope.get_param_normalized(fx::BaccanScope::Time) == Approx(time).margin(1e-4));
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
    editor.frame();
    ImGui::GetIO().AddMouseWheelEvent(0.0F, 3.0F);
    editor.frames(2);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
    editor.frame();
    CHECK(fx::BaccanScope::gain_db_for(scope.get_param_normalized(fx::BaccanScope::Gain)) == Approx(6.0F).margin(0.01F));

    // a live view does not pan
    editor.changes.clear();
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    editor.frame();
    editor.move({600.0F, 260.0F});
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    editor.frames(2);
    CHECK(editor.changes.empty());

    // the Freeze button, then drag to the right: earlier signal comes into view
    const ImVec2 freeze = editor.locate(editor.id_of("Freeze", fx::BaccanScope::Freeze));
    REQUIRE(freeze.x > 0.0F);
    editor.click(freeze);
    REQUIRE(scope.get_param_normalized(fx::BaccanScope::Freeze) == 1.0F);
    REQUIRE(scope.capture().valid());
    const std::size_t window = fx::BaccanScope::window_frames(kRate, scope.get_param_normalized(fx::BaccanScope::Time));
    const auto start = [&] {
        return fx::BaccanScope::view_start(scope.capture().size(), window,
                                           scope.get_param_normalized(fx::BaccanScope::Position));
    };
    const std::size_t newest = start();
    editor.move({300.0F, 260.0F});
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    editor.frames(2);
    editor.move({500.0F, 260.0F});
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    editor.frames(2);
    CHECK(start() < newest);
    // 200 of ~915 pixels: about a fifth of the window
    const double moved = static_cast<double>(newest - start());
    CHECK(moved > 0.15 * static_cast<double>(window));
    CHECK(moved < 0.30 * static_cast<double>(window));

    // live again, then a new freeze: back on the newest signal, not where the last one was panned
    const ImVec2 frozen = editor.locate(editor.id_of("Frozen", fx::BaccanScope::Freeze));
    REQUIRE(frozen.x > 0.0F);
    editor.click(frozen);
    REQUIRE(scope.get_param_normalized(fx::BaccanScope::Freeze) == 0.0F);
    CHECK(scope.get_param_normalized(fx::BaccanScope::Position) < 1.0F); // unfreezing writes no pan
    const ImVec2 again = editor.locate(editor.id_of("Freeze", fx::BaccanScope::Freeze));
    REQUIRE(again.x > 0.0F);
    editor.changes.clear();
    editor.click(again);
    CHECK(scope.get_param_normalized(fx::BaccanScope::Freeze) == 1.0F);
    CHECK(scope.get_param_normalized(fx::BaccanScope::Position) == 1.0F);
    REQUIRE(editor.changes.size() == 2);
    CHECK(editor.changes.back().id == fx::BaccanScope::Freeze); // undone first
}

TEST_CASE("Editor buttons: view modes, spectrogram view and the meter reset", "[m26][analyzer][ui]") {
    {
        fx::BaccanSpectrum spectrum;
        spectrum.activate(kRate, 512);
        Editor editor(spectrum);
        const ImVec2 button = editor.locate(editor.id_of("Spectrogram", fx::BaccanSpectrum::View));
        REQUIRE(button.x > 0.0F);
        editor.click(button);
        CHECK(spectrum.get_param_normalized(fx::BaccanSpectrum::View) == 0.5F);
        feed(spectrum, 48000);
        editor.frames(2);
        CHECK(spectrum.spectrogram().columns() > 0);
    }
    {
        fx::BaccanVectorscope vectorscope;
        vectorscope.activate(kRate, 512);
        Editor editor(vectorscope);
        const ImVec2 polar = editor.locate(editor.id_of("Polar", fx::BaccanVectorscope::View));
        REQUIRE(polar.x > 0.0F);
        editor.click(polar);
        CHECK(vectorscope.get_param_normalized(fx::BaccanVectorscope::View) == 1.0F);
    }
    {
        fx::BaccanMeter meter;
        meter.activate(kRate, 512);
        Editor editor(meter, {520.0F, 400.0F});
        feed(meter, 9600);
        editor.frames(2);
        REQUIRE(meter.analyzer().channel(0).max_peak > 0.5);
        const ImVec2 reset = editor.locate(editor.id_of("Reset"));
        REQUIRE(reset.x > 0.0F);
        editor.click(reset);
        CHECK(meter.analyzer().channel(0).max_peak == 0.0);
        CHECK(editor.changes.empty()); // not a project change
    }
}

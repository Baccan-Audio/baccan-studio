// The activity indicator (docs/ACTIVITY.md): a Dear ImGui context with no window or renderer, a
// main menu bar like the application's, jobs in the registry and synthetic mouse input. Hovering
// opens the list of every job; its Cancel button stops the job; moving away closes it.
#include "ui/activity_indicator.hpp"

#include "core/job_registry.hpp"

#include <catch2/catch_test_macros.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <atomic>
#include <string>
#include <vector>

using baccan::core::JobRegistry;

namespace {

class IndicatorHarness {
public:
    baccan::ui::ActivityIndicator indicator;
    ImVec2 pill_min{};
    ImVec2 pill_max{};

    IndicatorHarness() {
        JobRegistry::global().clear();
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1400.0F, 700.0F);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        io.Fonts->AddFontDefault();
    }
    IndicatorHarness(const IndicatorHarness&) = delete;
    IndicatorHarness& operator=(const IndicatorHarness&) = delete;
    ~IndicatorHarness() {
        ImGui::DestroyContext();
        JobRegistry::global().clear();
    }

    /// One frame: the menu bar with the indicator ending 300 px from the right edge.
    void frame() {
        ImGuiIO& io = ImGui::GetIO();
        io.DeltaTime = 1.0F / 60.0F;
        ImGui::NewFrame();
        if (ImGui::BeginMainMenuBar()) {
            if (ImGui::BeginMenu("File")) {
                ImGui::EndMenu();
            }
            indicator.draw_in_menu_bar(ImGui::GetWindowWidth() - 300.0F);
            if (ImGui::GetCurrentContext()->LastItemData.ID == ImGui::GetID("##activity_indicator")) {
                pill_min = ImGui::GetItemRectMin();
                pill_max = ImGui::GetItemRectMax();
            }
            ImGui::EndMainMenuBar();
        }
        ImGui::Render();
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            frame();
        }
    }
    void move_to(ImVec2 p) {
        ImGui::GetIO().AddMousePosEvent(p.x, p.y);
        frames(2);
    }
    void click_at(ImVec2 p) {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMousePosEvent(p.x, p.y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frames(2);
    }
    [[nodiscard]] static ImGuiWindow* list_window() {
        ImGuiWindow* w = ImGui::FindWindowByName("Background activity##activity_list");
        return w != nullptr && w->Active ? w : nullptr;
    }
    [[nodiscard]] ImVec2 pill_center() const {
        return ImVec2((pill_min.x + pill_max.x) * 0.5F, (pill_min.y + pill_max.y) * 0.5F);
    }
};

} // namespace

TEST_CASE("The activity indicator is absent while idle and names one job", "[ui][activity]") {
    IndicatorHarness h;
    h.frames(2);
    CHECK(h.indicator.width() == 0.0F);
    CHECK(h.pill_max.x == 0.0F); // nothing drawn

    auto job = JobRegistry::global().start("project_save", "Saving project", "Song.baccan");
    h.frames(2);
    CHECK(h.indicator.width() > 0.0F);
    CHECK(h.pill_max.x > h.pill_min.x);
    // It ends where it was asked to (left of the title and GPU text).
    CHECK(h.pill_max.x <= ImGui::GetIO().DisplaySize.x - 300.0F + 1.0F);
    CHECK(baccan::ui::activity_needs_redraw());
    job.finish();
}

TEST_CASE("Hovering the indicator lists every job; Cancel stops one; leaving closes the list", "[ui][activity]") {
    IndicatorHarness h;
    std::atomic<bool> stop{false};
    auto scan = JobRegistry::global().start("plugin_scan", "Scanning plugins", "Kontakt 8.vst3",
                                            [&stop] { stop = true; });
    scan.set_progress(0.3F);
    std::vector<JobRegistry::Job> others;
    for (int i = 0; i < 11; ++i) { // ten or more: the list scrolls instead of growing off screen
        others.push_back(JobRegistry::global().start("x", "Job " + std::to_string(i)));
    }
    h.frames(2);
    REQUIRE(h.pill_max.x > h.pill_min.x);
    CHECK(IndicatorHarness::list_window() == nullptr);

    h.move_to(h.pill_center());
    CHECK(h.indicator.list_open());
    ImGuiWindow* list = IndicatorHarness::list_window();
    REQUIRE(list != nullptr);
    CHECK(list->Pos.y >= h.pill_max.y); // below the indicator
    CHECK(list->Size.y < ImGui::GetIO().DisplaySize.y * 0.8F);

    // The first row is the scan (oldest first); its Cancel button sits at the right of the row.
    ImGuiWindow* rows = nullptr;
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        if (w->ParentWindow == list && w->Active) {
            rows = w;
        }
    }
    REQUIRE(rows != nullptr);
    // Find the button by scanning the first row for the point where an item is hovered (the only
    // one a row has; the scroll bar at the far right is left out).
    ImVec2 found{-1.0F, -1.0F};
    for (float y = rows->Pos.y + 2.0F; y < rows->Pos.y + 30.0F && found.x < 0.0F; y += 3.0F) {
        for (float x = rows->Pos.x + rows->Size.x - 24.0F; x > rows->Pos.x + rows->Size.x * 0.5F && found.x < 0.0F; x -= 5.0F) {
            ImGui::GetIO().AddMousePosEvent(x, y);
            h.frame();
            const ImGuiContext& g = *ImGui::GetCurrentContext();
            if (g.HoveredId != 0 && g.HoveredWindow == rows) {
                found = ImVec2(x, y);
            }
        }
    }
    REQUIRE(found.x >= 0.0F);
    CHECK(h.indicator.list_open()); // moving over the list keeps it open
    h.click_at(found);
    CHECK(stop.load());
    CHECK(scan.cancel_requested());

    // Away from both: closes after a short delay.
    ImGui::GetIO().AddMousePosEvent(10.0F, 600.0F);
    for (int i = 0; i < 40; ++i) {
        h.frame();
    }
    CHECK_FALSE(h.indicator.list_open());
    CHECK(IndicatorHarness::list_window() == nullptr);
    scan.cancelled();
}

TEST_CASE("A pinned list stays open (screenshots)", "[ui][activity]") {
    IndicatorHarness h;
    auto job = JobRegistry::global().start("export_audio", "Exporting audio", "Mix.flac");
    h.indicator.set_list_pinned(true);
    h.frames(3);
    CHECK(h.indicator.list_open());
    CHECK(IndicatorHarness::list_window() != nullptr);
    job.finish();
}

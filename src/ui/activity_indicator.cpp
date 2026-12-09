#include "ui/activity_indicator.hpp"

#include "core/job_registry.hpp"
#include "ui/theme.hpp"

#include <SDL3/SDL.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace baccan::ui {

namespace {

using Registry = core::JobRegistry;
constexpr float kPi = std::numbers::pi_v<float>;
constexpr double kCloseDelayS = 0.3; ///< the list stays this long after the mouse leaves

ImU32 scale_alpha(ImU32 color, float alpha) {
    const auto a = static_cast<float>((color >> IM_COL32_A_SHIFT) & 0xFFU) * std::clamp(alpha, 0.0F, 1.0F);
    return (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(a) << IM_COL32_A_SHIFT);
}

void spinner_at(ImDrawList* dl, ImVec2 center, float radius, ImU32 color, float thickness) {
    const auto t = static_cast<float>(ImGui::GetTime());
    const float start = t * 2.0F * kPi * 0.9F;
    // The arc breathes between a quarter and three quarters of a turn while it spins.
    const float span = kPi * (1.0F + 0.5F * std::sin(t * 2.6F));
    dl->PathArcTo(center, radius, start, start + span, 24);
    dl->PathStroke(color, thickness);
}

void tick_at(ImDrawList* dl, ImVec2 c, float r, ImU32 color, float thickness) {
    dl->AddLine(ImVec2(c.x - r * 0.75F, c.y + r * 0.05F), ImVec2(c.x - r * 0.2F, c.y + r * 0.6F), color, thickness);
    dl->AddLine(ImVec2(c.x - r * 0.2F, c.y + r * 0.6F), ImVec2(c.x + r * 0.8F, c.y - r * 0.6F), color, thickness);
}

void cross_at(ImDrawList* dl, ImVec2 c, float r, ImU32 color, float thickness) {
    const float k = r * 0.6F;
    dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), color, thickness);
    dl->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y - k), color, thickness);
}

/// The state icon of a job: a spinner while it runs, a tick or a cross once it ended.
void state_icon(ImDrawList* dl, ImVec2 center, float radius, Registry::State state, ImU32 running_color) {
    const float th = std::max(1.5F, radius * 0.28F);
    switch (state) {
    case Registry::State::Running:
        spinner_at(dl, center, radius, running_color, th);
        break;
    case Registry::State::Done:
        tick_at(dl, center, radius, tokens().success, th);
        break;
    case Registry::State::Failed:
        cross_at(dl, center, radius, tokens().danger, th);
        break;
    case Registry::State::Cancelled:
        cross_at(dl, center, radius, ImGui::GetColorU32(ImGuiCol_TextDisabled), th);
        break;
    }
}

/// A thin bar: filled to `fraction`, or a band sweeping across it when the progress is unknown.
void progress_line(ImDrawList* dl, ImVec2 min, ImVec2 max, float fraction, ImU32 color) {
    dl->AddRectFilled(min, max, scale_alpha(color, 0.18F), (max.y - min.y) * 0.5F);
    const float w = max.x - min.x;
    if (fraction >= 0.0F) {
        dl->AddRectFilled(min, ImVec2(min.x + w * std::clamp(fraction, 0.0F, 1.0F), max.y), color, (max.y - min.y) * 0.5F);
        return;
    }
    const auto t = static_cast<float>(ImGui::GetTime());
    const float band = w * 0.3F;
    const float phase = std::fmod(t * 0.8F, 1.0F); // left to right, again and again
    const float x0 = min.x - band + (w + band) * phase;
    dl->PushClipRect(min, max, true);
    dl->AddRectFilledMultiColor(ImVec2(x0, min.y), ImVec2(x0 + band * 0.5F, max.y), scale_alpha(color, 0.0F), color, color,
                                scale_alpha(color, 0.0F));
    dl->AddRectFilledMultiColor(ImVec2(x0 + band * 0.5F, min.y), ImVec2(x0 + band, max.y), color, scale_alpha(color, 0.0F),
                                scale_alpha(color, 0.0F), color);
    dl->PopClipRect();
}

std::string fit(const std::string& text, float max_width) {
    if (ImGui::CalcTextSize(text.c_str()).x <= max_width) {
        return text;
    }
    std::string cut = text;
    while (!cut.empty() && ImGui::CalcTextSize((cut + "...").c_str()).x > max_width) {
        cut.pop_back();
        while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0U) == 0x80U) {
            cut.pop_back(); // never half a UTF-8 character
        }
        if (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0U) == 0xC0U) {
            cut.pop_back();
        }
    }
    return cut + "...";
}

std::string duration_text(double seconds) {
    char buf[32];
    if (seconds < 60.0) {
        std::snprintf(buf, sizeof(buf), "%.0f s", std::max(0.0, std::floor(seconds)));
    } else {
        std::snprintf(buf, sizeof(buf), "%d min %02d s", static_cast<int>(seconds) / 60, static_cast<int>(seconds) % 60);
    }
    return buf;
}

/// How visible an ended job still is: it fades out during its last second on screen.
float fade_of(const Registry::Info& j) {
    if (j.state == Registry::State::Running) {
        return 1.0F;
    }
    const double linger = j.state == Registry::State::Failed ? Registry::kFailedLingerS : Registry::kDoneLingerS;
    return static_cast<float>(std::clamp(linger - j.finished_ago_s, 0.0, 1.0));
}

struct Layout {
    float height = 0.0F;
    float pad = 0.0F;
    float icon = 0.0F;
    float text_max = 0.0F;
};

Layout layout() {
    const float fs = ImGui::GetFontSize();
    return {ImGui::GetFrameHeight() - 2.0F, fs * 0.55F, fs * 0.9F, fs * 26.0F};
}

/// The progress shown after the text ("  62%"), or nothing.
std::string percent_text(const core::ActivitySummary& s) {
    if (s.look != core::ActivitySummary::Look::Running || s.running != 1 || s.progress < 0.0F) {
        return {};
    }
    char pct[16];
    std::snprintf(pct, sizeof(pct), "  %d%%", static_cast<int>(std::lround(s.progress * 100.0F)));
    return pct;
}

std::string pill_text(const core::ActivitySummary& s) {
    return s.text + percent_text(s);
}

/// Room kept for the digits the progress does not have yet: the pill does not grow as it counts.
float percent_slack(const core::ActivitySummary& s) {
    const std::string pct = percent_text(s);
    return pct.empty() ? 0.0F : std::max(0.0F, ImGui::CalcTextSize("  100%").x - ImGui::CalcTextSize(pct.c_str()).x);
}

} // namespace

// ---- Shared queues ------------------------------------------------------------------------------

core::BackgroundTasks& background_tasks() {
    static core::BackgroundTasks tasks;
    return tasks;
}

core::AfterFrameQueue& after_frame_queue() {
    static core::AfterFrameQueue queue;
    return queue;
}

namespace {
std::atomic<bool> g_ui_events_enabled{true};
} // namespace

void set_ui_events_enabled(bool enabled) noexcept {
    g_ui_events_enabled.store(enabled, std::memory_order_release);
}

void wake_ui() {
    if (!g_ui_events_enabled.load(std::memory_order_acquire) ||
        SDL_WasInit(SDL_INIT_EVENTS) == 0) {
        return;
    }
    SDL_Event wake{};
    wake.type = SDL_EVENT_USER;
    (void)SDL_PushEvent(&wake); // thread-safe
}

bool activity_needs_redraw() {
    return Registry::global().needs_redraw();
}

void draw_spinner(float radius, ImU32 color) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = std::max(radius * 2.0F, ImGui::GetTextLineHeight());
    ImGui::Dummy(ImVec2(radius * 2.0F, h));
    spinner_at(ImGui::GetWindowDrawList(), ImVec2(p.x + radius, p.y + h * 0.5F), radius * 0.8F,
               color != 0 ? color : tokens().accent, std::max(1.5F, radius * 0.25F));
}

// ---- Indicator ----------------------------------------------------------------------------------

float ActivityIndicator::width() const {
    const auto jobs = Registry::global().snapshot();
    const core::ActivitySummary s = core::summarize_activity(jobs);
    if (s.look == core::ActivitySummary::Look::Idle) {
        return 0.0F;
    }
    const Layout l = layout();
    const float text_w = std::min(ImGui::CalcTextSize(pill_text(s).c_str()).x, l.text_max);
    return l.pad * 2.0F + l.icon + l.pad * 0.7F + text_w + percent_slack(s);
}

void ActivityIndicator::draw_in_menu_bar(float right_x) {
    const auto jobs = Registry::global().snapshot();
    const core::ActivitySummary s = core::summarize_activity(jobs);
    if (s.look == core::ActivitySummary::Look::Idle) {
        list_open_ = false;
        return;
    }
    const Layout l = layout();
    const std::string text = fit(pill_text(s), l.text_max);
    const float w = l.pad * 2.0F + l.icon + l.pad * 0.7F + ImGui::CalcTextSize(text.c_str()).x + percent_slack(s);

    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 2.0F);
    const float x = std::max(ImGui::GetCursorPosX(), right_x - w);
    ImGui::SetCursorPosX(x);
    ImGui::InvisibleButton("##activity_indicator", ImVec2(w, l.height));
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup);
    const ImVec2 box_min = ImGui::GetItemRectMin();
    const ImVec2 box_max = ImGui::GetItemRectMax();

    // Colours: brass while working, amber outline when the window itself waits, green / red after.
    ImU32 tint = tokens().accent;
    float alpha = 1.0F;
    if (s.look == core::ActivitySummary::Look::Done) {
        tint = tokens().success;
    } else if (s.look == core::ActivitySummary::Look::Failed) {
        tint = tokens().danger;
    }
    if (s.running == 0 && !jobs.empty()) {
        float most = 0.0F;
        for (const auto& j : jobs) {
            most = std::max(most, fade_of(j));
        }
        alpha = most;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = l.height * 0.5F;
    dl->AddRectFilled(box_min, box_max, scale_alpha(tint, (hovered ? 0.26F : 0.16F) * alpha), r);
    dl->AddRect(box_min, box_max, scale_alpha(tint, (s.window_waits ? 0.95F : 0.45F) * alpha), r,
                s.window_waits ? 1.6F : 1.0F);
    if (s.look == core::ActivitySummary::Look::Running) {
        // A thin line along the bottom: the single job's progress, or a sweep when it is unknown.
        const float inset = r * 0.9F;
        progress_line(dl, ImVec2(box_min.x + inset, box_max.y - 3.0F), ImVec2(box_max.x - inset, box_max.y - 1.5F),
                      s.running == 1 ? s.progress : -1.0F, scale_alpha(tint, 0.9F));
    }
    const ImVec2 icon_c(box_min.x + l.pad + l.icon * 0.5F, (box_min.y + box_max.y) * 0.5F);
    const Registry::State icon_state = s.look == core::ActivitySummary::Look::Running ? Registry::State::Running
                                       : s.look == core::ActivitySummary::Look::Failed ? Registry::State::Failed
                                                                                       : Registry::State::Done;
    state_icon(dl, icon_c, l.icon * 0.42F, icon_state, scale_alpha(tint, alpha));
    if (s.running > 1) { // a small count badge on the spinner
        char n[8];
        std::snprintf(n, sizeof(n), "%zu", std::min<std::size_t>(s.running, 99));
        const float fs = ImGui::GetFontSize() * 0.62F;
        const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.0F, n);
        dl->AddText(ImGui::GetFont(), fs, ImVec2(icon_c.x - ts.x * 0.5F, icon_c.y - ts.y * 0.5F),
                    ImGui::GetColorU32(ImGuiCol_Text), n);
    }
    const ImVec2 text_pos(icon_c.x + l.icon * 0.5F + l.pad * 0.7F, (box_min.y + box_max.y - ImGui::GetTextLineHeight()) * 0.5F);
    const ImU32 text_col = s.look == core::ActivitySummary::Look::Failed ? scale_alpha(tokens().danger, alpha)
                                                                         : scale_alpha(ImGui::GetColorU32(ImGuiCol_Text), alpha);
    dl->AddText(text_pos, text_col, text.c_str());

    // The list: opens on hover and stays while the mouse is over the indicator or the list.
    if (hovered || pinned_) {
        list_open_ = true;
        left_at_ = -1.0;
    }
    if (list_open_) {
        draw_list(box_min, box_max);
    }
}

void ActivityIndicator::draw_list(const ImVec2& anchor_min, const ImVec2& anchor_max) {
    const auto jobs = Registry::global().snapshot();
    if (jobs.empty()) {
        list_open_ = false;
        return;
    }
    const float fs = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float list_w = fs * 30.0F;
    const float x = std::clamp(anchor_max.x, vp->WorkPos.x + list_w, vp->WorkPos.x + vp->WorkSize.x);
    ImGui::SetNextWindowPos(ImVec2(x, anchor_max.y + fs * 0.35F), ImGuiCond_Always, ImVec2(1.0F, 0.0F));
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::SetNextWindowSize(ImVec2(list_w, 0.0F), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.97F);
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                                        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                                        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, fs * 0.45F);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fs * 0.8F, fs * 0.6F));
    const bool open = ImGui::Begin("Background activity##activity_list", nullptr, kFlags);
    ImGui::PopStyleVar(2);
    if (open) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        std::size_t running = 0;
        for (const auto& j : jobs) {
            running += j.state == Registry::State::Running ? 1U : 0U;
        }
        ImGui::TextUnformatted("Background activity");
        ImGui::SameLine();
        ImGui::TextDisabled(running == 1 ? "1 running" : "%zu running", running);
        ImGui::Separator();
        // As tall as its rows, up to about half the window: ten jobs or a hundred then scroll.
        const float max_h = std::max(fs * 12.0F, vp->WorkSize.y * 0.5F);
        ImGui::SetNextWindowSizeConstraints(ImVec2(0.0F, 0.0F), ImVec2(FLT_MAX, max_h));
        ImGui::BeginChild("##activity_rows", ImVec2(0.0F, 0.0F), ImGuiChildFlags_AutoResizeY);
        for (const auto& j : jobs) {
            ImGui::PushID(static_cast<int>(j.id));
            const float alpha = fade_of(j);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.35F, alpha) * ImGui::GetStyle().Alpha);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 p = ImGui::GetCursorScreenPos();
            state_icon(dl, ImVec2(p.x + fs * 0.5F, p.y + ImGui::GetTextLineHeight() * 0.5F), fs * 0.38F, j.state,
                       j.on_ui_thread ? tokens().accent : ImGui::GetColorU32(ImGuiCol_Text));
            ImGui::Indent(fs * 1.3F);
            ImGui::TextUnformatted(j.label.c_str());
            const float right = ImGui::GetContentRegionAvail().x;
            if (j.cancellable && !j.cancel_requested) {
                ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right - fs * 3.6F + fs * 1.3F));
                if (ImGui::SmallButton("Cancel")) {
                    (void)Registry::global().cancel(j.id);
                }
            } else if (j.cancel_requested && j.state == Registry::State::Running) {
                ImGui::SameLine();
                ImGui::TextDisabled("(cancelling...)");
            }
            if (!j.detail.empty()) {
                ImGui::TextDisabled("%s", fit(j.detail, right).c_str());
            }
            if (j.state == Registry::State::Running) {
                const ImVec2 b = ImGui::GetCursorScreenPos();
                const float bar_w = right - fs * 4.6F;
                progress_line(dl, ImVec2(b.x, b.y + fs * 0.3F), ImVec2(b.x + bar_w, b.y + fs * 0.62F), j.progress,
                              j.on_ui_thread ? tokens().accent : scale_alpha(tokens().accent, 0.85F));
                ImGui::Dummy(ImVec2(bar_w, fs * 0.9F));
                ImGui::SameLine();
                if (j.progress >= 0.0F) {
                    ImGui::TextDisabled("%3d%%  %s", static_cast<int>(std::lround(j.progress * 100.0F)),
                                        duration_text(j.elapsed_s).c_str());
                } else {
                    ImGui::TextDisabled("%s", duration_text(j.elapsed_s).c_str());
                }
                if (j.on_ui_thread) {
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().accent),
                                       "The window waits for it (plugins need this thread)");
                }
            } else {
                const ImU32 col = j.state == Registry::State::Failed ? tokens().danger
                                  : j.state == Registry::State::Done ? tokens().success
                                                                     : ImGui::GetColorU32(ImGuiCol_TextDisabled);
                const std::string outcome = j.message.empty()
                                                ? std::string(j.state == Registry::State::Done ? "Done" : "Ended")
                                                : j.message;
                ImGui::PushStyleColor(ImGuiCol_Text, col);
                ImGui::TextWrapped("%s  (%s)", outcome.c_str(), duration_text(j.elapsed_s).c_str());
                ImGui::PopStyleColor();
            }
            ImGui::Unindent(fs * 1.3F);
            ImGui::PopStyleVar();
            ImGui::Spacing();
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    const bool over_list = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByPopup);
    ImGui::End();
    const bool over_anchor = ImGui::IsMouseHoveringRect(anchor_min, anchor_max, false);
    // The gap between the indicator and the list counts as "over" (the mouse crosses it).
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool in_gap = mouse.y >= anchor_max.y && mouse.y <= anchor_max.y + fs * 0.5F && mouse.x >= anchor_min.x - fs &&
                        mouse.x <= anchor_max.x + fs;
    if (over_list || over_anchor || in_gap || pinned_) {
        left_at_ = -1.0;
    } else if (left_at_ < 0.0) {
        left_at_ = ImGui::GetTime();
    } else if (ImGui::GetTime() - left_at_ > kCloseDelayS) {
        list_open_ = false;
        left_at_ = -1.0;
    }
}

// ---- Preview (screenshots) ----------------------------------------------------------------------

void start_activity_preview_from_env(ActivityIndicator& indicator) {
    const char* count_env = std::getenv("BACCAN_ACTIVITY_PREVIEW");
    if (count_env == nullptr || *count_env == '\0') {
        return;
    }
    const int count = std::clamp(std::atoi(count_env), 0, 100);
    struct Sample {
        const char* kind;
        const char* label;
        const char* detail;
        float progress;
        bool ui;
        bool cancellable;
    };
    static constexpr Sample kSamples[] = {
        {"project_save", "Saving project", "Harbour Lights.baccan", 0.62F, false, false},
        {"plugin_scan", "Scanning plugins", "Kontakt 8.vst3", 0.35F, false, true},
        {"export_audio", "Exporting audio", "Harbour Lights.flac", 0.81F, false, false},
        {"tune_analysis", "Analysing pitch", "Lead vocal", -1.0F, false, false},
        {"plugin_load", "Loading Vital", "Vital.clap", -1.0F, true, false},
        {"audio_edit", "Editing audio", "Normalize: Take 3", 0.18F, false, false},
        {"tempo_stretch", "Stretching to the tempo", "Drum loop 92 bpm", 0.5F, false, false},
        {"player_load", "Loading instrument", "Upright Piano", -1.0F, false, false},
    };
    static std::vector<std::unique_ptr<Registry::Job>> held; // run until the program ends
    for (int i = 0; i < count; ++i) {
        const Sample& s = kSamples[static_cast<std::size_t>(i) % std::size(kSamples)];
        auto job = std::make_unique<Registry::Job>(Registry::global().start(
            s.kind, s.label, s.detail, s.cancellable ? std::function<void()>([] {}) : std::function<void()>{}));
        job->set_progress(s.progress);
        job->set_on_ui_thread(s.ui);
        held.push_back(std::move(job));
    }
    if (const char* open = std::getenv("BACCAN_ACTIVITY_PREVIEW_OPEN"); open != nullptr && *open == '1') {
        indicator.set_list_pinned(true);
    }
}

} // namespace baccan::ui

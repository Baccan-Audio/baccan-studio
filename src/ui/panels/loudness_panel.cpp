#include "ui/panels/loudness_panel.hpp"

#include "ui/fonts.hpp"
#include "ui/kit.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace baccan::ui {

namespace {

constexpr float kFloorLufs = -60.0F;
constexpr double kTargetLufs = -23.0; // EBU R 128

void format_lufs(char* buf, std::size_t size, double v) {
    if (std::isinf(v) || v < -99.0) {
        std::snprintf(buf, size, "-inf");
    } else {
        std::snprintf(buf, size, "%.1f", v);
    }
}

/// Starts a readout's column at a fixed width, so a longer value does not move the next one.
void begin_column(float width) {
    ImGui::BeginGroup();
    const ImVec2 top = ImGui::GetCursorPos();
    ImGui::Dummy(ImVec2(std::min(width, ImGui::GetContentRegionAvail().x), 0.0F));
    ImGui::SetCursorPos(top);
}

void readout(const char* label, double value, const char* unit, float width, bool highlight = false) {
    char text[24];
    format_lufs(text, sizeof text, value);
    begin_column(width);
    ImGui::TextDisabled("%s", label);
    if (highlight) {
        ImGui::PushStyleColor(ImGuiCol_Text, tokens().accent);
    }
    ImGui::PushFont(fonts::strong(), fonts::kReadout);
    ImGui::Text("%s", text);
    ImGui::PopFont();
    if (highlight) {
        ImGui::PopStyleColor();
    }
    ImGui::TextDisabled("%s", unit);
    ImGui::EndGroup();
}

} // namespace

void LoudnessPanel::draw() {
    const audio::MasterAnalysis::Results meter = engine_.master_analysis().results();
    const bool playing = engine_.transport().is_playing();
    if (playing && !was_playing_ && reset_on_play_) {
        engine_.master_analysis().reset_loudness();
        history_.clear();
    }
    was_playing_ = playing;

    const double momentary = meter.momentary;
    const double short_term = meter.short_term;
    const double integrated = meter.integrated;

    const auto now = std::chrono::steady_clock::now();
    if (now - last_sample_ >= std::chrono::milliseconds(100)) {
        last_sample_ = now;
        const auto clamp_lufs = [](double v) { return std::isinf(v) ? kFloorLufs : std::max(kFloorLufs, static_cast<float>(v)); };
        history_.emplace_back(clamp_lufs(momentary), clamp_lufs(short_term));
        while (history_.size() > 600) {
            history_.pop_front();
        }
    }

    const float scale = ImGui::GetStyle().FontScaleDpi;
    // The readouts wrap onto more rows in a narrow panel instead of running past it.
    ImGui::PushFont(fonts::strong(), fonts::kReadout);
    const float value_w = ImGui::CalcTextSize("-00.0").x;
    ImGui::PopFont();
    const float readout_w = std::max(ImGui::CalcTextSize("Short-term").x, value_w);
    const float gap = 28.0F * scale;
    readout("Momentary", momentary, "LUFS", readout_w);
    kit::same_line_or_wrap(readout_w, gap);
    readout("Short-term", short_term, "LUFS", readout_w);
    kit::same_line_or_wrap(readout_w, gap);
    const bool near_target = !std::isinf(integrated) && std::fabs(integrated - kTargetLufs) <= 1.0;
    readout("Integrated", integrated, "LUFS", readout_w, near_target);
    kit::same_line_or_wrap(readout_w, gap);
    {
        char lra[16];
        std::snprintf(lra, sizeof lra, "%.1f", meter.loudness_range);
        begin_column(readout_w);
        ImGui::TextDisabled("Range");
        ImGui::PushFont(fonts::strong(), fonts::kReadout);
        ImGui::Text("%s", lra);
        ImGui::PopFont();
        ImGui::TextDisabled("LU");
        ImGui::EndGroup();
    }
    kit::same_line_or_wrap(readout_w, gap);
    readout("True peak", meter.true_peak_db, "dBTP", readout_w, meter.true_peak_db > -1.0);

    if (kit::button("Reset")) {
        engine_.master_analysis().reset_loudness();
        history_.clear();
    }
    kit::same_line_or_wrap(kit::button_width("Reset on play"));
    if (kit::toggle_pill("Reset on play", reset_on_play_)) { // elides in a narrow panel
        reset_on_play_ = !reset_on_play_;
    }
    char target[48];
    std::snprintf(target, sizeof target, "target %.0f LUFS (EBU R 128)", kTargetLufs);
    kit::same_line_or_wrap(ImGui::CalcTextSize(target).x);
    kit::text_fit(target, 0.0F, tokens().text_dim);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float hist_h = std::max(40.0F * scale, avail_h * 0.38F);

    // ---- Loudness history (momentary thin, short-term thick), -60..0 LUFS ----------------------
    {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + avail_w, p0.y + hist_h);
        dl->AddRectFilled(p0, p1, tokens().canvas, 3.0F);
        const auto y_for = [&](float lufs) {
            const float t = std::clamp((lufs - kFloorLufs) / (0.0F - kFloorLufs), 0.0F, 1.0F);
            return p1.y - t * hist_h;
        };
        for (const float mark : {-50.0F, -40.0F, -30.0F, -20.0F, -10.0F}) {
            dl->AddLine(ImVec2(p0.x, y_for(mark)), ImVec2(p1.x, y_for(mark)), tokens().grid_bar);
            char t[8];
            std::snprintf(t, sizeof t, "%.0f", static_cast<double>(mark));
            dl->AddText(ImVec2(p0.x + 3.0F, y_for(mark) - ImGui::GetTextLineHeight()), tokens().text_faint, t);
        }
        dl->AddLine(ImVec2(p0.x, y_for(static_cast<float>(kTargetLufs))),
                    ImVec2(p1.x, y_for(static_cast<float>(kTargetLufs))), with_alpha(tokens().success, 0.78F), 1.5F);
        if (history_.size() >= 2) {
            const float step = avail_w / 600.0F;
            const float x_start = p1.x - step * static_cast<float>(history_.size() - 1);
            for (int series = 0; series < 2; ++series) {
                std::vector<ImVec2> pts;
                pts.reserve(history_.size());
                for (std::size_t i = 0; i < history_.size(); ++i) {
                    const float v = series == 0 ? history_[i].first : history_[i].second;
                    pts.emplace_back(x_start + step * static_cast<float>(i), y_for(v));
                }
                dl->AddPolyline(pts.data(), static_cast<int>(pts.size()),
                                series == 0 ? with_alpha(tokens().info, 0.6F) : tokens().accent,
                                series == 0 ? 1.0F : 2.0F, ImDrawFlags_None);
            }
        }
        ImGui::Dummy(ImVec2(avail_w, hist_h));
    }

    // ---- Spectrum: 64 log-spaced bars, -90..0 dBFS, fast attack / slow release -----------------
    {
        const auto& sp = meter.spectrum_db;
        const float h = std::max(40.0F * scale, ImGui::GetContentRegionAvail().y - 18.0F * scale);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + avail_w, p0.y + h);
        dl->AddRectFilled(p0, p1, tokens().canvas, 3.0F);
        const float bar_w = avail_w / static_cast<float>(sp.size());
        for (std::size_t b = 0; b < sp.size(); ++b) {
            shown_[b] = sp[b] > shown_[b] ? sp[b] : shown_[b] * 0.9F + sp[b] * 0.1F;
            const float t = std::clamp((shown_[b] + 90.0F) / 90.0F, 0.0F, 1.0F);
            const float x = p0.x + bar_w * static_cast<float>(b);
            dl->AddRectFilled(ImVec2(x + 1.0F, p1.y - t * h), ImVec2(x + bar_w - 1.0F, p1.y),
                              t > 0.92F ? tokens().meter_high : tokens().info);
        }
        ImGui::Dummy(ImVec2(avail_w, h));
        // Placed by their measured widths, so the last one ends at the panel's edge.
        const float lo_w = ImGui::CalcTextSize("20 Hz").x;
        const float mid_w = ImGui::CalcTextSize("630 Hz").x;
        const float hi_w = ImGui::CalcTextSize("20 kHz").x;
        const float origin_x = ImGui::GetCursorPosX();
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        ImGui::TextDisabled("20 Hz");
        if (avail_w >= lo_w + mid_w + hi_w + 2.0F * gap) {
            ImGui::SameLine(origin_x + (avail_w - mid_w) * 0.5F);
            ImGui::TextDisabled("630 Hz");
        }
        if (avail_w >= lo_w + hi_w + gap) {
            ImGui::SameLine(origin_x + avail_w - hi_w);
            ImGui::TextDisabled("20 kHz");
        }
    }
}

} // namespace baccan::ui

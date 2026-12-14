// 0.2 Teleprompter: the Timeline's Lyrics lane (docs/LYRICS.md). Each line of the song's lyrics is
// a block, like a subtitle in a video editor: drag it to move, drag its edges to change when it
// starts or ends, double-click to retype it, right-click for more. Part of TimelineView.
#include "ui/panels/timeline_view.hpp"

#include "ui/kit.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace baccan::ui {

namespace {

constexpr double kMinLineBeats = 0.25;

} // namespace

void TimelineView::handle_lyrics_lane(ImDrawList* dl, const LyricsGeometry& g, bool hovered, bool& left_clicked,
                                      bool& right_clicked, bool double_clicked) {
    const ImGuiIO& io = ImGui::GetIO();
    const core::ProjectModel& proj = bus_.model();
    const auto& lines = proj.lyrics;
    const float edge = 5.0F * g.scale;
    const bool in_lane = hovered && io.MousePos.x >= g.lane_x0 && io.MousePos.x <= g.end_x &&
                         io.MousePos.y >= g.y0 && io.MousePos.y < g.y1;
    const double mouse_beat = x_to_beat(io.MousePos.x, g.lane_x0);
    const auto snapped = [&](double b) { return io.KeyAlt ? b : snap_beat(b); };

    // Background and the lane's name in the header column.
    dl->AddRectFilled(ImVec2(g.lane_x0, g.y0), ImVec2(g.end_x, g.y1), mix(tokens().window, tokens().accent, 0.04F));
    dl->AddLine(ImVec2(g.lane_x0, g.y1 - 1.0F), ImVec2(g.end_x, g.y1 - 1.0F), tokens().hairline);
    {
        const char* name = "Lyrics";
        const float th = ImGui::GetTextLineHeight();
        dl->AddText(ImVec2(g.lane_x0 - ImGui::CalcTextSize(name).x - 8.0F * g.scale, g.y0 + (g.y1 - g.y0 - th) * 0.5F),
                    tokens().text_dim, name);
    }

    // Blocks.
    const double playhead = engine_.transport().beat_position();
    std::uint32_t hovered_id = 0;
    LyricDrag hovered_part = LyricDrag::None;
    dl->PushClipRect(ImVec2(g.lane_x0, g.y0), ImVec2(g.end_x, g.y1), true);
    for (const core::LyricLineModel& l : lines) {
        const float x0 = beat_to_x(l.start_beat, g.lane_x0);
        const float x1 = beat_to_x(l.start_beat + l.length_beats, g.lane_x0);
        if (x1 < g.lane_x0 || x0 > g.end_x) {
            continue;
        }
        const ImVec2 p0(x0, g.y0 + 2.0F * g.scale);
        const ImVec2 p1(std::max(x0 + 2.0F, x1 - 1.0F), g.y1 - 3.0F * g.scale);
        const bool now = playhead >= l.start_beat && playhead < l.start_beat + l.length_beats;
        const bool over = in_lane && io.MousePos.x >= x0 && io.MousePos.x <= x1;
        if (over) {
            hovered_id = l.line_id;
            hovered_part = io.MousePos.x <= x0 + edge ? LyricDrag::Start
                           : io.MousePos.x >= x1 - edge ? LyricDrag::End
                                                         : LyricDrag::Move;
        }
        const bool active = lyric_drag_ != LyricDrag::None && lyric_drag_id_ == l.line_id;
        const ImU32 fill = now ? tokens().accent : mix(tokens().raised, tokens().accent, over || active ? 0.35F : 0.18F);
        dl->AddRectFilled(p0, p1, fill, 3.0F * g.scale);
        dl->AddRect(p0, p1, now ? tokens().accent_hi : tokens().hairline, 3.0F * g.scale);
        const float pad = 4.0F * g.scale;
        if (p1.x - p0.x > pad * 2.0F + 4.0F) {
            const std::string shown = kit::elide(l.text, p1.x - p0.x - pad * 2.0F);
            dl->AddText(ImVec2(p0.x + pad, p0.y + (p1.y - p0.y - ImGui::GetTextLineHeight()) * 0.5F),
                        now ? tokens().on_accent : tokens().text, shown.c_str());
        }
    }
    dl->PopClipRect();

    if (in_lane && lyric_drag_ == LyricDrag::None) {
        if (hovered_part == LyricDrag::Start || hovered_part == LyricDrag::End) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        }
        if (hovered_id != 0U) {
            if (const core::LyricLineModel* l = proj.find_lyric_line(hovered_id); l != nullptr) {
                ImGui::SetTooltip("%s\nDrag: move · Edges: start / end · Double-click: edit · Right-click: more",
                                  l->text.c_str());
            }
        } else {
            ImGui::SetTooltip("Double-click: add a line · Right-click: Teleprompter");
        }
    }

    // Clicks.
    if (in_lane && double_clicked) {
        lyric_edit_id_ = hovered_id;
        lyric_ctx_beat_ = snapped(mouse_beat);
        const core::LyricLineModel* l = proj.find_lyric_line(hovered_id);
        std::snprintf(lyric_edit_buf_.data(), lyric_edit_buf_.size(), "%s", l != nullptr ? l->text.c_str() : "");
        lyric_edit_open_ = true;
        lyric_drag_ = LyricDrag::None;
        left_clicked = false;
    } else if (in_lane && left_clicked) {
        if (const core::LyricLineModel* l = proj.find_lyric_line(hovered_id); l != nullptr) {
            lyric_drag_ = hovered_part;
            lyric_drag_id_ = l->line_id;
            lyric_anchor_beat_ = mouse_beat;
            lyric_orig_start_ = l->start_beat;
            lyric_orig_len_ = l->length_beats;
            lyric_moved_ = false;
        }
        left_clicked = false; // the lane never selects or deselects clips
    }
    if (in_lane && right_clicked) {
        lyric_ctx_id_ = hovered_id;
        lyric_ctx_beat_ = snapped(mouse_beat);
        ImGui::OpenPopup("##lyrics_ctx");
        right_clicked = false;
    }

    // Active drag.
    if (lyric_drag_ == LyricDrag::None) {
        return;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (!lyric_moved_) {
            if (const core::LyricLineModel* l = proj.find_lyric_line(lyric_drag_id_); l != nullptr) {
                seek_to_beat(l->start_beat); // a plain click jumps to the line
            }
        }
        lyric_drag_ = LyricDrag::None;
        bus_.break_coalescing();
        return;
    }
    const core::LyricLineModel* l = proj.find_lyric_line(lyric_drag_id_);
    if (l == nullptr) {
        lyric_drag_ = LyricDrag::None;
        return;
    }
    ImGui::SetMouseCursor(lyric_drag_ == LyricDrag::Move ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_ResizeEW);
    if (!ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0F)) {
        return;
    }
    lyric_moved_ = true;
    const double delta = mouse_beat - lyric_anchor_beat_;
    const double orig_end = lyric_orig_start_ + lyric_orig_len_;
    double start = lyric_orig_start_;
    double len = lyric_orig_len_;
    switch (lyric_drag_) {
    case LyricDrag::Move:
        start = std::max(0.0, snapped(lyric_orig_start_ + delta));
        break;
    case LyricDrag::Start:
        start = std::clamp(snapped(lyric_orig_start_ + delta), 0.0, orig_end - kMinLineBeats);
        len = orig_end - start;
        break;
    case LyricDrag::End:
        len = std::max(kMinLineBeats, snapped(orig_end + delta) - lyric_orig_start_);
        break;
    case LyricDrag::None:
        break;
    }
    (void)bus_.update_lyric_line(l->line_id, start, len, {}, true);
}

void TimelineView::draw_lyrics_popups() {
    const core::ProjectModel& proj = bus_.model();
    if (ImGui::BeginPopup("##lyrics_ctx")) {
        if (const core::LyricLineModel* l = proj.find_lyric_line(lyric_ctx_id_); l != nullptr) {
            ImGui::TextDisabled("%s", kit::elide(l->text, 320.0F * kit::scale()).c_str());
            ImGui::Separator();
            if (ImGui::MenuItem("Edit text...")) {
                lyric_edit_id_ = l->line_id;
                std::snprintf(lyric_edit_buf_.data(), lyric_edit_buf_.size(), "%s", l->text.c_str());
                lyric_edit_open_ = true;
            }
            if (ImGui::MenuItem("Start at the playhead")) {
                (void)bus_.update_lyric_line(l->line_id, std::max(0.0, engine_.transport().beat_position()),
                                             l->length_beats, {});
            }
            if (ImGui::MenuItem("End at the playhead", nullptr, false,
                                engine_.transport().beat_position() > l->start_beat)) {
                (void)bus_.update_lyric_line(l->line_id, l->start_beat,
                                             engine_.transport().beat_position() - l->start_beat, {});
            }
            if (ImGui::MenuItem("Delete line")) {
                (void)bus_.delete_lyric_line(l->line_id);
            }
            ImGui::Separator();
        } else if (ImGui::MenuItem("Add a line here...")) {
            lyric_edit_id_ = 0;
            lyric_edit_buf_[0] = '\0';
            lyric_edit_open_ = true;
        }
        if (ImGui::MenuItem("Show the Teleprompter") && open_lyrics_) {
            open_lyrics_(false);
        }
        if (ImGui::MenuItem("Edit the lyrics...") && open_lyrics_) {
            open_lyrics_(true);
        }
        ImGui::EndPopup();
    }

    if (lyric_edit_open_) {
        ImGui::OpenPopup("##lyric_edit");
        lyric_edit_open_ = false;
        lyric_edit_focus_ = true;
    }
    if (ImGui::BeginPopup("##lyric_edit")) {
        const core::LyricLineModel* l = proj.find_lyric_line(lyric_edit_id_);
        kit::caption(l != nullptr ? "Edit line" : "New line");
        if (lyric_edit_focus_) {
            ImGui::SetKeyboardFocusHere();
            lyric_edit_focus_ = false;
        }
        ImGui::SetNextItemWidth(360.0F * kit::scale());
        const bool enter = ImGui::InputText("##lyric_text", lyric_edit_buf_.data(), lyric_edit_buf_.size(),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        if (enter || kit::button("OK")) {
            const std::string text(lyric_edit_buf_.data());
            if (l != nullptr) {
                (void)bus_.update_lyric_line(l->line_id, l->start_beat, l->length_beats, text);
            } else {
                const double len = proj.transport.tempo_map().bar_at(lyric_ctx_beat_).beats_per_bar;
                (void)bus_.add_lyric_line(lyric_ctx_beat_, len, text);
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (kit::button("Cancel")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

} // namespace baccan::ui

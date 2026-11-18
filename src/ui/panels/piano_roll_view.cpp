#include "ui/panels/piano_roll_view.hpp"

#include "ui/theme.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace baccan::ui {

namespace {

constexpr std::array<bool, 12> kIsBlackKey{
    {false, true, false, true, false, false, true, false, true, false, true, false}};
constexpr std::array<const char*, 12> kPitchNames{
    {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"}};

ImU32 rgba_to_imu32(std::uint32_t rgba, std::uint32_t alpha_override = 0) noexcept {
    const std::uint32_t r = (rgba >> 24U) & 0xFFU;
    const std::uint32_t g = (rgba >> 16U) & 0xFFU;
    const std::uint32_t b = (rgba >> 8U) & 0xFFU;
    const std::uint32_t a = alpha_override > 0 ? alpha_override : (rgba & 0xFFU);
    return IM_COL32(r, g, b, a);
}

} // namespace

PianoRollView::PianoRollView(audio::AudioEngine& engine, core::CommandBus& command_bus) noexcept
    : engine_(engine)
    , bus_(command_bus) {
}

void PianoRollView::open_clip(std::uint32_t track_id, std::uint32_t clip_id) noexcept {
    track_id_ = track_id;
    clip_id_ = clip_id;
    selected_note_id_ = 0;
    scroll_beats_ = 0.0F;
    focus_requested_ = true;
}

void PianoRollView::ensure_valid_clip() noexcept {
    const core::ProjectModel& proj = bus_.model();
    if (const core::ClipModel* existing = proj.find_clip(track_id_, clip_id_);
        existing != nullptr && existing->kind == core::ClipKind::Midi) {
        return;
    }
    for (const core::TrackModel& trk : proj.tracks) {
        if (trk.kind != core::TrackCategory::Instrument) {
            continue;
        }
        for (const core::ClipModel& clp : trk.clips) {
            if (clp.kind == core::ClipKind::Midi) {
                track_id_ = trk.track_id;
                clip_id_ = clp.clip_id;
                return;
            }
        }
    }
}

double PianoRollView::snap_beat(double beat) const noexcept {
    const double clamped = std::max(0.0, beat);
    if (snap_step_beats_ <= 0.0) {
        return clamped;
    }
    return std::round(clamped / snap_step_beats_) * snap_step_beats_;
}

void PianoRollView::draw_toolbar() {
    ensure_valid_clip();
    const core::ProjectModel& proj = bus_.model();
    const core::TrackModel* cur_trk = proj.find_track(track_id_);
    const core::ClipModel* cur_clp = proj.find_clip(track_id_, clip_id_);

    char combo_preview[128]{};
    if (cur_trk != nullptr && cur_clp != nullptr) {
        std::snprintf(combo_preview, sizeof(combo_preview), "%s · %s", cur_trk->name.c_str(),
                      cur_clp->name.c_str());
    } else {
        std::snprintf(combo_preview, sizeof(combo_preview), "(No MIDI Clip)");
    }

    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0F);
    if (ImGui::BeginCombo("##pr_clip_sel", combo_preview)) {
        for (const core::TrackModel& trk : proj.tracks) {
            if (trk.kind != core::TrackCategory::Instrument) {
                continue;
            }
            for (const core::ClipModel& clp : trk.clips) {
                if (clp.kind != core::ClipKind::Midi) {
                    continue;
                }
                char item_lbl[128]{};
                std::snprintf(item_lbl, sizeof(item_lbl), "%s · %s (bar %.1f)", trk.name.c_str(),
                              clp.name.c_str(), (clp.start_beat / 4.0) + 1.0);
                const bool sel = (trk.track_id == track_id_ && clp.clip_id == clip_id_);
                if (ImGui::Selectable(item_lbl, sel)) {
                    track_id_ = trk.track_id;
                    clip_id_ = clp.clip_id;
                    selected_note_id_ = 0;
                }
            }
        }
        ImGui::EndCombo();
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5F);
    const char* snap_lbl = "1/4 beat";
    if (snap_step_beats_ <= 0.0) {
        snap_lbl = "Snap Off";
    } else if (std::fabs(snap_step_beats_ - 0.125) < 1e-4) {
        snap_lbl = "1/8 beat";
    } else if (std::fabs(snap_step_beats_ - 0.5) < 1e-4) {
        snap_lbl = "1/2 beat";
    } else if (std::fabs(snap_step_beats_ - 1.0) < 1e-4) {
        snap_lbl = "1 beat";
    }
    if (ImGui::BeginCombo("Snap", snap_lbl)) {
        if (ImGui::Selectable("1/8 beat", std::fabs(snap_step_beats_ - 0.125) < 1e-4)) {
            snap_step_beats_ = 0.125;
        }
        if (ImGui::Selectable("1/4 beat", std::fabs(snap_step_beats_ - 0.25) < 1e-4)) {
            snap_step_beats_ = 0.25;
        }
        if (ImGui::Selectable("1/2 beat", std::fabs(snap_step_beats_ - 0.5) < 1e-4)) {
            snap_step_beats_ = 0.5;
        }
        if (ImGui::Selectable("1 beat", std::fabs(snap_step_beats_ - 1.0) < 1e-4)) {
            snap_step_beats_ = 1.0;
        }
        if (ImGui::Selectable("Snap Off", snap_step_beats_ <= 0.0)) {
            snap_step_beats_ = 0.0;
        }
        ImGui::EndCombo();
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0F);
    ImGui::SliderFloat("Zoom", &pixels_per_beat_, 20.0F, 240.0F, "%.0f px");

    ImGui::SameLine();
    if (ImGui::Button("+ Note") && cur_clp != nullptr) {
        const std::uint32_t nid =
            bus_.add_midi_note(track_id_, clip_id_, 69, 100, 0.0, default_note_beats_);
        if (nid != 0) {
            selected_note_id_ = nid;
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(selected_note_id_ == 0);
    if (ImGui::Button("Del Note")) {
        bus_.delete_midi_note(track_id_, clip_id_, selected_note_id_);
        selected_note_id_ = 0;
    }
    ImGui::EndDisabled();
}

void PianoRollView::draw() {
    ensure_valid_clip();
    const core::ProjectModel& proj = bus_.model();
    const core::TrackModel* track = proj.find_track(track_id_);
    const core::ClipModel* clip = proj.find_clip(track_id_, clip_id_);
    if (track == nullptr || clip == nullptr || clip->kind != core::ClipKind::Midi) {
        ImGui::TextDisabled("Select or double-click a MIDI clip on the Timeline to edit notes.");
        return;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const float scale = ImGui::GetStyle().FontScaleDpi;

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x <= 40.0F || avail.y <= 60.0F) {
        return;
    }

    const float key_w = 52.0F * scale;
    const float ruler_h = 20.0F * scale;
    const float vel_h = 58.0F * scale;
    const float row_h = row_height_ * scale;
    const float grid_x0 = origin.x + key_w;
    const float grid_y0 = origin.y + ruler_h;
    const float grid_y1 = origin.y + avail.y - vel_h;
    const float vel_y0 = grid_y1 + 2.0F * scale;
    const float vel_y1 = origin.y + avail.y;
    const ImVec2 end(origin.x + avail.x, origin.y + avail.y);

    const int visible_rows = std::max(1, static_cast<int>((grid_y1 - grid_y0) / row_h));

    ImGui::InvisibleButton("##piano_roll_canvas", avail,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();

    // Scroll & Zoom via wheel
    if (hovered && io.MouseWheel != 0.0F) {
        if (io.KeyCtrl) {
            pixels_per_beat_ =
                std::clamp(pixels_per_beat_ * std::pow(1.15F, io.MouseWheel), 16.0F, 240.0F);
        } else if (io.KeyShift) {
            scroll_beats_ = std::max(0.0F, scroll_beats_ - io.MouseWheel * 2.0F);
        } else {
            top_pitch_ =
                std::clamp(top_pitch_ + static_cast<int>(io.MouseWheel * 2.0F), visible_rows, 127);
        }
    }
    if (hovered && io.MouseWheelH != 0.0F) {
        scroll_beats_ = std::max(0.0F, scroll_beats_ - io.MouseWheelH * 2.0F);
    }
    if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        scroll_beats_ = std::max(0.0F, scroll_beats_ - io.MouseDelta.x / pixels_per_beat_);
        if (std::fabs(io.MouseDelta.y) >= row_h * 0.5F) {
            top_pitch_ =
                std::clamp(top_pitch_ + (io.MouseDelta.y > 0.0F ? 1 : -1), visible_rows, 127);
        }
    }

    // Delete key deletes selected note
    if (hovered && selected_note_id_ != 0 &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
        bus_.delete_midi_note(track_id_, clip_id_, selected_note_id_);
        selected_note_id_ = 0;
    }

    dl->PushClipRect(origin, end, true);
    dl->AddRectFilled(origin, end, palette::kPanelBg);

    // 1. Pitch rows and left-hand piano keyboard
    int new_audition_pitch = -1;
    for (int row = 0; row < visible_rows; ++row) {
        const int pitch = top_pitch_ - row;
        if (pitch < 0 || pitch > 127) {
            continue;
        }
        const float y0 = grid_y0 + static_cast<float>(row) * row_h;
        const float y1 = y0 + row_h;
        const auto note_in_oct = static_cast<std::size_t>(pitch % 12);
        const bool is_black = kIsBlackKey[note_in_oct];

        // Grid row background
        dl->AddRectFilled(ImVec2(grid_x0, y0), ImVec2(end.x, y1),
                          is_black ? IM_COL32(20, 21, 26, 255) : IM_COL32(27, 29, 35, 255));
        dl->AddLine(ImVec2(grid_x0, y1), ImVec2(end.x, y1),
                    note_in_oct == 0 ? IM_COL32(55, 58, 68, 255) : IM_COL32(34, 36, 42, 255));

        // Piano key on the left
        const bool key_hovered = hovered && io.MousePos.x >= origin.x && io.MousePos.x < grid_x0 &&
                                 io.MousePos.y >= y0 && io.MousePos.y < y1;
        if (key_hovered && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            new_audition_pitch = pitch;
        }
        ImU32 key_col = is_black ? IM_COL32(32, 34, 40, 255) : IM_COL32(205, 208, 215, 255);
        if (audition_pitch_ == pitch) {
            key_col = palette::kAccent;
        }
        dl->AddRectFilled(ImVec2(origin.x, y0), ImVec2(grid_x0 - 2.0F, y1 - 1.0F), key_col);
        if (note_in_oct == 0 || key_hovered) {
            char key_lbl[16]{};
            std::snprintf(key_lbl, sizeof(key_lbl), "%s%d", kPitchNames[note_in_oct],
                          (pitch / 12) - 1);
            dl->AddText(ImVec2(origin.x + 4.0F * scale, y0 + 1.0F),
                        is_black ? IM_COL32(220, 220, 225, 255) : IM_COL32(20, 20, 24, 255),
                        key_lbl);
        }
    }

    if (new_audition_pitch != audition_pitch_) {
        if (audition_pitch_ >= 0) {
            engine_.submit_command(audio::EngineCommand::make_note_off(
                track_id_, static_cast<std::uint8_t>(audition_pitch_)));
        }
        if (new_audition_pitch >= 0) {
            engine_.submit_command(audio::EngineCommand::make_note_on(
                track_id_, static_cast<std::uint8_t>(new_audition_pitch), 0.85F));
        }
        audition_pitch_ = new_audition_pitch;
    }

    // 2. Time grid (beats & sub-beats) + top ruler
    dl->AddRectFilled(ImVec2(origin.x, origin.y), ImVec2(end.x, grid_y0),
                      IM_COL32(28, 30, 36, 255));
    const double step = snap_step_beats_ > 0.0 ? snap_step_beats_ : 0.25;
    const int first_step = static_cast<int>(std::floor(static_cast<double>(scroll_beats_) / step));
    const int max_steps =
        static_cast<int>((end.x - grid_x0) / (pixels_per_beat_ * static_cast<float>(step))) + 4;

    for (int s = first_step; s < first_step + max_steps; ++s) {
        const double beat = static_cast<double>(s) * step;
        if (beat > clip->length_beats) {
            break;
        }
        const float x = grid_x0 + (static_cast<float>(beat) - scroll_beats_) * pixels_per_beat_;
        if (x < grid_x0) {
            continue;
        }
        const bool is_whole_beat = std::fabs(beat - std::round(beat)) < 1e-4;
        const bool is_bar = is_whole_beat && (static_cast<int>(std::round(beat)) % 4 == 0);
        dl->AddLine(ImVec2(x, is_whole_beat ? origin.y : grid_y0), ImVec2(x, grid_y1),
                    is_bar ? palette::kGridMajor
                           : (is_whole_beat ? IM_COL32(255, 255, 255, 24) : palette::kGridMinor));
        if (is_whole_beat) {
            char b_lbl[16]{};
            std::snprintf(b_lbl, sizeof(b_lbl), "%d.%d",
                          (static_cast<int>(std::round(beat)) / 4) + 1,
                          (static_cast<int>(std::round(beat)) % 4) + 1);
            dl->AddText(ImVec2(x + 3.0F, origin.y + 2.0F * scale),
                        ImGui::GetColorU32(ImGuiCol_TextDisabled), b_lbl);
        }
    }

    // Clip end boundary marker
    const float clip_end_x =
        grid_x0 + (static_cast<float>(clip->length_beats) - scroll_beats_) * pixels_per_beat_;
    if (clip_end_x >= grid_x0 && clip_end_x <= end.x) {
        dl->AddRectFilled(ImVec2(clip_end_x, grid_y0), ImVec2(end.x, grid_y1),
                          IM_COL32(10, 10, 12, 140));
        dl->AddLine(ImVec2(clip_end_x, origin.y), ImVec2(clip_end_x, vel_y1), palette::kAccentDim,
                    2.0F);
    }

    // 3. Velocity lane background
    dl->AddRectFilled(ImVec2(origin.x, grid_y1), ImVec2(end.x, vel_y1), IM_COL32(18, 19, 23, 255));
    dl->AddLine(ImVec2(origin.x, grid_y1), ImVec2(end.x, grid_y1), IM_COL32(60, 64, 74, 255));
    dl->AddText(ImVec2(origin.x + 4.0F * scale, vel_y0 + 4.0F * scale),
                ImGui::GetColorU32(ImGuiCol_TextDisabled), "Vel");

    // 4. Draw Notes + Velocity stems & handle mouse interactions
    const ImU32 note_fill = rgba_to_imu32(track->color_rgba);
    const ImU32 note_border = IM_COL32(255, 255, 255, 220);

    std::uint32_t hovered_note_id = 0;
    bool hovered_right_edge = false;

    for (const core::MidiNote& n : clip->notes) {
        const float nx0 =
            grid_x0 + (static_cast<float>(n.start_beat) - scroll_beats_) * pixels_per_beat_;
        const float nx1 =
            nx0 + std::max(6.0F, static_cast<float>(n.length_beats) * pixels_per_beat_);
        const int row = top_pitch_ - static_cast<int>(n.pitch);
        const float ny0 = grid_y0 + static_cast<float>(row) * row_h + 1.0F;
        const float ny1 = ny0 + row_h - 2.0F;

        const bool is_sel = (n.note_id == selected_note_id_);

        if (ny1 >= grid_y0 && ny0 <= grid_y1 && nx1 >= grid_x0 && nx0 <= end.x) {
            const float draw_x0 = std::max(grid_x0, nx0);
            dl->AddRectFilled(ImVec2(draw_x0, ny0), ImVec2(nx1, ny1),
                              is_sel ? palette::kAccent : note_fill, 3.0F);
            dl->AddRect(ImVec2(draw_x0, ny0), ImVec2(nx1, ny1),
                        is_sel ? note_border : IM_COL32(15, 16, 20, 200), 3.0F);

            if (hovered && io.MousePos.x >= draw_x0 && io.MousePos.x <= nx1 &&
                io.MousePos.y >= ny0 && io.MousePos.y <= ny1) {
                hovered_note_id = n.note_id;
                hovered_right_edge =
                    (nx1 - io.MousePos.x) <= std::min(8.0F * scale, (nx1 - draw_x0) * 0.35F);
            }
        }

        // Velocity stem in bottom lane
        if (nx0 >= grid_x0 && nx0 <= end.x) {
            const float v_norm = static_cast<float>(n.velocity) / 127.0F;
            const float stem_top = vel_y1 - (vel_y1 - vel_y0 - 6.0F * scale) * v_norm;
            const ImU32 stem_col = is_sel ? palette::kAccent : note_fill;
            dl->AddLine(ImVec2(nx0 + 2.0F, vel_y1 - 2.0F), ImVec2(nx0 + 2.0F, stem_top), stem_col,
                        3.0F * scale);
            dl->AddCircleFilled(ImVec2(nx0 + 2.0F, stem_top), 3.5F * scale, stem_col);
        }
    }

    // Handle mouse click / drag start
    const bool in_grid =
        hovered && io.MousePos.x >= grid_x0 && io.MousePos.y >= grid_y0 && io.MousePos.y < grid_y1;
    const bool in_vel =
        hovered && io.MousePos.x >= grid_x0 && io.MousePos.y >= vel_y0 && io.MousePos.y <= vel_y1;

    if (in_grid && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hovered_note_id != 0) {
        bus_.delete_midi_note(track_id_, clip_id_, hovered_note_id);
        if (selected_note_id_ == hovered_note_id) {
            selected_note_id_ = 0;
        }
    } else if (in_grid && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const double click_beat =
            static_cast<double>(scroll_beats_) +
            static_cast<double>(io.MousePos.x - grid_x0) / static_cast<double>(pixels_per_beat_);
        const int click_row = static_cast<int>((io.MousePos.y - grid_y0) / row_h);
        const int click_pitch = std::clamp(top_pitch_ - click_row, 0, 127);

        if (hovered_note_id != 0) {
            selected_note_id_ = hovered_note_id;
            drag_note_id_ = hovered_note_id;
            drag_mode_ = hovered_right_edge ? DragMode::ResizeNote : DragMode::MoveNote;
            drag_anchor_beat_ = click_beat;
            for (const core::MidiNote& n : clip->notes) {
                if (n.note_id == hovered_note_id) {
                    drag_orig_start_ = n.start_beat;
                    drag_orig_len_ = n.length_beats;
                    break;
                }
            }
        } else {
            // Click on empty grid cell inserts a new snapped note!
            const double start_b =
                snap_step_beats_ > 0.0
                    ? std::floor(std::max(0.0, click_beat) / snap_step_beats_) * snap_step_beats_
                    : std::max(0.0, click_beat);
            if (start_b < clip->length_beats) {
                const std::uint32_t new_id =
                    bus_.add_midi_note(track_id_, clip_id_, static_cast<std::uint8_t>(click_pitch),
                                       100, start_b, default_note_beats_);
                if (new_id != 0) {
                    selected_note_id_ = new_id;
                    drag_note_id_ = new_id;
                    drag_mode_ = DragMode::ResizeNote;
                    drag_anchor_beat_ = start_b + default_note_beats_;
                    drag_orig_start_ = start_b;
                    drag_orig_len_ = default_note_beats_;
                }
            }
        }
    } else if (in_vel && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        drag_mode_ = DragMode::EditVelocity;
    }

    // Ongoing drag updates
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && drag_mode_ != DragMode::None) {
        const double mouse_beat =
            static_cast<double>(scroll_beats_) +
            static_cast<double>(io.MousePos.x - grid_x0) / static_cast<double>(pixels_per_beat_);
        const int mouse_row = static_cast<int>((io.MousePos.y - grid_y0) / row_h);
        const auto mouse_pitch =
            static_cast<std::uint8_t>(std::clamp(top_pitch_ - mouse_row, 0, 127));

        if (drag_mode_ == DragMode::MoveNote || drag_mode_ == DragMode::ResizeNote) {
            for (const core::MidiNote& n : clip->notes) {
                if (n.note_id == drag_note_id_) {
                    if (drag_mode_ == DragMode::MoveNote) {
                        const double raw_start =
                            std::max(0.0, drag_orig_start_ + (mouse_beat - drag_anchor_beat_));
                        const double new_start =
                            std::min(clip->length_beats - 0.0625, snap_beat(raw_start));
                        bus_.update_midi_note(track_id_, clip_id_, drag_note_id_, mouse_pitch,
                                              n.velocity, new_start, n.length_beats, true);
                    } else {
                        const double step_min = snap_step_beats_ > 0.0 ? snap_step_beats_ : 0.0625;
                        const double raw_len =
                            std::max(step_min, drag_orig_len_ + (mouse_beat - drag_anchor_beat_));
                        const double new_len = std::max(step_min, snap_beat(raw_len));
                        default_note_beats_ = new_len;
                        bus_.update_midi_note(track_id_, clip_id_, drag_note_id_, n.pitch,
                                              n.velocity, n.start_beat, new_len, true);
                    }
                    break;
                }
            }
        } else if (drag_mode_ == DragMode::EditVelocity) {
            // Find closest note horizontally to the mouse cursor
            const float norm_y = std::clamp((vel_y1 - io.MousePos.y) /
                                                std::max(1.0F, vel_y1 - vel_y0 - 6.0F * scale),
                                            0.01F, 1.0F);
            const auto new_vel =
                static_cast<std::uint8_t>(std::clamp(static_cast<int>(norm_y * 127.0F), 1, 127));

            std::uint32_t target_id = selected_note_id_;
            double best_dist = 0.5;
            for (const core::MidiNote& n : clip->notes) {
                const double d = std::fabs(n.start_beat - mouse_beat);
                if (d < best_dist) {
                    best_dist = d;
                    target_id = n.note_id;
                }
            }
            if (target_id != 0) {
                selected_note_id_ = target_id;
                for (const core::MidiNote& n : clip->notes) {
                    if (n.note_id == target_id) {
                        bus_.update_midi_note(track_id_, clip_id_, target_id, n.pitch, new_vel,
                                              n.start_beat, n.length_beats, true);
                        break;
                    }
                }
            }
        }
    } else if (drag_mode_ != DragMode::None) {
        drag_mode_ = DragMode::None;
        drag_note_id_ = 0;
        bus_.break_coalescing();
    }

    // 5. Playhead relative to this clip
    const double rel_play_beat = engine_.transport().beat_position() - clip->start_beat;
    if (rel_play_beat >= 0.0 && rel_play_beat <= clip->length_beats) {
        const float px =
            grid_x0 + (static_cast<float>(rel_play_beat) - scroll_beats_) * pixels_per_beat_;
        if (px >= grid_x0 && px <= end.x) {
            dl->AddLine(ImVec2(px, origin.y), ImVec2(px, vel_y1), palette::kAccent, 2.0F);
        }
    }

    dl->PopClipRect();
}

} // namespace baccan::ui

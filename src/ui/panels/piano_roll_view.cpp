#include "ui/panels/piano_roll_view.hpp"

#include "ui/icons.hpp"
#include "ui/kit.hpp"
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
    clear_selection();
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

    draw_play_mode_switch();
    // The clip chooser narrows in a narrow Piano Roll, so the tools stay on fewer rows.
    const float clip_w = std::clamp(ImGui::GetContentRegionAvail().x * 0.3F, ImGui::GetFontSize() * 8.0F,
                                    ImGui::GetFontSize() * 14.0F);
    kit::same_line_or_wrap(clip_w);
    ImGui::SetNextItemWidth(std::min(clip_w, ImGui::GetContentRegionAvail().x));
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
                    clear_selection();
                }
            }
        }
        ImGui::EndCombo();
    }

    static constexpr std::array<kit::SnapStep, 4> kSnaps = {{
        {"1/8 beat", 0.125}, {"1/4 beat", 0.25}, {"1/2 beat", 0.5}, {"1 beat", 1.0}}};
    kit::same_line_or_wrap(kit::snap_control_width(kSnaps), ImGui::GetStyle().ItemSpacing.x * 2.0F);
    (void)kit::snap_control("snap", &snap_step_beats_, &last_snap_beats_, kSnaps);

    kit::same_line_or_wrap(kit::zoom_buttons_width(), ImGui::GetStyle().ItemSpacing.x * 2.0F);
    (void)kit::zoom_buttons("zoom", &pixels_per_beat_, 20.0F, 240.0F, "horizontal zoom");

    kit::same_line_or_wrap(kit::icon_button_width(), ImGui::GetStyle().ItemSpacing.x * 2.0F);
    ImGui::BeginDisabled(cur_clp == nullptr);
    if (kit::icon_button("add_note", icons::kPlus, "Add a note (A4 at the clip start); or click on the grid")) {
        const std::uint32_t nid =
            bus_.add_midi_note(track_id_, clip_id_, 69, 100, 0.0, default_note_beats_);
        if (nid != 0) {
            select_only(nid);
        }
    }
    ImGui::EndDisabled();
    kit::same_line_or_wrap(kit::icon_button_width());
    ImGui::BeginDisabled(selected_notes_.empty());
    if (kit::icon_button("del_note", icons::kTrash2, "Delete the selected notes (Del)")) {
        delete_selection();
    }
    ImGui::EndDisabled();
    // M22: quantize the selection (or every note when nothing is selected) to the snap grid.
    kit::same_line_or_wrap(kit::icon_button_width());
    ImGui::BeginDisabled(cur_clp == nullptr);
    if (kit::icon_button("quantize", icons::kGrid3x3, nullptr)) {
        quantize_selection(ImGui::GetIO().KeyShift ? 0.5F : 1.0F);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Quantize: move note starts to the snap grid (Ctrl+U); Shift+click = half way");
    }
    // M23: glide mode - drag a note up/down to slant its pitch (no bend events or automation).
    kit::same_line_or_wrap(kit::icon_button_width());
    if (kit::icon_button("glide", icons::kTrendingUp, nullptr, glide_mode_)) {
        glide_mode_ = !glide_mode_;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Glide mode (Ctrl+G): drag a note's left half to slant its start, the right\n"
                          "half to slant its end (Shift = free, otherwise whole semitones).\n"
                          "Double-click a note to flatten it. The slide is played by the\n"
                          "instrument without pitch-bend events.");
    }
    if (!selected_notes_.empty()) {
        char count[32];
        std::snprintf(count, sizeof count, "%zu selected", selected_notes_.size());
        kit::same_line_or_wrap(kit::readout_width(count, "0000 selected"));
        ImGui::AlignTextToFramePadding();
        kit::readout(count, "0000 selected", tokens().text_dim);
    }
    kit::same_line_or_wrap(kit::icon_button_width());
    (void)kit::icon_button("help", icons::kCircleHelp, nullptr);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Click: add note / select   Drag: move   Drag right edge: resize\n"
            "Ctrl+Click: toggle selection   Shift+Click: add to selection\n"
            "Ctrl/Shift + drag on empty grid: box selection\n"
            "Ctrl+A: select all   Esc: deselect   Del: delete selected\n"
            "Ctrl+C / Ctrl+X / Ctrl+V: copy / cut / paste at playhead\n"
            "Ctrl+D: duplicate   Up/Down: transpose (Shift: octave)\n"
            "Left/Right: move by snap step   Right-click: delete\n"
            "Ctrl+G: glide mode (drag a note up/down to slant it)");
    }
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
    // The velocity lane gives way in a short Piano Roll, so the grid keeps most of the room.
    const float vel_h = std::clamp(avail.y * 0.2F, 24.0F * scale, 58.0F * scale);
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

    // Keyboard shortcuts act on the focused Piano Roll window (Ctrl+A, Del, Ctrl+C/X/V/D, arrows)
    prune_selection(*clip);
    handle_shortcuts(*clip);
    clip = proj.find_clip(track_id_, clip_id_); // shortcuts may have mutated the model
    if (clip == nullptr) {
        return;
    }

    follow_shown_clip();
    scrub_ruler(clip->start_beat, hovered && io.MousePos.y < grid_y0 && io.MousePos.x >= grid_x0, grid_x0, end.x);

    dl->PushClipRect(origin, end, true);
    dl->AddRectFilled(origin, end, tokens().canvas);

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
                          is_black ? tokens().window : tokens().frame);
        dl->AddLine(ImVec2(grid_x0, y1), ImVec2(end.x, y1),
                    note_in_oct == 0 ? tokens().grid_bar : tokens().grid_minor);

        // Piano key on the left
        const bool key_hovered = hovered && io.MousePos.x >= origin.x && io.MousePos.x < grid_x0 &&
                                 io.MousePos.y >= y0 && io.MousePos.y < y1;
        if (key_hovered && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            new_audition_pitch = pitch;
        }
        ImU32 key_col = is_black ? tokens().key_black : tokens().key_white;
        if (audition_pitch_ == pitch) {
            key_col = tokens().accent;
        }
        dl->AddRectFilled(ImVec2(origin.x, y0), ImVec2(grid_x0 - 2.0F, y1 - 1.0F), key_col);
        if (note_in_oct == 0 || key_hovered) {
            char key_lbl[16]{};
            std::snprintf(key_lbl, sizeof(key_lbl), "%s%d", kPitchNames[note_in_oct],
                          (pitch / 12) - 1);
            dl->AddText(ImVec2(origin.x + 4.0F * scale, y0 + 1.0F),
                        text_on(key_col),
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
                      tokens().window);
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
                    is_bar ? tokens().grid_bar
                           : (is_whole_beat ? tokens().grid_beat : tokens().grid_minor));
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
                          with_alpha(tokens().canvas, 140.0F / 255.0F));
        dl->AddLine(ImVec2(clip_end_x, origin.y), ImVec2(clip_end_x, vel_y1), tokens().accent_lo,
                    2.0F);
    }

    // 3. Velocity lane background
    dl->AddRectFilled(ImVec2(origin.x, grid_y1), ImVec2(end.x, vel_y1), tokens().canvas);
    dl->AddLine(ImVec2(origin.x, grid_y1), ImVec2(end.x, grid_y1), ink(40));
    {
        // the label doubles as the lane selector (click: Velocity / Pitch bend / CC ...)
        const std::string lbl = lane_label() + " v";
        const ImVec2 tp(origin.x + 4.0F * scale, vel_y0 + 4.0F * scale);
        const ImVec2 ts = ImGui::CalcTextSize(lbl.c_str());
        const bool over = hovered && io.MousePos.x >= tp.x && io.MousePos.x <= tp.x + ts.x &&
                          io.MousePos.y >= tp.y && io.MousePos.y <= tp.y + ts.y;
        dl->AddText(tp, over ? tokens().accent : ImGui::GetColorU32(ImGuiCol_TextDisabled), lbl.c_str());
        if (over) {
            ImGui::SetTooltip("Choose what this lane edits: note velocity, pitch bend or a controller curve");
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                ImGui::OpenPopup("##pr_lane_menu");
            }
        }
    }
    if (ImGui::BeginPopup("##pr_lane_menu")) {
        const auto pick = [&](LaneKind k, std::uint8_t n, const char* label) {
            if (ImGui::MenuItem(label, nullptr, lane_kind_ == k && (k != LaneKind::CC || lane_cc_ == n))) {
                lane_kind_ = k;
                lane_cc_ = n;
            }
        };
        pick(LaneKind::Velocity, 0, "Velocity");
        pick(LaneKind::PitchBend, 0, "Pitch bend");
        pick(LaneKind::ChannelPressure, 0, "Aftertouch (channel pressure)");
        pick(LaneKind::CC, 1, "Mod wheel (CC 1)");
        pick(LaneKind::CC, 7, "Volume (CC 7)");
        pick(LaneKind::CC, 10, "Pan (CC 10)");
        pick(LaneKind::CC, 11, "Expression (CC 11)");
        pick(LaneKind::CC, 64, "Sustain pedal (CC 64)");
        int cc = lane_cc_;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0F);
        if (ImGui::InputInt("Other CC", &cc, 1, 10, ImGuiInputTextFlags_EnterReturnsTrue)) {
            lane_kind_ = LaneKind::CC;
            lane_cc_ = static_cast<std::uint8_t>(std::clamp(cc, 0, 119));
        }
        ImGui::EndPopup();
    }

    // 4. Draw Notes + Velocity stems & handle mouse interactions
    const ImU32 note_fill = rgba_to_imu32(track->color_rgba);
    const ImU32 note_border = ink(220);

    std::uint32_t hovered_note_id = 0;
    float hovered_note_mid_x = 0.0F;
    bool hovered_right_edge = false;

    for (const core::MidiNote& n : clip->notes) {
        const float nx0 =
            grid_x0 + (static_cast<float>(n.start_beat) - scroll_beats_) * pixels_per_beat_;
        const float nx1 =
            nx0 + std::max(6.0F, static_cast<float>(n.length_beats) * pixels_per_beat_);
        const int row = top_pitch_ - static_cast<int>(n.pitch);
        const float ny0 = grid_y0 + static_cast<float>(row) * row_h + 1.0F;
        const float ny1 = ny0 + row_h - 2.0F;
        // Glide notes are slanted: the left end sits at pitch + bend_start, the right end at
        // pitch + bend_end (a plain note has both at the key's own row).
        const float top_s = ny0 - n.bend_start * row_h;
        const float top_e = ny0 - n.bend_end * row_h;
        const float body_h = ny1 - ny0;
        const float ymin = std::min(top_s, top_e);
        const float ymax = std::max(top_s, top_e) + body_h;

        const bool is_sel = is_selected(n.note_id);

        if (ymax >= grid_y0 && ymin <= grid_y1 && nx1 >= grid_x0 && nx0 <= end.x) {
            const float draw_x0 = std::max(grid_x0, nx0);
            if (n.has_glide()) {
                const std::array<ImVec2, 4> poly{ImVec2(nx0, top_s), ImVec2(nx1, top_e),
                                                  ImVec2(nx1, top_e + body_h),
                                                  ImVec2(nx0, top_s + body_h)};
                dl->AddConvexPolyFilled(poly.data(), 4, is_sel ? tokens().accent : note_fill);
                dl->AddPolyline(poly.data(), 4, is_sel ? note_border : with_alpha(tokens().shadow, 200.0F / 255.0F),
                                1.0F, ImDrawFlags_Closed);
                // Small tick at the key's own row so the nominal pitch stays readable.
                dl->AddLine(ImVec2(nx0, ny0 + body_h * 0.5F), ImVec2(nx0 + 5.0F * scale, ny0 + body_h * 0.5F),
                            ink(160), 2.0F);
            } else {
                dl->AddRectFilled(ImVec2(draw_x0, ny0), ImVec2(nx1, ny1),
                                  is_sel ? tokens().accent : note_fill, 3.0F);
                dl->AddRect(ImVec2(draw_x0, ny0), ImVec2(nx1, ny1),
                            is_sel ? note_border : with_alpha(tokens().shadow, 200.0F / 255.0F), 3.0F);
            }

            // Follow the slant under the cursor (the body is a band around the pitch line).
            const float t_x = nx1 > nx0 ? std::clamp((io.MousePos.x - nx0) / (nx1 - nx0), 0.0F, 1.0F) : 0.0F;
            const float body_top = top_s + (top_e - top_s) * t_x;
            if (hovered && io.MousePos.x >= draw_x0 && io.MousePos.x <= nx1 &&
                io.MousePos.y >= body_top && io.MousePos.y <= body_top + body_h) {
                hovered_note_id = n.note_id;
                hovered_note_mid_x = 0.5F * (nx0 + nx1);
                hovered_right_edge =
                    (nx1 - io.MousePos.x) <= std::min(8.0F * scale, (nx1 - draw_x0) * 0.35F);
            }
        }

        // Velocity stem in bottom lane
        if (lane_kind_ == LaneKind::Velocity && nx0 >= grid_x0 && nx0 <= end.x) {
            const float v_norm = static_cast<float>(n.velocity) / 127.0F;
            const float stem_top = vel_y1 - (vel_y1 - vel_y0 - 6.0F * scale) * v_norm;
            const ImU32 stem_col = is_sel ? tokens().accent : note_fill;
            dl->AddLine(ImVec2(nx0 + 2.0F, vel_y1 - 2.0F), ImVec2(nx0 + 2.0F, stem_top), stem_col,
                        3.0F * scale);
            dl->AddCircleFilled(ImVec2(nx0 + 2.0F, stem_top), 3.5F * scale, stem_col);
        }
    }

    // M25: controller / pitch-bend curve in the bottom lane
    const core::ControllerLane* ctrl_lane = nullptr;
    const core::ControllerKind ctrl_kind = lane_kind_ == LaneKind::PitchBend         ? core::ControllerKind::PitchBend
                                           : lane_kind_ == LaneKind::ChannelPressure ? core::ControllerKind::ChannelPressure
                                                                                     : core::ControllerKind::CC;
    std::uint32_t hovered_ctrl_point = 0;
    const float lane_top = vel_y0 + 4.0F * scale;
    const float lane_bottom = vel_y1 - 4.0F * scale;
    const auto ctrl_value_to_y = [&](float v) { return lane_bottom - std::clamp(v, 0.0F, 1.0F) * (lane_bottom - lane_top); };
    const auto ctrl_beat_to_x = [&](double b) {
        return grid_x0 + (static_cast<float>(b) - scroll_beats_) * pixels_per_beat_;
    };
    if (lane_kind_ != LaneKind::Velocity) {
        for (const core::ControllerLane& l : clip->controllers) {
            if (l.same_target(ctrl_kind, lane_cc_)) {
                ctrl_lane = &l;
            }
        }
        if (lane_kind_ == LaneKind::PitchBend) {
            dl->AddLine(ImVec2(grid_x0, ctrl_value_to_y(0.5F)), ImVec2(end.x, ctrl_value_to_y(0.5F)), ink(40));
        }
        if (ctrl_lane != nullptr && !ctrl_lane->points.empty()) {
            const ImU32 col = with_alpha(tokens().info, 235.0F / 255.0F);
            const auto& pts = ctrl_lane->points;
            dl->AddLine(ImVec2(grid_x0, ctrl_value_to_y(pts.front().value)),
                        ImVec2(std::max(grid_x0, ctrl_beat_to_x(pts.front().beat)), ctrl_value_to_y(pts.front().value)),
                        with_alpha(tokens().info, 110.0F / 255.0F), 1.5F);
            for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
                dl->AddLine(ImVec2(ctrl_beat_to_x(pts[i].beat), ctrl_value_to_y(pts[i].value)),
                            ImVec2(ctrl_beat_to_x(pts[i + 1].beat), ctrl_value_to_y(pts[i + 1].value)), col, 2.0F);
            }
            dl->AddLine(ImVec2(ctrl_beat_to_x(pts.back().beat), ctrl_value_to_y(pts.back().value)),
                        ImVec2(clip_end_x, ctrl_value_to_y(pts.back().value)), with_alpha(tokens().info, 110.0F / 255.0F), 1.5F);
            for (const core::ControllerPoint& pt : pts) {
                const float px = ctrl_beat_to_x(pt.beat);
                const float py = ctrl_value_to_y(pt.value);
                if (px < grid_x0 - 6.0F || px > end.x + 6.0F) {
                    continue;
                }
                const float dx = io.MousePos.x - px;
                const float dy = io.MousePos.y - py;
                const bool hot = hovered && dx * dx + dy * dy <= (9.0F * scale) * (9.0F * scale);
                if (hot) {
                    hovered_ctrl_point = pt.point_id;
                    ImGui::SetTooltip("Beat %.2f, value %.0f%% - drag to move, right-click to delete", pt.beat,
                                      static_cast<double>(pt.value * 100.0F));
                }
                dl->AddCircleFilled(ImVec2(px, py), (hot || ctrl_drag_point_ == pt.point_id ? 5.0F : 4.0F) * scale,
                                    hot || ctrl_drag_point_ == pt.point_id ? tokens().text : tokens().accent);
            }
        } else {
            dl->AddText(ImVec2(grid_x0 + 8.0F * scale, vel_y0 + 4.0F * scale), tokens().text_faint,
                        "Click to draw a curve");
        }
    }

    // Handle mouse click / drag start
    const bool in_grid =
        hovered && io.MousePos.x >= grid_x0 && io.MousePos.y >= grid_y0 && io.MousePos.y < grid_y1;
    const bool in_vel =
        hovered && io.MousePos.x >= grid_x0 && io.MousePos.y >= vel_y0 && io.MousePos.y <= vel_y1;
    const double mouse_beat_now =
        static_cast<double>(scroll_beats_) +
        static_cast<double>(io.MousePos.x - grid_x0) / static_cast<double>(pixels_per_beat_);
    // Continuous pitch coordinate: note `p` occupies [p, p + 1).
    const float mouse_pitch_f =
        static_cast<float>(top_pitch_ + 1) - (io.MousePos.y - grid_y0) / row_h;
    const bool mod_ctrl = io.KeyCtrl;
    const bool mod_shift = io.KeyShift;

    if (in_grid && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hovered_note_id != 0) {
        // Right-click deletes the whole selection if the note is part of it, else just that note.
        if (is_selected(hovered_note_id) && selected_notes_.size() > 1) {
            delete_selection();
        } else {
            bus_.delete_midi_note(track_id_, clip_id_, hovered_note_id);
            std::erase(selected_notes_, hovered_note_id);
        }
    } else if (in_grid && glide_mode_ && hovered_note_id != 0 &&
               ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        // Double-click in glide mode flattens the note(s).
        std::vector<core::MidiNote> flat;
        for (const core::MidiNote& n : clip->notes) {
            if ((n.note_id == hovered_note_id ||
                 (is_selected(hovered_note_id) && is_selected(n.note_id))) && n.has_glide()) {
                core::MidiNote u = n;
                u.bend_start = 0.0F;
                u.bend_end = 0.0F;
                flat.push_back(u);
            }
        }
        if (!flat.empty()) {
            bus_.break_coalescing();
            bus_.update_midi_notes(track_id_, clip_id_, flat, false, "Flatten Glide");
        }
        drag_mode_ = DragMode::None;
    } else if (in_grid && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const int click_row = static_cast<int>((io.MousePos.y - grid_y0) / row_h);
        const int click_pitch = std::clamp(top_pitch_ - click_row, 0, 127);

        if (hovered_note_id != 0) {
            if (mod_ctrl) {
                // Ctrl+Click toggles the note in/out of the selection (no drag).
                toggle_selected(hovered_note_id);
            } else {
                if (mod_shift) {
                    add_selected(hovered_note_id);
                } else if (!is_selected(hovered_note_id)) {
                    select_only(hovered_note_id);
                }
                // Start a group move/resize of the whole selection (or a glide drag).
                drag_note_id_ = hovered_note_id;
                drag_mode_ = hovered_right_edge ? DragMode::ResizeNote : DragMode::MoveNote;
                if (glide_mode_) {
                    drag_mode_ = DragMode::GlideNote;
                    glide_end_ = io.MousePos.x >= hovered_note_mid_x;
                    drag_anchor_pitch_f_ = mouse_pitch_f;
                }
                drag_anchor_beat_ = mouse_beat_now;
                drag_anchor_pitch_ = click_pitch;
                drag_moved_ = false;
                drag_orig_notes_.clear();
                for (const core::MidiNote& n : clip->notes) {
                    if (is_selected(n.note_id)) {
                        drag_orig_notes_.push_back(n);
                    }
                }
            }
        } else if (mod_ctrl || mod_shift) {
            // Ctrl/Shift + drag on empty grid: rubber-band (box) selection, additive.
            drag_mode_ = DragMode::Marquee;
            marquee_beat0_ = mouse_beat_now;
            marquee_pitch0_ = mouse_pitch_f;
            marquee_additive_ = true;
        } else {
            // Plain click on empty grid: deselect all and insert a new snapped note.
            clear_selection();
            const double start_b =
                snap_step_beats_ > 0.0
                    ? std::floor(std::max(0.0, mouse_beat_now) / snap_step_beats_) * snap_step_beats_
                    : std::max(0.0, mouse_beat_now);
            if (start_b < clip->length_beats) {
                const std::uint32_t new_id =
                    bus_.add_midi_note(track_id_, clip_id_, static_cast<std::uint8_t>(click_pitch),
                                       100, start_b, default_note_beats_);
                clip = proj.find_clip(track_id_, clip_id_);
                if (new_id != 0 && clip != nullptr) {
                    select_only(new_id);
                    drag_note_id_ = new_id;
                    drag_mode_ = DragMode::ResizeNote;
                    drag_anchor_beat_ = start_b + default_note_beats_;
                    drag_anchor_pitch_ = click_pitch;
                    drag_moved_ = false;
                    drag_orig_notes_.clear();
                    for (const core::MidiNote& n : clip->notes) {
                        if (n.note_id == new_id) {
                            drag_orig_notes_.push_back(n);
                        }
                    }
                }
            }
        }
    } else if (in_vel && lane_kind_ != LaneKind::Velocity && ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
               hovered_ctrl_point != 0) {
        (void)bus_.delete_controller_point(track_id_, clip_id_, ctrl_kind, lane_cc_, hovered_ctrl_point);
    } else if (in_vel && lane_kind_ != LaneKind::Velocity && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hovered_ctrl_point != 0) {
            ctrl_drag_point_ = hovered_ctrl_point;
        } else {
            const float v = std::clamp((lane_bottom - io.MousePos.y) / std::max(1.0F, lane_bottom - lane_top), 0.0F, 1.0F);
            ctrl_drag_point_ = bus_.add_controller_point(track_id_, clip_id_, ctrl_kind, lane_cc_,
                                                         std::clamp(snap_beat(mouse_beat_now), 0.0, clip->length_beats), v, true);
        }
        drag_mode_ = DragMode::EditController;
    } else if (in_vel && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        drag_mode_ = DragMode::EditVelocity;
    }
    if (clip == nullptr) {
        dl->PopClipRect();
        return;
    }

    // Ongoing drag updates
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && drag_mode_ != DragMode::None) {
        const int mouse_row = static_cast<int>(std::floor((io.MousePos.y - grid_y0) / row_h));
        const int mouse_pitch = std::clamp(top_pitch_ - mouse_row, 0, 127);

        if (drag_mode_ == DragMode::GlideNote && !drag_orig_notes_.empty()) {
            // Whole semitones unless Shift is held; applies to every selected note.
            float semis = mouse_pitch_f - drag_anchor_pitch_f_;
            if (!io.KeyShift) {
                semis = std::round(semis);
            }
            std::vector<core::MidiNote> updated = drag_orig_notes_;
            for (core::MidiNote& n : updated) {
                float& end = glide_end_ ? n.bend_end : n.bend_start;
                end = std::clamp(end + semis, -core::kMaxGlideSemitones, core::kMaxGlideSemitones);
            }
            drag_moved_ = drag_moved_ || std::fabs(semis) > 1e-3F;
            if (drag_moved_) {
                bus_.update_midi_notes(track_id_, clip_id_, updated, true, "Glide Notes");
                ImGui::SetTooltip("%s %+.1f st", glide_end_ ? "End" : "Start",
                                  static_cast<double>(glide_end_ ? updated.front().bend_end
                                                                 : updated.front().bend_start));
            }
        } else if ((drag_mode_ == DragMode::MoveNote || drag_mode_ == DragMode::ResizeNote) &&
            !drag_orig_notes_.empty()) {
            // Anchor note decides the snapped delta so the whole group stays on the grid.
            const core::MidiNote* anchor = &drag_orig_notes_.front();
            for (const core::MidiNote& n : drag_orig_notes_) {
                if (n.note_id == drag_note_id_) {
                    anchor = &n;
                    break;
                }
            }
            std::vector<core::MidiNote> updated = drag_orig_notes_;
            if (drag_mode_ == DragMode::MoveNote) {
                // Clamp the beat delta so no note goes before 0 or past the clip end.
                double min_start = clip->length_beats;
                double max_start = 0.0;
                int min_pitch = 127;
                int max_pitch = 0;
                for (const core::MidiNote& n : drag_orig_notes_) {
                    min_start = std::min(min_start, n.start_beat);
                    max_start = std::max(max_start, n.start_beat);
                    min_pitch = std::min(min_pitch, static_cast<int>(n.pitch));
                    max_pitch = std::max(max_pitch, static_cast<int>(n.pitch));
                }
                const double raw_anchor = anchor->start_beat + (mouse_beat_now - drag_anchor_beat_);
                double d_beat = snap_beat(std::max(0.0, raw_anchor)) - anchor->start_beat;
                d_beat = std::clamp(d_beat, -min_start, clip->length_beats - 0.0625 - max_start);
                const int d_pitch =
                    std::clamp(mouse_pitch - drag_anchor_pitch_, -min_pitch, 127 - max_pitch);
                for (core::MidiNote& n : updated) {
                    n.start_beat += d_beat;
                    n.pitch = static_cast<std::uint8_t>(static_cast<int>(n.pitch) + d_pitch);
                }
                drag_moved_ = drag_moved_ || std::fabs(d_beat) > 1e-9 || d_pitch != 0;
            } else {
                const double step_min = snap_step_beats_ > 0.0 ? snap_step_beats_ : 0.0625;
                const double raw_len =
                    std::max(step_min, anchor->length_beats + (mouse_beat_now - drag_anchor_beat_));
                const double new_anchor_len = std::max(step_min, snap_beat(raw_len));
                const double d_len = new_anchor_len - anchor->length_beats;
                for (core::MidiNote& n : updated) {
                    n.length_beats = std::max(step_min, n.length_beats + d_len);
                }
                default_note_beats_ = new_anchor_len;
                drag_moved_ = drag_moved_ || std::fabs(d_len) > 1e-9;
            }
            if (drag_moved_) {
                bus_.update_midi_notes(track_id_, clip_id_, updated, true,
                                       drag_mode_ == DragMode::MoveNote ? "Move MIDI Notes"
                                                                        : "Resize MIDI Notes");
            }
        } else if (drag_mode_ == DragMode::EditController) {
            if (ctrl_drag_point_ != 0) {
                const float v = std::clamp((lane_bottom - io.MousePos.y) / std::max(1.0F, lane_bottom - lane_top), 0.0F, 1.0F);
                const double b = std::clamp(io.KeyAlt ? mouse_beat_now : snap_beat(mouse_beat_now), 0.0, clip->length_beats);
                (void)bus_.move_controller_point(track_id_, clip_id_, ctrl_kind, lane_cc_, ctrl_drag_point_, b, v, true);
            }
        } else if (drag_mode_ == DragMode::EditVelocity) {
            const float norm_y = std::clamp((vel_y1 - io.MousePos.y) /
                                                std::max(1.0F, vel_y1 - vel_y0 - 6.0F * scale),
                                            0.01F, 1.0F);
            const auto new_vel =
                static_cast<std::uint8_t>(std::clamp(static_cast<int>(norm_y * 127.0F), 1, 127));

            // Closest note horizontally to the cursor; if it is selected, edit the whole selection.
            std::uint32_t target_id = 0;
            double best_dist = 0.5;
            for (const core::MidiNote& n : clip->notes) {
                const double d = std::fabs(n.start_beat - mouse_beat_now);
                if (d < best_dist) {
                    best_dist = d;
                    target_id = n.note_id;
                }
            }
            if (target_id != 0) {
                const bool group = is_selected(target_id) && selected_notes_.size() > 1;
                std::vector<core::MidiNote> updated;
                for (const core::MidiNote& n : clip->notes) {
                    if (n.note_id == target_id || (group && is_selected(n.note_id))) {
                        core::MidiNote u = n;
                        u.velocity = new_vel;
                        updated.push_back(u);
                    }
                }
                if (!group) {
                    select_only(target_id);
                }
                bus_.update_midi_notes(track_id_, clip_id_, updated, true, "Edit Velocity");
            }
        } else if (drag_mode_ == DragMode::Marquee) {
            // Draw the rubber-band rectangle (selection is applied on release).
            const float mx0 = grid_x0 + (static_cast<float>(marquee_beat0_) - scroll_beats_) *
                                            pixels_per_beat_;
            const float my0 =
                grid_y0 + (static_cast<float>(top_pitch_ + 1) - marquee_pitch0_) * row_h;
            const ImVec2 r_min(std::min(mx0, io.MousePos.x), std::min(my0, io.MousePos.y));
            const ImVec2 r_max(std::max(mx0, io.MousePos.x), std::max(my0, io.MousePos.y));
            dl->AddRectFilled(r_min, r_max, tokens().accent_soft);
            dl->AddRect(r_min, r_max, tokens().accent, 0.0F, 1.5F);
        }
    } else if (drag_mode_ != DragMode::None) {
        if (drag_mode_ == DragMode::Marquee) {
            const double b0 = std::min(marquee_beat0_, mouse_beat_now);
            const double b1 = std::max(marquee_beat0_, mouse_beat_now);
            const float p0 = std::min(marquee_pitch0_, mouse_pitch_f);
            const float p1 = std::max(marquee_pitch0_, mouse_pitch_f);
            if (!marquee_additive_) {
                clear_selection();
            }
            for (const core::MidiNote& n : clip->notes) {
                const auto np = static_cast<float>(n.pitch);
                const bool beat_hit = n.start_beat < b1 && (n.start_beat + n.length_beats) > b0;
                const bool pitch_hit = np < p1 && (np + 1.0F) > p0;
                if (beat_hit && pitch_hit) {
                    add_selected(n.note_id);
                }
            }
        }
        drag_mode_ = DragMode::None;
        drag_note_id_ = 0;
        ctrl_drag_point_ = 0;
        drag_orig_notes_.clear();
        bus_.break_coalescing();
    }

    clip = proj.find_clip(track_id_, clip_id_); // drags may have mutated the model
    if (clip == nullptr) {
        dl->PopClipRect();
        return;
    }

    update_note_preview(*clip);

    // 5. Playhead relative to this clip (also past its end, where a click on the ruler may put it)
    const double rel_play_beat = engine_.transport().beat_position() - clip->start_beat;
    if (rel_play_beat >= 0.0) {
        const float px =
            grid_x0 + (static_cast<float>(rel_play_beat) - scroll_beats_) * pixels_per_beat_;
        if (px >= grid_x0 && px <= end.x) {
            dl->AddLine(ImVec2(px, origin.y), ImVec2(px, vel_y1), tokens().accent, scrubbing_ ? 3.0F : 2.0F);
            const float hw = 6.0F * scale; // the handle on the ruler, as on the Timeline
            dl->AddTriangleFilled(ImVec2(px - hw, origin.y), ImVec2(px + hw, origin.y),
                                  ImVec2(px, origin.y + ruler_h * 0.7F), tokens().accent);
        }
    }

    dl->PopClipRect();
    drawn_ = true;
}

// ---- Selection helpers ---------------------------------------------------------------------------

bool PianoRollView::is_selected(std::uint32_t note_id) const noexcept {
    return std::ranges::find(selected_notes_, note_id) != selected_notes_.end();
}

void PianoRollView::select_only(std::uint32_t note_id) {
    selected_notes_.clear();
    selected_notes_.push_back(note_id);
}

void PianoRollView::toggle_selected(std::uint32_t note_id) {
    if (is_selected(note_id)) {
        std::erase(selected_notes_, note_id);
    } else {
        selected_notes_.push_back(note_id);
    }
}

void PianoRollView::add_selected(std::uint32_t note_id) {
    if (!is_selected(note_id)) {
        selected_notes_.push_back(note_id);
    }
}

void PianoRollView::prune_selection(const core::ClipModel& clip) {
    std::erase_if(selected_notes_, [&clip](std::uint32_t id) {
        return std::ranges::none_of(clip.notes,
                                    [id](const core::MidiNote& n) { return n.note_id == id; });
    });
}

// ---- Keyboard shortcuts --------------------------------------------------------------------------

void PianoRollView::handle_shortcuts(const core::ClipModel& clip) {
    // Only when the Piano Roll window (or one of its children) has keyboard focus and no text
    // field is being edited. Ctrl+Z / Ctrl+Y stay global (AppShell).
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) ||
        ImGui::GetIO().WantTextInput) {
        return;
    }
    const ImGuiInputFlags repeat = ImGuiInputFlags_Repeat;

    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_A)) {
        selected_notes_.clear();
        for (const core::MidiNote& n : clip.notes) {
            selected_notes_.push_back(n.note_id);
        }
        return;
    }
    if (ImGui::Shortcut(ImGuiKey_Escape)) {
        clear_selection();
        return;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_G)) {
        glide_mode_ = !glide_mode_;
        return;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_C)) {
        copy_selection(clip);
        return;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_X)) {
        copy_selection(clip);
        delete_selection();
        return;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_V)) {
        // Paste at the playhead if it lies inside this clip, otherwise right after the clipboard
        // block's original position.
        const double rel_play = engine_.transport().beat_position() - clip.start_beat;
        double at = -1.0;
        if (rel_play >= 0.0 && rel_play < clip.length_beats) {
            at = snap_beat(rel_play);
        }
        paste_clipboard(clip, at);
        return;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_U)) {
        quantize_selection(1.0F);
        return;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_D)) {
        // Duplicate: copy the selection and paste it right after its own end.
        copy_selection(clip);
        paste_clipboard(clip, -1.0);
        return;
    }
    if (selected_notes_.empty()) {
        return;
    }
    if (ImGui::Shortcut(ImGuiKey_Delete) || ImGui::Shortcut(ImGuiKey_Backspace)) {
        delete_selection();
        return;
    }
    const double step = snap_step_beats_ > 0.0 ? snap_step_beats_ : 0.25;
    if (ImGui::Shortcut(ImGuiKey_UpArrow, repeat)) {
        nudge_selection(clip, 1, 0.0);
    } else if (ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_UpArrow, repeat)) {
        nudge_selection(clip, 12, 0.0);
    } else if (ImGui::Shortcut(ImGuiKey_DownArrow, repeat)) {
        nudge_selection(clip, -1, 0.0);
    } else if (ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_DownArrow, repeat)) {
        nudge_selection(clip, -12, 0.0);
    } else if (ImGui::Shortcut(ImGuiKey_RightArrow, repeat)) {
        nudge_selection(clip, 0, step);
    } else if (ImGui::Shortcut(ImGuiKey_LeftArrow, repeat)) {
        nudge_selection(clip, 0, -step);
    }
}

void PianoRollView::delete_selection() {
    if (selected_notes_.empty()) {
        return;
    }
    bus_.delete_midi_notes(track_id_, clip_id_, selected_notes_);
    clear_selection();
}

void PianoRollView::copy_selection(const core::ClipModel& clip) {
    clipboard_.clear();
    for (const core::MidiNote& n : clip.notes) {
        if (is_selected(n.note_id)) {
            clipboard_.push_back(n);
        }
    }
}

void PianoRollView::paste_clipboard(const core::ClipModel& clip, double at_beat) {
    if (clipboard_.empty()) {
        return;
    }
    double first = clipboard_.front().start_beat;
    double last_end = 0.0;
    for (const core::MidiNote& n : clipboard_) {
        first = std::min(first, n.start_beat);
        last_end = std::max(last_end, n.start_beat + n.length_beats);
    }
    // at_beat < 0: place the block right after its own end (duplicate semantics).
    const double target = at_beat >= 0.0 ? at_beat : snap_beat(last_end);
    const double offset = target - first;

    std::vector<core::MidiNote> to_add;
    for (core::MidiNote n : clipboard_) {
        n.start_beat += offset;
        if (n.start_beat < clip.length_beats) {
            to_add.push_back(n);
        }
    }
    const std::vector<std::uint32_t> ids =
        bus_.add_midi_notes(track_id_, clip_id_, to_add, "Paste MIDI Notes");
    if (!ids.empty()) {
        selected_notes_ = ids;
        // Keep subsequent Ctrl+D presses chaining forward.
        copy_selection(*bus_.model().find_clip(track_id_, clip_id_));
    }
}

void PianoRollView::nudge_selection(const core::ClipModel& clip, int semitones, double beats) {
    std::vector<core::MidiNote> updated;
    int min_pitch = 127;
    int max_pitch = 0;
    double min_start = clip.length_beats;
    double max_start = 0.0;
    for (const core::MidiNote& n : clip.notes) {
        if (is_selected(n.note_id)) {
            updated.push_back(n);
            min_pitch = std::min(min_pitch, static_cast<int>(n.pitch));
            max_pitch = std::max(max_pitch, static_cast<int>(n.pitch));
            min_start = std::min(min_start, n.start_beat);
            max_start = std::max(max_start, n.start_beat);
        }
    }
    if (updated.empty()) {
        return;
    }
    const int d_pitch = std::clamp(semitones, -min_pitch, 127 - max_pitch);
    const double d_beat = std::clamp(beats, -min_start, clip.length_beats - 0.0625 - max_start);
    if (d_pitch == 0 && std::fabs(d_beat) < 1e-9) {
        return;
    }
    for (core::MidiNote& n : updated) {
        n.pitch = static_cast<std::uint8_t>(static_cast<int>(n.pitch) + d_pitch);
        n.start_beat += d_beat;
    }
    bus_.update_midi_notes(track_id_, clip_id_, updated, false,
                           d_pitch != 0 ? "Transpose MIDI Notes" : "Nudge MIDI Notes");
}

std::string PianoRollView::lane_label() const {
    switch (lane_kind_) {
    case LaneKind::Velocity:
        return "Vel";
    case LaneKind::PitchBend:
        return "Bend";
    case LaneKind::ChannelPressure:
        return "AT";
    case LaneKind::CC:
        return lane_cc_ == 1 ? "Mod" : lane_cc_ == 7 ? "Vol" : lane_cc_ == 10 ? "Pan" : lane_cc_ == 11 ? "Expr"
               : lane_cc_ == 64 ? "Sust" : "CC" + std::to_string(lane_cc_);
    }
    return "Vel";
}

void PianoRollView::quantize_selection(float strength) {
    const double grid = snap_step_beats_ > 0.0 ? snap_step_beats_ : 0.25;
    (void)bus_.quantize_notes(track_id_, clip_id_, selected_notes_, grid, strength);
}

} // namespace baccan::ui

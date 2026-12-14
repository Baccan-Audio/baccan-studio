#include "ui/panels/timeline_view.hpp"

#include "audio/track_render.hpp"
#include "core/audio_stretch.hpp"
#include "core/clip_channels.hpp"
#include "core/wav_io.hpp"
#include "plugins/plugin_scanner.hpp"
#include "ui/fonts.hpp"
#include "ui/icons.hpp"
#include "ui/kit.hpp"
#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <numbers>
#include <string>

namespace baccan::ui {

namespace {

constexpr float kMinPixelsPerBeat = 4.0F;
constexpr float kMaxPixelsPerBeat = 256.0F;
constexpr float kHeaderWidth = 222.0F;
constexpr float kLaneHeight = 62.0F;

ImU32 rgba_to_imu32(std::uint32_t rgba, std::uint32_t alpha_override = 0) noexcept {
    const std::uint32_t r = (rgba >> 24U) & 0xFFU;
    const std::uint32_t g = (rgba >> 16U) & 0xFFU;
    const std::uint32_t b = (rgba >> 8U) & 0xFFU;
    const std::uint32_t a = alpha_override > 0 ? alpha_override : (rgba & 0xFFU);
    return IM_COL32(r, g, b, a);
}

} // namespace

TimelineView::TimelineView(audio::AudioEngine& engine, core::CommandBus& command_bus,
                           PianoRollView& piano_roll) noexcept
    : engine_(engine)
    , bus_(command_bus)
    , piano_roll_(piano_roll) {
}

double TimelineView::snap_beat(double beat) const noexcept {
    const double clamped = std::max(0.0, beat);
    if (snap_step_beats_ <= 0.0) {
        return clamped;
    }
    return std::round(clamped / snap_step_beats_) * snap_step_beats_;
}

void TimelineView::draw_toolbar() {
    const core::ProjectModel& proj = bus_.model();

    if (kit::icon_button("add_track", icons::kPlus, "Add a track")) {
        ImGui::OpenPopup("##add_track_menu");
    }
    if (ImGui::BeginPopup("##add_track_menu")) { // body kept at the old indentation (small diff)
    if (ImGui::MenuItem("Instrument track")) {
        char name[32]{};
        std::snprintf(name, sizeof(name), "Synth %u", static_cast<unsigned>(proj.next_track_id));
        const std::uint32_t tid =
            bus_.create_track(core::TrackCategory::Instrument, name, 0xE0A030FF);
        if (tid != 0) {
            selected_track_id_ = tid;
            engine_.set_active_midi_track_id(tid);
        }
    }
    ImGui::SetItemTooltip("Create a new 1:1 Instrument Track (Baccan Basic Synth)");

    if (ImGui::MenuItem("Audio track")) {
        char name[32]{};
        std::snprintf(name, sizeof(name), "Audio %u", static_cast<unsigned>(proj.next_track_id));
        const std::uint32_t tid =
            bus_.create_track(core::TrackCategory::Audio, name, 0x56B870FF, "");
        if (tid != 0) {
            selected_track_id_ = tid;
        }
    }
    ImGui::SetItemTooltip("Create a new 1:1 Audio Track");

    if (ImGui::MenuItem("Aux return")) {
        char name[32]{};
        std::snprintf(name, sizeof(name), "Aux %u", static_cast<unsigned>(proj.next_track_id));
        const std::uint32_t tid = bus_.create_track(core::TrackCategory::Aux, name, 0x408CE6FF, "");
        if (tid != 0) {
            bus_.load_device(tid, 0, "builtin.reverb");
        }
    }
    ImGui::SetItemTooltip("Create a new Aux Return Track");

    if (ImGui::MenuItem("Group track")) {
        char name[32]{};
        std::snprintf(name, sizeof(name), "Group %u", static_cast<unsigned>(proj.next_track_id));
        const std::uint32_t tid =
            bus_.create_track(core::TrackCategory::Group, name, 0x9A6FD0FF, "");
        if (tid != 0) {
            selected_track_id_ = tid;
        }
    }
    ImGui::SetItemTooltip("Create a Group (bus) track: route tracks into it from the track "
                          "menu (Output) or the Mixer strip");
    ImGui::EndPopup();
    }

    const core::TrackModel* sel_trk = proj.find_track(selected_track_id_);
    if (sel_trk != nullptr && sel_trk->kind == core::TrackCategory::Instrument) {
        kit::same_line_or_wrap(kit::icon_button_width());
        char tip[160];
        std::snprintf(tip, sizeof tip, "New MIDI clip on %s, after its last clip (opens it in the Piano Roll)",
                      sel_trk->name.c_str());
        if (kit::icon_button("new_midi_clip", icons::kFilePlus, tip)) {
            double start_b = 0.0;
            for (const core::ClipModel& c : sel_trk->clips) {
                start_b = std::max(start_b, c.start_beat + c.length_beats);
            }
            const std::uint32_t cid = bus_.create_midi_clip(
                selected_track_id_, "MIDI Clip", start_b, 4.0,
                {{0, 60, 100, 0.0, 1.0}, {0, 64, 100, 1.0, 1.0}, {0, 67, 100, 2.0, 2.0}});
            if (cid != 0) {
                select_clip_only(selected_track_id_, cid);
                piano_roll_.open_clip(selected_track_id_, cid);
            }
        }
    }

    static constexpr std::array<kit::SnapStep, 4> kSnaps = {{
        {"1/4 beat", 0.25}, {"1/2 beat", 0.5}, {"1 beat", 1.0}, {"1 bar", 4.0}}};
    kit::same_line_or_wrap(kit::snap_control_width(kSnaps), ImGui::GetStyle().ItemSpacing.x * 2.0F);
    (void)kit::snap_control("snap", &snap_step_beats_, &last_snap_beats_, kSnaps);

    kit::same_line_or_wrap(kit::icon_button_width(), ImGui::GetStyle().ItemSpacing.x * 2.0F);
    const bool loop_en = proj.transport.loop_enabled;
    if (kit::icon_button("loop", icons::kRepeat, nullptr, loop_en)) {
        bus_.set_transport_loop(!loop_en, proj.transport.loop_start_beats, proj.transport.loop_end_beats);
        engine_.submit_command(audio::EngineCommand::make_loop(
            !loop_en, static_cast<float>(proj.transport.loop_start_beats),
            static_cast<float>(proj.transport.loop_end_beats)));
    }
    ImGui::SetItemTooltip("Loop %.2f - %.2f beats (Ctrl+L); drag on the loop strip to set it",
                          proj.transport.loop_start_beats, proj.transport.loop_end_beats);

    kit::same_line_or_wrap(kit::zoom_buttons_width(), ImGui::GetStyle().ItemSpacing.x * 2.0F);
    (void)kit::zoom_buttons("zoom", &pixels_per_beat_, kMinPixelsPerBeat, kMaxPixelsPerBeat, "horizontal zoom");
}

void TimelineView::draw() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const core::ProjectModel& proj = bus_.model();

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x <= 1.0F || avail.y <= 1.0F) {
        return;
    }
    // Headers take about a third of a narrow Timeline (names elide; buttons keep their size).
    const float header_w = std::clamp(avail.x * 0.32F, 170.0F * scale, kHeaderWidth * scale);
    // Ruler = marker lane + loop strip + time strip (M14)
    const float time_h = ImGui::GetFrameHeight();
    // A short Timeline (compact window) gets slimmer ruler strips, so more of the tracks show.
    const float ruler_k = avail.y < time_h * 12.0F ? 0.75F : 1.0F;
    const float marker_h = time_h * 0.95F * ruler_k;
    const float loop_h = time_h * 0.55F * ruler_k;
    const float tempo_h = time_h * 0.85F * ruler_k; // M25 tempo / signature strip
    // 0.2 Teleprompter: the Lyrics lane, under the time strip, only when the song has lyrics.
    const float lyrics_h = proj.lyrics.empty() ? 0.0F : time_h * 1.05F * ruler_k;
    const float ruler_h = tempo_h + marker_h + loop_h + time_h + lyrics_h;
    const float tempo_y0 = origin.y;
    const float marker_y0 = origin.y + tempo_h;
    const float loop_y0 = marker_y0 + marker_h;
    const float time_y0 = loop_y0 + loop_h;
    const float lane_h = kLaneHeight * scale;
    const float lane_x0 = origin.x + header_w;
    const ImVec2 end(origin.x + avail.x, origin.y + avail.y);

    ImGui::InvisibleButton("##timeline_canvas", avail,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);

    // Accept Drag & Drop from BrowserPanel (WAV samples & Plugins, M7)
    if (ImGui::BeginDragDropTarget()) {
        const double drop_beat = snap_beat(std::max(
            0.0, static_cast<double>(scroll_beats_) +
                     static_cast<double>(io.MousePos.x - lane_x0) /
                         static_cast<double>(pixels_per_beat_)));
        if (const ImGuiPayload* wav_payload = ImGui::AcceptDragDropPayload("BACCAN_WAV_PATH")) {
            const std::filesystem::path wav_path(static_cast<const char*>(wav_payload->Data));
            if (auto buf = core::load_audio_file(wav_path); buf != nullptr && buf->frame_count() > 0) {
                std::uint32_t target_tid = 0;
                if (const core::TrackModel* sel = proj.find_track(selected_track_id_);
                    sel != nullptr && sel->kind == core::TrackCategory::Audio) {
                    target_tid = sel->track_id;
                } else {
                    for (const core::TrackModel& tm : proj.tracks) {
                        if (tm.kind == core::TrackCategory::Audio) {
                            target_tid = tm.track_id;
                            break;
                        }
                    }
                }
                if (target_tid == 0U) {
                    target_tid = bus_.create_track(core::TrackCategory::Audio,
                                                   wav_path.stem().string(), 0x4EA378FF);
                }
                if (target_tid != 0U) {
                    const double dur_sec =
                        static_cast<double>(buf->frame_count()) /
                        std::max(1.0, static_cast<double>(buf->sample_rate));
                    const auto& tempo = engine_.transport().tempo_map();
                    const double dur_beats = std::max(
                        0.25, tempo.beat_at_seconds(tempo.seconds_at(drop_beat) + dur_sec) - drop_beat);
                    (void)bus_.create_audio_clip(target_tid, wav_path.stem().string(), drop_beat,
                                                 dur_beats, wav_path.string(), std::move(buf));
                }
            }
        }
        if (const ImGuiPayload* plug_payload = ImGui::AcceptDragDropPayload("BACCAN_PLUGIN_ID")) {
            const std::string plugin_id(static_cast<const char*>(plug_payload->Data));
            if (const auto desc = plugins::PluginScanner::global().find_descriptor(plugin_id);
                desc.has_value()) {
                if (desc->is_instrument) {
                    std::uint32_t tid = selected_track_id_;
                    const core::TrackModel* sel = proj.find_track(tid);
                    if (sel == nullptr || sel->kind != core::TrackCategory::Instrument) {
                        tid = bus_.create_track(core::TrackCategory::Instrument, desc->name,
                                                0xD49B3DFF, plugin_id);
                    } else {
                        (void)bus_.load_device(tid, -1, plugin_id);
                    }
                } else if (desc->is_effect) {
                    std::uint32_t tid = selected_track_id_;
                    const core::TrackModel* sel = proj.find_track(tid);
                    if (sel == nullptr && !proj.tracks.empty()) {
                        sel = &proj.tracks.front();
                        tid = sel->track_id;
                    }
                    if (sel != nullptr) {
                        int slot = 0;
                        for (std::size_t i = 0; i < core::TrackModel::kMaxInserts; ++i) {
                            if (!sel->inserts[i].has_value()) {
                                slot = static_cast<int>(i);
                                break;
                            }
                        }
                        (void)bus_.load_device(tid, slot, plugin_id);
                    }
                }
            }
        }
        ImGui::EndDragDropTarget();
    }

    const bool hovered = ImGui::IsItemHovered();
    bool left_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    bool right_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    const bool double_clicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);

    // Vertical scrolling: all track rows plus the open automation rows may not fit.
    const float rows_top = origin.y + ruler_h;
    const float view_h = std::max(1.0F, end.y - rows_top);
    const float auto_head_h = 24.0F * scale;
    const float auto_lane_h = 52.0F * scale;
    float content_h = 0.0F;
    for (const core::TrackModel& trk : proj.tracks) {
        content_h += lane_h;
        if (const auto it = auto_expanded_.find(trk.track_id); it != auto_expanded_.end() && it->second) {
            content_h += auto_head_h + auto_lane_h * static_cast<float>(trk.automation_lanes.size());
        }
    }
    const float max_scroll_y = std::max(0.0F, content_h - view_h);
    const float bar_w = max_scroll_y > 0.0F ? 10.0F * scale : 0.0F;
    const float thumb_h = max_scroll_y > 0.0F ? std::max(24.0F * scale, view_h * view_h / content_h) : 0.0F;
    const float thumb_range = std::max(1.0F, view_h - thumb_h);
    if (max_scroll_y > 0.0F && hovered && left_clicked && io.MousePos.x >= end.x - bar_w &&
        io.MousePos.y >= rows_top) {
        const float thumb_y = rows_top + thumb_range * (scroll_y_ / max_scroll_y);
        const bool on_thumb = io.MousePos.y >= thumb_y && io.MousePos.y <= thumb_y + thumb_h;
        scrollbar_grab_ = on_thumb ? io.MousePos.y - thumb_y : thumb_h * 0.5F;
        dragging_scrollbar_ = true;
        left_clicked = false;
    }
    if (dragging_scrollbar_) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            scroll_y_ = (io.MousePos.y - scrollbar_grab_ - rows_top) / thumb_range * max_scroll_y;
        } else {
            dragging_scrollbar_ = false;
        }
    }

    const bool over_headers = io.MousePos.x < lane_x0 && io.MousePos.y >= rows_top;
    if (hovered && io.MouseWheel != 0.0F && over_headers && !io.KeyCtrl) {
        scroll_y_ -= io.MouseWheel * lane_h * 0.75F;
    } else if (hovered && io.MouseWheel != 0.0F) {
        if (io.KeyCtrl) {
            const float mouse_beat = scroll_beats_ + (io.MousePos.x - lane_x0) / pixels_per_beat_;
            pixels_per_beat_ = std::clamp(pixels_per_beat_ * std::pow(1.15F, io.MouseWheel),
                                          kMinPixelsPerBeat, kMaxPixelsPerBeat);
            scroll_beats_ = mouse_beat - (io.MousePos.x - lane_x0) / pixels_per_beat_;
        } else {
            scroll_beats_ -= io.MouseWheel * 4.0F;
        }
    }
    if (hovered && io.MouseWheelH != 0.0F) {
        scroll_beats_ -= io.MouseWheelH * 4.0F;
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        scroll_beats_ -= io.MouseDelta.x / pixels_per_beat_;
    }
    if (reveal_beat_.has_value()) {
        const float visible = (end.x - lane_x0) / pixels_per_beat_;
        const auto beat = static_cast<float>(*reveal_beat_);
        if (beat < scroll_beats_ || beat > scroll_beats_ + visible * 0.95F) {
            scroll_beats_ = beat - visible * 0.25F;
        }
        reveal_beat_.reset();
    }
    scroll_beats_ = std::max(0.0F, scroll_beats_);
    scroll_y_ = std::clamp(scroll_y_, 0.0F, max_scroll_y); // also after lanes or tracks go away

    // Keyboard shortcuts on the focused Timeline (Ctrl+A, Esc, Del)
    prune_clip_selection();
    handle_shortcuts();

    dl->PushClipRect(origin, end, true);

    // Backgrounds
    dl->AddRectFilled(origin, end, tokens().canvas);
    dl->AddRectFilled(origin, ImVec2(lane_x0, end.y), tokens().card);
    dl->AddRectFilled(ImVec2(lane_x0, origin.y), ImVec2(end.x, origin.y + ruler_h),
                      tokens().window);

    // Loop region shading on ruler and lanes (Issue #39)
    if (proj.transport.loop_enabled) {
        const float lx0 =
            lane_x0 + (static_cast<float>(proj.transport.loop_start_beats) - scroll_beats_) *
                          pixels_per_beat_;
        const float lx1 =
            lane_x0 +
            (static_cast<float>(proj.transport.loop_end_beats) - scroll_beats_) * pixels_per_beat_;
        if (lx1 > lane_x0 && lx0 < end.x) {
            const float cx0 = std::max(lane_x0, lx0);
            const float cx1 = std::min(end.x, lx1);
            dl->AddRectFilled(ImVec2(cx0, origin.y + ruler_h), ImVec2(cx1, end.y),
                              with_alpha(tokens().loop_region, 0.055F));
            if (lx0 >= lane_x0) {
                dl->AddLine(ImVec2(cx0, loop_y0), ImVec2(cx0, end.y), tokens().accent_lo, 1.5F);
            }
            if (lx1 <= end.x) {
                dl->AddLine(ImVec2(cx1, loop_y0), ImVec2(cx1, end.y), tokens().accent_lo, 1.5F);
            }
        }
    }

    // Clicking on the ruler, or grabbing the playhead line anywhere, starts playhead scrubbing.
    {
        const float cur_play_x =
            lane_x0 + (static_cast<float>(engine_.transport().beat_position()) - scroll_beats_) *
                          pixels_per_beat_;
        const bool on_ruler = io.MousePos.y >= time_y0 && io.MousePos.y <= time_y0 + time_h;
        const bool near_playhead = std::fabs(io.MousePos.x - cur_play_x) <= 5.0F * scale;
        if (hovered && io.MousePos.x >= lane_x0 && (on_ruler || near_playhead)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (left_clicked) {
                scrubbing_playhead_ = true;
                last_scrub_beat_ = -1.0;
                left_clicked = false;
            }
        }
    }

    // Grid + ruler: bars follow the signature changes of the tempo map (D-017)
    {
        const auto& tmap = engine_.transport().tempo_map();
        const bool draw_beats = pixels_per_beat_ >= 10.0F;
        const double last_visible = static_cast<double>(scroll_beats_) +
                                    static_cast<double>(end.x - lane_x0) / static_cast<double>(pixels_per_beat_);
        for (int bar = tmap.bar_at(static_cast<double>(scroll_beats_)).bar; bar < 1'000'000; ++bar) {
            const double bar_beat = tmap.beat_of_bar(bar);
            if (bar_beat > last_visible + 1.0) {
                break;
            }
            const auto pos = tmap.bar_at(bar_beat);
            const float x = lane_x0 + (static_cast<float>(bar_beat) - scroll_beats_) * pixels_per_beat_;
            const float bar_px = pixels_per_beat_ * static_cast<float>(pos.beats_per_bar);
            if (x >= lane_x0 - 1.0F && x <= end.x) {
                dl->AddLine(ImVec2(x, time_y0), ImVec2(x, end.y), tokens().grid_beat);
                if (bar_px >= 28.0F || ((bar - 1) % 4) == 0) {
                    char label[16];
                    std::snprintf(label, sizeof(label), "%d", bar);
                    dl->AddText(ImVec2(x + 4.0F, time_y0 + 2.0F), ImGui::GetColorU32(ImGuiCol_TextDisabled), label);
                }
            }
            if (draw_beats) {
                for (double k = 1.0; k < pos.beats_per_bar - 1e-9; k += 1.0) {
                    const float bx = lane_x0 + (static_cast<float>(bar_beat + k) - scroll_beats_) * pixels_per_beat_;
                    if (bx >= lane_x0 && bx <= end.x) {
                        dl->AddLine(ImVec2(bx, time_y0 + time_h * 0.6F), ImVec2(bx, end.y), tokens().grid_minor);
                    }
                }
            }
        }
    }

    // Marker lane + loop strip (M14)
    handle_ruler(dl, RulerGeometry{tempo_y0, lane_x0, end.x, marker_y0, loop_y0, time_y0,
                                   origin.y + ruler_h, scale},
                 hovered, left_clicked, right_clicked, double_clicked);
    if (lyrics_h > 0.0F) {
        handle_lyrics_lane(dl, LyricsGeometry{origin.x, lane_x0, end.x, time_y0 + time_h, origin.y + ruler_h, scale},
                           hovered, left_clicked, right_clicked, double_clicked);
    }

    // Track headers, lanes and clips
    std::uint32_t hovered_clip_track = 0;
    std::uint32_t hovered_clip_id = 0;
    bool hovered_clip_resize = false;
    bool hovered_clip_trim = false;      // M22: left edge
    int hovered_clip_fade = 0;           // M22: 1 = fade-in handle, 2 = fade-out handle
    std::uint32_t hovered_lane_track = 0;
    std::uint32_t toggle_arm_track = 0;
    std::uint32_t open_ctx_track = 0;
    std::uint32_t toggle_mute_track = 0;
    std::uint32_t toggle_solo_track = 0;
    std::uint32_t toggle_auto_track = 0;
    std::uint32_t add_auto_track = 0;
    std::uint32_t delete_auto_track = 0;      // with delete_auto_lane: that lane
    std::uint32_t delete_auto_lane = 0;
    std::uint32_t delete_all_auto_track = 0;
    std::uint32_t open_auto_menu_track = 0;
    std::uint32_t open_auto_menu_lane = 0;
    std::uint32_t toggle_auto_enable_track = 0;
    std::uint32_t toggle_auto_enable_lane = 0;
    bool toggle_auto_enable_next = true;

    std::uint32_t hovered_auto_track = 0;
    std::uint32_t hovered_auto_lane = 0;
    std::uint32_t hovered_auto_point = 0;
    float hovered_auto_y0 = 0.0F;
    float hovered_auto_y1 = 0.0F;

    struct RowRange {
        std::uint32_t track_id;
        float y0;
        float y1;
    };
    std::vector<RowRange> rows;
    rows.reserve(proj.tracks.size());

    // Rows scrolled under the ruler are neither drawn nor clickable there.
    dl->PushClipRect(ImVec2(origin.x, rows_top), end, true);
    const bool rows_hovered = hovered && io.MousePos.y >= rows_top && io.MousePos.x < end.x - bar_w;
    float y_cursor = rows_top - scroll_y_;
    for (const core::TrackModel& trk : proj.tracks) {
        const float y1 = y_cursor + lane_h;
        rows.push_back({trk.track_id, y_cursor, y1});
        if (y_cursor >= end.y) {
            break;
        }
        const bool is_aux = (trk.kind == core::TrackCategory::Aux);
        const bool is_sel = (trk.track_id == selected_track_id_);
        const bool has_auto_data = !trk.automation_lanes.empty();
        const bool is_auto_open = auto_expanded_.contains(trk.track_id)
                                      ? auto_expanded_[trk.track_id]
                                      : false;

        // Header: name, device and a small meter; the R A M S buttons are quiet. They show while
        // the row is hovered, or whenever they are on, and keep their place (docs/UI_DESIGN.md).
        const float btn_sz = 18.0F * scale;
        const float btn_gap = 3.0F * scale;
        const float meter_w = 4.0F * scale;
        const float meter_x0 = lane_x0 - 6.0F * scale - meter_w;
        const float btn_y = y_cursor + (lane_h - btn_sz) * 0.5F;
        const float s_x0 = meter_x0 - 6.0F * scale - btn_sz;
        const float m_x0 = is_aux ? s_x0 : (s_x0 - btn_gap - btn_sz);
        const float a_x0 = m_x0 - btn_gap - btn_sz;
        const float r_x0 = a_x0 - btn_gap - btn_sz;
        const ImVec2 r_min(r_x0, btn_y);
        const ImVec2 r_max(r_x0 + btn_sz, btn_y + btn_sz);
        const ImVec2 a_min(a_x0, btn_y);
        const ImVec2 a_max(a_x0 + btn_sz, btn_y + btn_sz);
        const ImVec2 m_min(m_x0, btn_y);
        const ImVec2 m_max(m_x0 + btn_sz, btn_y + btn_sz);
        const ImVec2 s_min(s_x0, btn_y);
        const ImVec2 s_max(s_x0 + btn_sz, btn_y + btn_sz);

        const bool row_hovered = rows_hovered && io.MousePos.y >= y_cursor && io.MousePos.y < y1 &&
                                 io.MousePos.x < lane_x0;
        const bool r_hov = trk.is_source() && rows_hovered && io.MousePos.x >= r_min.x &&
                           io.MousePos.x <= r_max.x && io.MousePos.y >= r_min.y &&
                           io.MousePos.y <= r_max.y;
        const bool a_hov = rows_hovered && io.MousePos.x >= a_min.x && io.MousePos.x <= a_max.x &&
                           io.MousePos.y >= a_min.y && io.MousePos.y <= a_max.y;
        const bool m_hov = rows_hovered && io.MousePos.x >= m_min.x && io.MousePos.x <= m_max.x &&
                           io.MousePos.y >= m_min.y && io.MousePos.y <= m_max.y;
        const bool s_hov = !is_aux && rows_hovered && io.MousePos.x >= s_min.x &&
                           io.MousePos.x <= s_max.x && io.MousePos.y >= s_min.y &&
                           io.MousePos.y <= s_max.y;

        if (rows_hovered && io.MousePos.y >= y_cursor && io.MousePos.y < y1) {
            if (io.MousePos.x < lane_x0 && left_clicked) {
                if (r_hov) {
                    toggle_arm_track = trk.track_id;
                } else if (a_hov) {
                    toggle_auto_track = trk.track_id;
                } else if (m_hov) {
                    toggle_mute_track = trk.track_id;
                } else if (s_hov) {
                    toggle_solo_track = trk.track_id;
                } else {
                    selected_track_id_ = trk.track_id;
                    note_click(trk.track_id);
                    if (trk.kind == core::TrackCategory::Instrument) {
                        engine_.set_active_midi_track_id(trk.track_id);
                    }
                }
            } else if (io.MousePos.x >= lane_x0) {
                hovered_lane_track = trk.track_id;
            }
            if (io.MousePos.x < lane_x0 && right_clicked) {
                open_ctx_track = trk.track_id;
            }
        }

        if (is_sel) {
            dl->AddRectFilled(ImVec2(origin.x, y_cursor), ImVec2(lane_x0, y1),
                              mix(tokens().card, tokens().accent, 0.12F));
        } else if (row_hovered) {
            dl->AddRectFilled(ImVec2(origin.x, y_cursor), ImVec2(lane_x0, y1), mix(tokens().card, tokens().text, 0.04F));
        }
        dl->AddLine(ImVec2(origin.x, y1 - 1.0F), ImVec2(lane_x0, y1 - 1.0F), tokens().hairline);

        const ImU32 trk_col = is_aux ? tokens().track_aux : rgba_to_imu32(trk.color_rgba);
        dl->AddRectFilled(ImVec2(origin.x, y_cursor), ImVec2(origin.x + 4.0F * scale, y1), trk_col);
        // Name and device stop before the buttons that are drawn (all of them while the row is
        // hovered, the lit ones otherwise), so a quiet header gives the name the whole room.
        const float text_x = origin.x + 12.0F * scale;
        float text_end = meter_x0 - 4.0F * scale;
        if (row_hovered) {
            text_end = trk.is_source() ? r_min.x : a_min.x;
        } else {
            if (!is_aux && trk.strip.solo) {
                text_end = std::min(text_end, s_min.x);
            }
            if (trk.strip.mute) {
                text_end = std::min(text_end, m_min.x);
            }
            if (is_auto_open || has_auto_data) {
                text_end = std::min(text_end, a_min.x);
            }
            if (trk.is_source() && trk.armed) {
                text_end = std::min(text_end, r_min.x);
            }
        }
        const float text_room = std::max(0.0F, text_end - text_x - 4.0F * scale);
        const float name_y = y_cursor + std::max(4.0F * scale, lane_h * 0.5F - ImGui::GetTextLineHeight() - 1.0F * scale);
        dl->AddText(ImVec2(text_x, name_y), ImGui::GetColorU32(ImGuiCol_Text), kit::elide(trk.name, text_room).c_str());

        // Second line: an icon for the kind of track, then its device (or where it is routed).
        const audio::ChannelStrip* strip = engine_.graph().find_strip(trk.track_id);
        const char* kind_icon = icons::kPiano;
        std::string sub;
        if (trk.kind == core::TrackCategory::Instrument) {
            const audio::AudioDevice* inst = strip != nullptr ? strip->device_at_slot(-1) : nullptr;
            sub = inst != nullptr ? inst->name() : "No instrument";
        } else if (trk.kind == core::TrackCategory::Audio) {
            kind_icon = icons::kAudioWaveform;
            char in[48];
            std::snprintf(in, sizeof in, "Audio \xc2\xb7 in %d%s", trk.input.first_channel + 1,
                          trk.input.stereo ? "+" : "");
            sub = in;
        } else if (is_aux) {
            kind_icon = icons::kWaves;
            sub = "Aux return";
        } else {
            kind_icon = icons::kLayers;
            sub = "Group";
        }
        int fx = 0;
        for (const auto& slot : trk.inserts) {
            fx += slot.has_value() ? 1 : 0;
        }
        if (fx > 0 && !is_aux) {
            sub += " \xc2\xb7 " + std::to_string(fx) + " FX";
        } else if (fx > 0 && strip != nullptr) {
            if (const audio::AudioDevice* first = strip->device_at_slot(0); first != nullptr) {
                sub = first->name();
            }
        }
        if (trk.output_track_id != 0) {
            // Routed tracks say where they go.
            if (const core::TrackModel* dest = proj.find_track(trk.output_track_id)) {
                sub += " > " + dest->name;
            }
        }
        if (trk.frozen) {
            sub = "Frozen" + (trk.output_track_id != 0 ? sub.substr(sub.find(" > ")) : std::string{});
        }
        {
            const fonts::Scoped small(fonts::regular(), fonts::kCaption);
            const float sub_y = name_y + ImGui::GetFontSize() * 0.0F + 2.0F * scale + lane_h * 0.0F;
            const float line_y = std::max(sub_y, y_cursor + lane_h * 0.5F + 1.0F * scale);
            const float icon_w = ImGui::CalcTextSize(kind_icon).x + 4.0F * scale;
            const ImU32 sub_col = trk.frozen ? tokens().info : ImGui::GetColorU32(ImGuiCol_TextDisabled);
            dl->AddText(ImVec2(text_x, line_y), sub_col, kind_icon);
            const std::string shown = kit::elide(sub, std::max(0.0F, text_room - icon_w));
            dl->AddText(ImVec2(text_x + icon_w, line_y), sub_col, shown.c_str());
            if (row_hovered && shown != sub && io.MousePos.x < r_min.x) {
                ImGui::SetTooltip("%s", sub.c_str());
            }
        }

        // A small level meter at the right edge (only for rows in view).
        if (strip != nullptr && y1 > rows_top) {
            const audio::MeterSnapshot meter = strip->meter_snapshot();
            const float peak = std::max(meter.peak_l, meter.peak_r);
            const float db = peak > 1e-6F ? 20.0F * std::log10(peak) : -120.0F;
            const float level = std::clamp((db + 60.0F) / 60.0F, 0.0F, 1.0F);
            const float my0 = y_cursor + 8.0F * scale;
            const float my1 = y1 - 8.0F * scale;
            dl->AddRectFilled(ImVec2(meter_x0, my0), ImVec2(meter_x0 + meter_w, my1), tokens().meter_bg, 2.0F * scale);
            if (level > 0.0F) {
                const float top = my1 - (my1 - my0) * level;
                const ImU32 col = db > -3.0F ? tokens().meter_high : (db > -12.0F ? tokens().meter_mid : tokens().meter_low);
                dl->AddRectFilled(ImVec2(meter_x0, top), ImVec2(meter_x0 + meter_w, my1), col, 2.0F * scale);
            }
        }

        // The buttons: a quiet letter on hover, a filled pill when on.
        const auto header_button = [&](ImVec2 b0, ImVec2 b1, const char* letter, bool on, ImU32 on_col, bool hov) {
            if (!on && !row_hovered) {
                return;
            }
            const ImU32 bg = on ? on_col : (hov ? tokens().raised_hi : tokens().raised);
            dl->AddRectFilled(b0, b1, bg, 3.0F * scale);
            const fonts::Scoped small(fonts::strong(), fonts::kCaption);
            const ImVec2 ts = ImGui::CalcTextSize(letter);
            dl->AddText(ImVec2(std::floor(b0.x + (btn_sz - ts.x) * 0.5F), std::floor(b0.y + (btn_sz - ts.y) * 0.5F)),
                        on ? text_on(bg) : (hov ? tokens().text : tokens().text_dim), letter);
        };
        if (trk.is_source()) {
            header_button(r_min, r_max, "R", trk.armed, tokens().record, r_hov);
            if (r_hov) {
                ImGui::SetTooltip("Record arm %s (%s)", trk.name.c_str(), trk.armed ? "armed" : "not armed");
            }
        }
        header_button(a_min, a_max, "A", is_auto_open, tokens().info, a_hov);
        if (!is_auto_open && has_auto_data && !row_hovered) {
            // Automation exists but is folded: a dot says so.
            dl->AddCircleFilled(ImVec2(a_min.x + btn_sz * 0.5F, a_min.y + btn_sz * 0.5F), 2.5F * scale,
                                with_alpha(tokens().info, 0.9F));
        }
        if (a_hov) {
            ImGui::SetTooltip("Automation lanes for %s (%zu)", trk.name.c_str(), trk.automation_lanes.size());
        }
        header_button(m_min, m_max, "M", trk.strip.mute, tokens().mute, m_hov);
        if (m_hov) {
            ImGui::SetTooltip("Mute %s (%s)", trk.name.c_str(), trk.strip.mute ? "muted" : "playing");
        }
        if (!is_aux) {
            header_button(s_min, s_max, "S", trk.strip.solo, tokens().solo, s_hov);
            if (s_hov) {
                ImGui::SetTooltip("Solo %s (%s)", trk.name.c_str(), trk.strip.solo ? "soloed" : "not soloed");
            }
        }

        // Draw clips on this lane
        for (const core::ClipModel& clip : trk.clips) {
            const float cx0 =
                lane_x0 + (static_cast<float>(clip.start_beat) - scroll_beats_) * pixels_per_beat_;
            const float cx1 = cx0 + static_cast<float>(clip.length_beats) * pixels_per_beat_;
            if (cx1 <= lane_x0 || cx0 >= end.x) {
                continue;
            }
            const float draw_x0 = std::max(lane_x0, cx0);
            const float draw_x1 = std::min(end.x, cx1);
            const float cy0 = y_cursor + 3.0F * scale;
            const float cy1 = y1 - 3.0F * scale;
            const float title_h = 16.0F * scale;

            const bool clip_sel = is_clip_selected(trk.track_id, clip.clip_id);
            dl->AddRectFilled(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy1),
                              clip.muted ? ink(34)
                                         : rgba_to_imu32(trk.color_rgba, trk.frozen ? 36 : 80),
                              4.0F);
            dl->AddRectFilled(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy0 + title_h),
                              clip.muted ? with_alpha(tokens().text_faint, 0.7F)
                                         : tint_for_fill(rgba_to_imu32(trk.color_rgba, trk.frozen ? 110 : 210)),
                              4.0F);
            dl->AddRect(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy1),
                        clip_sel ? ink(240) : trk_col, 4.0F,
                        clip_sel ? 2.0F : 1.0F);

            dl->AddText(ImVec2(draw_x0 + 5.0F * scale, cy0 + 1.0F * scale),
                        text_on(clip.muted ? tokens().text_faint : tint_for_fill(rgba_to_imu32(trk.color_rgba))),
                        clip.muted ? (clip.name + " (muted)").c_str() : clip.name.c_str());
            if (tune_renderer_ != nullptr && clip.kind == core::ClipKind::Audio) {
                const audio::TuneRenderStatus status = tune_renderer_->status(trk.track_id, clip.clip_id);
                if (status.pending() && status.pending_ms > 150.0) { // quick renders do not flicker
                    char text[32];
                    std::snprintf(text, sizeof text, "rendering %.0f %%",
                                  static_cast<double>(status.progress) * 100.0);
                    const ImVec2 size = ImGui::CalcTextSize(text);
                    const ImVec2 pos(draw_x1 - size.x - 6.0F * scale, cy0 + 1.0F * scale);
                    if (pos.x > draw_x0 + 5.0F * scale) {
                        dl->AddRectFilled(ImVec2(pos.x - 4.0F * scale, pos.y),
                                          ImVec2(pos.x + size.x + 3.0F * scale, pos.y + size.y),
                                          with_alpha(mix(tokens().canvas, tokens().accent, 0.18F), 0.92F), 3.0F);
                        dl->AddText(pos, tokens().accent, text);
                    }
                }
            }

            // Preview MIDI notes or RAM audio waveform inside the clip body
            const float body_y0 = cy0 + title_h + 2.0F * scale;
            const float body_y1 = cy1 - 2.0F * scale;
            if (clip.kind == core::ClipKind::Midi && body_y1 > body_y0) {
                for (const core::MidiNote& n : clip.notes) {
                    const float nx0 = cx0 + static_cast<float>(n.start_beat) * pixels_per_beat_;
                    const float nx1 =
                        nx0 + std::max(2.0F, static_cast<float>(n.length_beats) * pixels_per_beat_);
                    if (nx1 <= draw_x0 || nx0 >= draw_x1) {
                        continue;
                    }
                    const float pitch_norm =
                        std::clamp((static_cast<float>(n.pitch) - 36.0F) / 48.0F, 0.0F, 1.0F);
                    const float ny =
                        body_y1 - pitch_norm * (body_y1 - body_y0 - 3.0F * scale) - 3.0F * scale;
                    dl->AddRectFilled(ImVec2(std::max(draw_x0, nx0), ny),
                                      ImVec2(std::min(draw_x1, nx1), ny + 2.5F * scale),
                                      ink(210));
                }
            } else if (clip.kind == core::ClipKind::Audio && clip.audio_buffer != nullptr &&
                       clip.audio_buffer->frame_count() > 0 && body_y1 > body_y0) {
                // Mono: one waveform. Stereo: left above right, so a silent channel is visible.
                const int lanes = is_mono(clip.audio_buffer) ? 1 : 2;
                const float wave_h = (body_y1 - body_y0) / static_cast<float>(lanes);
                const float half_h = 0.45F * wave_h;
                const std::size_t n_frames = clip.audio_buffer->frame_count();
                // Map timeline beats to source frames (tempo + clip source offset).
                const auto& tempo = engine_.transport().tempo_map();
                const core::ClipTimeline timeline(clip, tempo); // D-022: which source second plays when
                const double sample_rate = static_cast<double>(clip.audio_buffer->sample_rate);
                const int cols = std::max(1, static_cast<int>((draw_x1 - draw_x0) / 2.0F));
                for (int c = 0; c < cols; ++c) {
                    const float px = draw_x0 + static_cast<float>(c) * 2.0F;
                    const double rel = std::clamp(
                        static_cast<double>((px - cx0) / std::max(1.0F, cx1 - cx0)), 0.0, 1.0);
                    double src_sec = timeline.source_at_beat(clip.start_beat + rel * clip.length_beats);
                    if (!timeline.follows() && clip.preserve_pitch) { // the buffer is already stretched
                        src_sec /= std::clamp(clip.playback_rate, 0.25, 4.0);
                    }
                    const auto f_pos = static_cast<std::size_t>(std::max(0.0, src_sec * sample_rate));
                    if (f_pos >= n_frames) {
                        break;
                    }
                    for (int lane = 0; lane < lanes; ++lane) {
                        const std::vector<float>& samples =
                            lane == 0 ? clip.audio_buffer->samples_l : clip.audio_buffer->samples_r;
                        const float amp = std::min(1.0F, std::fabs(samples[f_pos]));
                        const float mid_y = body_y0 + (static_cast<float>(lane) + 0.5F) * wave_h;
                        dl->AddLine(ImVec2(px, mid_y - amp * half_h), ImVec2(px, mid_y + amp * half_h),
                                    ink(200));
                    }
                }
            }

            if (clip.kind == core::ClipKind::Audio) {
                draw_tempo_badge(*dl, trk.track_id, clip, draw_x0, draw_x1, cy1);
            }

            // Audio clip fades (M22): shaded ramps plus small handles on the title bar.
            if (clip.kind == core::ClipKind::Audio) {
                const float top = cy0 + title_h;
                if (clip.fade_in_beats > 0.0) {
                    const float fx = cx0 + static_cast<float>(clip.fade_in_beats) * pixels_per_beat_;
                    dl->AddTriangleFilled(ImVec2(cx0, top), ImVec2(std::min(fx, draw_x1), top),
                                          ImVec2(cx0, cy1), tokens().shadow);
                    dl->AddLine(ImVec2(cx0, cy1), ImVec2(std::min(fx, draw_x1), top), ink(190), 1.5F);
                }
                if (clip.fade_out_beats > 0.0) {
                    const float fx = cx1 - static_cast<float>(clip.fade_out_beats) * pixels_per_beat_;
                    dl->AddTriangleFilled(ImVec2(cx1, top), ImVec2(std::max(fx, draw_x0), top),
                                          ImVec2(cx1, cy1), tokens().shadow);
                    dl->AddLine(ImVec2(std::max(fx, draw_x0), top), ImVec2(cx1, cy1), ink(190), 1.5F);
                }
                if ((draw_x1 - draw_x0) > 28.0F * scale) {
                    const float hs = 4.0F * scale;
                    const float hy = cy0 + title_h * 0.5F;
                    const float hin = std::max(cx0 + static_cast<float>(clip.fade_in_beats) * pixels_per_beat_, cx0 + 6.0F * scale);
                    const float hout = std::min(cx1 - static_cast<float>(clip.fade_out_beats) * pixels_per_beat_, cx1 - 6.0F * scale);
                    if (hin >= draw_x0 && hin <= draw_x1) {
                        dl->AddRectFilled(ImVec2(hin - hs, hy - hs), ImVec2(hin + hs, hy + hs), ink(220));
                    }
                    if (hout >= draw_x0 && hout <= draw_x1) {
                        dl->AddRectFilled(ImVec2(hout - hs, hy - hs), ImVec2(hout + hs, hy + hs), ink(220));
                    }
                }
                if (clip.gain_db != 0.0F) {
                    char gtxt[16];
                    std::snprintf(gtxt, sizeof gtxt, "%+.1f dB", static_cast<double>(clip.gain_db));
                    dl->AddText(ImVec2(draw_x1 - 52.0F * scale, cy1 - 14.0F * scale), ink(220), gtxt);
                }
            }
            if (clip.muted) { // the content stays readable, but clearly switched off
                dl->AddRectFilled(ImVec2(draw_x0, cy0 + title_h), ImVec2(draw_x1, cy1), with_alpha(tokens().canvas, 0.59F));
            }

            if (rows_hovered && io.MousePos.x >= draw_x0 && io.MousePos.x <= draw_x1 &&
                io.MousePos.y >= cy0 && io.MousePos.y <= cy1) {
                hovered_clip_track = trk.track_id;
                hovered_clip_id = clip.clip_id;
                const bool wide = (draw_x1 - draw_x0) > 28.0F * scale;
                hovered_clip_resize = (draw_x1 - io.MousePos.x) <= 9.0F * scale;
                hovered_clip_trim = wide && (io.MousePos.x - draw_x0) <= 9.0F * scale && cx0 >= lane_x0 - 1.0F;
                hovered_clip_fade = 0;
                if (clip.kind == core::ClipKind::Audio && wide && io.MousePos.y <= cy0 + title_h) {
                    const float fin_x = cx0 + static_cast<float>(clip.fade_in_beats) * pixels_per_beat_;
                    const float fout_x = cx1 - static_cast<float>(clip.fade_out_beats) * pixels_per_beat_;
                    if (std::fabs(io.MousePos.x - std::max(fin_x, cx0 + 6.0F * scale)) <= 7.0F * scale) {
                        hovered_clip_fade = 1;
                    } else if (std::fabs(io.MousePos.x - std::min(fout_x, cx1 - 6.0F * scale)) <= 7.0F * scale) {
                        hovered_clip_fade = 2;
                    }
                }
            }
        }

        // Live audio recording overlay clip (M8)
        if (engine_.is_capturing_audio() && engine_.capture_target_track_id() == trk.track_id) {
            const double rec_start = engine_.capture_start_beat();
            const double rec_end =
                std::max(rec_start + 0.25, engine_.transport().beat_position());
            const float rx0 =
                lane_x0 + (static_cast<float>(rec_start) - scroll_beats_) * pixels_per_beat_;
            const float rx1 =
                lane_x0 + (static_cast<float>(rec_end) - scroll_beats_) * pixels_per_beat_;
            if (rx1 > lane_x0 && rx0 < end.x) {
                const float draw_x0 = std::max(lane_x0, rx0);
                const float draw_x1 = std::min(end.x, rx1);
                const float cy0 = y_cursor + 3.0F * scale;
                const float cy1 = y1 - 3.0F * scale;
                const float title_h = 16.0F * scale;

                dl->AddRectFilled(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy1),
                                  with_alpha(tokens().record, 0.35F), 4.0F);
                dl->AddRectFilled(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy0 + title_h),
                                  with_alpha(tokens().record, 0.78F), 4.0F);
                dl->AddRect(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy1),
                            with_alpha(tokens().record, 0.92F), 4.0F, 1.5F);
                dl->AddText(ImVec2(draw_x0 + 5.0F * scale, cy0 + 1.0F * scale),
                            text_on(tokens().record), "REC...");

                const float body_y0 = cy0 + title_h + 3.0F * scale;
                const float body_y1 = cy1 - 3.0F * scale;
                if (body_y1 > body_y0 && draw_x1 > draw_x0 + 4.0F * scale) {
                    const float peak = std::clamp(engine_.capture_live_peak(), 0.0F, 1.0F);
                    const float bar_max_w = draw_x1 - draw_x0 - 6.0F * scale;
                    const float bar_w = std::max(2.0F * scale, peak * bar_max_w);
                    const float bar_h = std::min(8.0F * scale, body_y1 - body_y0);
                    const float bar_y0 = 0.5F * (body_y0 + body_y1 - bar_h);
                    dl->AddRectFilled(ImVec2(draw_x0 + 3.0F * scale, bar_y0),
                                      ImVec2(draw_x0 + 3.0F * scale + bar_w, bar_y0 + bar_h),
                                      with_alpha(mix(tokens().record, tokens().text, 0.4F), 0.86F), 2.0F);
                }
            }
        }

        dl->AddLine(ImVec2(origin.x, y1), ImVec2(end.x, y1), tokens().hairline);
        y_cursor = y1;

        // Automation rows (M6): a header strip with "Add..." / "Delete all", then every lane
        if (is_auto_open && y_cursor < end.y) {
            const ImU32 head_bg = mix(tokens().card, tokens().info, 0.08F);
            const ImU32 stripe = tokens().info;
            const auto button = [&](float x0, float y0, float w, const char* label, ImU32 bg,
                                    ImU32 bg_hover) {
                const ImVec2 mn(x0, y0);
                const ImVec2 mx(x0 + w, y0 + 18.0F * scale);
                const bool over = rows_hovered && io.MousePos.x >= mn.x && io.MousePos.x <= mx.x &&
                                  io.MousePos.y >= mn.y && io.MousePos.y <= mx.y;
                dl->AddRectFilled(mn, mx, over ? bg_hover : bg, 3.0F);
                const ImVec2 ts = ImGui::CalcTextSize(label);
                dl->AddText(ImVec2(mn.x + (w - ts.x) * 0.5F, mn.y + (mx.y - mn.y - ts.y) * 0.5F),
                            text_on(over ? bg_hover : bg), label);
                return over;
            };
            const ImU32 grey = tokens().raised;
            const ImU32 grey_hover = tokens().raised_hi;
            const ImU32 red = mix(tokens().raised, tokens().danger, 0.45F);
            const ImU32 red_hover = tokens().danger;
            const auto text_width = [&](const char* t) { return ImGui::CalcTextSize(t).x + 12.0F * scale; };

            // Header strip
            {
                const float hy0 = y_cursor;
                const float hy1 = hy0 + auto_head_h;
                dl->AddRectFilled(ImVec2(origin.x, hy0), ImVec2(end.x, hy1), head_bg);
                dl->AddRectFilled(ImVec2(origin.x, hy0), ImVec2(origin.x + 5.0F * scale, hy1), stripe);
                const std::size_t count = trk.automation_lanes.size();
                const std::string title =
                    count == 0 ? std::string("No automation")
                               : std::to_string(count) + (count == 1 ? " lane" : " lanes");
                dl->AddText(ImVec2(origin.x + 12.0F * scale, hy0 + 4.0F * scale),
                            tokens().info, title.c_str());
                const float all_w = text_width("Delete all");
                const float add_w = text_width("Add...");
                const float all_x = lane_x0 - 8.0F * scale - all_w;
                const float add_x = all_x - 6.0F * scale - add_w;
                if (button(add_x, hy0 + 3.0F * scale, add_w, "Add...", grey, grey_hover) && left_clicked) {
                    add_auto_track = trk.track_id;
                }
                if (count > 0 &&
                    button(all_x, hy0 + 3.0F * scale, all_w, "Delete all", red, red_hover)) {
                    ImGui::SetTooltip("Delete every automation lane of %s (Ctrl+Z restores them)",
                                      trk.name.c_str());
                    if (left_clicked) {
                        delete_all_auto_track = trk.track_id;
                    }
                }
                if (rows_hovered && right_clicked && io.MousePos.y >= hy0 && io.MousePos.y < hy1) {
                    open_auto_menu_track = trk.track_id;
                }
                dl->AddLine(ImVec2(origin.x, hy1), ImVec2(end.x, hy1), tokens().hairline);
                y_cursor = hy1;
            }

            for (const core::AutomationLane& lane : trk.automation_lanes) {
                const float ay0 = y_cursor;
                const float ay1 = ay0 + auto_lane_h;
                y_cursor = ay1;
                if (ay1 <= rows_top || ay0 >= end.y) {
                    continue; // scrolled out of sight
                }
                const float pad_y = 6.0F * scale;
                const float curve_y0 = ay0 + pad_y;
                const float curve_y1 = ay1 - pad_y;
                const bool in_row = rows_hovered && io.MousePos.y >= ay0 && io.MousePos.y < ay1;

                dl->AddRectFilled(ImVec2(origin.x, ay0), ImVec2(end.x, ay1), mix(tokens().canvas, tokens().info, 0.05F));
                dl->AddRectFilled(ImVec2(origin.x, ay0), ImVec2(lane_x0, ay1), head_bg);
                dl->AddRectFilled(ImVec2(origin.x, ay0), ImVec2(origin.x + 5.0F * scale, ay1), stripe);

                // Horizontal 50% reference line
                const float mid_ay = 0.5F * (curve_y0 + curve_y1);
                dl->AddLine(ImVec2(lane_x0, mid_ay), ImVec2(end.x, mid_ay), tokens().grid_bar);

                const std::string target_label = automation_lane_label(trk, lane);
                dl->PushClipRect(ImVec2(origin.x, ay0), ImVec2(lane_x0 - 4.0F * scale, ay1), true);
                dl->AddText(ImVec2(origin.x + 12.0F * scale, ay0 + 6.0F * scale),
                            tokens().info, target_label.c_str());
                dl->PopClipRect();

                const float small_y = ay0 + 27.0F * scale;
                const float en_w = 42.0F * scale;
                const float del_w = text_width("Delete");
                const float en_x = origin.x + 12.0F * scale;
                if (button(en_x, small_y, en_w, lane.enabled ? "On" : "Off",
                           lane.enabled ? mix(tokens().raised, tokens().success, 0.55F) : mix(tokens().raised, tokens().danger, 0.3F),
                           lane.enabled ? tokens().success : mix(tokens().raised, tokens().danger, 0.45F)) &&
                    left_clicked) {
                    toggle_auto_enable_track = trk.track_id;
                    toggle_auto_enable_lane = lane.lane_id;
                    toggle_auto_enable_next = !lane.enabled;
                }
                if (button(en_x + en_w + 6.0F * scale, small_y, del_w, "Delete", red, red_hover) &&
                    left_clicked) {
                    delete_auto_track = trk.track_id;
                    delete_auto_lane = lane.lane_id;
                }

                // Polyline & breakpoint handles
                const ImU32 line_col =
                    lane.enabled ? with_alpha(tokens().info, 0.92F) : with_alpha(tokens().text_faint, 0.63F);
                const float pt_r = 4.5F * scale;
                bool point_here = false;
                if (!lane.points.empty()) {
                    const auto point_x = [&](double beat) {
                        return lane_x0 + (static_cast<float>(beat) - scroll_beats_) * pixels_per_beat_;
                    };
                    const auto val_to_y = [&](float norm_v) {
                        return curve_y1 - std::clamp(norm_v, 0.0F, 1.0F) * (curve_y1 - curve_y0);
                    };

                    // Flat extension from lane_x0 to first point
                    const float first_x = point_x(lane.points.front().beat);
                    const float first_y = val_to_y(lane.points.front().value);
                    if (first_x > lane_x0) {
                        dl->AddLine(ImVec2(lane_x0, first_y), ImVec2(std::min(end.x, first_x), first_y),
                                    line_col, 1.8F);
                    }
                    // Segments between consecutive points
                    for (std::size_t k = 0; k + 1 < lane.points.size(); ++k) {
                        const float x0 = point_x(lane.points[k].beat);
                        const float x1 = point_x(lane.points[k + 1].beat);
                        if (x1 >= lane_x0 && x0 <= end.x) {
                            dl->AddLine(ImVec2(x0, val_to_y(lane.points[k].value)),
                                        ImVec2(x1, val_to_y(lane.points[k + 1].value)), line_col, 2.0F);
                        }
                    }
                    // Flat extension from last point to end.x
                    const float last_x = point_x(lane.points.back().beat);
                    const float last_y = val_to_y(lane.points.back().value);
                    if (last_x < end.x) {
                        dl->AddLine(ImVec2(std::max(lane_x0, last_x), last_y), ImVec2(end.x, last_y),
                                    line_col, 1.8F);
                    }
                    // Breakpoint handles & hit-testing
                    for (const core::AutomationPoint& pt : lane.points) {
                        const float px = point_x(pt.beat);
                        const float py = val_to_y(pt.value);
                        if (px < lane_x0 - pt_r || px > end.x + pt_r) {
                            continue;
                        }
                        const float dx = io.MousePos.x - px;
                        const float dy = io.MousePos.y - py;
                        const bool pt_hov = in_row && io.MousePos.x >= lane_x0 - pt_r &&
                                            (dx * dx + dy * dy) <= (pt_r * 2.2F) * (pt_r * 2.2F);
                        if (pt_hov) {
                            point_here = true;
                            hovered_auto_track = trk.track_id;
                            hovered_auto_lane = lane.lane_id;
                            hovered_auto_point = pt.point_id;
                            hovered_auto_y0 = curve_y0;
                            hovered_auto_y1 = curve_y1;
                            ImGui::SetTooltip("Beat %.2f | Val %.0f%% (Drag to move, Right-click to delete)",
                                              pt.beat, static_cast<double>(pt.value * 100.0F));
                        }
                        const bool is_drag_pt = dragging_auto_point_ && drag_auto_point_ == pt.point_id;
                        dl->AddCircleFilled(
                            ImVec2(px, py), pt_r,
                            (pt_hov || is_drag_pt) ? tokens().text : tokens().accent);
                        dl->AddCircle(ImVec2(px, py), pt_r, with_alpha(tokens().canvas, 0.86F), 0, 1.5F);
                    }
                }
                if (in_row && !point_here && io.MousePos.x >= lane_x0) {
                    hovered_auto_track = trk.track_id;
                    hovered_auto_lane = lane.lane_id;
                    hovered_auto_y0 = curve_y0;
                    hovered_auto_y1 = curve_y1;
                }
                if (in_row && !point_here && right_clicked) {
                    open_auto_menu_track = trk.track_id;
                    open_auto_menu_lane = lane.lane_id;
                }
                dl->AddLine(ImVec2(origin.x, ay1), ImVec2(end.x, ay1), tokens().hairline);
            }
        }
    }
    dl->PopClipRect(); // the rows
    if (bar_w > 0.0F) {
        const float thumb_y = rows_top + thumb_range * (scroll_y_ / max_scroll_y);
        dl->AddRectFilled(ImVec2(end.x - bar_w, rows_top), end, with_alpha(tokens().window, 0.86F));
        dl->AddRectFilled(ImVec2(end.x - bar_w + 2.0F, thumb_y), ImVec2(end.x - 2.0F, thumb_y + thumb_h),
                          dragging_scrollbar_ ? tokens().accent : tokens().text_faint, 3.0F);
    }

    if (toggle_auto_track != 0) {
        // Only shows or hides the rows: lanes come from "Add..." or recording.
        auto_expanded_[toggle_auto_track] = !auto_expanded_[toggle_auto_track];
    }
    if (add_auto_track != 0) {
        // M25: "Add..." opens a menu with every parameter of the track
        auto_menu_track_ = add_auto_track;
        ImGui::OpenPopup("##auto_target");
    }
    if (delete_auto_lane != 0) {
        (void)bus_.remove_automation_lane(delete_auto_track, delete_auto_lane);
        hovered_auto_lane = 0;
    }
    if (delete_all_auto_track != 0) {
        delete_all_automation(delete_all_auto_track);
        hovered_auto_lane = 0;
    }
    if (open_auto_menu_track != 0) {
        ctx_auto_track_ = open_auto_menu_track;
        ctx_auto_lane_ = open_auto_menu_lane;
        ImGui::OpenPopup("##auto_ctx_menu");
    }
    if (toggle_auto_enable_track != 0 && toggle_auto_enable_lane != 0) {
        (void)bus_.set_automation_lane_enabled(
            toggle_auto_enable_track, toggle_auto_enable_lane, toggle_auto_enable_next);
    }

    if (toggle_arm_track != 0) {
        if (const core::TrackModel* trk = proj.find_track(toggle_arm_track); trk != nullptr) {
            (void)bus_.set_track_armed(toggle_arm_track, !trk->armed);
        }
    }
    if (toggle_mute_track != 0) {
        if (const core::TrackModel* trk = proj.find_track(toggle_mute_track); trk != nullptr) {
            const bool next_mute = !trk->strip.mute;
            bus_.set_strip_mute(toggle_mute_track, next_mute);
            engine_.submit_command(
                audio::EngineCommand::make_strip_mute(toggle_mute_track, next_mute));
        }
    }
    if (toggle_solo_track != 0) {
        if (const core::TrackModel* trk = proj.find_track(toggle_solo_track); trk != nullptr) {
            const bool next_solo = !trk->strip.solo;
            bus_.set_strip_solo(toggle_solo_track, next_solo);
            engine_.submit_command(
                audio::EngineCommand::make_strip_solo(toggle_solo_track, next_solo));
        }
    }

    // Automation point interaction: click to add, drag to move, right-click to delete
    if (hovered_auto_lane != 0 && hovered_auto_track != 0) {
        if (hovered_auto_point != 0 && right_clicked) {
            (void)bus_.delete_automation_point(
                hovered_auto_track, hovered_auto_lane, hovered_auto_point);
        } else if (hovered_auto_point != 0 && left_clicked) {
            dragging_auto_point_ = true;
            drag_auto_track_ = hovered_auto_track;
            drag_auto_lane_ = hovered_auto_lane;
            drag_auto_point_ = hovered_auto_point;
            drag_auto_y0_ = hovered_auto_y0;
            drag_auto_y1_ = hovered_auto_y1;
        } else if (hovered_auto_point == 0 && left_clicked) {
            const double click_b = snap_beat(std::max(
                0.0, static_cast<double>(scroll_beats_) +
                         static_cast<double>(io.MousePos.x - lane_x0) /
                             static_cast<double>(pixels_per_beat_)));
            const float norm_v = std::clamp(
                (hovered_auto_y1 - io.MousePos.y) /
                    std::max(1.0F, hovered_auto_y1 - hovered_auto_y0),
                0.0F, 1.0F);
            const std::uint32_t new_pid =
                bus_.add_automation_point(hovered_auto_track, hovered_auto_lane, click_b, norm_v);
            if (new_pid != 0U) {
                dragging_auto_point_ = true;
                drag_auto_track_ = hovered_auto_track;
                drag_auto_lane_ = hovered_auto_lane;
                drag_auto_point_ = new_pid;
                drag_auto_y0_ = hovered_auto_y0;
                drag_auto_y1_ = hovered_auto_y1;
            }
        }
    }

    if (dragging_auto_point_) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const double drag_b = snap_beat(std::max(
                0.0, static_cast<double>(scroll_beats_) +
                         static_cast<double>(io.MousePos.x - lane_x0) /
                             static_cast<double>(pixels_per_beat_)));
            const float drag_v = std::clamp(
                (drag_auto_y1_ - io.MousePos.y) / std::max(1.0F, drag_auto_y1_ - drag_auto_y0_),
                0.0F, 1.0F);
            (void)bus_.move_automation_point(
                drag_auto_track_, drag_auto_lane_, drag_auto_point_, drag_b, drag_v, true);
        } else {
            dragging_auto_point_ = false;
            drag_auto_point_ = 0;
            bus_.break_coalescing();
        }
    }

    // Clip interaction: Ctrl+Click toggles, Shift+Click adds, drag moves the whole selection,
    // right edge resizes, double-click opens the Piano Roll (MIDI) or the Audio Editor (audio),
    // right-click opens the clip menu.
    const double mouse_beat_now =
        static_cast<double>(scroll_beats_) +
        static_cast<double>(io.MousePos.x - lane_x0) / static_cast<double>(pixels_per_beat_);
    if (hovered_clip_id != 0 && drag_mode_ == ClipDragMode::None &&
        (hovered_clip_resize || hovered_clip_trim || hovered_clip_fade != 0)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    if (hovered_clip_id != 0) {
        if (right_clicked) {
            // M22: a context menu instead of deleting straight away (Delete is one of its items).
            if (!is_clip_selected(hovered_clip_track, hovered_clip_id)) {
                select_clip_only(hovered_clip_track, hovered_clip_id);
            }
            selected_track_id_ = hovered_clip_track;
            selected_clip_id_ = hovered_clip_id;
            ctx_clip_track_ = hovered_clip_track;
            ctx_clip_id_ = hovered_clip_id;
            ctx_clip_beat_ = mouse_beat_now;
            ImGui::OpenPopup("##clip_ctx_menu");
        } else if (double_clicked) {
            selected_track_id_ = hovered_clip_track;
            select_clip_only(hovered_clip_track, hovered_clip_id);
            const core::ClipModel* clp = proj.find_clip(hovered_clip_track, hovered_clip_id);
            if (clp != nullptr && clp->kind == core::ClipKind::Midi) {
                piano_roll_.open_clip(hovered_clip_track, hovered_clip_id);
            } else if (clp != nullptr && open_audio_editor_) {
                open_audio_editor_(hovered_clip_track, hovered_clip_id);
            }
        } else if (left_clicked && io.KeyCtrl) {
            toggle_clip_selection(hovered_clip_track, hovered_clip_id);
            selected_track_id_ = hovered_clip_track;
        } else if (left_clicked) {
            selected_track_id_ = hovered_clip_track;
            if (io.KeyShift) {
                add_clip_to_selection(hovered_clip_track, hovered_clip_id);
            } else if (!is_clip_selected(hovered_clip_track, hovered_clip_id)) {
                select_clip_only(hovered_clip_track, hovered_clip_id);
            }
            selected_clip_id_ = hovered_clip_id;
            drag_track_id_ = hovered_clip_track;
            drag_clip_id_ = hovered_clip_id;
            // Resize applies to the grabbed clip only; Move drags the whole selection.
            drag_mode_ = (hovered_clip_resize && selected_clips_.size() <= 1) ? ClipDragMode::Resize
                                                                              : ClipDragMode::Move;
            if (selected_clips_.size() <= 1) {
                if (hovered_clip_fade == 1) {
                    drag_mode_ = ClipDragMode::FadeIn;
                } else if (hovered_clip_fade == 2) {
                    drag_mode_ = ClipDragMode::FadeOut;
                } else if (hovered_clip_trim) {
                    drag_mode_ = ClipDragMode::TrimStart;
                }
            }
            if (const core::ClipModel* fc = proj.find_clip(hovered_clip_track, hovered_clip_id); fc != nullptr) {
                drag_orig_fade_in_ = fc->fade_in_beats;
                drag_orig_fade_out_ = fc->fade_out_beats;
                drag_orig_gain_db_ = fc->gain_db;
            }
            drag_anchor_beat_ = mouse_beat_now;
            drag_group_orig_.clear();
            for (const core::CommandBus::ClipRef& r : selected_clips_) {
                if (const core::ClipModel* c = proj.find_clip(r.track_id, r.clip_id); c != nullptr) {
                    drag_group_orig_.push_back({r.track_id, r.clip_id, c->start_beat});
                }
            }
            if (const core::ClipModel* clp = proj.find_clip(hovered_clip_track, hovered_clip_id);
                clp != nullptr) {
                drag_orig_start_ = clp->start_beat;
                drag_orig_len_ = clp->length_beats;
            }
        }
    } else if (double_clicked && hovered_lane_track != 0) {
        // Double-click on empty lane creates a new 4-beat clip at the clicked bar.
        const core::TrackModel* trk = proj.find_track(hovered_lane_track);
        const double click_b =
            static_cast<double>(scroll_beats_) +
            static_cast<double>(io.MousePos.x - lane_x0) / static_cast<double>(pixels_per_beat_);
        const double bar_b = std::floor(std::max(0.0, click_b) / 4.0) * 4.0;
        if (trk != nullptr && trk->kind == core::TrackCategory::Instrument) {
            const std::uint32_t cid =
                bus_.create_midi_clip(hovered_lane_track, "MIDI Clip", bar_b, 4.0);
            if (cid != 0) {
                selected_track_id_ = hovered_lane_track;
                select_clip_only(hovered_lane_track, cid);
                piano_roll_.open_clip(hovered_lane_track, cid);
            }
        }
    } else if (left_clicked && hovered_lane_track != 0 && hovered_auto_lane == 0 &&
               (io.KeyCtrl || io.KeyShift)) {
        // Ctrl/Shift + drag on empty lane space: box selection of clips (additive).
        marquee_active_ = true;
        marquee_additive_ = true;
        marquee_beat0_ = mouse_beat_now;
        marquee_y0_ = io.MousePos.y;
    } else if (left_clicked && hovered_lane_track != 0 && hovered_auto_lane == 0) {
        // Single click on empty lane space selects the track, clears the clip selection and
        // moves/scrubs the playhead.
        selected_track_id_ = hovered_lane_track;
        clear_clip_selection();
        scrubbing_playhead_ = true;
        last_scrub_beat_ = -1.0;
    }

    // Box (marquee) selection of clips across tracks
    if (marquee_active_) {
        const float mx0 =
            lane_x0 + (static_cast<float>(marquee_beat0_) - scroll_beats_) * pixels_per_beat_;
        const ImVec2 r_min(std::min(mx0, io.MousePos.x), std::min(marquee_y0_, io.MousePos.y));
        const ImVec2 r_max(std::max(mx0, io.MousePos.x), std::max(marquee_y0_, io.MousePos.y));
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            dl->AddRectFilled(r_min, r_max, with_alpha(tokens().accent, 0.14F));
            dl->AddRect(r_min, r_max, tokens().accent, 0.0F, 1.5F);
        } else {
            const double b0 = std::min(marquee_beat0_, mouse_beat_now);
            const double b1 = std::max(marquee_beat0_, mouse_beat_now);
            if (!marquee_additive_) {
                clear_clip_selection();
            }
            for (const RowRange& row : rows) {
                if (row.y1 < r_min.y || row.y0 > r_max.y) {
                    continue;
                }
                if (const core::TrackModel* t = proj.find_track(row.track_id); t != nullptr) {
                    for (const core::ClipModel& c : t->clips) {
                        if (c.start_beat < b1 && (c.start_beat + c.length_beats) > b0) {
                            add_clip_to_selection(t->track_id, c.clip_id);
                        }
                    }
                }
            }
            marquee_active_ = false;
        }
    } else if (right_clicked && hovered_clip_id == 0 && hovered_lane_track != 0 &&
               hovered_auto_lane == 0) {
        // Not on a clip: opening a second popup here would replace the clip menu.
        open_ctx_track = hovered_lane_track;
    }

    // Playhead scrubbing: follows the mouse while the left button is held (Shift = snap to grid).
    if (scrubbing_playhead_) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const double raw_beat =
                std::max(0.0, static_cast<double>(scroll_beats_) +
                                  static_cast<double>(io.MousePos.x - lane_x0) /
                                      static_cast<double>(pixels_per_beat_));
            const double beat = io.KeyShift ? snap_beat(raw_beat) : raw_beat;
            if (std::fabs(beat - last_scrub_beat_) > 1e-6) {
                last_scrub_beat_ = beat;
                engine_.seek_to_beat(beat);
            }
            // Auto-scroll when scrubbing past the visible edges.
            if (io.MousePos.x > end.x - 8.0F * scale) {
                scroll_beats_ += 0.25F;
            } else if (io.MousePos.x < lane_x0 + 2.0F && scroll_beats_ > 0.0F) {
                scroll_beats_ = std::max(0.0F, scroll_beats_ - 0.25F);
            }
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        } else {
            scrubbing_playhead_ = false;
        }
    }

    // Track context menu request (right-click on header or empty lane space)
    if (open_ctx_track != 0) {
        ctx_track_id_ = open_ctx_track;
        selected_track_id_ = open_ctx_track;
        if (const core::TrackModel* t = proj.find_track(open_ctx_track); t != nullptr) {
            rename_buf_.fill('\0');
            std::snprintf(rename_buf_.data(), rename_buf_.size(), "%s", t->name.c_str());
        }
        ImGui::OpenPopup("##track_ctx_menu");
    }

    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && drag_mode_ != ClipDragMode::None) {
        const double mouse_beat =
            static_cast<double>(scroll_beats_) +
            static_cast<double>(io.MousePos.x - lane_x0) / static_cast<double>(pixels_per_beat_);
        if (drag_mode_ == ClipDragMode::Move) {
            // Snap the grabbed clip, then apply the same delta to the whole selection.
            const double new_start =
                snap_beat(std::max(0.0, drag_orig_start_ + (mouse_beat - drag_anchor_beat_)));
            double delta = new_start - drag_orig_start_;
            double min_start = drag_orig_start_;
            for (const core::CommandBus::ClipRef& r : drag_group_orig_) {
                min_start = std::min(min_start, r.start_beat);
            }
            delta = std::max(delta, -min_start);
            if (drag_group_orig_.size() > 1) {
                std::vector<core::CommandBus::ClipRef> moved = drag_group_orig_;
                for (core::CommandBus::ClipRef& r : moved) {
                    r.start_beat += delta;
                }
                bus_.move_clips(moved, true);
            } else {
                bus_.move_resize_clip(drag_track_id_, drag_clip_id_, drag_orig_start_ + delta,
                                      drag_orig_len_, true);
            }
        } else if (drag_mode_ == ClipDragMode::TrimStart) {
            bus_.trim_clip_start(drag_track_id_, drag_clip_id_, snap_beat(std::max(0.0, mouse_beat)), true);
        } else if (drag_mode_ == ClipDragMode::FadeIn || drag_mode_ == ClipDragMode::FadeOut) {
            if (const core::ClipModel* fc = proj.find_clip(drag_track_id_, drag_clip_id_); fc != nullptr) {
                const double fi = drag_mode_ == ClipDragMode::FadeIn
                                      ? std::max(0.0, mouse_beat - fc->start_beat) : fc->fade_in_beats;
                const double fo = drag_mode_ == ClipDragMode::FadeOut
                                      ? std::max(0.0, fc->start_beat + fc->length_beats - mouse_beat) : fc->fade_out_beats;
                bus_.set_clip_audio_params(drag_track_id_, drag_clip_id_, fc->gain_db, fi, fo, true);
            }
        } else if (drag_mode_ == ClipDragMode::Resize) {
            const double min_step = snap_step_beats_ > 0.0 ? snap_step_beats_ : 0.25;
            const double new_len =
                std::max(min_step, snap_beat(drag_orig_len_ + (mouse_beat - drag_anchor_beat_)));
            bus_.move_resize_clip(drag_track_id_, drag_clip_id_, drag_orig_start_, new_len, true);
        }
    } else if (drag_mode_ != ClipDragMode::None) {
        drag_mode_ = ClipDragMode::None;
        drag_clip_id_ = 0;
        bus_.break_coalescing();
    }

    dl->AddLine(ImVec2(lane_x0, origin.y + ruler_h), ImVec2(end.x, origin.y + ruler_h),
                tokens().hairline);
    dl->AddLine(ImVec2(lane_x0, origin.y), ImVec2(lane_x0, end.y), tokens().hairline);

    // Live Playhead cursor
    const auto play_beats = static_cast<float>(engine_.transport().beat_position());
    const float play_x = lane_x0 + (play_beats - scroll_beats_) * pixels_per_beat_;
    if (play_x >= lane_x0 && play_x <= end.x) {
        dl->AddLine(ImVec2(play_x, origin.y), ImVec2(play_x, end.y), tokens().accent,
                    scrubbing_playhead_ ? 3.0F : 2.0F);
        // Triangular handle on the ruler (drag it, or anywhere on the ruler, to scrub)
        const float hw = 6.0F * scale;
        dl->AddTriangleFilled(ImVec2(play_x - hw, time_y0), ImVec2(play_x + hw, time_y0),
                              ImVec2(play_x, time_y0 + time_h * 0.7F), tokens().accent);
    }

    dl->PopClipRect();

    draw_empty_state(ImVec2(lane_x0, rows_top), end);
    draw_track_context_menu();
    draw_clip_context_menu();
    draw_automation_menu();
    draw_ruler_popups();
    draw_lyrics_popups();
}

bool TimelineView::song_is_empty() const {
    return std::ranges::all_of(bus_.model().tracks, [](const core::TrackModel& t) { return t.clips.empty(); });
}

void TimelineView::draw_empty_state(ImVec2 area_min, ImVec2 area_max) {
    // A new, empty song: say what to do first, over the lanes (a child window, so its buttons get
    // the clicks; the Timeline underneath still takes drops from the Browser around it).
    if (!song_is_empty()) {
        return;
    }
    const float s = ImGui::GetStyle().FontScaleDpi;
    const float pad = 16.0F * s;
    const float room_w = area_max.x - area_min.x - 2.0F * pad;
    const float room_h = area_max.y - area_min.y - 2.0F * pad;
    if (room_w < 120.0F * s || room_h < ImGui::GetFrameHeight() * 1.6F) {
        return; // no room: the toolbar's + and the Browser still do it
    }
    // A short Timeline gets the buttons alone.
    const bool full = room_h >= ImGui::GetFrameHeight() * 6.0F;
    const float w = std::min(room_w, 460.0F * s);
    // Centred horizontally, in the upper third of the lanes.
    ImGui::SetCursorScreenPos(ImVec2(area_min.x + (area_max.x - area_min.x - w) * 0.5F,
                                     area_min.y + (full ? std::min(pad * 2.0F, room_h * 0.1F) : pad * 0.5F)));
    const ImVec2 backup = ImGui::GetCursorScreenPos();
    ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0.0F), ImVec2(w, room_h));
    if (kit::begin_card("##empty_song", nullptr, ImVec2(w, 0.0F))) {
        if (full) {
            kit::title("Start your song");
            ImGui::PushStyleColor(ImGuiCol_Text, tokens().text_dim);
            ImGui::TextWrapped("Add a track and draw a clip, or drag a sample or a plugin from the Browser onto the "
                               "Timeline. Space plays, F1 opens the user guide.");
            ImGui::PopStyleColor();
            ImGui::Spacing();
        }
        const auto action = [](const char* icon, const char* text, const char* tip, bool primary, bool first) {
            const std::string label = std::string(icon) + "  " + text;
            if (!first) {
                kit::same_line_or_wrap(kit::button_width(label.c_str()));
            }
            if (primary) {
                ImGui::PushStyleColor(ImGuiCol_Button, tokens().accent);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, tokens().accent_hi);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, tokens().accent_lo);
                ImGui::PushStyleColor(ImGuiCol_Text, tokens().on_accent);
            }
            const bool clicked = kit::button(label.c_str());
            if (primary) {
                ImGui::PopStyleColor(4);
            }
            ImGui::SetItemTooltip("%s", tip);
            return clicked;
        };
        const core::ProjectModel& proj = bus_.model();
        const core::TrackModel* inst = nullptr;
        for (const core::TrackModel& t : proj.tracks) {
            if (t.kind == core::TrackCategory::Instrument) {
                inst = &t;
                break;
            }
        }
        if (inst != nullptr) {
            char tip[160];
            std::snprintf(tip, sizeof tip, "A 1-bar MIDI clip on %s, opened in the Piano Roll", inst->name.c_str());
            if (action(icons::kFilePlus, full ? "New MIDI clip" : "MIDI clip", tip, true, true)) {
                const std::uint32_t tid = inst->track_id;
                const std::uint32_t cid = bus_.create_midi_clip(tid, "MIDI Clip", 0.0, 4.0, {});
                if (cid != 0) {
                    selected_track_id_ = tid;
                    select_clip_only(tid, cid);
                    piano_roll_.open_clip(tid, cid);
                }
            }
        }
        if (action(icons::kPiano, full ? "Instrument track" : "Instrument", "A new track with the Baccan synth", inst == nullptr,
                   inst == nullptr)) {
            char name[32]{};
            std::snprintf(name, sizeof(name), "Synth %u", static_cast<unsigned>(proj.next_track_id));
            if (const std::uint32_t tid = bus_.create_track(core::TrackCategory::Instrument, name, 0xE0A030FF);
                tid != 0) {
                selected_track_id_ = tid;
                engine_.set_active_midi_track_id(tid);
            }
        }
        if (action(icons::kAudioWaveform, full ? "Audio track" : "Audio", "A new track to record or hold audio files", false, false)) {
            char name[32]{};
            std::snprintf(name, sizeof(name), "Audio %u", static_cast<unsigned>(proj.next_track_id));
            if (const std::uint32_t tid = bus_.create_track(core::TrackCategory::Audio, name, 0x56B870FF, "");
                tid != 0) {
                selected_track_id_ = tid;
            }
        }
        if (empty_actions_.open_project &&
            action(icons::kFolderOpen, full ? "Open a project..." : "Open...", "Open a saved song (Ctrl+O)", false, false)) {
            empty_actions_.open_project();
        }
        // A short card leaves the demo to File > Demo Songs, so the buttons stay on one row.
        if (full && empty_actions_.open_demo &&
            action(icons::kSparkles, "Open the demo song", "A finished song to look around in", false, false)) {
            empty_actions_.open_demo();
        }
    }
    kit::end_card();
    ImGui::SetCursorScreenPos(backup);
    ImGui::Dummy(ImVec2(0.0F, 0.0F));
}

void TimelineView::draw_track_context_menu() {
    if (!ImGui::BeginPopup("##track_ctx_menu")) {
        return;
    }
    const core::TrackModel* found = bus_.model().find_track(ctx_track_id_);
    if (found == nullptr) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    // A copy: the menu's actions replace the model while the rest of the menu is still being drawn.
    const core::TrackModel snapshot = *found;
    const core::TrackModel* trk = &snapshot;

    ImGui::TextDisabled("%s", trk->name.c_str());
    ImGui::Separator();

    // Inline rename
    ImGui::SetNextItemWidth(180.0F * ImGui::GetStyle().FontScaleDpi);
    if (ImGui::InputText("##rename_track", rename_buf_.data(), rename_buf_.size(),
                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
        if (rename_buf_[0] != '\0') {
            (void)bus_.rename_track(ctx_track_id_, std::string(rename_buf_.data()));
        }
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Rename (Enter)");

    ImGui::Separator();
    const std::uint32_t tid = ctx_track_id_;
    const bool is_aux = trk->kind == core::TrackCategory::Aux;
    const bool muted = trk->strip.mute;
    const bool soloed = trk->strip.solo;
    const bool armed = trk->armed;

    if (ImGui::MenuItem("Mute", nullptr, muted)) {
        bus_.set_strip_mute(tid, !muted);
        engine_.submit_command(audio::EngineCommand::make_strip_mute(tid, !muted));
    }
    if (!is_aux && ImGui::MenuItem("Solo", nullptr, soloed)) {
        bus_.set_strip_solo(tid, !soloed);
        engine_.submit_command(audio::EngineCommand::make_strip_solo(tid, !soloed));
    }
    if (trk->is_source() && ImGui::MenuItem("Record Arm", nullptr, armed)) {
        (void)bus_.set_track_armed(tid, !armed);
    }
    if (!trk->automation_lanes.empty()) {
        const std::string item = "Delete all automation (" + std::to_string(trk->automation_lanes.size()) + ")";
        if (ImGui::MenuItem(item.c_str())) {
            delete_all_automation(tid);
        }
    }

    ImGui::Separator();
    // M22: reorder, duplicate, colour
    if (ImGui::MenuItem("Move up")) {
        const auto& ts = bus_.model().tracks;
        std::size_t idx = 0;
        std::size_t grp = 0;
        for (const auto& t : ts) {
            if ((t.kind == core::TrackCategory::Aux) == is_aux) {
                if (t.track_id == tid) {
                    idx = grp;
                }
                ++grp;
            }
        }
        if (idx > 0) {
            (void)bus_.move_track(tid, idx - 1);
        }
    }
    if (ImGui::MenuItem("Move down")) {
        const auto& ts = bus_.model().tracks;
        std::size_t idx = 0;
        std::size_t grp = 0;
        for (const auto& t : ts) {
            if ((t.kind == core::TrackCategory::Aux) == is_aux) {
                if (t.track_id == tid) {
                    idx = grp;
                }
                ++grp;
            }
        }
        (void)bus_.move_track(tid, idx + 1);
    }
    if (!is_aux) {
        // M24: output routing and grouping
        const core::ProjectModel& proj = bus_.model();
        if (ImGui::BeginMenu("Output")) {
            if (ImGui::MenuItem("Master", nullptr, trk->output_track_id == 0)) {
                (void)bus_.set_track_output(tid, 0);
            }
            for (const core::TrackModel& g : proj.tracks) {
                if (g.kind == core::TrackCategory::Group && proj.can_route_to(tid, g.track_id)) {
                    ImGui::PushID(static_cast<int>(g.track_id));
                    if (ImGui::MenuItem(g.name.c_str(), nullptr,
                                        trk->output_track_id == g.track_id)) {
                        (void)bus_.set_track_output(tid, g.track_id);
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Group into new bus")) {
            char gname[48]{};
            std::snprintf(gname, sizeof(gname), "%s Bus", trk->name.c_str());
            if (const std::uint32_t gid = bus_.group_tracks({tid}, gname); gid != 0) {
                selected_track_id_ = gid;
            }
        }
    }
    if (trk->is_source()) {
        // M24: freeze / bounce (offline render of the track after its inserts, before the fader)
        const auto render_dir = [this]() {
            return render_dir_ ? render_dir_() : std::filesystem::temp_directory_path() / "baccan-renders";
        };
        const auto rate = static_cast<std::uint32_t>(std::max(8000.0, engine_.transport().sample_rate()));
        if (trk->frozen) {
            if (ImGui::MenuItem("Unfreeze track")) {
                (void)bus_.unfreeze_track(tid);
            }
        } else {
            if (ImGui::MenuItem("Freeze track", nullptr, false, !trk->clips.empty())) {
                (void)audio::freeze_track(bus_, tid, render_dir(), rate);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Renders the track and plays the audio instead of the instrument "
                                  "and effects (saves CPU). Clips and devices are locked until "
                                  "you unfreeze.");
            }
            if (ImGui::MenuItem("Render in place (new track)", nullptr, false, !trk->clips.empty())) {
                if (const std::uint32_t copy = audio::bounce_track(bus_, tid, render_dir(), rate); copy != 0) {
                    selected_track_id_ = copy;
                }
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Renders the whole track (effects included, before the fader) into audio "
                                  "on a new track below and mutes the original. For a part of it, use "
                                  "Render in place in the clip menu.");
            }
        }
        if (ImGui::MenuItem("Merge all clips", nullptr, false, trk->clips.size() >= 2)) {
            const int removed = bus_.merge_track_clips(tid);
            if (removed > 0) {
                clear_clip_selection();
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("MIDI: one clip. Audio: joins clips that continue each other "
                              "(e.g. after a split); other audio is left alone.");
        }
    }
    if (!is_aux && ImGui::MenuItem("Duplicate track")) {
        if (const std::uint32_t copy = bus_.duplicate_track(tid, engine_.graph().capture_track_plugin_states(tid)); copy != 0) {
            selected_track_id_ = copy;
        }
    }
    {
        static constexpr std::array<std::uint32_t, 8> kColors{
            0xE0A030FFU, 0xE04A4AFFU, 0x4EA378FFU, 0x3A7BD5FFU,
            0x9A6FD0FFU, 0x2EC4C4FFU, 0xD46AB0FFU, 0xB0B0B0FFU};
        ImGui::TextDisabled("Colour");
        for (std::size_t i = 0; i < kColors.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const std::uint32_t c = kColors[i];
            const ImVec4 col(static_cast<float>((c >> 24U) & 0xFFU) / 255.0F,
                             static_cast<float>((c >> 16U) & 0xFFU) / 255.0F,
                             static_cast<float>((c >> 8U) & 0xFFU) / 255.0F, 1.0F);
            if (ImGui::ColorButton("##col", col, ImGuiColorEditFlags_NoTooltip,
                                   ImVec2(16.0F * ImGui::GetStyle().FontScaleDpi, 16.0F * ImGui::GetStyle().FontScaleDpi))) {
                (void)bus_.set_track_color(tid, c);
            }
            ImGui::PopID();
            if (i + 1 < kColors.size()) {
                ImGui::SameLine();
            }
        }
    }
    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Text, tokens().danger);
    const bool do_delete = ImGui::MenuItem("Delete Track");
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Removes the track and its clips (undo with Ctrl+Z)");
    }
    ImGui::EndPopup();

    if (do_delete) {
        if (bus_.remove_track(tid)) {
            if (selected_track_id_ == tid) {
                selected_track_id_ = 0;
                selected_clip_id_ = 0;
            }
            drag_mode_ = ClipDragMode::None;
            auto_expanded_.erase(tid);
        }
        ctx_track_id_ = 0;
    }
}

// ---- Clip multi-selection ------------------------------------------------------------------------

bool TimelineView::is_clip_selected(std::uint32_t track_id, std::uint32_t clip_id) const noexcept {
    return std::ranges::any_of(selected_clips_,
                       [&](const core::CommandBus::ClipRef& r) {
                           return r.track_id == track_id && r.clip_id == clip_id;
                       });
}

void TimelineView::select_clip_only(std::uint32_t track_id, std::uint32_t clip_id) {
    note_click(track_id);
    selected_clips_.clear();
    selected_clips_.push_back({track_id, clip_id, 0.0});
    selected_clip_id_ = clip_id;
}

void TimelineView::add_clip_to_selection(std::uint32_t track_id, std::uint32_t clip_id) {
    note_click(track_id);
    if (!is_clip_selected(track_id, clip_id)) {
        selected_clips_.push_back({track_id, clip_id, 0.0});
    }
    selected_clip_id_ = clip_id;
}

void TimelineView::toggle_clip_selection(std::uint32_t track_id, std::uint32_t clip_id) {
    if (is_clip_selected(track_id, clip_id)) {
        std::erase_if(selected_clips_, [&](const core::CommandBus::ClipRef& r) {
            return r.track_id == track_id && r.clip_id == clip_id;
        });
        if (selected_clip_id_ == clip_id) {
            selected_clip_id_ = selected_clips_.empty() ? 0 : selected_clips_.back().clip_id;
        }
    } else {
        add_clip_to_selection(track_id, clip_id);
    }
}

void TimelineView::clear_clip_selection() noexcept {
    selected_clips_.clear();
    selected_clip_id_ = 0;
}

void TimelineView::prune_clip_selection() {
    const core::ProjectModel& proj = bus_.model();
    std::erase_if(selected_clips_, [&proj](const core::CommandBus::ClipRef& r) {
        return proj.find_clip(r.track_id, r.clip_id) == nullptr;
    });
    if (selected_clip_id_ != 0 &&
        std::ranges::none_of(selected_clips_,
                     [this](const core::CommandBus::ClipRef& r) {
                         return r.clip_id == selected_clip_id_;
                     })) {
        selected_clip_id_ = selected_clips_.empty() ? 0 : selected_clips_.back().clip_id;
    }
}

void TimelineView::handle_shortcuts() {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) ||
        ImGui::GetIO().WantTextInput) {
        return;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_A)) {
        selected_clips_.clear();
        for (const core::TrackModel& t : bus_.model().tracks) {
            for (const core::ClipModel& c : t.clips) {
                selected_clips_.push_back({t.track_id, c.clip_id, 0.0});
            }
        }
        selected_clip_id_ = selected_clips_.empty() ? 0 : selected_clips_.back().clip_id;
        return;
    }
    if (ImGui::Shortcut(ImGuiKey_Escape)) {
        clear_clip_selection();
        return;
    }
    if (!selected_clips_.empty() &&
        (ImGui::Shortcut(ImGuiKey_Delete) || ImGui::Shortcut(ImGuiKey_Backspace))) {
        bus_.delete_clips(selected_clips_);
        clear_clip_selection();
        return;
    }
    // M22 clip editing
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_C)) {
        copy_selected_clips(false);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_X)) {
        copy_selected_clips(true);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_V)) {
        paste_clips_at(engine_.transport().beat_position(), 0);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_D)) {
        duplicate_selected_clips();
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_B)) {
        split_selected_clips_at(engine_.transport().beat_position());
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_J)) {
        (void)merge_selected_clips();
    }
}

void TimelineView::select_refs(const std::vector<core::CommandBus::ClipRef>& refs) {
    selected_clips_.clear();
    for (const auto& r : refs) {
        selected_clips_.push_back({r.track_id, r.clip_id, 0.0});
    }
    selected_clip_id_ = refs.empty() ? 0 : refs.back().clip_id;
}

void TimelineView::copy_selected_clips(bool cut) {
    if (selected_clips_.empty()) {
        return;
    }
    clip_clipboard_.clear();
    for (const auto& r : selected_clips_) {
        if (const core::ClipModel* c = bus_.model().find_clip(r.track_id, r.clip_id)) {
            clip_clipboard_.push_back({r.track_id, *c});
        }
    }
    if (cut && !clip_clipboard_.empty()) {
        bus_.delete_clips(selected_clips_);
        clear_clip_selection();
    }
}

void TimelineView::paste_clips_at(double beat, std::uint32_t target_track_id) {
    if (clip_clipboard_.empty()) {
        return;
    }
    // All copied from one track and another compatible track is selected: paste there.
    if (target_track_id == 0) {
        bool one_track = true;
        for (const auto& it : clip_clipboard_) {
            one_track = one_track && it.track_id == clip_clipboard_.front().track_id;
        }
        const core::TrackModel* sel = bus_.model().find_track(selected_track_id_);
        if (one_track && sel != nullptr && sel->track_id != clip_clipboard_.front().track_id &&
            sel->kind == (clip_clipboard_.front().clip.kind == core::ClipKind::Midi
                              ? core::TrackCategory::Instrument
                              : core::TrackCategory::Audio)) {
            target_track_id = sel->track_id;
        }
    }
    const auto made = bus_.paste_clips(clip_clipboard_, std::max(0.0, snap_beat(beat)), target_track_id);
    select_refs(made);
}

void TimelineView::duplicate_selected_clips() {
    if (selected_clips_.empty()) {
        return;
    }
    select_refs(bus_.duplicate_clips(selected_clips_));
}

int TimelineView::merge_selected_clips() {
    std::vector<std::uint32_t> tracks;
    for (const auto& r : selected_clips_) {
        if (std::ranges::find(tracks, r.track_id) == tracks.end()) {
            tracks.push_back(r.track_id);
        }
    }
    std::vector<core::CommandBus::ClipRef> result;
    int merged_groups = 0;
    for (const std::uint32_t tid : tracks) {
        std::vector<std::uint32_t> ids;
        for (const auto& r : selected_clips_) {
            if (r.track_id == tid) {
                ids.push_back(r.clip_id);
            }
        }
        if (ids.size() < 2) {
            for (const std::uint32_t id : ids) {
                result.push_back({tid, id, 0.0});
            }
            continue;
        }
        if (const std::uint32_t kept = bus_.merge_clips(tid, ids); kept != 0) {
            result.push_back({tid, kept, 0.0});
            ++merged_groups;
        } else {
            for (const std::uint32_t id : ids) {
                result.push_back({tid, id, 0.0});
            }
        }
    }
    if (merged_groups > 0) {
        select_refs(result);
    }
    return merged_groups;
}

void TimelineView::split_selected_clips_at(double beat) {
    std::vector<core::CommandBus::ClipRef> pieces;
    std::vector<core::CommandBus::ClipRef> targets = selected_clips_;
    if (targets.empty()) {
        // Nothing selected: split every clip under the cut position on the selected track.
        if (const core::TrackModel* t = bus_.model().find_track(selected_track_id_)) {
            for (const auto& c : t->clips) {
                if (beat > c.start_beat && beat < c.start_beat + c.length_beats) {
                    targets.push_back({t->track_id, c.clip_id, 0.0});
                }
            }
        }
    }
    for (const auto& r : targets) {
        if (const std::uint32_t right = bus_.split_clip(r.track_id, r.clip_id, beat); right != 0) {
            pieces.push_back({r.track_id, r.clip_id, 0.0});
            pieces.push_back({r.track_id, right, 0.0});
        }
    }
    if (!pieces.empty()) {
        select_refs(pieces);
    }
}

void TimelineView::draw_mono_menu() {
    // The selected clips (a right click selects the one under the cursor).
    std::vector<core::CommandBus::ClipRef> targets = selected_clips_;
    if (targets.empty()) {
        targets.push_back({ctx_clip_track_, ctx_clip_id_, 0.0});
    }
    const bool stereo = std::ranges::any_of(targets, [this](const core::CommandBus::ClipRef& ref) {
        const core::TrackModel* track = bus_.model().find_track(ref.track_id);
        const core::ClipModel* c = bus_.model().find_clip(ref.track_id, ref.clip_id);
        return track != nullptr && !track->frozen && c != nullptr && c->kind == core::ClipKind::Audio &&
               c->audio_buffer != nullptr && !is_mono(c->audio_buffer);
    });
    if (!ImGui::BeginMenu("Convert to mono", stereo)) {
        if (!stereo && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Already mono (or the track is frozen)");
        }
        return;
    }
    const auto item = [&](const char* label, core::MonoSource source, const char* help) {
        if (ImGui::MenuItem(label)) {
            const auto directory = render_dir_ ? render_dir_()
                                               : std::filesystem::temp_directory_path() / "baccan-renders";
            const core::MonoConversionResult result =
                core::convert_clips_to_mono(bus_, targets, source, directory);
            if (notify_) {
                notify_(result.error.empty()
                            ? "Converted " + std::to_string(result.converted) + " clip(s) to mono. Ctrl+Z undoes it."
                            : result.error);
            }
        }
        ImGui::SetItemTooltip("%s", help);
    };
    item("Mix left + right", core::MonoSource::Mix, "The average of both channels");
    item("Left channel only", core::MonoSource::Left, "Keeps the left channel at its level, on both sides");
    item("Right channel only", core::MonoSource::Right, "Keeps the right channel at its level, on both sides");
    ImGui::EndMenu();
}

bool TimelineView::is_mono(const std::shared_ptr<const core::AudioClipBuffer>& buffer) {
    // Comparing the channels of a long take every frame would be wasteful: remember the answer.
    auto& [alive, mono] = mono_cache_[buffer.get()];
    if (alive.lock() != buffer) {
        alive = buffer;
        mono = core::is_dual_mono(*buffer);
    }
    return mono;
}

void TimelineView::render_selected_clips_in_place() {
    std::vector<core::CommandBus::ClipRef> refs = selected_clips_;
    if (refs.empty()) {
        refs.push_back({ctx_clip_track_, ctx_clip_id_, 0.0});
    }
    std::map<std::uint32_t, std::vector<std::uint32_t>> parts;
    for (const core::CommandBus::ClipRef& ref : refs) {
        parts[ref.track_id].push_back(ref.clip_id);
    }
    const auto directory = render_dir_ ? render_dir_() : std::filesystem::temp_directory_path() / "baccan-renders";
    const auto rate = static_cast<std::uint32_t>(std::max(8000.0, engine_.transport().sample_rate()));
    std::uint32_t last = 0;
    int made = 0;
    for (const auto& [track, clips] : parts) { // one new track, and one undo step, per source track
        if (const std::uint32_t id = audio::bounce_track(bus_, track, directory, rate, 4.0, clips); id != 0) {
            last = id;
            ++made;
        }
    }
    if (const core::TrackModel* track = bus_.model().find_track(last); track != nullptr && !track->clips.empty()) {
        selected_track_id_ = last;
        select_clip_only(last, track->clips.front().clip_id);
        selected_clip_id_ = track->clips.front().clip_id;
    }
    if (notify_) {
        notify_(made == 0 ? std::string("Nothing could be rendered")
                          : std::string("Rendered to ") + (made == 1 ? "a new track" : std::to_string(made) + " new tracks") +
                                " below; the rendered clips are muted (" +
                                (made == 1 ? "Ctrl+Z undoes it)" : "Ctrl+Z undoes one track at a time)"));
    }
}

void TimelineView::draw_clip_context_menu() {
    if (!ImGui::BeginPopup("##clip_ctx_menu")) {
        return;
    }
    const core::ClipModel* found = bus_.model().find_clip(ctx_clip_track_, ctx_clip_id_);
    if (found == nullptr) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    // A copy: the menu's actions replace the model while the rest of the menu is still being drawn.
    const core::ClipModel snapshot = *found;
    const core::ClipModel* clip = &snapshot;
    const std::size_t count = std::max<std::size_t>(1, selected_clips_.size());
    ImGui::TextDisabled("%s%s", clip->name.c_str(), count > 1 ? " (+ selection)" : "");
    ImGui::Separator();
    if (clip->kind == core::ClipKind::Audio && open_audio_editor_) {
        if (ImGui::MenuItem("Edit audio...", "Double-click", false, clip->audio_buffer != nullptr)) {
            open_audio_editor_(ctx_clip_track_, ctx_clip_id_);
        }
        ImGui::SetItemTooltip("Audio Editor: trim, split, cut, fades, level, loudness, mono");
    }
    if (clip->kind == core::ClipKind::Audio && open_pitch_editor_) {
        if (ImGui::MenuItem("Edit pitch...", nullptr, false, clip->audio_buffer != nullptr)) {
            open_pitch_editor_(ctx_clip_track_, ctx_clip_id_);
        }
        ImGui::SetItemTooltip("Baccan Tune: edit the notes of this clip (voice, bass, leads)");
    }
    if (clip->kind == core::ClipKind::Audio && send_to_sampler_) {
        if (ImGui::BeginMenu("Send to Sampler", clip->audio_buffer != nullptr)) {
            if (ImGui::MenuItem("New sampler track")) {
                send_to_sampler_(ctx_clip_track_, ctx_clip_id_, 0);
            }
            for (const core::TrackModel& t : bus_.model().tracks) {
                if (t.instrument.has_value() && core::is_sampler(*t.instrument) && !t.frozen) {
                    ImGui::PushID(static_cast<int>(t.track_id));
                    if (ImGui::MenuItem(("Replace the sample of " + t.name).c_str())) {
                        send_to_sampler_(ctx_clip_track_, ctx_clip_id_, t.track_id);
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndMenu();
        }
        ImGui::SetItemTooltip("Play this audio as an instrument (what the clip plays, rendered into a new file)");
    }
    if (clip->kind == core::ClipKind::Audio) {
        draw_mono_menu();
        ImGui::Separator();
    }
    if (ImGui::MenuItem("Split at playhead", "Ctrl+B")) {
        split_selected_clips_at(engine_.transport().beat_position());
    }
    if (ImGui::MenuItem("Split here")) {
        split_selected_clips_at(snap_beat(ctx_clip_beat_));
    }
    {
        // Merge needs two or more selected clips on one track.
        bool can_merge = false;
        for (const auto& a : selected_clips_) {
            for (const auto& b : selected_clips_) {
                can_merge = can_merge || (a.track_id == b.track_id && a.clip_id != b.clip_id);
            }
        }
        if (ImGui::MenuItem("Merge selected clips", "Ctrl+J", false, can_merge)) {
            (void)merge_selected_clips();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !can_merge) {
            ImGui::SetTooltip("Select two or more clips on the same track (Ctrl+click)");
        }
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Copy", "Ctrl+C")) {
        copy_selected_clips(false);
    }
    if (ImGui::MenuItem("Cut", "Ctrl+X")) {
        copy_selected_clips(true);
    }
    if (ImGui::MenuItem("Paste at playhead", "Ctrl+V", false, !clip_clipboard_.empty())) {
        paste_clips_at(engine_.transport().beat_position(), 0);
    }
    if (ImGui::MenuItem("Duplicate", "Ctrl+D")) {
        duplicate_selected_clips();
    }
    if (save_sample_ && ImGui::MenuItem("Save as sample", nullptr, false,
                                        clip->kind == core::ClipKind::Audio)) {
        save_sample_(ctx_clip_track_, ctx_clip_id_);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(clip->kind == core::ClipKind::Audio
                              ? "Writes this clip's audio (trim, rate, gain, fades) to your sample folder"
                              : "Only audio clips: bounce the track first");
    }
    {
        const core::TrackModel* track = bus_.model().find_track(ctx_clip_track_);
        const bool editable = track != nullptr && !track->frozen;
        const bool muted = clip->muted;
        if (ImGui::MenuItem("Render in place", nullptr, false, editable && track->is_source() && !muted)) {
            render_selected_clips_in_place();
        }
        ImGui::SetItemTooltip("Renders the selected clips, effects included, into audio on a new track below "
                              "and mutes them; the rest of the track keeps playing");
        const char* label = muted ? (count > 1 ? "Unmute clips" : "Unmute clip")
                                  : (count > 1 ? "Mute clips" : "Mute clip");
        if (ImGui::MenuItem(label, nullptr, false, editable)) {
            std::vector<core::CommandBus::ClipRef> refs = selected_clips_;
            if (refs.empty()) {
                refs.push_back({ctx_clip_track_, ctx_clip_id_, 0.0});
            }
            (void)bus_.set_clips_muted(refs, !muted);
        }
    }
    ImGui::Separator();
    static std::array<char, 64> name_buf{};
    if (ImGui::IsWindowAppearing()) {
        name_buf.fill('\0');
        std::snprintf(name_buf.data(), name_buf.size(), "%s", clip->name.c_str());
    }
    ImGui::SetNextItemWidth(170.0F * ImGui::GetStyle().FontScaleDpi);
    if (ImGui::InputText("##rename_clip", name_buf.data(), name_buf.size(),
                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
        (void)bus_.rename_clip(ctx_clip_track_, ctx_clip_id_, std::string(name_buf.data()));
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Rename (Enter)");
    if (clip->kind == core::ClipKind::Audio) {
        ImGui::Separator();
        float gain = clip->gain_db;
        float fin = static_cast<float>(clip->fade_in_beats);
        float fout = static_cast<float>(clip->fade_out_beats);
        const float maxf = static_cast<float>(clip->length_beats);
        bool changed = false;
        ImGui::SetNextItemWidth(170.0F * ImGui::GetStyle().FontScaleDpi);
        changed |= ImGui::SliderFloat("Gain (dB)", &gain, -24.0F, 12.0F, "%.1f");
        {
            const auto hooks = widgets::number_hooks("%.1f dB");
            changed |= widgets::value_context_menu("##ctx_gain", &gain, -24.0F, 12.0F, 0.0F, &hooks);
        }
        ImGui::SetNextItemWidth(170.0F * ImGui::GetStyle().FontScaleDpi);
        changed |= ImGui::SliderFloat("Fade in (beats)", &fin, 0.0F, maxf, "%.2f");
        {
            const auto hooks = widgets::number_hooks("%.2f beats");
            changed |= widgets::value_context_menu("##ctx_fin", &fin, 0.0F, maxf, 0.0F, &hooks);
        }
        ImGui::SetNextItemWidth(170.0F * ImGui::GetStyle().FontScaleDpi);
        changed |= ImGui::SliderFloat("Fade out (beats)", &fout, 0.0F, maxf, "%.2f");
        {
            const auto hooks = widgets::number_hooks("%.2f beats");
            changed |= widgets::value_context_menu("##ctx_fout", &fout, 0.0F, maxf, 0.0F, &hooks);
        }
        if (changed) {
            (void)bus_.set_clip_audio_params(ctx_clip_track_, ctx_clip_id_, gain, fin, fout, true);
        } else if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            bus_.break_coalescing();
        }
        draw_tempo_menu(); // last: it changes lengths and fades
    }
    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Text, tokens().danger);
    const bool do_delete = ImGui::MenuItem(count > 1 ? "Delete selected clips" : "Delete", "Del");
    ImGui::PopStyleColor();
    ImGui::EndPopup();
    if (do_delete) {
        if (selected_clips_.size() > 1) {
            bus_.delete_clips(selected_clips_);
        } else {
            (void)bus_.delete_clip(ctx_clip_track_, ctx_clip_id_);
        }
        clear_clip_selection();
    }
}


// ---- Loop region & markers (M14) ----------------------------------------------------------------

namespace {

constexpr std::array<std::uint32_t, 8> kMarkerColors{
    0xE0A030FFU, 0xE04A4AFFU, 0x4EA378FFU, 0x3A7BD5FFU,
    0x9A6FD0FFU, 0x2EC4C4FFU, 0xD46AB0FFU, 0xB0B0B0FFU,
};

ImU32 rgba_u32(std::uint32_t rgba, int alpha = -1) {
    const auto a = alpha >= 0 ? static_cast<std::uint32_t>(alpha) : (rgba & 0xFFU);
    return IM_COL32((rgba >> 24U) & 0xFFU, (rgba >> 16U) & 0xFFU, (rgba >> 8U) & 0xFFU, a);
}

} // namespace

void TimelineView::seek_to_beat(double beat) { engine_.seek_to_beat(beat); }

void TimelineView::set_loop(bool enabled, double start_beat, double end_beat, bool coalesce) {
    const double s = std::max(0.0, std::min(start_beat, end_beat));
    const double e = std::max(s + 0.25, std::max(start_beat, end_beat));
    (void)bus_.set_transport_loop(enabled, s, e, coalesce);
    engine_.submit_command(audio::EngineCommand::make_loop(enabled, static_cast<float>(s),
                                                           static_cast<float>(e)));
}

void TimelineView::toggle_loop() {
    const auto& tp = bus_.model().transport;
    set_loop(!tp.loop_enabled, tp.loop_start_beats, tp.loop_end_beats);
}

void TimelineView::loop_selection() {
    const core::ProjectModel& proj = bus_.model();
    double b0 = 1e18;
    double b1 = -1.0;
    for (const core::CommandBus::ClipRef& r : selected_clips_) {
        if (const core::ClipModel* c = proj.find_clip(r.track_id, r.clip_id); c != nullptr) {
            b0 = std::min(b0, c->start_beat);
            b1 = std::max(b1, c->start_beat + c->length_beats);
        }
    }
    if (b1 < 0.0) {
        if (const core::TrackModel* t = proj.find_track(selected_track_id_); t != nullptr) {
            for (const core::ClipModel& c : t->clips) {
                b0 = std::min(b0, c.start_beat);
                b1 = std::max(b1, c.start_beat + c.length_beats);
            }
        }
    }
    if (b1 > b0) {
        set_loop(true, b0, b1);
    }
}

void TimelineView::loop_whole_song() {
    double song_end = 0.0;
    for (const core::TrackModel& t : bus_.model().tracks) {
        for (const core::ClipModel& c : t.clips) {
            song_end = std::max(song_end, c.start_beat + c.length_beats);
        }
    }
    if (song_end > 0.0) {
        set_loop(true, 0.0, song_end);
    }
}

void TimelineView::add_marker_at_playhead() {
    const double beat = snap_beat(engine_.transport().beat_position());
    const std::size_t n = bus_.model().markers.size();
    (void)bus_.add_marker(beat, "Marker " + std::to_string(n + 1),
                          kMarkerColors[n % kMarkerColors.size()]);
}

void TimelineView::jump_to_marker(int direction) {
    const double now = engine_.transport().beat_position();
    const auto& markers = bus_.model().markers;
    constexpr double kEps = 1e-3;
    if (direction > 0) {
        for (const core::MarkerModel& m : markers) {
            if (m.beat > now + kEps) {
                seek_to_beat(m.beat);
                return;
            }
        }
    } else {
        for (auto it = markers.rbegin(); it != markers.rend(); ++it) {
            if (it->beat < now - kEps) {
                seek_to_beat(it->beat);
                return;
            }
        }
        seek_to_beat(0.0);
    }
}

void TimelineView::handle_ruler(ImDrawList* dl, const RulerGeometry& g, bool hovered,
                                bool& left_clicked, bool& right_clicked, bool double_clicked) {
    const ImGuiIO& io = ImGui::GetIO();
    const core::ProjectModel& proj = bus_.model();
    const auto& tp = proj.transport;
    const float edge = 5.0F * g.scale;
    const bool in_x = io.MousePos.x >= g.lane_x0 && io.MousePos.x <= g.end_x;
    const bool in_marker = hovered && in_x && io.MousePos.y >= g.marker_y0 &&
                           io.MousePos.y < g.loop_y0;
    const bool in_loop = hovered && in_x && io.MousePos.y >= g.loop_y0 &&
                         io.MousePos.y < g.time_y0;
    const double mouse_beat = x_to_beat(io.MousePos.x, g.lane_x0);
    const auto snapped = [&](double b) { return io.KeyAlt ? b : snap_beat(b); };

    // ---- Tempo / signature strip (M25, D-017) -----------------------------------------------
    {
        const auto& tmap = engine_.transport().tempo_map();
        const float ty0 = g.tempo_y0;
        const float ty1 = g.marker_y0;
        const float inner = std::max(4.0F, ty1 - ty0 - 6.0F * g.scale);
        const bool in_tempo = hovered && in_x && io.MousePos.y >= ty0 && io.MousePos.y < ty1;
        dl->AddRectFilled(ImVec2(g.lane_x0, ty0), ImVec2(g.end_x, ty1), mix(tokens().window, tokens().info, 0.05F));
        dl->AddLine(ImVec2(g.lane_x0, ty1), ImVec2(g.end_x, ty1), tokens().hairline);

        double lo = tmap.base_bpm();
        double hi = lo;
        for (const core::TempoPoint& pt : tmap.tempo_points()) {
            lo = std::min(lo, pt.bpm);
            hi = std::max(hi, pt.bpm);
        }
        if (ruler_drag_ == RulerDrag::Tempo) { // keep the scale fixed while dragging
            lo = tempo_drag_lo_;
            hi = tempo_drag_hi_;
        } else {
            lo = std::max(core::kMinTempoBpm, lo - 15.0);
            hi = std::min(core::kMaxTempoBpm, hi + 15.0);
            if (hi - lo < 30.0) {
                hi = lo + 30.0;
            }
        }
        const auto y_for = [&](double bpm) {
            const double t = std::clamp((bpm - lo) / (hi - lo), 0.0, 1.0);
            return ty1 - 3.0F * g.scale - static_cast<float>(t) * inner;
        };
        // tempo curve
        {
            std::vector<ImVec2> pts;
            for (float x = g.lane_x0; x <= g.end_x; x += 3.0F) {
                const double beat = x_to_beat(x, g.lane_x0);
                pts.emplace_back(x, y_for(tmap.bpm_at(beat)));
            }
            if (pts.size() >= 2) {
                dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), with_alpha(tokens().info, 0.78F), 1.5F,
                                ImDrawFlags_None);
            }
        }
        // signature labels (bar starts) and tempo handles
        struct Handle { double beat; double bpm; bool base; };
        std::vector<Handle> handles;
        handles.push_back({0.0, tmap.base_bpm(), true});
        for (const core::TempoPoint& pt : tmap.tempo_points()) {
            handles.push_back({pt.beat, pt.bpm, false});
        }
        // Signature labels sit at the top left of their bar; a tempo value that would fall on one
        // is moved to its right, so the two never overlap (the first bar has both).
        std::vector<std::pair<float, float>> sig_spans; // x range of each signature label
        const auto sig_label = [&](double beat, std::uint8_t num, std::uint8_t den) {
            const float x = beat_to_x(beat, g.lane_x0);
            if (x < g.lane_x0 - 40.0F || x > g.end_x) {
                return;
            }
            char t[12];
            std::snprintf(t, sizeof t, "%u/%u", static_cast<unsigned>(num), static_cast<unsigned>(den));
            const float w = ImGui::CalcTextSize(t).x;
            const float lx = x + 6.0F * g.scale; // clear of the tempo handle on the same bar line
            dl->AddText(ImVec2(lx, ty0 + 1.0F), tokens().accent, t);
            sig_spans.emplace_back(lx, lx + w);
        };
        sig_label(0.0, tmap.bar_at(0.0).num, tmap.bar_at(0.0).den);
        for (const core::SignaturePoint& sp : tmap.signature_points()) {
            sig_label(sp.beat, sp.num, sp.den);
        }
        const Handle* hot = nullptr;
        for (const Handle& h : handles) {
            const float x = beat_to_x(h.beat, g.lane_x0);
            if (x < g.lane_x0 - 8.0F || x > g.end_x + 8.0F) {
                continue;
            }
            const float y = y_for(h.bpm);
            const bool is_hot = in_tempo && std::fabs(io.MousePos.x - x) <= 7.0F * g.scale &&
                                std::fabs(io.MousePos.y - y) <= 9.0F * g.scale;
            if (is_hot) {
                hot = &h;
            }
            const bool dragged = ruler_drag_ == RulerDrag::Tempo && std::fabs(h.beat - tempo_drag_beat_) < 1e-6;
            const float r = (is_hot || dragged ? 4.5F : 3.5F) * g.scale;
            dl->AddRectFilled(ImVec2(x - r, y - r), ImVec2(x + r, y + r),
                              dragged || is_hot ? tokens().accent_hi : tokens().info);
            char t[12];
            std::snprintf(t, sizeof t, "%.0f", h.bpm);
            float tx = x + r + 2.0F;
            const float tw = ImGui::CalcTextSize(t).x;
            for (const auto& [s0, s1] : sig_spans) {
                if (tx < s1 + 4.0F * g.scale && tx + tw > s0) {
                    tx = s1 + 6.0F * g.scale;
                }
            }
            dl->AddText(ImVec2(tx, std::min(ty1 - ImGui::GetTextLineHeight() - 1.0F, y - ImGui::GetTextLineHeight() * 0.5F)),
                        with_alpha(tokens().text_dim, 0.9F), t);
        }
        if (in_tempo) {
            if (hot != nullptr) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ImGui::SetTooltip("%.2f BPM at beat %.2f - drag: move / change · right-click: edit",
                                  hot->bpm, hot->beat);
            } else {
                ImGui::SetTooltip("Tempo map: double-click to add a tempo change, right-click for the "
                                  "tempo and time signature here");
            }
            if (double_clicked && hot == nullptr) {
                (void)bus_.set_tempo_point(snapped(mouse_beat), tmap.bpm_at(mouse_beat), false);
                left_clicked = false;
            } else if (left_clicked && hot != nullptr) {
                ruler_drag_ = RulerDrag::Tempo;
                tempo_drag_beat_ = hot->beat;
                tempo_drag_lo_ = lo;
                tempo_drag_hi_ = hi;
                ruler_moved_ = false;
                left_clicked = false;
            } else if (left_clicked) {
                left_clicked = false; // empty strip: no click-through to the lanes
            }
            if (right_clicked) {
                ctx_tempo_beat_ = hot != nullptr ? hot->beat : snapped(mouse_beat);
                tempo_edit_bpm_ = static_cast<float>(hot != nullptr ? hot->bpm : tmap.bpm_at(mouse_beat));
                ImGui::OpenPopup("##tempo_ctx");
                right_clicked = false;
            }
        }
        if (ruler_drag_ == RulerDrag::Tempo) {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                ruler_drag_ = RulerDrag::None;
                bus_.break_coalescing();
            } else {
                const double bpm = lo + static_cast<double>((ty1 - 3.0F * g.scale - io.MousePos.y) / inner) * (hi - lo);
                const double nb = tempo_drag_beat_ < 1e-6 ? 0.0 : snapped(mouse_beat);
                if (bus_.update_tempo_point(tempo_drag_beat_, std::max(0.001, nb), std::clamp(bpm, core::kMinTempoBpm, core::kMaxTempoBpm), true)) {
                    tempo_drag_beat_ = tempo_drag_beat_ < 1e-6 ? 0.0 : std::max(0.001, nb);
                }
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            }
            return; // the rest of the ruler waits until the drag ends
        }
    }

    // Backgrounds + separators
    dl->AddRectFilled(ImVec2(g.lane_x0, g.marker_y0), ImVec2(g.end_x, g.loop_y0),
                      tokens().window);
    dl->AddRectFilled(ImVec2(g.lane_x0, g.loop_y0), ImVec2(g.end_x, g.time_y0),
                      tokens().frame);
    dl->AddLine(ImVec2(g.lane_x0, g.loop_y0), ImVec2(g.end_x, g.loop_y0), tokens().hairline);
    dl->AddLine(ImVec2(g.lane_x0, g.time_y0), ImVec2(g.end_x, g.time_y0), tokens().hairline);

    // ---- Loop strip -----------------------------------------------------------------------
    const float lx0 = beat_to_x(tp.loop_start_beats, g.lane_x0);
    const float lx1 = beat_to_x(tp.loop_end_beats, g.lane_x0);
    if (tp.loop_end_beats > tp.loop_start_beats && lx1 > g.lane_x0 && lx0 < g.end_x) {
        const ImU32 fill = tp.loop_enabled ? with_alpha(tokens().accent, 0.67F) : with_alpha(tokens().text_faint, 0.35F);
        dl->AddRectFilled(ImVec2(std::max(lx0, g.lane_x0), g.loop_y0 + 2.0F),
                          ImVec2(std::min(lx1, g.end_x), g.time_y0 - 2.0F), fill, 3.0F);
    }
    enum class LoopHit { None, Start, End, Body };
    LoopHit loop_hit = LoopHit::None;
    if (in_loop) {
        if (std::fabs(io.MousePos.x - lx0) <= edge) {
            loop_hit = LoopHit::Start;
        } else if (std::fabs(io.MousePos.x - lx1) <= edge) {
            loop_hit = LoopHit::End;
        } else if (io.MousePos.x > lx0 && io.MousePos.x < lx1) {
            loop_hit = LoopHit::Body;
        }
        ImGui::SetMouseCursor(loop_hit == LoopHit::Body   ? ImGuiMouseCursor_Hand
                              : loop_hit == LoopHit::None ? ImGuiMouseCursor_Arrow
                                                          : ImGuiMouseCursor_ResizeEW);
        if (loop_hit == LoopHit::None) {
            ImGui::SetTooltip("Drag to set the loop region (Alt: no snap)");
        }
    }
    if (in_loop && double_clicked && loop_hit != LoopHit::None) {
        toggle_loop();
        left_clicked = false;
        ruler_drag_ = RulerDrag::None;
    } else if (in_loop && left_clicked) {
        ruler_anchor_beat_ = snapped(mouse_beat);
        ruler_orig_start_ = tp.loop_start_beats;
        ruler_orig_end_ = tp.loop_end_beats;
        ruler_drag_ = loop_hit == LoopHit::Start  ? RulerDrag::LoopStart
                      : loop_hit == LoopHit::End  ? RulerDrag::LoopEnd
                      : loop_hit == LoopHit::Body ? RulerDrag::LoopMove
                                                  : RulerDrag::LoopCreate;
        left_clicked = false;
    }
    if (in_loop && right_clicked) {
        ctx_ruler_beat_ = mouse_beat;
        ImGui::OpenPopup("##loop_ctx");
        right_clicked = false;
    }

    // ---- Markers ----------------------------------------------------------------------------
    std::uint32_t hovered_marker = 0;
    const float label_pad = 4.0F * g.scale;
    // 0.2: where the project's video starts (moved in the Video panel), drawn under the markers.
    if (proj.video.has_value()) {
        const float x = beat_to_x(proj.video->start_beat, g.lane_x0);
        const char* tag = "Video";
        const float tw = ImGui::CalcTextSize(tag).x;
        if (x + tw + 2.0F * label_pad >= g.lane_x0 && x <= g.end_x) {
            const ImU32 col = IM_COL32(70, 110, 190, 200);
            dl->AddRectFilled(ImVec2(x, g.marker_y0 + 2.0F), ImVec2(x + tw + 2.0F * label_pad, g.loop_y0 - 2.0F),
                              col, 3.0F);
            dl->AddText(ImVec2(x + label_pad,
                               g.marker_y0 + 2.0F + (g.loop_y0 - g.marker_y0 - 4.0F - ImGui::GetTextLineHeight()) * 0.5F),
                        IM_COL32(255, 255, 255, 235), tag);
            dl->AddLine(ImVec2(x, g.marker_y0), ImVec2(x, g.bottom + 10000.0F), IM_COL32(70, 110, 190, 90), 1.0F);
        }
    }
    for (const core::MarkerModel& m : proj.markers) {
        const float x = beat_to_x(m.beat, g.lane_x0);
        const float tw = ImGui::CalcTextSize(m.name.c_str()).x;
        if (x + tw + 2.0F * label_pad < g.lane_x0 || x > g.end_x) {
            continue;
        }
        const bool hot = in_marker && io.MousePos.x >= x - edge &&
                         io.MousePos.x <= x + tw + 2.0F * label_pad;
        if (hot) {
            hovered_marker = m.marker_id;
        }
        const bool active = ruler_drag_ == RulerDrag::Marker && ruler_marker_id_ == m.marker_id;
        dl->AddRectFilled(ImVec2(x, g.marker_y0 + 2.0F),
                          ImVec2(x + tw + 2.0F * label_pad, g.loop_y0 - 2.0F),
                          tint_for_fill(rgba_u32(m.color_rgba, hot || active ? 255 : 200)), 3.0F);
        dl->AddText(ImVec2(x + label_pad, g.marker_y0 + 2.0F + (g.loop_y0 - g.marker_y0 - 4.0F -
                                                                ImGui::GetTextLineHeight()) *
                                                                   0.5F),
                    text_on(tint_for_fill(rgba_u32(m.color_rgba, 255))), m.name.c_str());
        dl->AddLine(ImVec2(x, g.marker_y0), ImVec2(x, g.bottom + 10000.0F),
                    rgba_u32(m.color_rgba, 90), active ? 2.0F : 1.0F);
    }
    if (in_marker) {
        if (hovered_marker != 0) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("Click: jump · Drag: move · Right-click: rename / colour / delete");
        } else {
            ImGui::SetTooltip("Double-click (or M) to add a marker");
        }
    }
    if (in_marker && double_clicked && hovered_marker == 0) {
        const std::size_t n = proj.markers.size();
        (void)bus_.add_marker(snapped(mouse_beat), "Marker " + std::to_string(n + 1),
                              kMarkerColors[n % kMarkerColors.size()]);
        left_clicked = false;
        ruler_drag_ = RulerDrag::None;
    } else if (in_marker && left_clicked && hovered_marker != 0) {
        const core::MarkerModel* m = proj.find_marker(hovered_marker);
        ruler_drag_ = RulerDrag::Marker;
        ruler_marker_id_ = hovered_marker;
        ruler_anchor_beat_ = mouse_beat;
        ruler_orig_start_ = m != nullptr ? m->beat : 0.0;
        ruler_moved_ = false;
        left_clicked = false;
    } else if (in_marker && left_clicked) {
        left_clicked = false; // empty marker lane: nothing (avoid lane click-through)
    }
    if (in_marker && right_clicked) {
        ctx_marker_id_ = hovered_marker;
        ctx_ruler_beat_ = mouse_beat;
        if (const core::MarkerModel* m = proj.find_marker(hovered_marker); m != nullptr) {
            std::snprintf(marker_name_buf_.data(), marker_name_buf_.size(), "%s", m->name.c_str());
        }
        ImGui::OpenPopup("##marker_ctx");
        right_clicked = false;
    }

    // ---- Active drags -----------------------------------------------------------------------
    if (ruler_drag_ == RulerDrag::None) {
        return;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (ruler_drag_ == RulerDrag::Marker && !ruler_moved_) {
            if (const core::MarkerModel* m = proj.find_marker(ruler_marker_id_); m != nullptr) {
                seek_to_beat(m->beat); // plain click on a marker jumps there
            }
        }
        ruler_drag_ = RulerDrag::None;
        bus_.break_coalescing();
        return;
    }
    const double b = snapped(mouse_beat);
    switch (ruler_drag_) {
    case RulerDrag::LoopCreate:
        if (std::fabs(b - ruler_anchor_beat_) >= 0.25) {
            set_loop(true, std::min(ruler_anchor_beat_, b), std::max(ruler_anchor_beat_, b), true);
        }
        break;
    case RulerDrag::LoopStart:
        set_loop(tp.loop_enabled, std::min(b, ruler_orig_end_ - 0.25), ruler_orig_end_, true);
        break;
    case RulerDrag::LoopEnd:
        set_loop(tp.loop_enabled, ruler_orig_start_, std::max(b, ruler_orig_start_ + 0.25), true);
        break;
    case RulerDrag::LoopMove: {
        const double len = ruler_orig_end_ - ruler_orig_start_;
        const double start = std::max(0.0, ruler_orig_start_ + (b - ruler_anchor_beat_));
        set_loop(tp.loop_enabled, start, start + len, true);
        break;
    }
    case RulerDrag::Marker:
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0F)) {
            ruler_moved_ = true;
            if (const core::MarkerModel* m = proj.find_marker(ruler_marker_id_); m != nullptr) {
                const double nb = snapped(ruler_orig_start_ + (mouse_beat - ruler_anchor_beat_));
                (void)bus_.update_marker(m->marker_id, nb, "", m->color_rgba, true);
            }
        }
        break;
    case RulerDrag::Tempo: // handled in the tempo strip
    case RulerDrag::None:
        break;
    }
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
}

/// "Volume", "Pan", "Send 1 -> Verb", "Cutoff (Lead Synth)" ... for the lane list and the target menu.
std::string TimelineView::automation_lane_label(const core::TrackModel& trk, const core::AutomationLane& lane) const {
    switch (lane.target_kind) {
    case core::AutomationTargetKind::StripGain:
        return "Volume";
    case core::AutomationTargetKind::StripPan:
        return "Pan";
    case core::AutomationTargetKind::SendGain: {
        const std::size_t idx = static_cast<std::size_t>(std::max(0, lane.slot_index));
        std::string name = "Send " + std::to_string(idx + 1);
        if (idx < trk.sends.size()) {
            if (const core::TrackModel* aux = bus_.model().find_track(trk.sends[idx].aux_track_id)) {
                name += " -> " + aux->name;
            }
        }
        return name;
    }
    case core::AutomationTargetKind::DeviceParam: {
        const audio::ChannelStrip* st = engine_.graph().find_strip(trk.track_id);
        const audio::AudioDevice* dev = st != nullptr ? st->device_at_slot(lane.slot_index) : nullptr;
        std::string where = lane.slot_index < 0 ? "Inst" : "FX " + std::to_string(lane.slot_index + 1);
        if (dev != nullptr && lane.param_id < dev->param_count()) {
            return std::string(dev->param_info(lane.param_id).name) + " (" + where + ")";
        }
        return "Param #" + std::to_string(lane.param_id) + " (" + where + ")";
    }
    }
    return "Lane";
}

void TimelineView::delete_all_automation(std::uint32_t track_id) {
    const std::size_t removed = bus_.remove_all_automation(track_id);
    if (removed > 0 && notify_) {
        notify_("Deleted " + std::to_string(removed) + (removed == 1 ? " automation lane" : " automation lanes") +
                " (Ctrl+Z restores them)");
    }
}

void TimelineView::draw_automation_menu() {
    if (!ImGui::BeginPopup("##auto_ctx_menu")) {
        return;
    }
    const core::TrackModel* trk = bus_.model().find_track(ctx_auto_track_);
    if (trk == nullptr) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    std::size_t total = 0;
    for (const core::TrackModel& t : bus_.model().tracks) {
        total += t.automation_lanes.size();
    }
    const std::size_t here = trk->automation_lanes.size();
    // Actions run after the last item: they replace the model the menu is reading.
    bool toggle = false;
    bool remove_one = false;
    bool remove_track = false;
    bool remove_project = false;
    bool enable_next = false;
    if (const core::AutomationLane* lane = bus_.model().find_automation_lane(ctx_auto_track_, ctx_auto_lane_);
        lane != nullptr) {
        ImGui::TextDisabled("%s", automation_lane_label(*trk, *lane).c_str());
        enable_next = !lane->enabled;
        toggle = ImGui::MenuItem(lane->enabled ? "Disable" : "Enable");
        remove_one = ImGui::MenuItem("Delete this lane");
        ImGui::Separator();
    }
    const std::string track_item = "Delete all automation of this track (" + std::to_string(here) + ")";
    remove_track = ImGui::MenuItem(track_item.c_str(), nullptr, false, here > 0);
    const std::string project_item = "Delete all automation in the project (" + std::to_string(total) + ")";
    remove_project = ImGui::MenuItem(project_item.c_str(), nullptr, false, total > 0);
    ImGui::EndPopup();

    if (toggle) {
        (void)bus_.set_automation_lane_enabled(ctx_auto_track_, ctx_auto_lane_, enable_next);
    } else if (remove_one) {
        (void)bus_.remove_automation_lane(ctx_auto_track_, ctx_auto_lane_);
    } else if (remove_track) {
        delete_all_automation(ctx_auto_track_);
    } else if (remove_project) {
        delete_all_automation(0);
    }
}

void TimelineView::draw_automation_popup() {
    if (!ImGui::BeginPopup("##auto_target")) {
        return;
    }
    const core::TrackModel* trk = bus_.model().find_track(auto_menu_track_);
    if (trk == nullptr) {
        ImGui::EndPopup();
        return;
    }
    const std::uint32_t tid = trk->track_id;
    const auto add = [&](core::AutomationTargetKind kind, int slot, std::uint32_t param) {
        (void)bus_.create_automation_lane(tid, kind, slot, param);
    };

    ImGui::SeparatorText("Automate");
    if (ImGui::MenuItem("Volume")) {
        add(core::AutomationTargetKind::StripGain, -1, 0);
    }
    if (ImGui::MenuItem("Pan")) {
        add(core::AutomationTargetKind::StripPan, -1, 0);
    }
    if (ImGui::BeginMenu("Send level", !trk->sends.empty())) {
        for (std::size_t i = 0; i < trk->sends.size(); ++i) {
            const core::TrackModel* aux = bus_.model().find_track(trk->sends[i].aux_track_id);
            if (aux == nullptr) {
                continue;
            }
            const std::string label = "Send " + std::to_string(i + 1) + " -> " + aux->name;
            if (ImGui::MenuItem(label.c_str())) {
                add(core::AutomationTargetKind::SendGain, static_cast<int>(i), 0);
            }
        }
        ImGui::EndMenu();
    }
    const audio::ChannelStrip* strip = engine_.graph().find_strip(tid);
    for (int slot = -1; strip != nullptr && slot < static_cast<int>(core::TrackModel::kMaxInserts); ++slot) {
        const audio::AudioDevice* dev = strip->device_at_slot(slot);
        if (dev == nullptr) {
            continue;
        }
        const std::string title = (slot < 0 ? std::string("Instrument: ") : "FX " + std::to_string(slot + 1) + ": ") + dev->name();
        if (ImGui::BeginMenu(title.c_str())) {
            std::string group;
            for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
                const audio::ParamInfo info = dev->param_info(i);
                const std::string g = info.group != nullptr ? info.group : "";
                if (g != group && !g.empty()) {
                    ImGui::SeparatorText(g.c_str());
                    group = g;
                }
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::MenuItem(info.name)) {
                    add(core::AutomationTargetKind::DeviceParam, slot, info.id);
                }
                ImGui::PopID();
            }
            ImGui::EndMenu();
        }
    }
    ImGui::EndPopup();
}

void TimelineView::draw_ruler_popups() {
    draw_automation_popup();
    if (ImGui::BeginPopup("##tempo_ctx")) {
        const auto& tmap = engine_.transport().tempo_map();
        const double beat = ctx_tempo_beat_;
        const core::TempoPoint* point = nullptr;
        for (const core::TempoPoint& p : tmap.tempo_points()) {
            if (std::fabs(p.beat - beat) < 1e-6) {
                point = &p;
            }
        }
        const bool is_base = beat < 1e-6;
        ImGui::TextDisabled("Beat %.2f", beat);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0F);
        if (ImGui::InputFloat("BPM", &tempo_edit_bpm_, 1.0F, 10.0F, "%.2f",
                              ImGuiInputTextFlags_EnterReturnsTrue)) {
            (void)bus_.set_tempo_point(beat, static_cast<double>(tempo_edit_bpm_), point != nullptr && point->ramp);
            ImGui::CloseCurrentPopup();
        }
        if (point != nullptr) {
            bool ramp = point->ramp;
            if (ImGui::Checkbox("Ramp to the next point", &ramp)) {
                (void)bus_.set_tempo_point(beat, point->bpm, ramp);
            }
        }
        if (ImGui::MenuItem("Set tempo here")) {
            (void)bus_.set_tempo_point(beat, static_cast<double>(tempo_edit_bpm_), point != nullptr && point->ramp);
        }
        if (ImGui::MenuItem("Delete tempo point", nullptr, false, !is_base && point != nullptr)) {
            (void)bus_.delete_tempo_point(beat);
        }
        ImGui::Separator();
        const auto here = tmap.bar_at(beat);
        char title[48];
        std::snprintf(title, sizeof title, "Time signature from bar %d (now %u/%u)", here.bar,
                      static_cast<unsigned>(here.num), static_cast<unsigned>(here.den));
        ImGui::TextDisabled("%s", title);
        static constexpr std::array<std::pair<std::uint8_t, std::uint8_t>, 10> kSigs{{
            {2, 4}, {3, 4}, {4, 4}, {5, 4}, {6, 4}, {6, 8}, {7, 8}, {9, 8}, {12, 8}, {7, 4}}};
        for (std::size_t i = 0; i < kSigs.size(); ++i) {
            char label[12];
            std::snprintf(label, sizeof label, "%u/%u", static_cast<unsigned>(kSigs[i].first),
                          static_cast<unsigned>(kSigs[i].second));
            if (ImGui::Selectable(label, here.num == kSigs[i].first && here.den == kSigs[i].second,
                                  ImGuiSelectableFlags_NoAutoClosePopups, ImVec2(ImGui::GetFontSize() * 2.5F, 0.0F))) {
                (void)bus_.set_signature_point(beat, kSigs[i].first, kSigs[i].second);
            }
            if (i % 5 != 4) {
                ImGui::SameLine();
            }
        }
        bool has_change = false;
        for (const core::SignaturePoint& s : tmap.signature_points()) {
            has_change = has_change || std::fabs(s.beat - tmap.bar_start_at(beat)) < 1e-6;
        }
        if (ImGui::MenuItem("Remove this time-signature change", nullptr, false, has_change)) {
            (void)bus_.delete_signature_point(tmap.bar_start_at(beat));
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopup("##loop_ctx")) {
        const bool en = bus_.model().transport.loop_enabled;
        if (ImGui::MenuItem("Loop enabled", "Ctrl+L", en)) {
            toggle_loop();
        }
        if (ImGui::MenuItem("Loop selected clips")) {
            loop_selection();
        }
        if (ImGui::MenuItem("Loop whole song")) {
            loop_whole_song();
        }
        if (ImGui::MenuItem("Loop this bar")) {
            const auto& tmap = engine_.transport().tempo_map();
            const double start = tmap.bar_start_at(ctx_ruler_beat_);
            set_loop(true, start, start + tmap.beats_per_bar_at(ctx_ruler_beat_));
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopup("##marker_ctx")) {
        const core::MarkerModel* m = bus_.model().find_marker(ctx_marker_id_);
        if (m == nullptr) {
            if (ImGui::MenuItem("Add marker here", "M")) {
                const std::size_t n = bus_.model().markers.size();
                (void)bus_.add_marker(snap_beat(ctx_ruler_beat_), "Marker " + std::to_string(n + 1),
                                      kMarkerColors[n % kMarkerColors.size()]);
            }
            ImGui::EndPopup();
            return;
        }
        const std::uint32_t id = m->marker_id;
        const double beat = m->beat;
        const std::uint32_t color = m->color_rgba;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0F);
        if (ImGui::InputText("##marker_name", marker_name_buf_.data(), marker_name_buf_.size(),
                             ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
            (void)bus_.update_marker(id, beat, marker_name_buf_.data(), color);
            ImGui::CloseCurrentPopup();
        }
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere(-1);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Rename")) {
            (void)bus_.update_marker(id, beat, marker_name_buf_.data(), color);
            ImGui::CloseCurrentPopup();
        }
        for (std::size_t i = 0; i < kMarkerColors.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const ImVec4 c = ImGui::ColorConvertU32ToFloat4(rgba_u32(kMarkerColors[i], 255));
            if (ImGui::ColorButton("##col", c, ImGuiColorEditFlags_NoTooltip,
                                   ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()))) {
                (void)bus_.update_marker(id, beat, "", kMarkerColors[i]);
            }
            ImGui::PopID();
            if (i + 1 < kMarkerColors.size()) {
                ImGui::SameLine();
            }
        }
        if (ImGui::MenuItem("Jump here")) {
            seek_to_beat(beat);
        }
        if (ImGui::MenuItem("Loop from this marker to the next")) {
            double next = -1.0;
            for (const core::MarkerModel& o : bus_.model().markers) {
                if (o.beat > beat + 1e-6) {
                    next = o.beat;
                    break;
                }
            }
            if (next > beat) {
                set_loop(true, beat, next);
            }
        }
        if (ImGui::MenuItem("Delete marker")) {
            (void)bus_.delete_marker(id);
        }
        ImGui::EndPopup();
    }
}

} // namespace baccan::ui

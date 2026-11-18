#include "ui/panels/timeline_view.hpp"

#include "core/wav_io.hpp"
#include "plugins/plugin_scanner.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <numbers>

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

std::shared_ptr<core::AudioClipBuffer> make_demo_ram_wav_clip() {
    constexpr std::uint32_t kSr = 48000;
    constexpr std::size_t kFrames = static_cast<std::size_t>(kSr) * 2U;
    auto buf = std::make_shared<core::AudioClipBuffer>();
    buf->sample_rate = kSr;
    buf->samples_l.resize(kFrames);
    buf->samples_r.resize(kFrames);
    for (std::size_t i = 0; i < kFrames; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSr);
        const float env = std::exp(-t * 2.2F);
        const float wave = 0.25F * env *
                           (std::sin(2.0F * std::numbers::pi_v<float> * 220.0F * t) +
                            0.5F * std::sin(2.0F * std::numbers::pi_v<float> * 330.0F * t));
        buf->samples_l[i] = wave;
        buf->samples_r[i] = wave;
    }
    return buf;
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

    if (ImGui::Button("+ Inst")) {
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

    ImGui::SameLine();
    if (ImGui::Button("+ Audio")) {
        char name[32]{};
        std::snprintf(name, sizeof(name), "Audio %u", static_cast<unsigned>(proj.next_track_id));
        const std::uint32_t tid =
            bus_.create_track(core::TrackCategory::Audio, name, 0x56B870FF, "");
        if (tid != 0) {
            selected_track_id_ = tid;
        }
    }
    ImGui::SetItemTooltip("Create a new 1:1 Audio Track");

    ImGui::SameLine();
    if (ImGui::Button("+ Aux")) {
        char name[32]{};
        std::snprintf(name, sizeof(name), "Aux %u", static_cast<unsigned>(proj.next_track_id));
        const std::uint32_t tid = bus_.create_track(core::TrackCategory::Aux, name, 0x408CE6FF, "");
        if (tid != 0) {
            bus_.load_device(tid, 0, "builtin.reverb");
        }
    }
    ImGui::SetItemTooltip("Create a new Aux Return Track");

    const core::TrackModel* sel_trk = proj.find_track(selected_track_id_);
    ImGui::SameLine();
    if (sel_trk != nullptr && sel_trk->kind == core::TrackCategory::Instrument) {
        if (ImGui::Button("+ MIDI Clip")) {
            double start_b = 0.0;
            for (const core::ClipModel& c : sel_trk->clips) {
                start_b = std::max(start_b, c.start_beat + c.length_beats);
            }
            const std::uint32_t cid = bus_.create_midi_clip(
                selected_track_id_, "MIDI Clip", start_b, 4.0,
                {{0, 60, 100, 0.0, 1.0}, {0, 64, 100, 1.0, 1.0}, {0, 67, 100, 2.0, 2.0}});
            if (cid != 0) {
                selected_clip_id_ = cid;
                piano_roll_.open_clip(selected_track_id_, cid);
            }
        }
    } else if (sel_trk != nullptr && sel_trk->kind == core::TrackCategory::Audio) {
        if (ImGui::Button("+ Audio Clip")) {
            double start_b = 0.0;
            for (const core::ClipModel& c : sel_trk->clips) {
                start_b = std::max(start_b, c.start_beat + c.length_beats);
            }
            selected_clip_id_ = bus_.create_audio_clip(selected_track_id_, "RAM Sample", start_b,
                                                       4.0, "", make_demo_ram_wav_clip());
        }
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.8F);
    const char* snap_lbl = "1 beat";
    if (snap_step_beats_ <= 0.0) {
        snap_lbl = "Snap Off";
    } else if (std::fabs(snap_step_beats_ - 0.25) < 1e-4) {
        snap_lbl = "1/4 beat";
    } else if (std::fabs(snap_step_beats_ - 0.5) < 1e-4) {
        snap_lbl = "1/2 beat";
    } else if (std::fabs(snap_step_beats_ - 4.0) < 1e-4) {
        snap_lbl = "1 bar";
    }
    if (ImGui::BeginCombo("Snap", snap_lbl)) {
        if (ImGui::Selectable("1/4 beat", std::fabs(snap_step_beats_ - 0.25) < 1e-4)) {
            snap_step_beats_ = 0.25;
        }
        if (ImGui::Selectable("1/2 beat", std::fabs(snap_step_beats_ - 0.5) < 1e-4)) {
            snap_step_beats_ = 0.5;
        }
        if (ImGui::Selectable("1 beat", std::fabs(snap_step_beats_ - 1.0) < 1e-4)) {
            snap_step_beats_ = 1.0;
        }
        if (ImGui::Selectable("1 bar (4b)", std::fabs(snap_step_beats_ - 4.0) < 1e-4)) {
            snap_step_beats_ = 4.0;
        }
        if (ImGui::Selectable("Snap Off", snap_step_beats_ <= 0.0)) {
            snap_step_beats_ = 0.0;
        }
        ImGui::EndCombo();
    }

    ImGui::SameLine();
    bool loop_en = proj.transport.loop_enabled;
    if (ImGui::Checkbox("Loop", &loop_en)) {
        bus_.set_transport_loop(loop_en, proj.transport.loop_start_beats,
                                proj.transport.loop_end_beats);
        engine_.submit_command(audio::EngineCommand::make_loop(
            loop_en, static_cast<float>(proj.transport.loop_start_beats),
            static_cast<float>(proj.transport.loop_end_beats)));
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5F);
    ImGui::SliderFloat("Zoom", &pixels_per_beat_, kMinPixelsPerBeat, kMaxPixelsPerBeat, "%.0f px/b",
                       ImGuiSliderFlags_Logarithmic);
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
    const float header_w = kHeaderWidth * scale;
    const float ruler_h = ImGui::GetFrameHeight();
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
            if (auto buf = core::load_wav_file(wav_path); buf != nullptr && buf->frame_count() > 0) {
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
                    const double dur_beats = std::max(0.25, dur_sec * (proj.transport.bpm / 60.0));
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
                        for (int i = 0; i < static_cast<int>(core::TrackModel::kMaxInserts); ++i) {
                            if (!sel->inserts[static_cast<std::size_t>(i)].has_value()) {
                                slot = i;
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
    const bool left_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const bool right_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    const bool double_clicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);

    if (hovered && io.MouseWheel != 0.0F) {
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
    scroll_beats_ = std::max(0.0F, scroll_beats_);

    if (hovered && selected_clip_id_ != 0 &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
        bus_.delete_clip(selected_track_id_, selected_clip_id_);
        selected_clip_id_ = 0;
    }

    dl->PushClipRect(origin, end, true);

    // Backgrounds
    dl->AddRectFilled(origin, end, palette::kPanelBg);
    dl->AddRectFilled(origin, ImVec2(lane_x0, end.y), IM_COL32(24, 25, 30, 255));
    dl->AddRectFilled(ImVec2(lane_x0, origin.y), ImVec2(end.x, origin.y + ruler_h),
                      IM_COL32(28, 30, 35, 255));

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
            dl->AddRectFilled(ImVec2(cx0, origin.y), ImVec2(cx1, origin.y + ruler_h),
                              IM_COL32(224, 160, 48, 70));
            dl->AddRectFilled(ImVec2(cx0, origin.y + ruler_h), ImVec2(cx1, end.y),
                              IM_COL32(224, 160, 48, 14));
            dl->AddLine(ImVec2(cx0, origin.y), ImVec2(cx0, end.y), palette::kAccentDim, 1.5F);
            dl->AddLine(ImVec2(cx1, origin.y), ImVec2(cx1, end.y), palette::kAccentDim, 1.5F);
        }
    }

    // Clicking on the ruler seeks the transport playhead.
    if (left_clicked && io.MousePos.x >= lane_x0 && io.MousePos.y <= origin.y + ruler_h) {
        const double beat = std::max(
            0.0, static_cast<double>(scroll_beats_ + (io.MousePos.x - lane_x0) / pixels_per_beat_));
        const std::uint64_t samples = engine_.transport().beats_to_samples(beat);
        engine_.submit_command(audio::EngineCommand::make_seek_samples(samples));
    }

    // Grid + ruler
    const int beats_per_bar = std::max(1, static_cast<int>(proj.transport.time_sig_num));
    const float bar_px = pixels_per_beat_ * static_cast<float>(beats_per_bar);
    const bool draw_beats = pixels_per_beat_ >= 10.0F;
    const int first_beat = static_cast<int>(std::floor(scroll_beats_));
    const int visible_beats = static_cast<int>((end.x - lane_x0) / pixels_per_beat_) + 2;
    for (int b = first_beat; b < first_beat + visible_beats; ++b) {
        const float x = lane_x0 + (static_cast<float>(b) - scroll_beats_) * pixels_per_beat_;
        const bool is_bar = (b % beats_per_bar) == 0;
        if (!is_bar && !draw_beats) {
            continue;
        }
        dl->AddLine(ImVec2(x, origin.y + (is_bar ? 0.0F : ruler_h * 0.6F)), ImVec2(x, end.y),
                    is_bar ? palette::kGridMajor : palette::kGridMinor);
        if (is_bar && (bar_px >= 28.0F || ((b / beats_per_bar) % 4) == 0)) {
            char label[16];
            std::snprintf(label, sizeof(label), "%d", (b / beats_per_bar) + 1);
            dl->AddText(ImVec2(x + 4.0F, origin.y + 2.0F),
                        ImGui::GetColorU32(ImGuiCol_TextDisabled), label);
        }
    }

    // Track headers, lanes and clips
    std::uint32_t hovered_clip_track = 0;
    std::uint32_t hovered_clip_id = 0;
    bool hovered_clip_resize = false;
    std::uint32_t hovered_lane_track = 0;
    std::uint32_t toggle_arm_track = 0;
    std::uint32_t toggle_mute_track = 0;
    std::uint32_t toggle_solo_track = 0;
    std::uint32_t toggle_auto_track = 0;
    std::uint32_t cycle_auto_target_track = 0;
    std::uint32_t toggle_auto_enable_track = 0;
    std::uint32_t toggle_auto_enable_lane = 0;
    bool toggle_auto_enable_next = true;

    std::uint32_t hovered_auto_track = 0;
    std::uint32_t hovered_auto_lane = 0;
    std::uint32_t hovered_auto_point = 0;
    float hovered_auto_y0 = 0.0F;
    float hovered_auto_y1 = 0.0F;

    const float auto_lane_h = 52.0F * scale;

    float y_cursor = origin.y + ruler_h;
    for (const core::TrackModel& trk : proj.tracks) {
        const float y1 = y_cursor + lane_h;
        if (y_cursor >= end.y) {
            break;
        }
        const bool is_audio = (trk.kind == core::TrackCategory::Audio);
        const bool is_aux = (trk.kind == core::TrackCategory::Aux);
        const bool is_sel = (trk.track_id == selected_track_id_);
        const bool has_auto_data = !trk.automation_lanes.empty();
        const bool is_auto_open = auto_expanded_.contains(trk.track_id)
                                      ? auto_expanded_[trk.track_id]
                                      : false;

        // Record Arm (R), Automation (A), Mute (M), and Solo (S) button rectangles inside header
        const float btn_sz = 22.0F * scale;
        const float btn_y = y_cursor + (lane_h - btn_sz) * 0.5F;
        const float s_x0 = lane_x0 - 8.0F * scale - btn_sz;
        const float m_x0 = is_aux ? s_x0 : (s_x0 - 4.0F * scale - btn_sz);
        const float a_x0 = m_x0 - 4.0F * scale - btn_sz;
        const float r_x0 = a_x0 - 4.0F * scale - btn_sz;
        const ImVec2 r_min(r_x0, btn_y);
        const ImVec2 r_max(r_x0 + btn_sz, btn_y + btn_sz);
        const ImVec2 a_min(a_x0, btn_y);
        const ImVec2 a_max(a_x0 + btn_sz, btn_y + btn_sz);
        const ImVec2 m_min(m_x0, btn_y);
        const ImVec2 m_max(m_x0 + btn_sz, btn_y + btn_sz);
        const ImVec2 s_min(s_x0, btn_y);
        const ImVec2 s_max(s_x0 + btn_sz, btn_y + btn_sz);

        const bool r_hov = is_audio && hovered && io.MousePos.x >= r_min.x &&
                           io.MousePos.x <= r_max.x && io.MousePos.y >= r_min.y &&
                           io.MousePos.y <= r_max.y;
        const bool a_hov = hovered && io.MousePos.x >= a_min.x && io.MousePos.x <= a_max.x &&
                           io.MousePos.y >= a_min.y && io.MousePos.y <= a_max.y;
        const bool m_hov = hovered && io.MousePos.x >= m_min.x && io.MousePos.x <= m_max.x &&
                           io.MousePos.y >= m_min.y && io.MousePos.y <= m_max.y;
        const bool s_hov = !is_aux && hovered && io.MousePos.x >= s_min.x &&
                           io.MousePos.x <= s_max.x && io.MousePos.y >= s_min.y &&
                           io.MousePos.y <= s_max.y;

        if (hovered && io.MousePos.y >= y_cursor && io.MousePos.y < y1) {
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
                    if (trk.kind == core::TrackCategory::Instrument) {
                        engine_.set_active_midi_track_id(trk.track_id);
                    }
                }
            } else if (io.MousePos.x >= lane_x0) {
                hovered_lane_track = trk.track_id;
            }
        }

        if (is_sel) {
            dl->AddRectFilled(ImVec2(origin.x, y_cursor), ImVec2(lane_x0, y1),
                              IM_COL32(42, 38, 30, 255));
        }

        const ImU32 trk_col = is_aux ? palette::kAuxTrack : rgba_to_imu32(trk.color_rgba);
        dl->AddRectFilled(ImVec2(origin.x, y_cursor), ImVec2(origin.x + 5.0F * scale, y1), trk_col);
        dl->AddText(ImVec2(origin.x + 12.0F * scale, y_cursor + 10.0F * scale),
                    ImGui::GetColorU32(ImGuiCol_Text), trk.name.c_str());

        const char* sub = "Instrument Track";
        if (trk.kind == core::TrackCategory::Audio) {
            sub = "Audio Track";
        } else if (is_aux) {
            sub = "Aux Return";
        }
        dl->AddText(ImVec2(origin.x + 12.0F * scale, y_cursor + 30.0F * scale),
                    ImGui::GetColorU32(ImGuiCol_TextDisabled), sub);

        // Render Record Arm (R) toggle button on Audio tracks
        if (is_audio) {
            const ImU32 r_bg =
                trk.armed ? IM_COL32(195, 45, 45, 255)
                          : (r_hov ? IM_COL32(62, 65, 76, 255) : IM_COL32(42, 44, 52, 255));
            dl->AddRectFilled(r_min, r_max, r_bg, 3.0F);
            dl->AddRect(r_min, r_max, IM_COL32(15, 16, 20, 180), 3.0F);
            const ImVec2 r_ts = ImGui::CalcTextSize("R");
            dl->AddText(
                ImVec2(r_min.x + (btn_sz - r_ts.x) * 0.5F, r_min.y + (btn_sz - r_ts.y) * 0.5F),
                IM_COL32(250, 240, 240, 255), "R");
            if (r_hov) {
                ImGui::SetTooltip("Record Arm %s (%s)", trk.name.c_str(),
                                  trk.armed ? "Armed" : "Disarmed");
            }
        }

        // Render Automation (A) toggle button
        const ImU32 a_bg =
            is_auto_open
                ? IM_COL32(68, 130, 196, 255)
                : (has_auto_data
                       ? IM_COL32(48, 80, 118, 255)
                       : (a_hov ? IM_COL32(62, 65, 76, 255) : IM_COL32(42, 44, 52, 255)));
        dl->AddRectFilled(a_min, a_max, a_bg, 3.0F);
        dl->AddRect(a_min, a_max, IM_COL32(15, 16, 20, 180), 3.0F);
        const ImVec2 a_ts = ImGui::CalcTextSize("A");
        dl->AddText(ImVec2(a_min.x + (btn_sz - a_ts.x) * 0.5F, a_min.y + (btn_sz - a_ts.y) * 0.5F),
                    IM_COL32(240, 244, 255, 255), "A");
        if (a_hov) {
            ImGui::SetTooltip("Automation Lanes for %s (%zu active)", trk.name.c_str(),
                              trk.automation_lanes.size());
        }

        // Render Mute (M) button
        const ImU32 m_bg = trk.strip.mute
                               ? IM_COL32(185, 55, 45, 255)
                               : (m_hov ? IM_COL32(62, 65, 76, 255) : IM_COL32(42, 44, 52, 255));
        dl->AddRectFilled(m_min, m_max, m_bg, 3.0F);
        dl->AddRect(m_min, m_max, IM_COL32(15, 16, 20, 180), 3.0F);
        const ImVec2 m_ts = ImGui::CalcTextSize("M");
        dl->AddText(ImVec2(m_min.x + (btn_sz - m_ts.x) * 0.5F, m_min.y + (btn_sz - m_ts.y) * 0.5F),
                    IM_COL32(240, 240, 245, 255), "M");
        if (m_hov) {
            ImGui::SetTooltip("Mute %s (%s)", trk.name.c_str(),
                              trk.strip.mute ? "Muted" : "Active");
        }

        // Render Solo (S) button on Source tracks
        if (!is_aux) {
            const ImU32 s_bg =
                trk.strip.solo ? palette::kAccent
                               : (s_hov ? IM_COL32(62, 65, 76, 255) : IM_COL32(42, 44, 52, 255));
            dl->AddRectFilled(s_min, s_max, s_bg, 3.0F);
            dl->AddRect(s_min, s_max, IM_COL32(15, 16, 20, 180), 3.0F);
            const ImVec2 s_ts = ImGui::CalcTextSize("S");
            dl->AddText(
                ImVec2(s_min.x + (btn_sz - s_ts.x) * 0.5F, s_min.y + (btn_sz - s_ts.y) * 0.5F),
                trk.strip.solo ? IM_COL32(18, 19, 22, 255) : IM_COL32(240, 240, 245, 255), "S");
            if (s_hov) {
                ImGui::SetTooltip("Solo %s (%s)", trk.name.c_str(),
                                  trk.strip.solo ? "Soloed" : "Normal");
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

            const bool clip_sel = (clip.clip_id == selected_clip_id_);
            dl->AddRectFilled(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy1),
                              rgba_to_imu32(trk.color_rgba, 80), 4.0F);
            dl->AddRectFilled(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy0 + title_h),
                              rgba_to_imu32(trk.color_rgba, 210), 4.0F);
            dl->AddRect(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy1),
                        clip_sel ? IM_COL32(255, 255, 255, 240) : trk_col, 4.0F,
                        clip_sel ? 2.0F : 1.0F);

            dl->AddText(ImVec2(draw_x0 + 5.0F * scale, cy0 + 1.0F * scale),
                        IM_COL32(15, 16, 20, 255), clip.name.c_str());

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
                                      IM_COL32(255, 255, 255, 210));
                }
            } else if (clip.kind == core::ClipKind::Audio && clip.audio_buffer != nullptr &&
                       clip.audio_buffer->frame_count() > 0 && body_y1 > body_y0) {
                const float mid_y = 0.5F * (body_y0 + body_y1);
                const float half_h = 0.45F * (body_y1 - body_y0);
                const std::size_t n_frames = clip.audio_buffer->frame_count();
                const int cols = std::max(1, static_cast<int>((draw_x1 - draw_x0) / 2.0F));
                for (int c = 0; c < cols; ++c) {
                    const float px = draw_x0 + static_cast<float>(c) * 2.0F;
                    const float rel =
                        std::clamp((px - cx0) / std::max(1.0F, cx1 - cx0), 0.0F, 1.0F);
                    const auto f_idx = std::min(
                        n_frames - 1, static_cast<std::size_t>(rel * static_cast<float>(n_frames)));
                    const float amp =
                        std::min(1.0F, std::fabs(clip.audio_buffer->samples_l[f_idx]));
                    dl->AddLine(ImVec2(px, mid_y - amp * half_h), ImVec2(px, mid_y + amp * half_h),
                                IM_COL32(235, 245, 235, 200));
                }
            }

            if (hovered && io.MousePos.x >= draw_x0 && io.MousePos.x <= draw_x1 &&
                io.MousePos.y >= cy0 && io.MousePos.y <= cy1) {
                hovered_clip_track = trk.track_id;
                hovered_clip_id = clip.clip_id;
                hovered_clip_resize = (draw_x1 - io.MousePos.x) <= 9.0F * scale;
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
                                  IM_COL32(210, 45, 45, 90), 4.0F);
                dl->AddRectFilled(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy0 + title_h),
                                  IM_COL32(205, 45, 45, 200), 4.0F);
                dl->AddRect(ImVec2(draw_x0, cy0), ImVec2(draw_x1, cy1),
                            IM_COL32(245, 85, 85, 235), 4.0F, 1.5F);
                dl->AddText(ImVec2(draw_x0 + 5.0F * scale, cy0 + 1.0F * scale),
                            IM_COL32(255, 245, 245, 255), "REC...");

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
                                      IM_COL32(255, 110, 110, 220), 2.0F);
                }
            }
        }

        dl->AddLine(ImVec2(origin.x, y1), ImVec2(end.x, y1), IM_COL32(14, 15, 18, 255));
        y_cursor = y1;

        // Expanded Automation Sub-Lane (M6)
        if (is_auto_open && y_cursor < end.y) {
            const float ay0 = y_cursor;
            const float ay1 = ay0 + auto_lane_h;
            const float pad_y = 6.0F * scale;
            const float curve_y0 = ay0 + pad_y;
            const float curve_y1 = ay1 - pad_y;

            dl->AddRectFilled(ImVec2(origin.x, ay0), ImVec2(end.x, ay1), IM_COL32(22, 25, 32, 255));
            dl->AddRectFilled(ImVec2(origin.x, ay0), ImVec2(lane_x0, ay1), IM_COL32(28, 32, 42, 255));
            dl->AddRectFilled(ImVec2(origin.x, ay0), ImVec2(origin.x + 5.0F * scale, ay1),
                              IM_COL32(68, 130, 196, 255));

            // Horizontal 50% reference line
            const float mid_ay = 0.5F * (curve_y0 + curve_y1);
            dl->AddLine(ImVec2(lane_x0, mid_ay), ImVec2(end.x, mid_ay), IM_COL32(55, 62, 78, 110));

            const core::AutomationLane* active_lane = nullptr;
            if (!trk.automation_lanes.empty()) {
                const std::size_t idx =
                    auto_lane_choice_[trk.track_id] % trk.automation_lanes.size();
                active_lane = &trk.automation_lanes[idx];
            }

            // Build human-readable label for the active automation target
            std::string target_label = "Volume (dB)";
            if (active_lane != nullptr) {
                if (active_lane->target_kind == core::AutomationTargetKind::StripPan) {
                    target_label = "Pan (L/R)";
                } else if (active_lane->target_kind == core::AutomationTargetKind::DeviceParam) {
                    const audio::ChannelStrip* st = engine_.graph().find_strip(trk.track_id);
                    const audio::AudioDevice* dev =
                        st != nullptr ? st->device_at_slot(active_lane->slot_index) : nullptr;
                    if (dev != nullptr && active_lane->param_id < dev->param_count()) {
                        target_label = std::string(dev->param_info(active_lane->param_id).name);
                    } else {
                        target_label = "Param #" + std::to_string(active_lane->param_id);
                    }
                }
            }

            dl->AddText(ImVec2(origin.x + 12.0F * scale, ay0 + 6.0F * scale),
                        IM_COL32(140, 190, 245, 255), target_label.c_str());

            // Target cycle button ("Next") and Enable toggle ("On"/"Off") inside automation header
            const float small_h = 18.0F * scale;
            const float small_y = ay0 + 26.0F * scale;
            const ImVec2 cyc_min(origin.x + 12.0F * scale, small_y);
            const ImVec2 cyc_max(origin.x + 74.0F * scale, small_y + small_h);
            const ImVec2 en_min(origin.x + 80.0F * scale, small_y);
            const ImVec2 en_max(origin.x + 122.0F * scale, small_y + small_h);

            const bool cyc_hov = hovered && io.MousePos.x >= cyc_min.x &&
                                 io.MousePos.x <= cyc_max.x && io.MousePos.y >= cyc_min.y &&
                                 io.MousePos.y <= cyc_max.y;
            const bool en_hov = hovered && io.MousePos.x >= en_min.x && io.MousePos.x <= en_max.x &&
                                io.MousePos.y >= en_min.y && io.MousePos.y <= en_max.y;

            dl->AddRectFilled(cyc_min, cyc_max,
                              cyc_hov ? IM_COL32(65, 72, 88, 255) : IM_COL32(44, 48, 60, 255),
                              3.0F);
            dl->AddText(ImVec2(cyc_min.x + 6.0F * scale, cyc_min.y + 2.0F * scale),
                        IM_COL32(230, 235, 245, 255), "Target >");

            const bool is_enabled = (active_lane != nullptr) ? active_lane->enabled : true;
            dl->AddRectFilled(
                en_min, en_max,
                is_enabled ? IM_COL32(55, 130, 80, 255) : IM_COL32(75, 45, 45, 255), 3.0F);
            dl->AddText(ImVec2(en_min.x + 8.0F * scale, en_min.y + 2.0F * scale),
                        IM_COL32(240, 245, 240, 255), is_enabled ? "On" : "Off");

            if (left_clicked && cyc_hov) {
                cycle_auto_target_track = trk.track_id;
            } else if (left_clicked && en_hov && active_lane != nullptr) {
                toggle_auto_enable_track = trk.track_id;
                toggle_auto_enable_lane = active_lane->lane_id;
                toggle_auto_enable_next = !active_lane->enabled;
            }

            // Draw polyline & breakpoint handles
            if (active_lane != nullptr) {
                const ImU32 line_col =
                    active_lane->enabled ? IM_COL32(105, 185, 255, 235) : IM_COL32(120, 125, 135, 160);
                const float pt_r = 4.5F * scale;

                if (!active_lane->points.empty()) {
                    const auto beat_to_x = [&](double beat) {
                        return lane_x0 +
                               (static_cast<float>(beat) - scroll_beats_) * pixels_per_beat_;
                    };
                    const auto val_to_y = [&](float norm_v) {
                        return curve_y1 - std::clamp(norm_v, 0.0F, 1.0F) * (curve_y1 - curve_y0);
                    };

                    // Flat extension from lane_x0 to first point
                    const float first_x = beat_to_x(active_lane->points.front().beat);
                    const float first_y = val_to_y(active_lane->points.front().value);
                    if (first_x > lane_x0) {
                        dl->AddLine(ImVec2(lane_x0, first_y), ImVec2(std::min(end.x, first_x), first_y),
                                    line_col, 1.8F);
                    }

                    // Segments between consecutive points
                    for (std::size_t k = 0; k + 1 < active_lane->points.size(); ++k) {
                        const float x0 = beat_to_x(active_lane->points[k].beat);
                        const float y0p = val_to_y(active_lane->points[k].value);
                        const float x1 = beat_to_x(active_lane->points[k + 1].beat);
                        const float y1p = val_to_y(active_lane->points[k + 1].value);
                        if (x1 >= lane_x0 && x0 <= end.x) {
                            dl->AddLine(ImVec2(x0, y0p), ImVec2(x1, y1p), line_col, 2.0F);
                        }
                    }

                    // Flat extension from last point to end.x
                    const float last_x = beat_to_x(active_lane->points.back().beat);
                    const float last_y = val_to_y(active_lane->points.back().value);
                    if (last_x < end.x) {
                        dl->AddLine(ImVec2(std::max(lane_x0, last_x), last_y), ImVec2(end.x, last_y),
                                    line_col, 1.8F);
                    }

                    // Breakpoint handles & hit-testing
                    for (const core::AutomationPoint& pt : active_lane->points) {
                        const float px = beat_to_x(pt.beat);
                        const float py = val_to_y(pt.value);
                        if (px < lane_x0 - pt_r || px > end.x + pt_r) {
                            continue;
                        }
                        const float dx = io.MousePos.x - px;
                        const float dy = io.MousePos.y - py;
                        const bool pt_hov = hovered && (dx * dx + dy * dy) <= (pt_r * 2.2F) * (pt_r * 2.2F);
                        if (pt_hov) {
                            hovered_auto_track = trk.track_id;
                            hovered_auto_lane = active_lane->lane_id;
                            hovered_auto_point = pt.point_id;
                            hovered_auto_y0 = curve_y0;
                            hovered_auto_y1 = curve_y1;
                            ImGui::SetTooltip("Beat %.2f | Val %.0f%% (Drag to move, Right-click to delete)",
                                              pt.beat, static_cast<double>(pt.value * 100.0F));
                        }
                        const bool is_drag_pt =
                            dragging_auto_point_ && drag_auto_point_ == pt.point_id;
                        dl->AddCircleFilled(
                            ImVec2(px, py), pt_r,
                            (pt_hov || is_drag_pt) ? IM_COL32(255, 255, 255, 255) : palette::kAccent);
                        dl->AddCircle(ImVec2(px, py), pt_r, IM_COL32(15, 16, 20, 220), 0, 1.5F);
                    }
                }

                if (hovered && hovered_auto_point == 0 && io.MousePos.x >= lane_x0 &&
                    io.MousePos.y >= ay0 && io.MousePos.y <= ay1) {
                    hovered_auto_track = trk.track_id;
                    hovered_auto_lane = active_lane->lane_id;
                    hovered_auto_y0 = curve_y0;
                    hovered_auto_y1 = curve_y1;
                }
            }

            dl->AddLine(ImVec2(origin.x, ay1), ImVec2(end.x, ay1), IM_COL32(14, 15, 18, 255));
            y_cursor = ay1;
        }
    }

    if (toggle_auto_track != 0) {
        const bool next_open = !auto_expanded_[toggle_auto_track];
        auto_expanded_[toggle_auto_track] = next_open;
        if (next_open) {
            if (const core::TrackModel* trk = proj.find_track(toggle_auto_track);
                trk != nullptr && trk->automation_lanes.empty()) {
                (void)bus_.create_automation_lane(
                    toggle_auto_track, core::AutomationTargetKind::StripGain, -1, 0U);
            }
        }
    }
    if (cycle_auto_target_track != 0) {
        if (const core::TrackModel* trk = proj.find_track(cycle_auto_target_track); trk != nullptr) {
            // Cycle among Volume -> Pan -> Instrument Cutoff (if Instrument) -> existing lanes
            const std::size_t next_choice = auto_lane_choice_[cycle_auto_target_track] + 1U;
            if (next_choice == 1U && trk->automation_lanes.size() < 2U) {
                (void)bus_.create_automation_lane(
                    cycle_auto_target_track, core::AutomationTargetKind::StripPan, -1, 0U);
            } else if (next_choice == 2U && trk->kind == core::TrackCategory::Instrument &&
                       trk->automation_lanes.size() < 3U) {
                (void)bus_.create_automation_lane(
                    cycle_auto_target_track, core::AutomationTargetKind::DeviceParam, -1, 3U);
            }
            auto_lane_choice_[cycle_auto_target_track] = next_choice;
        }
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

    // Clip interaction: select, double-click to Piano Roll, drag move/resize, right-click delete
    if (hovered_clip_id != 0) {
        if (right_clicked) {
            bus_.delete_clip(hovered_clip_track, hovered_clip_id);
            if (selected_clip_id_ == hovered_clip_id) {
                selected_clip_id_ = 0;
            }
        } else if (double_clicked) {
            selected_track_id_ = hovered_clip_track;
            selected_clip_id_ = hovered_clip_id;
            const core::ClipModel* clp = proj.find_clip(hovered_clip_track, hovered_clip_id);
            if (clp != nullptr && clp->kind == core::ClipKind::Midi) {
                piano_roll_.open_clip(hovered_clip_track, hovered_clip_id);
            }
        } else if (left_clicked) {
            selected_track_id_ = hovered_clip_track;
            selected_clip_id_ = hovered_clip_id;
            drag_track_id_ = hovered_clip_track;
            drag_clip_id_ = hovered_clip_id;
            drag_mode_ = hovered_clip_resize ? ClipDragMode::Resize : ClipDragMode::Move;
            drag_anchor_beat_ =
                static_cast<double>(scroll_beats_) + static_cast<double>(io.MousePos.x - lane_x0) /
                                                         static_cast<double>(pixels_per_beat_);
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
                selected_clip_id_ = cid;
                piano_roll_.open_clip(hovered_lane_track, cid);
            }
        }
    }

    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && drag_mode_ != ClipDragMode::None) {
        const double mouse_beat =
            static_cast<double>(scroll_beats_) +
            static_cast<double>(io.MousePos.x - lane_x0) / static_cast<double>(pixels_per_beat_);
        if (drag_mode_ == ClipDragMode::Move) {
            const double new_start =
                snap_beat(std::max(0.0, drag_orig_start_ + (mouse_beat - drag_anchor_beat_)));
            bus_.move_resize_clip(drag_track_id_, drag_clip_id_, new_start, drag_orig_len_, true);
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
                IM_COL32(0, 0, 0, 255));
    dl->AddLine(ImVec2(lane_x0, origin.y), ImVec2(lane_x0, end.y), IM_COL32(0, 0, 0, 255));

    // Live Playhead cursor
    const auto play_beats = static_cast<float>(engine_.transport().beat_position());
    const float play_x = lane_x0 + (play_beats - scroll_beats_) * pixels_per_beat_;
    if (play_x >= lane_x0 && play_x <= end.x) {
        dl->AddLine(ImVec2(play_x, origin.y), ImVec2(play_x, end.y), palette::kAccent, 2.0F);
    }

    dl->PopClipRect();
}

} // namespace baccan::ui

// D-022: audio clips and the project tempo in the Timeline: the clip menu's "Tempo" entry and the
// label on followed clips.
#include "ui/panels/timeline_view.hpp"

#include "audio/tempo_stretch.hpp"
#include "core/clip_tempo.hpp"
#include "ui/theme.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace baccan::ui {

void TimelineView::draw_tempo_menu() {
    // The selected audio clips (a right click selects the one under the cursor).
    std::vector<core::CommandBus::ClipRef> refs = selected_clips_;
    if (refs.empty()) {
        refs.push_back({ctx_clip_track_, ctx_clip_id_, 0.0});
    }
    int audio = 0;
    int following = 0;
    int keeping_pitch = 0;
    bool frozen = false;
    const core::TempoMap tempo = bus_.model().transport.tempo_map();
    double shown_bpm = 0.0; // the source tempo of the clip under the cursor, else the project's there
    bool known = false;
    for (const core::CommandBus::ClipRef& ref : refs) {
        const core::TrackModel* track = bus_.model().find_track(ref.track_id);
        const core::ClipModel* clip = bus_.model().find_clip(ref.track_id, ref.clip_id);
        if (track == nullptr || clip == nullptr || clip->kind != core::ClipKind::Audio) {
            continue;
        }
        frozen = frozen || track->frozen;
        ++audio;
        following += core::clip_follows_tempo(*clip) ? 1 : 0;
        keeping_pitch += clip->preserve_pitch ? 1 : 0;
        if (shown_bpm <= 0.0 || (ref.track_id == ctx_clip_track_ && ref.clip_id == ctx_clip_id_)) {
            known = clip->source_tempo.known();
            shown_bpm = known ? clip->source_tempo.bpm : tempo.bpm_at(clip->start_beat);
        }
    }
    if (audio == 0) {
        return;
    }
    if (!ImGui::BeginMenu("Tempo", !frozen)) {
        if (frozen && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("The track is frozen: unfreeze it first");
        }
        return;
    }
    if (ImGui::IsWindowAppearing()) {
        source_bpm_field_ = static_cast<float>(shown_bpm);
    }
    const auto apply = [&](const core::ClipTempoChange& change) {
        (void)bus_.set_clips_tempo(refs, change);
    };
    if (ImGui::MenuItem("Follow project tempo", nullptr, following == audio)) {
        apply({.follow_tempo = true});
    }
    ImGui::SetItemTooltip("The clip keeps its place and length in beats when the BPM changes.\n"
                          "A clip of unknown tempo is taken to be right at the current one.");
    if (ImGui::MenuItem("Keep natural speed", nullptr, following == 0)) {
        apply({.follow_tempo = false});
    }
    ImGui::SetItemTooltip("The audio plays at the speed of its file, whatever the BPM");
    ImGui::Separator();
    if (ImGui::MenuItem("Keep pitch", nullptr, keeping_pitch == audio)) {
        apply({.preserve_pitch = true});
    }
    ImGui::SetItemTooltip("A speed change is made by time-stretching");
    if (ImGui::MenuItem("Pitch follows speed", nullptr, keeping_pitch == 0)) {
        apply({.preserve_pitch = false});
    }
    ImGui::SetItemTooltip("Like tape: faster is higher");
    ImGui::Separator();
    if (known) {
        ImGui::TextDisabled("Source tempo: %.2f BPM", shown_bpm);
    } else {
        ImGui::TextDisabled("Source tempo: unknown");
    }
    ImGui::SetNextItemWidth(90.0F * ImGui::GetStyle().FontScaleDpi);
    const bool entered = ImGui::InputFloat("BPM##source", &source_bpm_field_, 0.0F, 0.0F, "%.2f",
                                           ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    const bool all_follow = following == audio;
    if (ImGui::Button(all_follow ? "Set" : "Set and follow") || entered) {
        apply({.follow_tempo = true,
               .source_bpm = std::clamp(static_cast<double>(source_bpm_field_), core::kMinTempoBpm,
                                        core::kMaxTempoBpm)});
    }
    ImGui::SetItemTooltip("The tempo the audio was made at; for files that carry none");
    ImGui::EndMenu();
}

void TimelineView::draw_tempo_badge(ImDrawList& draw, std::uint32_t track_id, const core::ClipModel& clip, float x0,
                                    float x1, float bottom) const {
    if (!core::clip_follows_tempo(clip)) {
        return;
    }
    char text[48];
    bool busy = false;
    if (stretch_service_ != nullptr && clip.preserve_pitch) {
        const audio::StretchStatus status = stretch_service_->status(track_id, clip.clip_id);
        busy = status.state == audio::StretchState::Rendering && status.pending_ms > 150.0; // no flicker
        if (busy) {
            std::snprintf(text, sizeof text, "stretching %.0f %%", static_cast<double>(status.progress) * 100.0);
        } else if (status.state == audio::StretchState::Failed) {
            std::snprintf(text, sizeof text, "stretch failed");
            busy = true;
        }
    }
    if (!busy) {
        std::snprintf(text, sizeof text, "%.4g BPM", clip.source_tempo.bpm);
    }
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const ImVec2 size = ImGui::CalcTextSize(text);
    const ImVec2 pos(x0 + 5.0F * scale, bottom - size.y - 2.0F * scale);
    if (pos.x + size.x + 6.0F * scale > x1) {
        return; // too narrow
    }
    draw.AddRectFilled(ImVec2(pos.x - 3.0F * scale, pos.y), ImVec2(pos.x + size.x + 3.0F * scale, pos.y + size.y),
                       busy ? with_alpha(mix(tokens().canvas, tokens().accent, 0.18F), 0.92F) : with_alpha(tokens().canvas, 0.67F), 3.0F);
    draw.AddText(pos, busy ? tokens().accent : with_alpha(tokens().text, 0.92F), text);
}

} // namespace baccan::ui

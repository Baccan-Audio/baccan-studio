// The Piano Roll's part in playback: the Song / Clip switch, the clickable ruler and the preview of
// the notes clicked or dragged in the grid.
#include "ui/panels/piano_roll_view.hpp"

#include "ui/kit.hpp"
#include "ui/theme.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace baccan::ui {

namespace {

/// How long a note sounds at least, however short the click: enough to hear a slow attack start.
constexpr double kMinPreviewSeconds = 0.25;

bool mode_button(const char* label, bool on) {
    return kit::toggle_pill(label, on, tokens().accent_lo);
}

} // namespace

void PianoRollView::draw_play_mode_switch() {
    follow_shown_clip();
    const core::ClipModel* clip = bus_.model().find_clip(track_id_, clip_id_);
    const auto& playing = engine_.clip_playback();
    const bool alone = playing.has_value();
    // An AI client may have chosen a clip other than the one shown: "Clip" then brings it here.
    const bool shows_it = alone && playing->track_id == track_id_ && playing->clip_id == clip_id_;
    if (mode_button("Song", !alone) && alone) {
        engine_.clear_clip_playback();
    }
    ImGui::SetItemTooltip("Play the whole song");
    ImGui::SameLine(0.0F, 2.0F);
    const bool usable = clip != nullptr && clip->kind == core::ClipKind::Midi && !clip->muted;
    ImGui::BeginDisabled(!shows_it && !usable);
    if (mode_button("Clip", alone) && !shows_it) {
        (void)engine_.set_clip_playback(bus_.model(), track_id_, clip_id_);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        const char* tip = "Play only the clip shown here, repeating, with its track alone";
        if (clip != nullptr && clip->muted) {
            tip = "This clip is muted: unmute it to play it alone";
        } else if (playing.has_value() && !shows_it) {
            tip = "Another clip is playing alone (see the transport bar). Click to play the one shown here.";
        }
        ImGui::SetTooltip("%s", tip);
    }
}

void PianoRollView::follow_shown_clip() noexcept {
    const std::pair<std::uint32_t, std::uint32_t> shown{track_id_, clip_id_};
    if (shown == shown_clip_) {
        return; // a clip chosen elsewhere (an AI client) stays until another is shown here
    }
    shown_clip_ = shown;
    if (engine_.clip_playback().has_value() && !engine_.set_clip_playback(bus_.model(), track_id_, clip_id_)) {
        engine_.clear_clip_playback(); // the new one cannot play alone (muted)
    }
}

void PianoRollView::scrub_ruler(double clip_start_beat, bool over_ruler, float grid_x0, float grid_x1) {
    const ImGuiIO& io = ImGui::GetIO();
    if (over_ruler) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            scrubbing_ = true;
            last_scrub_beat_ = -1.0;
        }
    }
    if (!scrubbing_) {
        return;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        scrubbing_ = false;
        return;
    }
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    const double raw = std::max(0.0, static_cast<double>(scroll_beats_) +
                                         static_cast<double>(io.MousePos.x - grid_x0) /
                                             static_cast<double>(pixels_per_beat_));
    double beat = clip_start_beat + (io.KeyShift ? snap_beat(raw) : raw);
    if (const auto& alone = engine_.clip_playback(); alone.has_value()) {
        // Playback stays inside that clip: so does the playhead.
        beat = std::clamp(beat, alone->start_beat, std::max(alone->start_beat, alone->end_beat - 0.001));
    }
    if (std::fabs(beat - last_scrub_beat_) > 1e-6) {
        last_scrub_beat_ = beat;
        engine_.seek_to_beat(beat);
        if (seek_listener_) {
            seek_listener_(beat);
        }
    }
    if (io.MousePos.x > grid_x1 - 8.0F) { // scroll on when dragging past an edge
        scroll_beats_ += 0.25F;
    } else if (io.MousePos.x < grid_x0 + 2.0F && scroll_beats_ > 0.0F) {
        scroll_beats_ = std::max(0.0F, scroll_beats_ - 0.25F);
    }
}

void PianoRollView::update_note_preview(const core::ClipModel& clip) {
    const core::MidiNote* held = nullptr;
    const bool holding = drag_mode_ == DragMode::MoveNote || drag_mode_ == DragMode::ResizeNote ||
                         drag_mode_ == DragMode::GlideNote;
    // Not while recording: the preview would be recorded as played notes.
    if (holding && ImGui::IsMouseDown(ImGuiMouseButton_Left) && !engine_.transport().is_recording()) {
        for (const core::MidiNote& n : clip.notes) {
            if (n.note_id == drag_note_id_) {
                held = &n;
            }
        }
    }
    const double now = ImGui::GetTime();
    if (held == nullptr) {
        if (preview_pitch_ >= 0 && (now >= preview_until_ || preview_track_ != track_id_)) {
            release_note_preview();
        }
        return;
    }
    if (preview_pitch_ == static_cast<int>(held->pitch) && preview_track_ == track_id_) {
        return;
    }
    release_note_preview();
    preview_pitch_ = held->pitch;
    preview_track_ = track_id_;
    preview_until_ = now + kMinPreviewSeconds;
    engine_.submit_command(audio::EngineCommand::make_note_on(
        preview_track_, held->pitch, static_cast<float>(held->velocity) / 127.0F));
}

void PianoRollView::release_note_preview() noexcept {
    if (preview_pitch_ >= 0) {
        engine_.submit_command(
            audio::EngineCommand::make_note_off(preview_track_, static_cast<std::uint8_t>(preview_pitch_)));
        preview_pitch_ = -1;
    }
}

void PianoRollView::end_frame() noexcept {
    if (!drawn_) {
        release_note_preview();
        if (audition_pitch_ >= 0) { // a key of the keyboard on the left, likewise
            engine_.submit_command(
                audio::EngineCommand::make_note_off(track_id_, static_cast<std::uint8_t>(audition_pitch_)));
            audition_pitch_ = -1;
        }
        scrubbing_ = false;
    }
    drawn_ = false;
}

} // namespace baccan::ui

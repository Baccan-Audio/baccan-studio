#include "ui/panels/audio_editor_view.hpp"

#include "core/audio_edit.hpp"
#include "core/pitch_edit.hpp"
#include "tune/edit.hpp"
#include "ui/kit.hpp"
#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace baccan::ui {
namespace {

constexpr double kMaxPixelsPerSample = 32.0;
constexpr float kEdgeGrabPixels = 5.0F;
constexpr double kZeroSearchSeconds = 0.01;

// Colours, read from the theme at draw time.
ImU32 kCanvasBg() { return tokens().canvas; }
ImU32 kLaneBg() { return tokens().window; }
ImU32 kWave() { return with_alpha(tokens().waveform, 235.0F / 255.0F); }
ImU32 kWaveSelected() { return tokens().accent_hi; }
ImU32 kWaveOver() { return tokens().danger; }
ImU32 kSelectionBg() { return tokens().selection; }
ImU32 kSelectionEdge() { return with_alpha(tokens().accent, 220.0F / 255.0F); }
ImU32 kCursor() { return ink(200); }
ImU32 kPlayhead() { return tokens().playhead; }
ImU32 kLine() { return ink(26); }
ImU32 kFullScaleLine() { return with_alpha(tokens().danger, 60.0F / 255.0F); }
ImU32 kText() { return tokens().text_dim; }
ImVec4 kError() { return ImGui::ColorConvertU32ToFloat4(tokens().danger); }
ImVec4 kNotice() { return ImGui::ColorConvertU32ToFloat4(tokens().warning); }
ImVec4 kGood() { return ImGui::ColorConvertU32ToFloat4(tokens().success); }

float ui_scale() {
    return ImGui::GetStyle().FontScaleDpi;
}

/// "1:02.345"
std::string time_text(double seconds, int decimals = 3) {
    const double s = std::max(0.0, seconds);
    const auto minutes = static_cast<long long>(s / 60.0);
    std::array<char, 48> text{};
    // Two digits of seconds, then the point and the decimals if there are any.
    std::snprintf(text.data(), text.size(), "%lld:%0*.*f", minutes, decimals > 0 ? decimals + 3 : 2, decimals,
                  s - static_cast<double>(minutes) * 60.0);
    return text.data();
}

/// Puts the next widget of width `width` on the current line if it fits, else on a new one.
void flow(float width) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x; // next line's edge
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) {
        ImGui::SameLine();
    }
}

/// After `SameLine()`: back to a new line when `width` no longer fits.
void flow_if_needed(float width) {
    if (ImGui::GetContentRegionAvail().x < width) {
        ImGui::NewLine();
    }
}

float button_width(const char* label) {
    return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0F;
}

/// The caption at the start of a row of buttons.
void row_label(const char* text) {
    ImGui::AlignTextToFramePadding();
    const float x = ImGui::GetCursorPosX();
    ImGui::TextDisabled("%s", text);
    ImGui::SameLine(x + 62.0F * ui_scale());
}

ImVec4 item_rect() {
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    return {a.x, a.y, b.x, b.y};
}

bool inside(const ImVec4& r, ImVec2 p) {
    return p.x >= r.x && p.x < r.z && p.y >= r.y && p.y < r.w;
}

ImU32 rgba_to_col(std::uint32_t rgba) {
    return IM_COL32((rgba >> 24U) & 0xFFU, (rgba >> 16U) & 0xFFU, (rgba >> 8U) & 0xFFU, 255);
}

} // namespace

struct AudioEditorView::Context {
    core::ClipModel clip;
    std::string track_name;
    ImU32 track_color = tokens().track_source;
    bool frozen = false;
    bool ready = false; ///< the waveform shown is the clip's current audio
    std::uint64_t revision = 0; ///< of the project when this was read
    std::string error;  ///< why the audio cannot be shown
    std::size_t shared_by = 0; ///< other clips that play the same file
    std::size_t zones_sharing = 0; ///< a zone target: the zones that play its file
};

AudioEditorView::AudioEditorView(audio::AudioEngine& engine, core::CommandBus& command_bus,
                                 audio::AudioEditService& service, audio::TuneRenderService* renderer) noexcept
    : engine_(engine)
    , bus_(command_bus)
    , service_(service)
    , renderer_(renderer) {}

void AudioEditorView::open_clip(std::uint32_t track_id, std::uint32_t clip_id,
                                std::optional<core::FrameRange> selection) {
    const core::ClipModel* clip = bus_.model().find_clip(track_id, clip_id);
    if (clip == nullptr || clip->kind != core::ClipKind::Audio) {
        return;
    }
    retarget(track_id, clip_id, std::nullopt, selection);
}

void AudioEditorView::open_zone(std::uint32_t track_id, std::uint32_t zone_id,
                                std::optional<core::FrameRange> selection) {
    if (core::zone_edit_clip(bus_.model(), track_id, zone_id).has_value()) {
        retarget(track_id, 0, zone_id, selection);
    }
}

std::optional<core::ClipModel> AudioEditorView::target_clip() const {
    if (!has_target_) {
        return std::nullopt;
    }
    if (zone_id_.has_value()) {
        return core::zone_edit_clip(bus_.model(), track_id_, *zone_id_);
    }
    const core::ClipModel* clip = bus_.model().find_clip(track_id_, clip_id_);
    return clip != nullptr ? std::optional<core::ClipModel>(*clip) : std::nullopt;
}

core::TempoMap AudioEditorView::target_tempo() const {
    return zone_id_.has_value() ? core::zone_edit_transport().tempo_map() : bus_.model().transport.tempo_map();
}

void AudioEditorView::retarget(std::uint32_t track_id, std::uint32_t clip_id,
                               std::optional<std::uint32_t> zone_id, std::optional<core::FrameRange> selection) {
    const bool same = has_target_ && track_id == track_id_ && clip_id == clip_id_ && zone_id == zone_id_ &&
                      generation_ == bus_.project_generation();
    if (!same) {
        stop();
        has_target_ = true;
        track_id_ = track_id;
        clip_id_ = clip_id;
        zone_id_ = zone_id;
        generation_ = bus_.project_generation();
        shown_ = {};
        selection_ = {};
        anchor_ = 0;
        fit_pending_ = true;
        amplitude_ = 1.0F;
        drag_ = Drag::None;
        pending_job_ = 0;
        say({}, false);
    }
    if (selection.has_value()) {
        set_selection(*selection);
    }
}

std::optional<ImVec4> AudioEditorView::button_rect(core::AudioEditOp op) const noexcept {
    return buttons_[static_cast<std::size_t>(op)];
}

void AudioEditorView::say(std::string message, bool error) {
    message_ = std::move(message);
    message_is_error_ = error;
}

// ---------------------------------------------------------------------------------------------
// Operations
// ---------------------------------------------------------------------------------------------

std::string AudioEditorView::why_not(core::AudioEditOp op) const {
    if (service_.busy()) {
        return "Still working on the previous edit";
    }
    core::AudioEditJob job;
    job.track_id = track_id_;
    job.clip_id = clip_id_;
    job.zone_id = zone_id_;
    job.op = op;
    job.selection = op == core::AudioEditOp::Split ? core::FrameRange{selection_.begin, selection_.begin}
                                                   : selection_;
    job.params.gain_db = gain_db_;
    job.params.peak_db = peak_db_;
    job.params.lufs = lufs_;
    job.paste = service_.clipboard();
    job.bake = &audio::bake_pitch_edit;
    std::string reason = core::prepare_audio_edit(bus_.model(), job);
    if (reason.empty() && op == core::AudioEditOp::Mono && shown_.peaks != nullptr && shown_.peaks->dual_mono()) {
        reason = "Already mono";
    }
    return reason;
}

void AudioEditorView::run(core::AudioEditOp op) {
    if (!has_target_) {
        return;
    }
    core::AudioEditParams params;
    params.gain_db = gain_db_;
    params.peak_db = peak_db_;
    params.lufs = lufs_;
    params.ceiling_db = limit_peaks_ ? std::optional<double>(-1.0) : std::nullopt;
    params.mono = mono_source_;
    const core::FrameRange selection =
        op == core::AudioEditOp::Split ? core::FrameRange{selection_.begin, selection_.begin} : selection_;
    const audio::AudioEditStatus status = service_.start(track_id_, clip_id_, op, selection, params, zone_id_);
    if (status.job == 0) {
        say(status.error, true);
        return;
    }
    if (op != core::AudioEditOp::Copy) {
        stop(); // the preview plays the audio being replaced
    }
    pending_job_ = status.job;
    say("Working...", false);
    follow_job();
}

void AudioEditorView::follow_job() {
    if (pending_job_ == 0) {
        return;
    }
    const audio::AudioEditStatus status = service_.status();
    if (status.job != pending_job_) {
        pending_job_ = 0; // another caller (MCP) started an edit since
        say({}, false);
        return;
    }
    if (status.state == audio::AudioEditState::Running) {
        return;
    }
    pending_job_ = 0;
    if (status.state == audio::AudioEditState::Failed) {
        say(status.error, true);
        return;
    }
    say(status.message, false);
    if (status.operation == "save_sample" || status.track_id != track_id_ || status.zone_id != zone_id_) {
        return;
    }
    const std::optional<core::AudioEditOp> op = core::parse_audio_edit_op(status.operation);
    if (op.has_value() && core::is_audio_geometry_op(*op)) {
        clip_id_ = status.clip_id;
        fit_pending_ = true;
    } else if (!zone_id_.has_value() && status.clip_id != clip_id_) {
        return;
    }
    set_selection(status.selection);
}

// ---------------------------------------------------------------------------------------------
// Playback
// ---------------------------------------------------------------------------------------------

void AudioEditorView::play() {
    const std::optional<core::ClipModel> found = target_clip();
    if (!found.has_value() || found->audio_buffer == nullptr) {
        return;
    }
    const core::ClipModel& clip = *found;
    const core::TempoMap tempo = target_tempo();
    const core::ClipTuneMap map = core::clip_tune_map(clip, tempo);
    const std::size_t source_frames = shown_.peaks != nullptr && shown_.clip.audio_buffer == clip.audio_buffer
                                          ? shown_.peaks->buffer()->frame_count()
                                          : 0;
    const core::ClipAudioRegion region = core::clip_audio_region(clip, tempo, source_frames);
    const std::size_t length = region.length();
    core::FrameRange range = selection_;
    range.begin = std::min(range.begin, length);
    range.end = std::clamp(range.end, range.begin, length);
    if (range.empty()) { // from the cursor to the end
        range = {range.begin < length ? range.begin : 0, length};
    }
    // The engine reads the buffer the clip plays (stretched clips: the stretched rendering).
    const double buffer_rate = clip.audio_buffer->sample_rate;
    const auto buffer_frame = [&](std::size_t frame) {
        const double source_s = static_cast<double>(region.first + frame) / region.sample_rate;
        return static_cast<std::size_t>(std::llround(source_s / map.buffer_scale * buffer_rate));
    };
    std::shared_ptr<audio::TuneSlot> slot;
    if (renderer_ != nullptr && audio::clip_needs_tune_render(clip)) {
        slot = renderer_->bind(track_id_, clip, tempo, std::nullopt, true);
    }
    // A clip that follows the tempo and keeps its pitch holds the take itself, which is previewed at
    // its own speed (the timeline plays it stretched, never at another pitch).
    const double speed = map.follow != nullptr && clip.preserve_pitch ? 1.0 : map.rate / map.buffer_scale;
    engine_.submit_command(audio::EngineCommand::make_play(false));
    play_serial_ = engine_.start_range_audition(clip.audio_buffer, std::move(slot), buffer_frame(range.begin),
                                                buffer_frame(range.end), speed,
                                                std::pow(10.0F, clip.gain_db / 20.0F), loop_);
    play_range_ = range;
    transport_stopped_seen_ = false;
}

void AudioEditorView::stop() {
    if (playing()) {
        engine_.stop_audition();
    }
    play_serial_ = 0;
}

void AudioEditorView::update_playback() {
    if (!playing()) {
        return;
    }
    if (!engine_.transport().is_playing()) {
        transport_stopped_seen_ = true;
    } else if (transport_stopped_seen_) {
        stop();
    }
}

// ---------------------------------------------------------------------------------------------
// View
// ---------------------------------------------------------------------------------------------

double AudioEditorView::frame_of_x(float x) const noexcept {
    return view_first_ + static_cast<double>(x - wave_rect_.x) * view_spp_;
}

float AudioEditorView::x_of_frame(double frame) const noexcept {
    return wave_rect_.x + static_cast<float>((frame - view_first_) / view_spp_);
}

void AudioEditorView::clamp_view() noexcept {
    const double width = std::max(1.0F, wave_rect_.z - wave_rect_.x);
    const auto length = static_cast<double>(shown_.region.length());
    if (length <= 0.0) {
        return;
    }
    const double most = std::max(length / width, 1.0 / kMaxPixelsPerSample);
    view_spp_ = std::clamp(view_spp_, 1.0 / kMaxPixelsPerSample, most);
    view_first_ = std::clamp(view_first_, 0.0, std::max(0.0, length - width * view_spp_));
}

void AudioEditorView::fit_view() noexcept {
    const double width = std::max(1.0F, wave_rect_.z - wave_rect_.x);
    view_first_ = 0.0;
    view_spp_ = static_cast<double>(shown_.region.length()) / width;
    clamp_view();
}

void AudioEditorView::zoom_to_selection() noexcept {
    if (selection_.empty()) {
        fit_view();
        return;
    }
    const double width = std::max(1.0F, wave_rect_.z - wave_rect_.x);
    const auto length = static_cast<double>(selection_.length());
    view_spp_ = length * 1.1 / width;
    clamp_view();
    view_first_ = static_cast<double>(selection_.begin) - 0.5 * (width * view_spp_ - length);
    clamp_view();
}

void AudioEditorView::zoom(double factor, float at_x) noexcept {
    const double under = frame_of_x(at_x);
    view_spp_ *= factor;
    clamp_view();
    view_first_ = under - static_cast<double>(at_x - wave_rect_.x) * view_spp_;
    clamp_view();
}

std::size_t AudioEditorView::position_at(const Context& ctx, float x) const noexcept {
    (void)ctx;
    const std::size_t length = shown_.region.length();
    auto frame = static_cast<std::size_t>(
        std::clamp(std::llround(frame_of_x(x)), 0LL, static_cast<long long>(length)));
    if (snap_zero_ && shown_.peaks != nullptr && frame > 0 && frame < length) {
        const auto reach = static_cast<std::size_t>(kZeroSearchSeconds * shown_.region.sample_rate);
        const std::size_t crossing = core::nearest_zero_crossing(*shown_.peaks->buffer(),
                                                                 shown_.region.first + frame, reach);
        frame = std::clamp(crossing, shown_.region.first, shown_.region.end) - shown_.region.first;
    }
    return frame;
}

void AudioEditorView::move_cursor(std::size_t frame, bool extend) noexcept {
    frame = std::min(frame, shown_.region.length());
    if (extend) {
        selection_ = {std::min(anchor_, frame), std::max(anchor_, frame)};
    } else {
        anchor_ = frame;
        selection_ = {frame, frame};
    }
    // Keep the moving end in sight.
    const double width = std::max(1.0F, wave_rect_.z - wave_rect_.x) * view_spp_;
    const auto at = static_cast<double>(frame);
    if (at < view_first_) {
        view_first_ = at;
    } else if (at > view_first_ + width) {
        view_first_ = at - width;
    }
    clamp_view();
}

bool AudioEditorView::build_context(Context& ctx) {
    if (!has_target_) {
        return false;
    }
    if (generation_ != bus_.project_generation()) { // another project: the ids mean nothing there
        stop();
        has_target_ = false;
        shown_ = {};
        return false;
    }
    follow_job();
    const core::ProjectModel& project = bus_.model();
    const core::TrackModel* track = project.find_track(track_id_);
    const std::optional<core::ClipModel> clip = target_clip();
    if (track == nullptr || !clip.has_value() || clip->kind != core::ClipKind::Audio) {
        return false; // deleted: undo brings it back
    }
    ctx.revision = bus_.revision();
    ctx.clip = *clip;
    ctx.track_name = track->name;
    ctx.track_color = rgba_to_col(track->color_rgba);
    ctx.frozen = track->frozen;
    if (!clip->audio_path.empty()) {
        for (const core::TrackModel& t : project.tracks) {
            ctx.shared_by += static_cast<std::size_t>(std::ranges::count_if(t.clips, [&](const core::ClipModel& c) {
                return (zone_id_.has_value() || c.clip_id != clip_id_) && c.audio_path == clip->audio_path;
            }));
        }
    }
    if (zone_id_.has_value() && track->instrument.has_value()) {
        ctx.zones_sharing = static_cast<std::size_t>(std::ranges::count_if(
            track->instrument->samples,
            [&](const core::SampleSlotModel& s) { return s.audio_path == clip->audio_path; }));
    }
    const audio::AudioEditView view = service_.view(ctx.clip);
    if (shown_.peaks != nullptr && shown_.clip.clip_id != clip_id_) {
        shown_ = {};
    }
    if (view.peaks != nullptr) {
        const core::TempoMap tempo = target_tempo();
        shown_.clip = ctx.clip;
        shown_.region = core::clip_audio_region(ctx.clip, tempo, view.peaks->buffer()->frame_count());
        shown_.peaks = view.peaks;
        ctx.ready = true;
        const std::size_t length = shown_.region.length();
        selection_.begin = std::min(selection_.begin, length);
        selection_.end = std::clamp(selection_.end, selection_.begin, length);
        anchor_ = std::min(anchor_, length);
    } else {
        ctx.error = view.error;
        if (!ctx.error.empty()) {
            shown_ = {};
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------------------------

void AudioEditorView::draw_toolbar() {
    Context ctx;
    if (!build_context(ctx)) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Audio Editor");
        return;
    }
    const float scale = ui_scale();
    ImGui::AlignTextToFramePadding();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(
        ImVec2(p.x, p.y + 4.0F * scale), ImVec2(p.x + 4.0F * scale, p.y + ImGui::GetFrameHeight() - 4.0F * scale),
        ctx.track_color, 2.0F);
    ImGui::Dummy(ImVec2(6.0F * scale, 0.0F));
    ImGui::SameLine();
    ImGui::TextDisabled("%s  /", ctx.track_name.c_str());
    ImGui::SameLine();
    if (zone_id_.has_value()) {
        ImGui::TextDisabled("Sampler zone %u  /", *zone_id_ + 1);
        ImGui::SameLine();
    }
    kit::text_fit(ctx.clip.name);
    if (shown_.peaks != nullptr) {
        const double seconds =
            static_cast<double>(shown_.region.length()) / std::max(1U, shown_.region.sample_rate);
        char info[96];
        std::snprintf(info, sizeof info, "%u Hz  %s  %s  (%zu samples)", shown_.region.sample_rate,
                      shown_.peaks->dual_mono() ? "mono" : "stereo", time_text(seconds).c_str(),
                      shown_.region.length());
        // On the same row when it fits, else below; shortened rather than cut off.
        kit::same_line_or_wrap(std::min(ImGui::CalcTextSize(info).x, ImGui::GetFontSize() * 8.0F), 16.0F * scale);
        kit::text_fit(info, 0.0F, tokens().text_dim);
    }
}

void AudioEditorView::draw() {
    buttons_.fill(std::nullopt);
    Context ctx;
    if (!build_context(ctx)) {
        wave_rect_ = overview_rect_ = {0.0F, 0.0F, 0.0F, 0.0F};
        ImGui::Dummy(ImVec2(0.0F, 12.0F * ui_scale()));
        ImGui::TextWrapped("%s", has_target_
                                     ? (zone_id_.has_value()
                                            ? "The sampler zone is gone. Undo (Ctrl+Z) brings it back."
                                            : "The clip is gone. Undo (Ctrl+Z) brings it back.")
                                     : "Right-click an audio clip on the Timeline and choose \"Edit audio...\", "
                                       "or double-click it.");
        return;
    }
    const ImVec2 room = ImGui::GetContentRegionAvail();
    compact_ = room.x < 880.0F * ui_scale() || room.y < 520.0F * ui_scale();
    draw_controls(ctx);
    draw_banner(ctx);
    const float status = ImGui::GetFrameHeightWithSpacing() * 3.0F + ImGui::GetStyle().ItemSpacing.y * 2.0F;
    const ImVec2 available = ImGui::GetContentRegionAvail();
    draw_canvas(ctx, {std::max(80.0F, available.x), std::max(120.0F * ui_scale(), available.y - status)});
    draw_status(ctx);
    draw_wave_menu(ctx);
    handle_shortcuts(ctx);
}

void AudioEditorView::op_button(const Context& ctx, core::AudioEditOp op, const char* label, const char* help) {
    const std::string reason = ctx.ready ? why_not(op) : std::string("The audio is still loading");
    ImGui::BeginDisabled(!reason.empty());
    const bool pressed = ImGui::Button(label);
    buttons_[static_cast<std::size_t>(op)] = item_rect();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s%s%s", help, reason.empty() ? "" : "\n", reason.c_str());
    }
    if (pressed) {
        run(op);
    }
}

bool AudioEditorView::op_menu_item(const Context& ctx, core::AudioEditOp op, const char* label,
                                   const char* shortcut) {
    const std::string reason = ctx.ready ? why_not(op) : std::string("The audio is still loading");
    const bool pressed = ImGui::MenuItem(label, shortcut, false, reason.empty());
    buttons_[static_cast<std::size_t>(op)] = item_rect();
    if (!reason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", reason.c_str());
    }
    if (pressed) {
        run(op);
    }
    return pressed;
}

void AudioEditorView::draw_edit_items(const Context& ctx) {
    using Op = core::AudioEditOp;
    (void)op_menu_item(ctx, Op::Trim, "Trim to selection", "Ctrl+T");
    (void)op_menu_item(ctx, Op::Split, "Split at cursor", "Ctrl+B");
    (void)op_menu_item(ctx, Op::ToNewClip, "Selection to new clip", nullptr);
    ImGui::Separator();
    (void)op_menu_item(ctx, Op::Cut, "Cut", "Ctrl+X");
    (void)op_menu_item(ctx, Op::Copy, "Copy", "Ctrl+C");
    (void)op_menu_item(ctx, Op::Paste, "Paste", "Ctrl+V");
    (void)op_menu_item(ctx, Op::Delete, "Delete", "Del");
}

void AudioEditorView::draw_process_items(const Context& ctx) {
    using Op = core::AudioEditOp;
    (void)op_menu_item(ctx, Op::Silence, "Silence", nullptr);
    (void)op_menu_item(ctx, Op::FadeIn, "Fade in", nullptr);
    (void)op_menu_item(ctx, Op::FadeOut, "Fade out", nullptr);
    (void)op_menu_item(ctx, Op::Reverse, "Reverse", nullptr);
    (void)op_menu_item(ctx, Op::RemoveDc, "Remove DC offset", nullptr);
    const std::string reason = ctx.ready ? why_not(Op::Mono) : std::string("The audio is still loading");
    if (ImGui::BeginMenu("Convert to mono", reason.empty())) {
        draw_mono_items();
        ImGui::EndMenu();
    }
    buttons_[static_cast<std::size_t>(Op::Mono)] = item_rect();
    if (!reason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", reason.c_str());
    }
}

void AudioEditorView::draw_mono_items() {
    const auto item = [&](const char* label, core::MonoSource source) {
        if (ImGui::MenuItem(label)) {
            mono_source_ = source;
            run(core::AudioEditOp::Mono);
        }
    };
    item("Mix left + right", core::MonoSource::Mix);
    item("Left channel only", core::MonoSource::Left);
    item("Right channel only", core::MonoSource::Right);
}

/// Gain, normalize to peak and to loudness, with their values: on one flowing row, or stacked.
void AudioEditorView::draw_level_controls(const Context& ctx, bool stacked) {
    using Op = core::AudioEditOp;
    const float scale = ui_scale();
    const float field = 92.0F * scale;
    const auto next = [&](const char* label) {
        if (!stacked) {
            flow(field + button_width(label) + 14.0F * scale);
        }
    };
    const auto value = [&](const char* id, const char* menu, float* v, float lo, float hi, float fallback,
                           const char* format) {
        ImGui::SetNextItemWidth(field);
        ImGui::DragFloat(id, v, 0.1F, lo, hi, format, ImGuiSliderFlags_AlwaysClamp);
        const auto hooks = widgets::number_hooks(format);
        (void)widgets::value_context_menu(menu, v, lo, hi, fallback, &hooks);
        ImGui::SameLine(0.0F, 4.0F * scale);
    };
    value("##gain", "##gain_menu", &gain_db_, -60.0F, 36.0F, 0.0F, "%+.1f dB");
    op_button(ctx, Op::Gain, "Apply gain", "Change the volume of the selection (or the whole clip) by this much");
    next("Normalize peak");
    value("##peak", "##peak_menu", &peak_db_, -48.0F, 0.0F, -1.0F, "%.1f dBFS");
    op_button(ctx, Op::NormalizePeak, "Normalize peak", "Raise or lower so the highest sample reaches this level");
    next("Normalize loudness");
    value("##lufs", "##lufs_menu", &lufs_, -40.0F, -5.0F, -14.0F, "%.1f LUFS");
    op_button(ctx, Op::NormalizeLoudness, "Normalize loudness",
              "Raise or lower so the integrated loudness (ITU-R BS.1770) reaches this value");
    if (!stacked) {
        flow(button_width("Limit to -1 dBTP") + ImGui::GetFrameHeight());
    }
    ImGui::Checkbox("Limit to -1 dBTP", &limit_peaks_);
    limit_rect_ = item_rect();
    ImGui::SetItemTooltip("Loudness: never raise the true peak above -1 dBTP, even if the target is then missed");
}

void AudioEditorView::draw_play_controls() {
    const bool on = playing();
    if (ImGui::Button(on ? "Stop###play" : "Play###play",
                      ImVec2(button_width("Stop") + 12.0F * ui_scale(), 0.0F))) {
        on ? stop() : play();
    }
    ImGui::SetItemTooltip("Play the selection, or from the cursor to the end (Enter).\n"
                          "The clip's gain is applied; track effects are not.");
    ImGui::SameLine();
    if (ImGui::Checkbox("Loop", &loop_)) {
        engine_.set_audition_loop(loop_);
    }
    ImGui::SetItemTooltip("Repeat what is being played (Ctrl+L)");
}

void AudioEditorView::draw_view_items() {
    if (ImGui::MenuItem("Zoom out (whole clip)", "Ctrl+0")) {
        fit_pending_ = true;
    }
    if (ImGui::MenuItem("Zoom to selection", "Ctrl+E", false, !selection_.empty())) {
        zoom_selection_pending_ = true;
    }
    if (ImGui::MenuItem("Select all", "Ctrl+A")) {
        set_selection({0, shown_.region.length()});
    }
    ImGui::MenuItem("Snap to zero crossings", nullptr, &snap_zero_);
    ImGui::TextDisabled("Wheel zooms, Shift+wheel scrolls,\nAlt+wheel changes the height");
}

void AudioEditorView::draw_save_button(const Context& ctx) {
    ImGui::BeginDisabled(!ctx.ready || service_.busy());
    if (ImGui::Button("Save as sample")) {
        const audio::AudioEditStatus status =
            service_.save_selection(track_id_, clip_id_, selection_, zone_id_);
        if (status.job == 0) {
            say(status.error, true);
        } else {
            pending_job_ = status.job;
            say("Saving...", false);
        }
    }
    save_rect_ = item_rect();
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Write the selection (or the whole clip), as it plays, to your sample folder");
}

void AudioEditorView::draw_controls(const Context& ctx) {
    using Op = core::AudioEditOp;
    const float scale = ui_scale();
    if (compact_) { // one row: the frequent buttons and menus for everything
        draw_play_controls();
        ImGui::SameLine(0.0F, 14.0F * scale);
        flow_if_needed(button_width("Edit"));
        const auto menu = [&](const char* label, ImVec4& rect, const auto& body) {
            const std::string popup = std::string("##menu_") + label;
            if (ImGui::Button(label)) {
                ImGui::OpenPopup(popup.c_str());
            }
            rect = item_rect();
            if (ImGui::BeginPopup(popup.c_str())) {
                body();
                ImGui::EndPopup();
            }
        };
        menu("Edit", menu_rects_[0], [&] { draw_edit_items(ctx); });
        flow(button_width("Process"));
        menu("Process", menu_rects_[1], [&] { draw_process_items(ctx); });
        flow(button_width("Level"));
        menu("Level", menu_rects_[2], [&] { draw_level_controls(ctx, true); });
        flow(button_width("View"));
        menu("View", menu_rects_[3], [&] { draw_view_items(); });
        flow(button_width("Save as sample"));
        draw_save_button(ctx);
        return;
    }
    const auto button = [&](Op op, const char* label, const char* help) {
        flow(button_width(label));
        op_button(ctx, op, label, help);
    };

    // Listening and looking.
    row_label("Listen");
    draw_play_controls();
    ImGui::SameLine(0.0F, 18.0F * scale);
    if (ImGui::Button("Zoom out")) {
        fit_pending_ = true;
    }
    ImGui::SetItemTooltip("Show the whole clip (Ctrl+0)");
    flow(button_width("Zoom to selection"));
    ImGui::BeginDisabled(selection_.empty());
    if (ImGui::Button("Zoom to selection")) {
        zoom_selection_pending_ = true;
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Ctrl+E. Mouse wheel zooms, Shift+wheel scrolls, Alt+wheel changes the height");
    flow(button_width("Snap to zero crossings") + ImGui::GetFrameHeight());
    ImGui::Checkbox("Snap to zero crossings", &snap_zero_);
    ImGui::SetItemTooltip("Selections and the cursor move to where the wave crosses zero, so cuts do not click");

    row_label("Edit");
    op_button(ctx, Op::Trim, "Trim", "Keep only the selection; the file is not touched (Ctrl+T)");
    button(Op::Split, "Split at cursor", "Two clips, cut at the cursor (Ctrl+B)");
    button(Op::ToNewClip, "To new clip", "The selection becomes a clip of its own");
    button(Op::Cut, "Cut", "Remove the selection and keep it for Paste (Ctrl+X)");
    button(Op::Copy, "Copy", "Keep the selection for Paste (Ctrl+C)");
    button(Op::Paste, "Paste", "Insert at the cursor, or replace the selection (Ctrl+V)");
    button(Op::Delete, "Delete", "Remove the selection; what follows moves up (Delete)");

    row_label("Process");
    op_button(ctx, Op::Silence, "Silence", "Mute the selection, keeping its length");
    button(Op::FadeIn, "Fade in", "Linear fade from silence over the selection");
    button(Op::FadeOut, "Fade out", "Linear fade to silence over the selection");
    button(Op::Reverse, "Reverse", "Play the selection backwards");
    button(Op::RemoveDc, "Remove DC", "Subtract the constant offset from each channel");
    {
        flow(button_width("Mono..."));
        const std::string reason = ctx.ready ? why_not(Op::Mono) : std::string("The audio is still loading");
        ImGui::BeginDisabled(!reason.empty());
        if (ImGui::Button("Mono...")) {
            ImGui::OpenPopup("##mono");
        }
        buttons_[static_cast<std::size_t>(Op::Mono)] = item_rect();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Convert the whole clip to mono%s%s", reason.empty() ? "" : "\n", reason.c_str());
        }
        if (ImGui::BeginPopup("##mono")) {
            draw_mono_items();
            ImGui::EndPopup();
        }
    }
    flow(button_width("Save as sample"));
    draw_save_button(ctx);

    row_label("Level");
    draw_level_controls(ctx, false);
}

/// The right-click menu of the waveform.
void AudioEditorView::draw_wave_menu(const Context& ctx) {
    if (!ImGui::BeginPopup("##wave_menu")) {
        return;
    }
    if (ImGui::MenuItem(selection_.empty() ? "Play from here" : "Play selection", "Enter")) {
        play();
    }
    ImGui::Separator();
    draw_edit_items(ctx);
    ImGui::Separator();
    draw_process_items(ctx);
    if (ImGui::BeginMenu("Level")) {
        draw_level_controls(ctx, true);
        ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::BeginMenu("View")) {
        draw_view_items();
        ImGui::EndMenu();
    }
    ImGui::EndPopup();
}

void AudioEditorView::draw_banner(const Context& ctx) {
    const auto note = [](const ImVec4& color, const std::string& text) {
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextWrapped("%s", text.c_str());
        ImGui::PopStyleColor();
    };
    if (ctx.frozen) {
        note(kNotice(), compact_ ? "Frozen track: read only."
                               : "The track is frozen: you can look, listen, measure, copy and save. Unfreeze it "
                                 "to edit.");
    }
    if (ctx.clip.pitch_edit != nullptr && !ctx.clip.pitch_edit->is_identity()) {
        op_button(ctx, core::AudioEditOp::BakePitch, "Print pitch edits",
                  "Render the Pitch Editor's changes into a new file for this clip (undoable)");
        ImGui::SameLine();
        note(kNotice(), compact_ ? "Pitch edits: print them to cut or reverse."
                               : "Pitch edits: gain, fades and the like keep them (you hear them; the wave is the "
                                 "original). Cut, delete, paste and reverse need them printed first.");
    }
    if (std::fabs(ctx.clip.playback_rate - 1.0) > 1e-4) {
        std::array<char, 200> text{};
        std::snprintf(text.data(), text.size(),
                      compact_ ? "%s x%.3f: editing the original audio."
                               : "%s clip (x%.3f): you edit the original audio; playback and the timeline apply "
                                 "the speed.",
                      ctx.clip.preserve_pitch ? "Stretched" : "Varispeed", ctx.clip.playback_rate);
        note(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), text.data());
    }
    if (core::clip_follows_tempo(ctx.clip)) {
        const double speed = core::clip_tune_map(ctx.clip, bus_.model().transport.tempo_map()).rate;
        const char* format = nullptr;
        if (ctx.clip.preserve_pitch) {
            format = compact_ ? "Follows the tempo (x%.3f): preview at the take's speed."
                              : "Follows the tempo (x%.3f): you edit the original audio and preview it at its own "
                                "speed; the timeline stretches it, keeping the pitch.";
        } else {
            format = compact_ ? "Follows the tempo (x%.3f): editing the original audio."
                              : "Follows the tempo (x%.3f), pitch following the speed: you edit the original audio; "
                                "playback and the timeline apply the speed.";
        }
        std::array<char, 200> text{};
        std::snprintf(text.data(), text.size(), format, speed);
        note(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), text.data());
    }
    if (zone_id_.has_value()) {
        std::array<char, 200> text{};
        if (ctx.zones_sharing > 1) {
            std::snprintf(text.data(), text.size(),
                          "Sampler sample: edits apply to the %zu zones that play this file.", ctx.zones_sharing);
        } else {
            std::snprintf(text.data(), text.size(), "Sampler sample: edits write a new file for this zone.");
        }
        note(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), text.data());
    }
    if (ctx.shared_by > 0 && !compact_) {
        ImGui::TextDisabled("%zu %s play%s this file: editing here does not change them.", ctx.shared_by,
                            zone_id_.has_value() ? "audio clip(s)" : "other clip(s)", ctx.shared_by == 1 ? "s" : "");
    }
}

void AudioEditorView::draw_ruler(ImDrawList* dl, ImVec4 r) const {
    const double sr = std::max(1U, shown_.region.sample_rate);
    const double seconds_per_pixel = view_spp_ / sr;
    const float scale = ui_scale();
    static constexpr std::array<double, 22> kSteps{0.00002, 0.00005, 0.0001, 0.0002, 0.0005, 0.001, 0.002, 0.005,
                                                   0.01,    0.02,    0.05,   0.1,    0.2,    0.5,   1.0,   2.0,
                                                   5.0,     10.0,    30.0,   60.0,   300.0,  600.0};
    double step = kSteps.back();
    for (const double candidate : kSteps) {
        if (candidate / seconds_per_pixel >= 90.0 * scale) {
            step = candidate;
            break;
        }
    }
    const int decimals = step >= 1.0 ? 0 : step >= 0.01 ? 2 : step >= 0.001 ? 3 : 5;
    const double from = view_first_ / sr;
    const double to = from + static_cast<double>(r.z - r.x) * seconds_per_pixel;
    dl->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.z, r.w), kLaneBg());
    for (auto k = static_cast<long long>(std::ceil(from / step)); static_cast<double>(k) * step <= to; ++k) {
        const double t = static_cast<double>(k) * step;
        const float x = x_of_frame(t * sr);
        dl->AddLine(ImVec2(x, r.y), ImVec2(x, r.w), kLine());
        dl->AddText(ImVec2(x + 3.0F * scale, r.y + 1.0F), kText(), time_text(t, decimals).c_str());
    }
}

void AudioEditorView::draw_waveform(const Context& ctx, ImDrawList* dl) {
    (void)ctx;
    const core::WaveformPeaks& peaks = *shown_.peaks;
    const core::AudioClipBuffer& source = *peaks.buffer();
    const std::size_t first = shown_.region.first;
    const std::size_t length = shown_.region.length();
    const int lanes = peaks.dual_mono() ? 1 : 2;
    const float scale = ui_scale();
    const float gap = 4.0F * scale;
    const float height = (wave_rect_.w - wave_rect_.y - gap * static_cast<float>(lanes - 1)) /
                         static_cast<float>(lanes);
    const float width = wave_rect_.z - wave_rect_.x;
    const float selected_x0 = x_of_frame(static_cast<double>(selection_.begin));
    const float selected_x1 = x_of_frame(static_cast<double>(selection_.end));

    for (int lane = 0; lane < lanes; ++lane) {
        const float top = wave_rect_.y + static_cast<float>(lane) * (height + gap);
        const float bottom = top + height;
        const float middle = 0.5F * (top + bottom);
        const float half = height * 0.47F * amplitude_;
        const auto y_of = [&](float v) { return middle - v * half; };
        dl->PushClipRect(ImVec2(wave_rect_.x, top), ImVec2(wave_rect_.z, bottom), true);
        dl->AddRectFilled(ImVec2(wave_rect_.x, top), ImVec2(wave_rect_.z, bottom), kLaneBg());
        if (!selection_.empty()) {
            dl->AddRectFilled(ImVec2(selected_x0, top), ImVec2(std::max(selected_x1, selected_x0 + 1.0F), bottom),
                              kSelectionBg());
        }
        dl->AddLine(ImVec2(wave_rect_.x, middle), ImVec2(wave_rect_.z, middle), kLine());
        for (const float full : {1.0F, -1.0F}) { // 0 dBFS
            dl->AddLine(ImVec2(wave_rect_.x, y_of(full)), ImVec2(wave_rect_.z, y_of(full)), kFullScaleLine());
        }
        const auto colour = [&](double frame, float lo, float hi) {
            if (lo < -1.0F || hi > 1.0F) {
                return kWaveOver();
            }
            return frame >= static_cast<double>(selection_.begin) && frame < static_cast<double>(selection_.end)
                       ? kWaveSelected()
                       : kWave();
        };
        if (view_spp_ >= 1.0) { // one column of minimum..maximum per pixel
            float previous_lo = 0.0F;
            float previous_hi = 0.0F;
            bool has_previous = false;
            for (float px = 0.0F; px < width; px += 1.0F) {
                const double from = view_first_ + static_cast<double>(px) * view_spp_;
                const auto a = static_cast<std::size_t>(from);
                if (a >= length) {
                    break;
                }
                const auto b = std::min(length, std::max(a + 1, static_cast<std::size_t>(from + view_spp_)));
                const auto [lo, hi] = peaks.range(lane, first + a, first + b);
                // Columns touch their neighbour, so a steep wave stays a line.
                const float low = has_previous ? std::min(lo, previous_hi) : lo;
                const float high = has_previous ? std::max(hi, previous_lo) : hi;
                const float x = wave_rect_.x + px;
                const float y0 = y_of(high);
                dl->AddRectFilled(ImVec2(x, y0), ImVec2(x + 1.0F, std::max(y_of(low), y0 + 1.0F)),
                                  colour(from, lo, hi));
                previous_lo = lo;
                previous_hi = hi;
                has_previous = true;
            }
        } else { // single samples
            const std::vector<float>& samples = lane == 0 ? source.samples_l : source.samples_r;
            const auto a = static_cast<std::size_t>(std::max(0.0, std::floor(view_first_)));
            const auto b = std::min(
                length, static_cast<std::size_t>(std::ceil(view_first_ + static_cast<double>(width) * view_spp_)) + 2);
            const bool dots = 1.0 / view_spp_ >= 6.0;
            for (std::size_t i = a; i < b; ++i) {
                const float v = samples[first + i];
                const ImVec2 point(x_of_frame(static_cast<double>(i)), y_of(v));
                const ImU32 col = colour(static_cast<double>(i), v, v);
                if (i + 1 < b) {
                    dl->AddLine(point, ImVec2(x_of_frame(static_cast<double>(i + 1)), y_of(samples[first + i + 1])),
                                col, 1.3F * scale);
                }
                if (dots) {
                    dl->AddCircleFilled(point, 2.4F * scale, col);
                }
            }
        }
        // The end of the audio.
        const float end_x = x_of_frame(static_cast<double>(length));
        if (end_x < wave_rect_.z) {
            dl->AddRectFilled(ImVec2(end_x, top), ImVec2(wave_rect_.z, bottom), kCanvasBg());
        }
        dl->AddText(ImVec2(wave_rect_.x + 4.0F * scale, top + 2.0F * scale), kText(),
                    lanes == 1 ? "Mono" : lane == 0 ? "L" : "R");
        dl->PopClipRect();
    }

    // Selection edges or the cursor, and the preview position.
    const auto upright = [&](float x, ImU32 col, float thickness) {
        if (x >= wave_rect_.x - 1.0F && x <= wave_rect_.z + 1.0F) {
            dl->AddLine(ImVec2(x, wave_rect_.y), ImVec2(x, wave_rect_.w), col, thickness);
        }
    };
    if (selection_.empty()) {
        upright(selected_x0, kCursor(), 1.0F);
    } else {
        upright(selected_x0, kSelectionEdge(), 1.0F);
        upright(selected_x1, kSelectionEdge(), 1.0F);
    }
    if (playing() && ctx.ready) {
        if (const auto position = engine_.audition_position(play_serial_)) {
            const core::ClipTuneMap map = core::clip_tune_map(shown_.clip, target_tempo());
            const double source_s = *position / shown_.clip.audio_buffer->sample_rate * map.buffer_scale;
            const double frame = source_s * shown_.region.sample_rate - static_cast<double>(first);
            const double visible = static_cast<double>(width) * view_spp_;
            if (drag_ == Drag::None && (frame > view_first_ + visible || frame < view_first_) &&
                !(loop_ && static_cast<double>(play_range_.length()) <= visible)) {
                view_first_ = frame - 0.05 * visible; // follow
                clamp_view();
            }
            upright(x_of_frame(frame), kPlayhead(), 1.5F * scale);
        }
    }
}

void AudioEditorView::draw_overview(const Context& ctx, ImDrawList* dl) {
    (void)ctx;
    const ImVec4 r = overview_rect_;
    const float width = r.z - r.x;
    const std::size_t first = shown_.region.first;
    const auto length = static_cast<double>(shown_.region.length());
    dl->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.z, r.w), kLaneBg());
    if (length <= 0.0 || width <= 1.0F) {
        return;
    }
    const float middle = 0.5F * (r.y + r.w);
    const float half = 0.46F * (r.w - r.y) / std::max(0.05F, std::min(1.0F, shown_.peaks->highest()));
    const double per_pixel = length / width;
    for (float px = 0.0F; px < width; px += 1.0F) {
        const auto a = static_cast<std::size_t>(static_cast<double>(px) * per_pixel);
        if (a >= shown_.region.length()) {
            break;
        }
        const auto b = std::max(a + 1, static_cast<std::size_t>(static_cast<double>(px + 1.0F) * per_pixel));
        const auto left = shown_.peaks->range(0, first + a, first + std::min(b, shown_.region.length()));
        const auto right = shown_.peaks->range(1, first + a, first + std::min(b, shown_.region.length()));
        const float top = std::max(r.y, middle - std::max(left.second, right.second) * half);
        const float bottom = std::min(r.w, middle - std::min(left.first, right.first) * half);
        dl->AddRectFilled(ImVec2(r.x + px, top), ImVec2(r.x + px + 1.0F, std::max(bottom, top + 1.0F)),
                          mix(tokens().waveform, tokens().canvas, 0.35F));
    }
    const auto x_of = [&](double frame) { return r.x + static_cast<float>(frame / length) * width; };
    if (!selection_.empty()) {
        dl->AddRectFilled(ImVec2(x_of(static_cast<double>(selection_.begin)), r.y),
                          ImVec2(x_of(static_cast<double>(selection_.end)), r.w), kSelectionBg());
    }
    const double visible = static_cast<double>(wave_rect_.z - wave_rect_.x) * view_spp_;
    dl->AddRect(ImVec2(x_of(view_first_), r.y), ImVec2(x_of(std::min(length, view_first_ + visible)), r.w),
                kSelectionEdge(), 2.0F);
}

void AudioEditorView::draw_canvas(const Context& ctx, ImVec2 size) {
    const float scale = ui_scale();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float ruler = 19.0F * scale;
    const float overview = 34.0F * scale;
    const float gap = 4.0F * scale;
    ruler_rect_ = {origin.x, origin.y, origin.x + size.x, origin.y + ruler};
    wave_rect_ = {origin.x, ruler_rect_.w + 1.0F, origin.x + size.x, origin.y + size.y - overview - gap};
    overview_rect_ = {origin.x, wave_rect_.w + gap, origin.x + size.x, origin.y + size.y};
    ImGui::InvisibleButton("##audio_canvas", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), kCanvasBg());
    if (shown_.peaks == nullptr || shown_.region.length() == 0) {
        const std::string text = !ctx.error.empty() ? ctx.error
                                 : ctx.ready        ? std::string("The clip plays no audio")
                                                    : std::string("Loading the audio...");
        dl->AddText(ImVec2(origin.x + 12.0F * scale, wave_rect_.y + 12.0F * scale), kText(), text.c_str());
        return;
    }
    // A button drawn above may have changed the project since `ctx` was read.
    const bool current = ctx.ready && ctx.revision == bus_.revision();
    if (current && fit_pending_) {
        fit_view();
        fit_pending_ = false;
    }
    if (current && zoom_selection_pending_) { // after a pending fit, so that it wins
        zoom_to_selection();
        zoom_selection_pending_ = false;
    }
    clamp_view();
    if (ctx.ready) {
        handle_input(ctx);
    }
    draw_ruler(dl, ruler_rect_);
    draw_waveform(ctx, dl);
    draw_overview(ctx, dl);
}

void AudioEditorView::handle_input(const Context& ctx) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const ImVec2 mouse = io.MousePos;
    const std::size_t length = shown_.region.length();

    if (hovered && io.MouseWheel != 0.0F) {
        if (io.KeyAlt) {
            amplitude_ = std::clamp(amplitude_ * std::pow(1.2F, io.MouseWheel), 0.5F, 64.0F);
        } else if (io.KeyShift) {
            view_first_ -= static_cast<double>(io.MouseWheel) * 80.0 * view_spp_;
            clamp_view();
        } else {
            zoom(std::pow(0.8, static_cast<double>(io.MouseWheel)), std::clamp(mouse.x, wave_rect_.x, wave_rect_.z));
        }
    }
    if (hovered && io.MouseWheelH != 0.0F) {
        view_first_ -= static_cast<double>(io.MouseWheelH) * 80.0 * view_spp_;
        clamp_view();
    }

    const bool near_begin = !selection_.empty() &&
                            std::fabs(mouse.x - x_of_frame(static_cast<double>(selection_.begin))) <= kEdgeGrabPixels;
    const bool near_end = !selection_.empty() &&
                          std::fabs(mouse.x - x_of_frame(static_cast<double>(selection_.end))) <= kEdgeGrabPixels;
    if (hovered && drag_ == Drag::None && inside(wave_rect_, mouse) && (near_begin || near_end)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }

    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && inside(wave_rect_, mouse)) {
        // A right click outside the selection moves the cursor there first.
        const std::size_t at = position_at(ctx, mouse.x);
        if (selection_.empty() || at < selection_.begin || at > selection_.end) {
            set_selection({at, at});
        }
        ImGui::SetWindowFocus();
        ImGui::OpenPopup("##wave_menu");
    }
    if (ImGui::IsItemActivated()) {
        drag_from_x_ = mouse.x;
        drag_view_first_ = view_first_;
        drag_moved_ = false;
        if (ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
            drag_ = Drag::Pan;
        } else if (inside(overview_rect_, mouse)) {
            drag_ = Drag::Overview;
        } else if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            selection_ = {0, length};
            anchor_ = 0;
            drag_ = Drag::None;
        } else {
            drag_ = Drag::Select;
            const std::size_t at = position_at(ctx, mouse.x);
            if (near_begin || near_end) { // take hold of an edge: the other one stays
                anchor_ = near_end ? selection_.begin : selection_.end;
            } else if (io.KeyShift) {
                if (!selection_.empty()) {
                    const std::size_t centre = selection_.begin + selection_.length() / 2;
                    anchor_ = at < centre ? selection_.end : selection_.begin;
                }
                selection_ = {std::min(anchor_, at), std::max(anchor_, at)};
            } else {
                anchor_ = at;
                selection_ = {at, at};
            }
        }
    }
    const bool held = ImGui::IsItemActive();
    if (drag_ != Drag::None && held) {
        drag_moved_ = drag_moved_ || std::fabs(mouse.x - drag_from_x_) > 2.0F;
        if (drag_ == Drag::Pan) {
            view_first_ = drag_view_first_ - static_cast<double>(mouse.x - drag_from_x_) * view_spp_;
        } else if (drag_ == Drag::Overview) {
            const double width = std::max(1.0F, overview_rect_.z - overview_rect_.x);
            const double centre =
                static_cast<double>(mouse.x - overview_rect_.x) / width * static_cast<double>(length);
            view_first_ = centre - 0.5 * static_cast<double>(wave_rect_.z - wave_rect_.x) * view_spp_;
        } else if (drag_moved_) {
            // Past the edges the view scrolls along.
            const float beyond = mouse.x < wave_rect_.x   ? mouse.x - wave_rect_.x
                                 : mouse.x > wave_rect_.z ? mouse.x - wave_rect_.z
                                                          : 0.0F;
            view_first_ += static_cast<double>(beyond) * view_spp_ * 0.15;
            clamp_view();
            const std::size_t at = position_at(ctx, std::clamp(mouse.x, wave_rect_.x, wave_rect_.z));
            selection_ = {std::min(anchor_, at), std::max(anchor_, at)};
        }
        clamp_view();
    }
    if (drag_ != Drag::None && !held) {
        if (drag_ == Drag::Select && loop_ && playing() && !selection_.empty() && selection_ != play_range_) {
            play(); // the loop follows the selection
        }
        drag_ = Drag::None;
    }
}

void AudioEditorView::draw_status(const Context& ctx) {
    const float scale = ui_scale();
    const std::size_t length = shown_.region.length();
    const double sr = std::max(1U, shown_.region.sample_rate);

    // The selection, to the sample.
    row_label("Selection");
    const auto field = [&](const char* label, std::size_t value, bool is_begin) {
        auto typed = static_cast<long long>(value);
        ImGui::SetNextItemWidth(96.0F * scale);
        ImGui::InputScalar(label, ImGuiDataType_S64, &typed);
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            const auto at = static_cast<std::size_t>(std::clamp(typed, 0LL, static_cast<long long>(length)));
            if (is_begin) {
                selection_ = {at, std::max(at, selection_.end)};
            } else {
                selection_ = {std::min(selection_.begin, at), at};
            }
            anchor_ = selection_.begin;
        }
    };
    ImGui::BeginDisabled(!ctx.ready);
    field("##sel_begin", selection_.begin, true);
    ImGui::SetItemTooltip("First sample of the selection (from the start of the clip)");
    ImGui::SameLine(0.0F, 4.0F * scale);
    ImGui::TextUnformatted("to");
    ImGui::SameLine(0.0F, 4.0F * scale);
    field("##sel_end", selection_.end, false);
    ImGui::SetItemTooltip("Sample after the last one selected");
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (selection_.empty()) {
        ImGui::TextDisabled("cursor at %s", time_text(static_cast<double>(selection_.begin) / sr).c_str());
    } else if (compact_) {
        ImGui::TextDisabled("= %.3f s", static_cast<double>(selection_.length()) / sr);
    } else {
        ImGui::TextDisabled("%zu samples   %s - %s   (%.3f s)", selection_.length(),
                            time_text(static_cast<double>(selection_.begin) / sr).c_str(),
                            time_text(static_cast<double>(selection_.end) / sr).c_str(),
                            static_cast<double>(selection_.length()) / sr);
    }

    // Measurements of the selection, or of the whole clip.
    row_label(selection_.empty() ? "Clip" : "Selected");
    if (ctx.ready && drag_ == Drag::None && length > 0) {
        const core::FrameRange range =
            selection_.empty() ? core::FrameRange{0, length} : selection_;
        const auto stats = service_.stats(shown_.peaks->buffer(), {shown_.region.first + range.begin,
                                                                   shown_.region.first + range.end});
        if (stats.has_value()) {
            stats_ = stats;
        } else if (stats_range_ != range || stats_source_ != shown_.peaks->buffer()) {
            stats_.reset();
        }
        stats_range_ = range;
        stats_source_ = shown_.peaks->buffer();
    }
    if (stats_.has_value()) {
        std::array<char, 40> loudness{};
        if (stats_->lufs.has_value()) {
            std::snprintf(loudness.data(), loudness.size(), "%.1f LUFS", *stats_->lufs);
        } else {
            std::snprintf(loudness.data(), loudness.size(), "- LUFS (needs 0.4 s of sound)");
        }
        ImGui::AlignTextToFramePadding();
        if (compact_) {
            if (stats_->lufs.has_value()) {
                ImGui::Text("Pk %.1f  TP %.1f  RMS %.1f dB  %s", stats_->peak_db, stats_->true_peak_db,
                            stats_->rms_db, loudness.data());
            } else {
                ImGui::Text("Pk %.1f  TP %.1f  RMS %.1f dB", stats_->peak_db, stats_->true_peak_db,
                            stats_->rms_db);
            }
        } else {
            ImGui::Text("Peak %.2f dBFS   True peak %.2f dBTP   RMS %.2f dB   Loudness %s", stats_->peak_db,
                        stats_->true_peak_db, stats_->rms_db, loudness.data());
        }
        // Over a few cycles the mean of a wave says nothing about a constant offset.
        const bool long_enough = static_cast<double>(stats_->frames) >= 0.5 * sr;
        if (long_enough && stats_->dc_offset > 0.001) {
            ImGui::SameLine();
            ImGui::TextColored(kNotice(), "  DC offset %.1f %%", stats_->dc_offset * 100.0);
        }
    } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("measuring...");
    }

    // The clip's own volume (not written into the file) and what happened last.
    row_label(zone_id_.has_value() ? "Zone gain" : "Clip gain");
    float gain = ctx.clip.gain_db;
    ImGui::BeginDisabled(ctx.frozen);
    ImGui::SetNextItemWidth(180.0F * scale);
    bool changed = ImGui::SliderFloat("##clip_gain", &gain, -24.0F, 24.0F, "%+.1f dB");
    gain_rect_ = item_rect();
    const bool released = ImGui::IsItemDeactivated();
    bool menu_changed = false;
    {
        const auto hooks = widgets::number_hooks("%+.1f dB");
        menu_changed = widgets::value_context_menu("##clip_gain_menu", &gain, -24.0F, 24.0F, 0.0F, &hooks);
        changed |= menu_changed;
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Volume of the whole clip when it plays; the audio and the numbers above stay as they are");
    }
    if (changed && zone_id_.has_value()) {
        const core::TrackModel* track = bus_.model().find_track(track_id_);
        if (track != nullptr && track->instrument.has_value()) {
            if (const core::SampleSlotModel* zone = track->instrument->find_sample(*zone_id_)) {
                core::SampleSlotModel louder = *zone;
                louder.zone.gain_db = gain;
                constexpr std::uint64_t kZoneGainKey = 0x5A47000000000000ULL;
                (void)bus_.set_sampler_zone(track_id_, std::move(louder),
                                            menu_changed ? 0ULL
                                                         : (kZoneGainKey | (static_cast<std::uint64_t>(track_id_) << 12U) | *zone_id_));
            }
        }
    } else if (changed) {
        (void)bus_.set_clip_audio_params(track_id_, clip_id_, gain, ctx.clip.fade_in_beats,
                                         ctx.clip.fade_out_beats, !menu_changed);
    }
    if (released || menu_changed) {
        bus_.break_coalescing();
    }
    if (!message_.empty()) {
        ImGui::SameLine(0.0F, 16.0F * scale);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(message_is_error_ ? kError() : service_.busy() ? kNotice() : kGood(), "%s", message_.c_str());
        ImGui::SetItemTooltip("%s", message_.c_str());
    }
}

void AudioEditorView::handle_shortcuts(const Context& ctx) {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::GetIO().WantTextInput ||
        drag_ != Drag::None || !ctx.ready) {
        return;
    }
    using Op = core::AudioEditOp;
    const ImGuiInputFlags repeat = ImGuiInputFlags_Repeat;
    const std::size_t length = shown_.region.length();
    if (ImGui::Shortcut(ImGuiKey_Enter) || ImGui::Shortcut(ImGuiKey_KeypadEnter)) {
        playing() ? stop() : play();
    }
    if (ImGui::Shortcut(ImGuiKey_Escape)) {
        if (playing()) {
            stop();
        } else {
            set_selection({selection_.begin, selection_.begin});
        }
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_L)) {
        loop_ = !loop_;
        engine_.set_audition_loop(loop_);
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_A)) {
        set_selection({0, length});
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_0)) {
        fit_pending_ = true;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_E)) {
        zoom_selection_pending_ = true;
    }
    if (ImGui::Shortcut(ImGuiKey_Delete) || ImGui::Shortcut(ImGuiKey_Backspace)) {
        run(Op::Delete);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_X)) {
        run(Op::Cut);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_C)) {
        run(Op::Copy);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_V)) {
        run(Op::Paste);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_T)) {
        run(Op::Trim);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_B)) {
        run(Op::Split);
    }
    // The cursor, or the moving end of the selection.
    const std::size_t moving = selection_.begin == anchor_ ? selection_.end : selection_.begin;
    const auto step = static_cast<std::size_t>(std::max(1.0, std::round(view_spp_)));
    for (const bool extend : {false, true}) {
        const ImGuiKeyChord shift = extend ? ImGuiMod_Shift : ImGuiMod_None;
        const std::size_t from = extend ? moving : selection_.begin;
        if (ImGui::Shortcut(shift | ImGuiKey_LeftArrow, repeat)) {
            move_cursor(from > step ? from - step : 0, extend);
        } else if (ImGui::Shortcut(shift | ImGuiKey_RightArrow, repeat)) {
            move_cursor((extend ? moving : selection_.end) + (selection_.empty() || extend ? step : 0), extend);
        } else if (ImGui::Shortcut(shift | ImGuiKey_Home)) {
            move_cursor(0, extend);
        } else if (ImGui::Shortcut(shift | ImGuiKey_End)) {
            move_cursor(length, extend);
        }
    }
}

} // namespace baccan::ui

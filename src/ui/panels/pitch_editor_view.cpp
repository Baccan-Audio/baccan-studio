#include "ui/panels/pitch_editor_view.hpp"

#include "ai/tune_vocoder.hpp"

#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <numbers>
#include <cstdio>
#include <initializer_list>

namespace baccan::ui {

namespace tune = baccan::tune;

// ---------------------------------------------------------------------------------------------
// Frame context, layout, colours and small helpers
// ---------------------------------------------------------------------------------------------

namespace {

/// A short, soft tone at `midi` (60 = C4): a sine with a little second harmonic, faded at both ends.
std::shared_ptr<const core::AudioClipBuffer> reference_tone(double midi) {
    constexpr std::uint32_t kRate = 48000;
    constexpr std::size_t kFrames = kRate * 35 / 100;
    const double hz = 440.0 * std::exp2((std::clamp(midi, 0.0, 127.0) - 69.0) / 12.0);
    auto tone = std::make_shared<core::AudioClipBuffer>();
    tone->sample_rate = kRate;
    tone->samples_l.resize(kFrames);
    for (std::size_t i = 0; i < kFrames; ++i) {
        const double phase = 2.0 * std::numbers::pi * hz * static_cast<double>(i) / kRate;
        const double fade = std::min({1.0, static_cast<double>(i) / (0.008 * kRate),
                                      static_cast<double>(kFrames - 1 - i) / (0.06 * kRate)});
        tone->samples_l[i] = static_cast<float>(fade * (0.16 * std::sin(phase) + 0.04 * std::sin(2.0 * phase)));
    }
    tone->samples_r = tone->samples_l;
    return tone;
}

} // namespace

struct PitchEditorView::Context {
    std::string track_name;
    ImU32 track_color = tokens().accent;
    bool frozen = false;
    core::ClipModel clip; ///< a copy: commands replace the model while the frame is drawn
    core::TempoMap tempo{120.0};
    core::ClipTuneMap map;
    audio::TuneStatus status;
    std::shared_ptr<const tune::PitchEdit> seed; ///< unedited notes from the analysis (may be null)
    std::shared_ptr<const tune::PitchEdit> edit; ///< what is shown: the clip's edit, else the seed
    double length_s = 0.0;                       ///< clip length on the timeline, seconds
    tune::DetectionSettings detection;           ///< the clip's (Normal without an edit)
    std::vector<tune::UnpitchedBlock> blocks;    ///< audio without a note (stored and found)

    [[nodiscard]] const tune::PitchContour* contour() const {
        return status.result != nullptr ? &status.result->contour : nullptr;
    }
    /// Where audio without a pitch is drawn at output time `t`: between the pitched notes around it.
    [[nodiscard]] double lane_midi(double t) const {
        const tune::EditNote* before = nullptr;
        const tune::EditNote* after = nullptr;
        for (const tune::EditNote& n : edit->notes) {
            if (n.unpitched) {
                continue;
            }
            if (n.end_s <= t) {
                before = &n;
            } else if (n.start_s >= t && after == nullptr) {
                after = &n;
            }
        }
        const auto pitch = [&](const tune::EditNote& n) {
            return tune::target_midi(n, edit->scale, map.transpose_semitones) + map.transpose_semitones;
        };
        if (before != nullptr && after != nullptr) {
            return 0.5 * (pitch(*before) + pitch(*after));
        }
        if (before != nullptr || after != nullptr) {
            return pitch(before != nullptr ? *before : *after);
        }
        return 60.0;
    }
    /// The pitch a note is drawn at (heard; for an unpitched block its lane).
    [[nodiscard]] double heard(const tune::EditNote& n) const {
        if (n.unpitched) {
            return lane_midi(0.5 * (n.start_s + n.end_s));
        }
        return tune::target_midi(n, edit->scale, map.transpose_semitones) + map.transpose_semitones;
    }
    [[nodiscard]] bool in_clip(const tune::EditNote& n) const {
        return n.end_s > map.window_start() + 1e-6 && n.start_s < map.window_end() - 1e-6;
    }
};

namespace {

struct Rect {
    float x0 = 0.0F;
    float y0 = 0.0F;
    float x1 = 0.0F;
    float y1 = 0.0F;
    [[nodiscard]] float w() const noexcept { return x1 - x0; }
    [[nodiscard]] float h() const noexcept { return y1 - y0; }
    [[nodiscard]] bool contains(ImVec2 p) const noexcept { return p.x >= x0 && p.x < x1 && p.y >= y0 && p.y < y1; }
    [[nodiscard]] ImVec2 min() const noexcept { return {x0, y0}; }
    [[nodiscard]] ImVec2 max() const noexcept { return {x1, y1}; }
};

constexpr std::size_t kPeakBlock = 64;
constexpr float kDragThreshold = 3.0F;

/// `col` with its alpha replaced by `alpha` (0..255). (The theme's `with_alpha` takes 0..1.)
ImU32 with_alpha(ImU32 col, int alpha) {
    return (col & ~IM_COL32_A_MASK) | (static_cast<ImU32>(std::clamp(alpha, 0, 255)) << IM_COL32_A_SHIFT);
}

ImU32 lighten(ImU32 col, float amount) {
    const auto channel = [&](int shift) {
        const auto v = static_cast<float>((col >> shift) & 0xFFU);
        return static_cast<ImU32>(std::clamp(v + (255.0F - v) * amount, 0.0F, 255.0F)) << shift;
    };
    return channel(IM_COL32_R_SHIFT) | channel(IM_COL32_G_SHIFT) | channel(IM_COL32_B_SHIFT) |
           (col & IM_COL32_A_MASK);
}

/// `col` shaded towards black by `amount` (a lighting effect, the same in both themes).
ImU32 darken(ImU32 col, float amount) {
    return (mix(col | IM_COL32_A_MASK, IM_COL32_BLACK, amount) & ~IM_COL32_A_MASK) | (col & IM_COL32_A_MASK);
}

/// A dark edge or separator line: black at `alpha` on the dark theme, a softer dark line on the
/// light one.
ImU32 edge(int alpha) { return with_alpha(tokens().shadow, tokens().dark ? alpha : alpha / 3); }

// Palette, read from the theme at draw time: canvas background, amber (accent) notes, the
// secondary hue (info) for the selection.
ImU32 kCanvasBg() { return tokens().canvas; }
ImU32 kRowInScale() { return tokens().frame; }
ImU32 kRowOutScale() { return tokens().window; }
ImU32 kRowRoot() { return mix(tokens().frame, tokens().accent, 0.08F); }
ImU32 kRowLine() { return edge(95); }
ImU32 kOctaveLine() { return ink(34); }
ImU32 kBarLine() { return tokens().grid_bar; }
ImU32 kBeatLine() { return tokens().grid_beat; }
ImU32 kSubLine() { return tokens().grid_minor; }
ImU32 kOutsideClip() { return with_alpha(tokens().canvas, 125); }

struct BlobColors {
    ImU32 top;
    ImU32 middle;
    ImU32 bottom;
    ImU32 rim;
};
/// A vertically shaded blob around `base`: lit top, base middle, shaded bottom, a rim that
/// stands out on the theme's background.
BlobColors blob_colors(ImU32 base, int alpha, int rim_alpha) {
    return {with_alpha(lighten(base, 0.2F), alpha), with_alpha(base, alpha), with_alpha(darken(base, 0.28F), alpha),
            with_alpha(mix(lighten(base, 0.15F), tokens().text, 0.35F), rim_alpha)};
}
BlobColors kBlobNormal() { return blob_colors(tokens().accent, 235, 255); }
BlobColors kBlobSelected() { return blob_colors(tokens().info, 245, 255); }
BlobColors kBlobMuted() { return blob_colors(tokens().text_faint, 150, 200); }
BlobColors kBlobUnpitched() { return blob_colors(tokens().text_dim, 120, 190); }
ImU32 kGhostFill() { return ink(16); }
ImU32 kGhostRim() { return ink(62); }
ImU32 kCurveEdited() { return with_alpha(mix(tokens().text, tokens().accent_hi, 0.12F), 245); }
ImU32 kCurveShadow() { return with_alpha(tokens().canvas, 120); }
ImU32 kCurveOriginal() { return ink(105); }
ImU32 kCurveBetween() { return with_alpha(mix(tokens().text, tokens().accent_hi, 0.3F), 75); }
ImU32 kPlayhead() { return tokens().playhead; }
ImU32 kTextBright() { return tokens().text; }
ImU32 kTextDim() { return tokens().text_dim; }
ImU32 kSea() { return tokens().info; }

bool is_black_key(int midi) {
    const int pc = ((midi % 12) + 12) % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}

void text_at(ImDrawList* dl, ImVec2 pos, ImU32 col, const char* text, float size_scale = 1.0F) {
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * size_scale, pos, col, text);
}

ImVec2 text_size(const char* text, float size_scale = 1.0F) {
    const ImVec2 s = ImGui::CalcTextSize(text);
    return {s.x * size_scale, s.y * size_scale};
}

/// A filled, vertically shaded "blob": `x`, the centre line `cy` and the half height per column.
void fill_blob(ImDrawList* dl, const std::vector<float>& x, const std::vector<float>& half, float cy,
               const BlobColors& c) {
    const auto n = static_cast<int>(x.size());
    if (n < 2) {
        return;
    }
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    dl->PrimReserve((n - 1) * 12, n * 3);
    const unsigned base = dl->_VtxCurrentIdx;
    for (int i = 0; i < n; ++i) {
        const auto u = static_cast<std::size_t>(i);
        dl->PrimWriteVtx(ImVec2(x[u], cy - half[u]), uv, c.top);
        dl->PrimWriteVtx(ImVec2(x[u], cy), uv, c.middle);
        dl->PrimWriteVtx(ImVec2(x[u], cy + half[u]), uv, c.bottom);
    }
    for (int i = 0; i + 1 < n; ++i) {
        const unsigned a = base + static_cast<unsigned>(i) * 3U;
        for (const unsigned k : {0U, 3U, 4U, 0U, 4U, 1U, 1U, 4U, 5U, 1U, 5U, 2U}) {
            dl->PrimWriteIdx(static_cast<ImDrawIdx>(a + k));
        }
    }
}

void stroke_blob(ImDrawList* dl, const std::vector<float>& x, const std::vector<float>& half, float cy,
                 ImU32 col, float thickness) {
    if (x.size() < 2) {
        return;
    }
    static std::vector<ImVec2> outline;
    outline.clear();
    for (std::size_t i = 0; i < x.size(); ++i) {
        outline.emplace_back(x[i], cy - half[i]);
    }
    for (std::size_t i = x.size(); i-- > 0;) {
        outline.emplace_back(x[i], cy + half[i]);
    }
    dl->AddPolyline(outline.data(), static_cast<int>(outline.size()), col, thickness, ImDrawFlags_Closed);
}

/// Diagonal lines over x0..x1 around cy: the mark of audio without a pitch.
void hatch(ImDrawList* dl, float x0, float x1, float cy, float half, ImU32 col, float scale) {
    const float step = 7.0F * scale;
    dl->PushClipRect(ImVec2(x0, cy - half), ImVec2(x1, cy + half), true);
    for (float x = x0 - 2.0F * half; x < x1; x += step) {
        dl->AddLine(ImVec2(x, cy + half), ImVec2(x + 2.0F * half, cy - half), col, 1.0F * scale);
    }
    dl->PopClipRect();
}

/// Buttons joined into one control; returns true when the choice changed.
bool segmented(const char* id, const char* const* labels, const char* const* tips, int count, int& value) {
    bool changed = false;
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(1.0F, 0.0F));
    for (int i = 0; i < count; ++i) {
        if (i > 0) {
            ImGui::SameLine();
        }
        const bool on = value == i;
        if (on) {
            ImGui::PushStyleColor(ImGuiCol_Button, tokens().accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, tokens().accent);
            ImGui::PushStyleColor(ImGuiCol_Text, tokens().on_accent);
        }
        if (ImGui::Button(labels[i])) {
            value = i;
            changed = true;
        }
        if (on) {
            ImGui::PopStyleColor(3);
        }
        ImGui::SetItemTooltip("%s", tips[i]);
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    return changed;
}

/// Continues on the same line if `width` more pixels fit, else starts a new one.
void flow(float width, float gap) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + gap + width <= right) {
        ImGui::SameLine(0.0F, gap);
    }
}

float button_width(const char* label) {
    return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0F;
}

/// A button with a drawn play or stop symbol before its label.
bool transport_button(const char* id, const char* label, bool stop, bool active) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float icon = 9.0F * scale;
    const float label_w = label[0] != '\0' ? ImGui::CalcTextSize(label).x + 6.0F * scale : 0.0F;
    const ImVec2 size(icon + label_w + ImGui::GetStyle().FramePadding.x * 2.0F, ImGui::GetFrameHeight());
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, tokens().accent_lo);
    }
    const bool pressed = ImGui::Button(id, size);
    if (active) {
        ImGui::PopStyleColor();
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetItemRectMin();
    const float x = a.x + ImGui::GetStyle().FramePadding.x;
    const float cy = a.y + size.y * 0.5F;
    if (stop) {
        dl->AddRectFilled(ImVec2(x, cy - icon * 0.45F), ImVec2(x + icon * 0.9F, cy + icon * 0.45F), kTextBright(), 1.0F);
    } else {
        dl->AddTriangleFilled(ImVec2(x, cy - icon * 0.55F), ImVec2(x + icon, cy), ImVec2(x, cy + icon * 0.55F),
                              kTextBright());
    }
    if (label_w > 0.0F) {
        dl->AddText(ImVec2(x + icon + 6.0F * scale, a.y + ImGui::GetStyle().FramePadding.y), kTextBright(), label);
    }
    return pressed;
}

ImU32 rgba_to_col(std::uint32_t rgba) {
    return IM_COL32((rgba >> 24U) & 0xFFU, (rgba >> 16U) & 0xFFU, (rgba >> 8U) & 0xFFU, 255);
}

} // namespace

struct PitchEditorView::Layout {
    float scale = 1.0F;
    Rect all;
    Rect ruler;
    Rect keys;
    Rect grid;
    Rect wave;
    Rect overview;
};

PitchEditorView::PitchEditorView(audio::AudioEngine& engine, core::CommandBus& command_bus,
                                 audio::TuneService& service, audio::TuneRenderService* renderer) noexcept
    : engine_(engine)
    , bus_(command_bus)
    , service_(service)
    , renderer_(renderer) {
}

void PitchEditorView::open_clip(std::uint32_t track_id, std::uint32_t clip_id) {
    const core::ClipModel* clip = bus_.model().find_clip(track_id, clip_id);
    if (clip == nullptr || clip->kind != core::ClipKind::Audio) {
        return;
    }
    end_drag();
    if (has_target_ && track_id == track_id_ && clip_id == clip_id_ && clip->audio_buffer == buffer_) {
        analysis_requested_ = false; // asking again restarts a cancelled analysis
        return;
    }
    stop_playback();
    has_target_ = true;
    track_id_ = track_id;
    clip_id_ = clip_id;
    buffer_ = clip->audio_buffer;
    analysis_requested_ = false;
    selected_.clear();
    hover_note_ = 0;
    fit_pending_ = true;
    view_ready_ = false;
    reveal_pending_ = false;
    curve_edit_.reset();
    curve_analysis_.reset();
    curve_.clear();
}

bool PitchEditorView::build_context(Context& ctx) {
    if (!has_target_) {
        return false;
    }
    const core::ProjectModel& proj = bus_.model();
    const core::TrackModel* track = proj.find_track(track_id_);
    const core::ClipModel* clip = proj.find_clip(track_id_, clip_id_);
    if (track == nullptr || clip == nullptr || clip->kind != core::ClipKind::Audio ||
        clip->audio_buffer == nullptr || clip->audio_buffer != buffer_) {
        return false; // deleted (undo brings it back) or another project was loaded
    }
    ctx.track_name = track->name;
    ctx.track_color = rgba_to_col(track->color_rgba);
    ctx.frozen = track->frozen;
    ctx.clip = *clip;
    ctx.tempo = proj.transport.tempo_map();
    ctx.map = core::clip_tune_map(ctx.clip, ctx.tempo);
    ctx.length_s = std::max(0.05, ctx.map.clip_length_s);
    ctx.detection = ctx.clip.pitch_edit != nullptr ? ctx.clip.pitch_edit->detection : tune::DetectionSettings{};
    ctx.status = service_.status(ctx.clip.audio_buffer, ctx.map.buffer_scale, ctx.detection);
    // Opening a clip starts its analysis once; a cancelled one waits to be asked for again.
    if (!analysis_requested_ && (ctx.status.state == audio::TuneState::None ||
                                 ctx.status.state == audio::TuneState::Cancelled)) {
        ctx.status = service_.request(ctx.clip.audio_buffer, ctx.map.buffer_scale, false, ctx.detection);
    }
    analysis_requested_ = true;
    ctx.seed = ctx.status.result != nullptr ? ctx.status.result->seed : nullptr;
    ctx.edit = ctx.clip.pitch_edit != nullptr ? ctx.clip.pitch_edit : ctx.seed;

    // Selected notes that no longer exist (undo, merge) are dropped.
    if (ctx.edit != nullptr) {
        std::erase_if(selected_, [&](std::uint32_t id) { return ctx.edit->find(id) == nullptr; });
    }
    // Audio without a note: recomputed when the edit or the analysis changes.
    if (ctx.edit != blocks_edit_ || ctx.status.result != blocks_analysis_) {
        blocks_edit_ = ctx.edit;
        blocks_analysis_ = ctx.status.result;
        blocks_.clear();
        if (ctx.edit != nullptr && ctx.contour() != nullptr) {
            blocks_ = tune::unpitched_blocks(*ctx.contour(), *ctx.edit);
        }
    }
    ctx.blocks = blocks_;
    update_detection(ctx);

    // Derived data: waveform peaks and the edited pitch curve.
    if (peaks_.buffer != ctx.clip.audio_buffer) {
        const core::AudioClipBuffer& b = *ctx.clip.audio_buffer;
        peaks_.buffer = ctx.clip.audio_buffer;
        peaks_.blocks.assign(b.frame_count() / kPeakBlock + 1, 0.0F);
        peaks_.highest = 0.05F;
        for (std::size_t i = 0; i < b.frame_count(); ++i) {
            const float v = std::max(std::fabs(b.samples_l[i]), std::fabs(b.samples_r[i]));
            float& block = peaks_.blocks[i / kPeakBlock];
            block = std::max(block, v);
            peaks_.highest = std::max(peaks_.highest, v);
        }
    }
    if (ctx.edit != curve_edit_ || ctx.status.result != curve_analysis_ ||
        ctx.map.transpose_semitones != curve_transpose_) {
        curve_edit_ = ctx.edit;
        curve_analysis_ = ctx.status.result;
        curve_transpose_ = ctx.map.transpose_semitones;
        curve_.clear();
        if (ctx.edit != nullptr && ctx.contour() != nullptr) {
            curve_ = tune::edit_frames(*ctx.contour(), *ctx.edit, ctx.map.transpose_semitones);
        }
    }
    return true;
}

float PitchEditorView::peak_between(double buffer_from_s, double buffer_to_s) const noexcept {
    if (peaks_.buffer == nullptr || peaks_.blocks.empty() || buffer_to_s < 0.0) {
        return 0.0F;
    }
    const double per_block = static_cast<double>(kPeakBlock) / static_cast<double>(peaks_.buffer->sample_rate);
    const double last = static_cast<double>(peaks_.blocks.size() - 1);
    if (buffer_from_s / per_block > last) {
        return 0.0F;
    }
    const auto a = static_cast<std::size_t>(std::clamp(buffer_from_s / per_block, 0.0, last));
    const auto b = static_cast<std::size_t>(std::clamp(buffer_to_s / per_block, static_cast<double>(a), last));
    float peak = 0.0F;
    for (std::size_t i = a; i <= b; ++i) {
        peak = std::max(peak, peaks_.blocks[i]);
    }
    return peak / peaks_.highest;
}

// ---------------------------------------------------------------------------------------------
// Coordinates, selection, hit testing
// ---------------------------------------------------------------------------------------------

float PitchEditorView::x_of_t(const Layout& l, double t) const noexcept {
    return l.grid.x0 + static_cast<float>(std::clamp((t - view_.t0) / view_.spp, -1.0e6, 1.0e6));
}

double PitchEditorView::t_of_x(const Layout& l, float x) const noexcept {
    return view_.t0 + static_cast<double>(x - l.grid.x0) * view_.spp;
}

float PitchEditorView::y_of_midi(const Layout& l, double midi) const noexcept {
    return l.grid.y0 + static_cast<float>(std::clamp((view_.top - midi) * view_.row, -1.0e6, 1.0e6));
}

double PitchEditorView::midi_of_y(const Layout& l, float y) const noexcept {
    return view_.top - static_cast<double>(y - l.grid.y0) / view_.row;
}

float PitchEditorView::x_of_source(const Context& ctx, const Layout& l, double source_s) const noexcept {
    return x_of_t(l, (source_s - ctx.map.offset_s) / ctx.map.rate);
}

double PitchEditorView::source_of_x(const Context& ctx, const Layout& l, float x) const noexcept {
    return ctx.map.offset_s + t_of_x(l, x) * ctx.map.rate;
}

float PitchEditorView::blob_half_height(const Layout& l) const noexcept {
    return std::clamp(static_cast<float>(view_.row) * 0.78F, 7.0F * l.scale, 30.0F * l.scale);
}

bool PitchEditorView::is_selected(std::uint32_t note_id) const noexcept {
    return std::find(selected_.begin(), selected_.end(), note_id) != selected_.end();
}

void PitchEditorView::select_only(std::uint32_t note_id) {
    selected_.assign(1, note_id);
}

void PitchEditorView::toggle_selected(std::uint32_t note_id) {
    if (std::erase(selected_, note_id) == 0) {
        selected_.push_back(note_id);
    }
}

std::optional<ImVec4> PitchEditorView::note_screen_rect(std::uint32_t note_id) const {
    for (const auto& [id, rect] : note_rects_) {
        if (id == note_id) {
            return rect;
        }
    }
    return std::nullopt;
}

std::uint32_t PitchEditorView::hit_note(const Context& ctx, const Layout& l, ImVec2 mouse, int& part) const {
    part = 0;
    if (ctx.edit == nullptr || !l.grid.contains(mouse)) {
        return 0;
    }
    const float half = std::max(blob_half_height(l), 8.0F * l.scale);
    const float slack = 3.0F * l.scale;
    std::uint32_t best = 0;
    float best_score = 1e9F;
    for (const tune::EditNote& n : ctx.edit->notes) {
        const float x0 = x_of_source(ctx, l, n.start_s);
        const float x1 = x_of_source(ctx, l, n.end_s);
        const float cy = y_of_midi(l, ctx.heard(n));
        if (mouse.x < x0 - slack || mouse.x > x1 + slack || std::fabs(mouse.y - cy) > half + slack) {
            continue;
        }
        const bool inside = mouse.x >= x0 && mouse.x < x1;
        const float score = std::fabs(mouse.y - cy) + (inside ? 0.0F : 1000.0F);
        if (score < best_score) {
            best_score = score;
            best = n.id;
            const float edge = std::min(7.0F * l.scale, (x1 - x0) * 0.25F);
            part = mouse.x < x0 + edge ? -1 : (mouse.x > x1 - edge ? 1 : 0);
        }
    }
    return best;
}

// ---------------------------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------------------------

template <typename Fn>
void PitchEditorView::edit_selected(Context& ctx, const Fn& change) {
    const std::vector<std::uint32_t> ids = selected_;
    (void)bus_.edit_pitch(
        track_id_, clip_id_, ctx.seed, ids.size() > 1 ? "Edit Pitch Notes" : "Edit Pitch Note",
        [&](tune::PitchEdit& edit) {
            for (const std::uint32_t id : ids) {
                if (tune::EditNote* n = edit.find(id)) {
                    change(*n);
                }
            }
            tune::sanitize(edit);
            return true;
        },
        core::CommandBus::PitchGesture::Notes);
}

// ---- Audio without a note, added notes, detection settings ---------------------------------------

int PitchEditorView::hit_block(const Context& ctx, const Layout& l, ImVec2 mouse) const {
    if (ctx.edit == nullptr || !l.grid.contains(mouse)) {
        return -1;
    }
    const float half = std::max(blob_half_height(l), 8.0F * l.scale);
    for (std::size_t i = 0; i < ctx.blocks.size(); ++i) {
        const tune::UnpitchedBlock& b = ctx.blocks[i];
        if (b.stored) {
            continue; // a stored block is a note of the edit (hit_note)
        }
        const float x0 = x_of_source(ctx, l, b.start_s);
        const float x1 = std::max(x0 + 4.0F * l.scale, x_of_source(ctx, l, b.end_s));
        const float cy = y_of_midi(l, ctx.lane_midi(0.5 * (b.start_s + b.end_s)));
        if (mouse.x >= x0 && mouse.x < x1 && std::fabs(mouse.y - cy) <= half) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::uint32_t PitchEditorView::store_block(Context& ctx, int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= ctx.blocks.size() || ctx.contour() == nullptr) {
        return 0;
    }
    const tune::UnpitchedBlock& b = ctx.blocks[static_cast<std::size_t>(index)];
    const std::uint32_t id = bus_.store_unpitched_block(track_id_, clip_id_, ctx.seed, *ctx.contour(),
                                                        0.5 * (b.source_start_s + b.source_end_s),
                                                        core::CommandBus::PitchGesture::Notes);
    if (id != 0) {
        if (const core::ClipModel* clip = bus_.model().find_clip(track_id_, clip_id_); clip != nullptr) {
            ctx.edit = clip->pitch_edit; // this frame goes on with the stored block
            ctx.clip.pitch_edit = clip->pitch_edit;
        }
    }
    return id;
}

void PitchEditorView::add_note_over(Context& ctx, double from_s, double to_s, double heard_midi) {
    if (ctx.contour() == nullptr || ctx.frozen) {
        return;
    }
    const double midi = (snap_ == tune::SnapMode::Off ? heard_midi : std::round(heard_midi)) - ctx.map.transpose_semitones;
    const tune::AddNoteResult r =
        bus_.add_pitch_note(track_id_, clip_id_, ctx.seed, *ctx.contour(), std::min(from_s, to_s),
                            std::max(from_s, to_s), midi);
    if (r.id != 0) {
        selected_ = {r.id};
    }
    set_notice(r.message);
}

void PitchEditorView::convert_selection(Context& ctx) {
    if (ctx.contour() == nullptr || ctx.edit == nullptr) {
        return;
    }
    std::string why;
    for (const std::uint32_t id : selected_) {
        const tune::EditNote* n = ctx.edit->find(id);
        if (n == nullptr || !n->unpitched) {
            continue;
        }
        std::string reason;
        if (!bus_.convert_unpitched_block(track_id_, clip_id_, ctx.seed, *ctx.contour(), id, std::nullopt, &reason)) {
            why = reason;
        }
    }
    set_notice(why);
}

void PitchEditorView::set_notice(std::string text) {
    notice_ = std::move(text);
    notice_since_ = std::chrono::steady_clock::now();
}

void PitchEditorView::update_detection(Context& ctx) {
    if (!pending_detection_.has_value()) {
        return;
    }
    if (*pending_detection_ == ctx.detection) {
        pending_detection_.reset();
        return;
    }
    const audio::TuneStatus s = service_.request(ctx.clip.audio_buffer, ctx.map.buffer_scale, false, *pending_detection_);
    if (s.state == audio::TuneState::Failed || s.state == audio::TuneState::Cancelled) {
        set_notice(s.state == audio::TuneState::Failed ? "The analysis with these settings failed: " + s.error
                                                       : std::string("Analysis cancelled: the settings were not changed."));
        pending_detection_.reset();
        return;
    }
    if (s.state != audio::TuneState::Ready || s.result == nullptr || confirm_open_) {
        return;
    }
    tune::RebaseResult r;
    if (ctx.clip.pitch_edit != nullptr) {
        r = tune::rebase_edit(*ctx.clip.pitch_edit, *s.result->seed);
    } else {
        r.edit = *s.result->seed;
    }
    if (r.lost.empty()) {
        apply_detection(ctx, r);
        return;
    }
    confirm_ = std::move(r);
    confirm_open_ = true; // never discard edits silently: ask first
}

void PitchEditorView::apply_detection(Context& ctx, const tune::RebaseResult& result) {
    const std::size_t before = ctx.edit != nullptr ? ctx.edit->notes.size() : 0;
    if (ctx.frozen) {
        set_notice("The track is frozen: unfreeze it to change the detection.");
    } else if (bus_.set_pitch_detection(track_id_, clip_id_, std::make_shared<const tune::PitchEdit>(result.edit))) {
        char text[160];
        std::snprintf(text, sizeof text, "%s detection: %zu notes (were %zu)%s",
                      tune::detection_preset_name(tune::preset_of(result.edit.detection)), result.edit.notes.size(),
                      before, result.kept > 0 ? ", your edits were kept" : "");
        set_notice(text);
        selected_.clear();
    }
    pending_detection_.reset();
    confirm_open_ = false;
}

void PitchEditorView::draw_detection_confirm(Context& ctx) {
    if (confirm_open_ && !ImGui::IsPopupOpen("Change note detection?")) {
        ImGui::OpenPopup("Change note detection?");
    }
    if (!ImGui::BeginPopupModal("Change note detection?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ImGui::TextUnformatted("With these settings some of your edits have no matching note any more.");
    ImGui::Text("Kept: %zu edited notes.   Lost: %zu.", confirm_.kept, confirm_.lost.size());
    if (ctx.edit != nullptr) {
        std::string list;
        for (std::size_t i = 0; i < confirm_.lost.size() && i < 12; ++i) {
            if (const tune::EditNote* n = ctx.edit->find(confirm_.lost[i]); n != nullptr) {
                char item[64];
                std::snprintf(item, sizeof item, "%s%s at %.2f s", list.empty() ? "" : ", ",
                              n->unpitched ? "block" : tune::note_name(ctx.heard(*n)).c_str(),
                              (n->start_s - ctx.map.offset_s) / ctx.map.rate);
                list += item;
            }
        }
        if (confirm_.lost.size() > 12) {
            list += ", ...";
        }
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0F);
        ImGui::TextDisabled("Lost: %s", list.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
    if (ImGui::Button("Apply and lose them")) {
        apply_detection(ctx, confirm_);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Keep the current notes") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        pending_detection_.reset();
        confirm_open_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void PitchEditorView::draw_detection_popup(Context& ctx) {
    if (!ImGui::BeginPopup("##detection")) {
        return;
    }
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const tune::DetectionSettings& shown = pending_detection_.value_or(ctx.detection);
    ImGui::TextUnformatted("Note detection of this clip");
    ImGui::TextDisabled("Changing it analyses the clip again; your edits are kept where the notes still match.");
    ImGui::Spacing();
    {
        static const char* const kNames[] = {"Strict", "Normal", "Sensitive"};
        static const char* const kTips[] = {tune::detection_preset_help(tune::DetectionPreset::Strict),
                                            tune::detection_preset_help(tune::DetectionPreset::Normal),
                                            tune::detection_preset_help(tune::DetectionPreset::Sensitive)};
        const tune::DetectionPreset current = tune::preset_of(shown);
        int value = current == tune::DetectionPreset::Custom ? -1 : static_cast<int>(current);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Sensitivity");
        ImGui::SameLine(0.0F, 6.0F * scale);
        if (segmented("sensitivity", kNames, kTips, 3, value) && value >= 0 && !ctx.frozen) {
            advanced_ = tune::detection_preset(static_cast<tune::DetectionPreset>(value));
            request_detection(advanced_);
        }
        if (current == tune::DetectionPreset::Custom) {
            ImGui::SameLine(0.0F, 8.0F * scale);
            ImGui::TextDisabled("(custom)");
        }
    }
    if (ImGui::IsWindowAppearing()) {
        advanced_ = shown;
    }
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Advanced", advanced_open_ ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
        advanced_open_ = true;
        struct Row {
            const char* label;
            float* value;
            int field;
            const char* format;
            const char* tip;
        };
        const Row rows[] = {
            {"Minimum note length", &advanced_.min_note_seconds, 0, "%.3f s",
             "Shorter pitched stretches are not notes. Lower it for short words (they are often only 30-60 ms "
             "of clear pitch)."},
            {"Voiced / unvoiced bias", &advanced_.unvoiced_bias, 1, "%.3f",
             "How readily audio counts as sung. Above 1: less (fewer false notes on breaths and noise). "
             "Below 1: more; it starts to matter below about 0.05 (half-spoken and breathy words)."},
            {"Minimum level", &advanced_.min_level_db, 2, "%.0f dBFS", "Quieter audio never becomes a note."},
            {"Split at", &advanced_.split_cents, 3, "%.0f cents", "A pitch step this large starts a new note."},
            {"Merge below", &advanced_.merge_cents, 4, "%.0f cents",
             "Neighbouring parts closer than this in pitch are one note."},
            {"Edge extension", &advanced_.edge_extend_seconds, 5, "%.3f s",
             "How far a note reaches into the quieter audio around it (consonants, breath before a word)."},
            {"Edge level range", &advanced_.edge_level_db, 6, "%.0f dB",
             "... while that audio stays within this many dB of the note."},
        };
        for (const Row& r : rows) {
            const tune::DetectionRange range = tune::detection_range(r.field);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.0F);
            const ImGuiSliderFlags flags = r.field == 1 ? ImGuiSliderFlags_Logarithmic : ImGuiSliderFlags_None;
            ImGui::SliderFloat(r.label, r.value, range.min, range.max, r.format, flags | ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip("%s", r.tip);
        }
        advanced_ = tune::clamp(advanced_);
        ImGui::BeginDisabled(ctx.frozen || advanced_ == ctx.detection);
        if (ImGui::Button("Analyse with these settings")) {
            request_detection(advanced_);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Reset")) {
            advanced_ = tune::DetectionSettings{};
        }
        ImGui::SetItemTooltip("Back to Normal (the detection Baccan Tune always used); press Analyse to apply.");
    }
    if (pending_detection_.has_value()) {
        const audio::TuneStatus s = service_.status(ctx.clip.audio_buffer, ctx.map.buffer_scale, *pending_detection_);
        ImGui::Spacing();
        ImGui::ProgressBar(s.progress, ImVec2(ImGui::GetFontSize() * 14.0F, 0.0F), "Analysing...");
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            (void)service_.cancel(ctx.clip.audio_buffer, ctx.map.buffer_scale, *pending_detection_);
            pending_detection_.reset();
        }
    }
    ImGui::EndPopup();
}

void PitchEditorView::split_at(Context& ctx, std::uint32_t note_id, double source_s) {
    const std::uint32_t created =
        bus_.split_pitch_note(track_id_, clip_id_, ctx.seed, note_id, source_s, ctx.contour());
    if (created != 0) {
        selected_ = {created};
    }
}

void PitchEditorView::split_at_playhead(Context& ctx) {
    if (ctx.edit == nullptr) {
        return;
    }
    const double source = ctx.map.offset_s + playhead_t(ctx) * ctx.map.rate;
    for (const tune::EditNote& n : ctx.edit->notes) {
        if (source > n.start_s && source < n.end_s) {
            split_at(ctx, n.id, source);
            return;
        }
    }
    if (hover_note_ != 0 && hover_source_s_ >= 0.0) {
        split_at(ctx, hover_note_, hover_source_s_);
    }
}

void PitchEditorView::merge_selection(Context& ctx) {
    if (selected_.size() < 2) {
        return;
    }
    const std::uint32_t kept = bus_.merge_pitch_notes(track_id_, clip_id_, ctx.seed, selected_, ctx.contour());
    if (kept != 0) {
        selected_ = {kept};
    }
}

void PitchEditorView::correct_selection(Context& ctx, float amount) {
    (void)bus_.correct_pitch(track_id_, clip_id_, ctx.seed, selected_, amount);
}

void PitchEditorView::draw_style_items(Context& ctx) {
    for (int i = 0; i < tune::kStyleCount; ++i) {
        const auto style = static_cast<tune::Style>(i);
        if (style == tune::Style::Gentle || style == tune::Style::Deeper) {
            ImGui::Separator();
        }
        if (ImGui::MenuItem(tune::style_name(style), nullptr, false, !ctx.frozen)) {
            apply_style(ctx, style);
        }
        ImGui::SetItemTooltip("%s", tune::style_help(style));
    }
}

void PitchEditorView::apply_style(Context& ctx, tune::Style style) {
    std::vector<std::uint32_t> ids = selected_;
    if (ids.empty() && ctx.edit != nullptr) {
        for (const tune::EditNote& n : ctx.edit->notes) {
            if (ctx.in_clip(n)) {
                ids.push_back(n.id);
            }
        }
    }
    if (ids.empty()) {
        return;
    }
    const double transpose = ctx.map.transpose_semitones;
    bus_.break_coalescing();
    (void)bus_.edit_pitch(track_id_, clip_id_, ctx.seed, std::string("Pitch Style: ") + tune::style_name(style),
                          [&](tune::PitchEdit& edit) { return tune::apply_style(edit, ids, style, transpose); });
}

void PitchEditorView::reset_selection(Context& ctx) {
    (void)ctx;
    if (!selected_.empty()) {
        (void)bus_.reset_pitch_notes(track_id_, clip_id_, selected_);
    }
}

void PitchEditorView::transpose_selection(Context& ctx, int steps, bool cents) {
    if (selected_.empty() || ctx.edit == nullptr) {
        return;
    }
    const double transpose = ctx.map.transpose_semitones;
    const tune::SnapMode snap = snap_;
    const std::vector<std::uint32_t> ids = selected_;
    (void)bus_.edit_pitch(track_id_, clip_id_, ctx.seed, "Transpose Pitch Notes", [&](tune::PitchEdit& edit) {
        for (const std::uint32_t id : ids) {
            tune::EditNote* n = edit.find(id);
            if (n == nullptr) {
                continue;
            }
            const double heard = tune::target_midi(*n, edit.scale, transpose) + transpose;
            double next = heard + (cents ? steps * 0.1 : steps);
            if (!cents && snap == tune::SnapMode::Semitone) {
                next = static_cast<double>(std::lround(heard) + steps);
            } else if (!cents && snap == tune::SnapMode::Scale) {
                next = static_cast<double>(edit.scale.step(heard, steps));
            }
            tune::set_target_midi(*n, std::clamp(next, 0.0, 127.0) - transpose);
        }
        return true;
    });
}

void PitchEditorView::nudge_selection(Context& ctx, double seconds) {
    if (selected_.empty()) {
        return;
    }
    const std::vector<std::uint32_t> ids = selected_;
    (void)bus_.edit_pitch(track_id_, clip_id_, ctx.seed, "Nudge Pitch Notes", [&](tune::PitchEdit& edit) {
        return tune::move_notes(edit, ids, seconds);
    });
}

void PitchEditorView::select_neighbour(Context& ctx, int direction) {
    if (ctx.edit == nullptr || ctx.edit->notes.empty()) {
        return;
    }
    std::vector<std::uint32_t> visible;
    for (const tune::EditNote& n : ctx.edit->notes) {
        if (ctx.in_clip(n)) {
            visible.push_back(n.id);
        }
    }
    if (visible.empty()) {
        return;
    }
    std::ptrdiff_t at = direction > 0 ? -1 : static_cast<std::ptrdiff_t>(visible.size());
    for (std::size_t i = 0; i < visible.size(); ++i) {
        if (is_selected(visible[i])) {
            at = static_cast<std::ptrdiff_t>(i);
            if (direction < 0) {
                break;
            }
        }
    }
    const auto next = std::clamp<std::ptrdiff_t>(at + direction, 0, static_cast<std::ptrdiff_t>(visible.size()) - 1);
    select_only(visible[static_cast<std::size_t>(next)]);
    // Keep the note on screen.
    if (const tune::EditNote* n = ctx.edit->find(selected_.front())) {
        const double a = (n->start_s - ctx.map.offset_s) / ctx.map.rate;
        const double b = (n->end_s - ctx.map.offset_s) / ctx.map.rate;
        const double span = static_cast<double>(ImGui::GetWindowWidth()) * goal_.spp * 0.65;
        if (a < goal_.t0 || b > goal_.t0 + span) {
            goal_.t0 = a - span * 0.2;
            zoom_x_anchored_ = false;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Playback (the edited audio: the timeline and the solo preview play the clip's live render)
// ---------------------------------------------------------------------------------------------

void PitchEditorView::play_in_mix(const Context& ctx) {
    stop_playback();
    double from = 0.0;
    if (ctx.edit != nullptr && !selected_.empty()) {
        double first = ctx.length_s;
        for (const std::uint32_t id : selected_) {
            if (const tune::EditNote* n = ctx.edit->find(id)) {
                first = std::min(first, (n->start_s - ctx.map.offset_s) / ctx.map.rate);
            }
        }
        from = std::clamp(first - 0.15, 0.0, ctx.length_s);
    }
    const double beat = ctx.tempo.beat_at_seconds(ctx.map.clip_start_s + from);
    engine_.seek_to_beat(beat);
    engine_.submit_command(audio::EngineCommand::make_play(true));
    own_transport_ = true;
    own_transport_seen_ = false;
    own_transport_since_ = std::chrono::steady_clock::now();
}

void PitchEditorView::play_solo(const Context& ctx, double from_t, double to_t) {
    stop_playback();
    const core::AudioClipBuffer& src = *ctx.clip.audio_buffer;
    from_t = std::clamp(from_t, 0.0, ctx.length_s);
    to_t = std::clamp(to_t, from_t, ctx.length_s);
    const auto frame_at = [&](double t) {
        const double buffer_s = (ctx.map.offset_s + t * ctx.map.rate) / ctx.map.buffer_scale;
        return static_cast<std::size_t>(std::clamp(buffer_s * src.sample_rate, 0.0,
                                                   static_cast<double>(src.frame_count())));
    };
    const std::size_t a = frame_at(from_t);
    const std::size_t b = frame_at(to_t);
    if (b <= a + 16) {
        return;
    }
    // Through the clip's live render, so what is heard follows the edits, also during the preview.
    const std::shared_ptr<audio::TuneSlot> slot =
        renderer_ != nullptr ? renderer_->bind(track_id_, ctx.clip, ctx.tempo, std::nullopt, true) : nullptr;
    engine_.submit_command(audio::EngineCommand::make_play(false));
    // A varispeed clip is read faster, as on the timeline.
    engine_.start_clip_audition(ctx.clip.audio_buffer, slot, a, b, ctx.map.rate / ctx.map.buffer_scale,
                                std::pow(10.0F, ctx.clip.gain_db / 20.0F));
    solo_ = true;
    solo_from_t_ = from_t;
    solo_length_s_ = to_t - from_t;
    solo_since_ = std::chrono::steady_clock::now();
}

void PitchEditorView::hear_selection(const Context& ctx) {
    if (ctx.edit == nullptr || selected_.empty()) {
        play_solo(ctx, 0.0, ctx.length_s);
        return;
    }
    double a = 1e18;
    double b = -1e18;
    for (const std::uint32_t id : selected_) {
        if (const tune::EditNote* n = ctx.edit->find(id)) {
            a = std::min(a, n->start_s);
            b = std::max(b, n->end_s);
        }
    }
    if (b > a) {
        play_solo(ctx, (a - ctx.map.offset_s) / ctx.map.rate, (b - ctx.map.offset_s) / ctx.map.rate);
    }
}

void PitchEditorView::update_preview(const Context& ctx) {
    if (preview_note_ == 0U) {
        return;
    }
    const tune::EditNote* note = ctx.edit != nullptr ? ctx.edit->find(preview_note_) : nullptr;
    if (preview_mode_ == PreviewMode::Off || note == nullptr) {
        preview_note_ = 0;
        return;
    }
    // Not faster than the ear can follow; the last position is always heard.
    const auto now = std::chrono::steady_clock::now();
    if (now - preview_since_ < std::chrono::milliseconds(90)) {
        return;
    }
    preview_note_ = 0;
    preview_since_ = now;
    preview_pitch_ = ctx.heard(*note);
    if (preview_mode_ == PreviewMode::Tone) {
        solo_ = false; // the tone takes the solo preview's place; the transport is left alone
        engine_.start_audition(reference_tone(preview_pitch_), 1.0F);
        return;
    }
    // The voice itself, through the live render. While the song plays the mix already says it all.
    if (engine_.transport().is_playing()) {
        return;
    }
    const double from = (note->start_s - ctx.map.offset_s) / ctx.map.rate;
    const double to = (note->end_s - ctx.map.offset_s) / ctx.map.rate;
    play_solo(ctx, from, std::min(to, from + 0.8));
}

void PitchEditorView::stop_playback() {
    if (solo_) {
        engine_.stop_audition();
        solo_ = false;
    }
    if (own_transport_) {
        engine_.submit_command(audio::EngineCommand::make_play(false));
        own_transport_ = false;
    }
}

void PitchEditorView::update_playback(const Context& ctx) {
    const auto now = std::chrono::steady_clock::now();
    if (solo_) {
        const double elapsed = std::chrono::duration<double>(now - solo_since_).count();
        if (elapsed > solo_length_s_ + 0.15 || (elapsed > 0.2 && !engine_.is_auditioning())) {
            solo_ = false;
        }
    }
    if (own_transport_) {
        const double t = ctx.tempo.seconds_at(engine_.transport().beat_position()) - ctx.map.clip_start_s;
        if (engine_.transport().is_playing()) {
            // Stop at the end of the clip, once the seek has taken effect.
            if (t >= -0.25 && t < ctx.length_s) {
                own_transport_seen_ = true;
            } else if (own_transport_seen_ && t >= ctx.length_s) {
                engine_.submit_command(audio::EngineCommand::make_play(false));
                own_transport_ = false;
            }
        } else if (own_transport_seen_ || now - own_transport_since_ > std::chrono::milliseconds(700)) {
            own_transport_ = false; // stopped from elsewhere
        }
    }
}

double PitchEditorView::playhead_t(const Context& ctx) const {
    if (solo_) {
        const double elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - solo_since_).count();
        return solo_from_t_ + std::min(elapsed, solo_length_s_);
    }
    return ctx.tempo.seconds_at(engine_.transport().beat_position()) - ctx.map.clip_start_s;
}

// ---------------------------------------------------------------------------------------------
// View: fit, zoom, scroll, follow
// ---------------------------------------------------------------------------------------------

void PitchEditorView::fit_view(const Context& ctx, const Layout& l, bool animate) {
    const double width = std::max(50.0, static_cast<double>(l.grid.w()));
    const double height = std::max(50.0, static_cast<double>(l.grid.h()));
    double lo = 200.0;
    double hi = -1.0;
    if (ctx.edit != nullptr) {
        for (const tune::EditNote& n : ctx.edit->notes) {
            if (ctx.in_clip(n)) {
                const double heard = ctx.heard(n);
                const double detected = n.detected_midi + ctx.map.transpose_semitones;
                lo = std::min({lo, heard, detected});
                hi = std::max({hi, heard, detected});
            }
        }
    }
    if (hi < lo) {
        lo = 55.0;
        hi = 67.0;
    }
    View fit;
    fit.spp = ctx.length_s * 1.03 / width;
    fit.t0 = -ctx.length_s * 0.015;
    const double rows = std::max(12.0, hi - lo + 4.5);
    fit.row = std::clamp(height / rows, 6.0 * l.scale, 34.0 * l.scale);
    fit.top = 0.5 * (lo + hi) + 0.5 * height / fit.row;
    goal_ = fit;
    zoom_x_anchored_ = false;
    zoom_y_anchored_ = false;
    if (!animate) {
        view_ = fit;
    }
}

void PitchEditorView::animate_view(const Context& ctx, const Layout& l) {
    const double width = std::max(50.0, static_cast<double>(l.grid.w()));
    const double height = std::max(50.0, static_cast<double>(l.grid.h()));
    const double min_spp = 0.0002;
    const double max_spp = std::max(min_spp * 2.0, ctx.length_s * 1.25 / width);
    const auto clamp_view = [&](View& v) {
        v.spp = std::clamp(v.spp, min_spp, max_spp);
        v.row = std::clamp(v.row, 5.0 * l.scale, 64.0 * l.scale);
        const double margin = width * v.spp * 0.4;
        v.t0 = std::clamp(v.t0, -margin,
                          std::max({-margin, -ctx.length_s * 0.015, ctx.length_s - width * v.spp + margin}));
        v.top = std::clamp(v.top, std::min(127.5, height / v.row - 0.5), 127.5);
    };
    clamp_view(goal_);
    const double k = 1.0 - std::exp(-static_cast<double>(ImGui::GetIO().DeltaTime) * 20.0);
    const auto approach = [k](double from, double to, double eps) {
        return std::fabs(to - from) < eps ? to : from + (to - from) * k;
    };
    // While zooming, the point under the mouse stays put and the origin follows the scale.
    if (zoom_x_anchored_) {
        view_.spp = std::exp(approach(std::log(view_.spp), std::log(goal_.spp), 1e-3));
        view_.t0 = anchor_t_ - static_cast<double>(anchor_px_) * view_.spp;
        if (std::fabs(view_.spp - goal_.spp) < goal_.spp * 1e-3) {
            view_.spp = goal_.spp;
            view_.t0 = anchor_t_ - static_cast<double>(anchor_px_) * view_.spp;
            goal_.t0 = view_.t0;
            zoom_x_anchored_ = false;
        }
    } else {
        view_.spp = approach(view_.spp, goal_.spp, goal_.spp * 1e-3);
        view_.t0 = approach(view_.t0, goal_.t0, view_.spp * 0.3);
    }
    if (zoom_y_anchored_) {
        view_.row = approach(view_.row, goal_.row, 0.02);
        view_.top = anchor_midi_ + static_cast<double>(anchor_py_) / view_.row;
        if (view_.row == goal_.row) {
            goal_.top = view_.top;
            zoom_y_anchored_ = false;
        }
    } else {
        view_.row = approach(view_.row, goal_.row, 0.02);
        view_.top = approach(view_.top, goal_.top, 0.01);
    }
    clamp_view(view_);
}

void PitchEditorView::follow_playhead(const Context& ctx, const Layout& l) {
    if (!follow_ || drag_ != Drag::None || (!solo_ && !engine_.transport().is_playing())) {
        return;
    }
    const double t = playhead_t(ctx);
    if (t < 0.0 || t > ctx.length_s) {
        return;
    }
    const double visible = static_cast<double>(l.grid.w()) * goal_.spp;
    if (t > goal_.t0 + visible * 0.9 || t < goal_.t0) {
        goal_.t0 = t - visible * 0.1;
        zoom_x_anchored_ = false;
    }
}

void PitchEditorView::reveal_selection(const Context& ctx, const Layout& l) {
    double t_lo = 1e18;
    double t_hi = -1e18;
    double lo = 1e18;
    double hi = -1e18;
    for (const std::uint32_t id : selected_) {
        if (const tune::EditNote* n = ctx.edit->find(id)) {
            t_lo = std::min(t_lo, (n->start_s - ctx.map.offset_s) / ctx.map.rate);
            t_hi = std::max(t_hi, (n->end_s - ctx.map.offset_s) / ctx.map.rate);
            lo = std::min(lo, ctx.heard(*n));
            hi = std::max(hi, ctx.heard(*n));
        }
    }
    if (hi < lo) {
        return;
    }
    const double visible_s = static_cast<double>(l.grid.w()) * goal_.spp;
    if (t_lo < goal_.t0 || t_hi > goal_.t0 + visible_s) {
        goal_.t0 = 0.5 * (t_lo + t_hi) - 0.5 * visible_s;
        zoom_x_anchored_ = false;
    }
    const double rows = static_cast<double>(l.grid.h()) / goal_.row;
    // Two rows above for the label, one below.
    if (hi + 2.0 > goal_.top) {
        goal_.top = hi + 2.0;
        zoom_y_anchored_ = false;
    } else if (lo - 1.0 < goal_.top - rows) {
        goal_.top = std::min(hi + 2.0, lo - 1.0 + rows);
        zoom_y_anchored_ = false;
    }
}

void PitchEditorView::handle_view_input(const Context& ctx, const Layout& l) {
    (void)ctx;
    const ImGuiIO& io = ImGui::GetIO();
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
        return;
    }
    const ImVec2 m = io.MousePos;
    const bool zoom_y = io.KeyAlt || (io.KeyCtrl && io.KeyShift) || (io.KeyCtrl && l.keys.contains(m));
    if (io.MouseWheel != 0.0F) {
        const double wheel = io.MouseWheel;
        if (zoom_y) {
            anchor_py_ = std::clamp(m.y - l.grid.y0, 0.0F, l.grid.h());
            anchor_midi_ = view_.top - static_cast<double>(anchor_py_) / view_.row;
            goal_.row = std::clamp(goal_.row * std::pow(1.18, wheel), 5.0 * l.scale, 64.0 * l.scale);
            zoom_y_anchored_ = true;
        } else if (io.KeyCtrl) {
            anchor_px_ = std::clamp(m.x - l.grid.x0, 0.0F, l.grid.w());
            anchor_t_ = view_.t0 + static_cast<double>(anchor_px_) * view_.spp;
            goal_.spp = std::max(0.0002, goal_.spp * std::pow(0.82, wheel));
            zoom_x_anchored_ = true;
        } else if (io.KeyShift || l.overview.contains(m) || l.ruler.contains(m) || l.wave.contains(m)) {
            goal_.t0 -= wheel * 70.0 * goal_.spp;
            zoom_x_anchored_ = false;
        } else {
            goal_.top += wheel * 2.0;
            zoom_y_anchored_ = false;
        }
    }
    if (io.MouseWheelH != 0.0F) {
        goal_.t0 -= static_cast<double>(io.MouseWheelH) * 70.0 * goal_.spp;
        zoom_x_anchored_ = false;
    }
}

// ---------------------------------------------------------------------------------------------
// Mouse editing
// ---------------------------------------------------------------------------------------------

void PitchEditorView::begin_drag(Context& ctx, const Layout& l, Drag mode, std::uint32_t note_id) {
    (void)l;
    drag_ = mode;
    drag_base_ = ctx.edit;
    drag_note_ = note_id;
    drag_from_ = ImGui::GetIO().MousePos;
    drag_started_ = false;
    drag_changed_ = false;
    drag_view_ = view_;
    last_seek_s_ = -1.0;
    bus_.break_coalescing();
    // Taking hold of a note in pitch plays it, as a reference for where it goes.
    preview_pitch_ = -1000.0;
    preview_note_ = mode == Drag::PitchMove ? note_id : 0U;
}

void PitchEditorView::end_drag() {
    if (drag_ == Drag::None) {
        return;
    }
    // A plain click on one note of a multi-selection selects just that note.
    const bool note_drag = drag_ == Drag::PitchMove || drag_ == Drag::TimeMove || drag_ == Drag::StartEdge ||
                           drag_ == Drag::EndEdge || drag_ == Drag::BoundaryStart || drag_ == Drag::BoundaryEnd;
    if (note_drag && !drag_started_ && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift) {
        select_only(drag_note_);
    }
    bus_.break_coalescing();
    drag_ = Drag::None;
    drag_base_.reset();
}

void PitchEditorView::cancel_drag() {
    preview_note_ = 0;
    if (drag_changed_) {
        (void)bus_.undo();
    }
    drag_started_ = true; // no click action
    end_drag();
}

void PitchEditorView::update_drag(Context& ctx, const Layout& l) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 m = io.MousePos;
    const float dx = m.x - drag_from_.x;
    const float dy = m.y - drag_from_.y;
    if (!drag_started_ && (std::fabs(dx) > kDragThreshold * l.scale || std::fabs(dy) > kDragThreshold * l.scale)) {
        drag_started_ = true;
    }
    if (drag_ == Drag::Seek) {
        const double t = std::max(-ctx.map.clip_start_s, t_of_x(l, m.x));
        if (std::fabs(t - last_seek_s_) > 1e-4) {
            last_seek_s_ = t;
            const double beat = ctx.tempo.beat_at_seconds(ctx.map.clip_start_s + t);
            engine_.seek_to_beat(beat);
        }
        return;
    }
    if (drag_ == Drag::Overview) {
        const double t = static_cast<double>((m.x - l.overview.x0) / l.overview.w()) * ctx.length_s;
        const double width = static_cast<double>(l.grid.w());
        const double right = view_.t0 + width * view_.spp;
        if (overview_mode_ < 0) {
            const double left = std::min(t, right - width * 0.0002);
            view_.spp = (right - left) / width;
            view_.t0 = left;
        } else if (overview_mode_ > 0) {
            view_.spp = std::max(0.0002, (t - view_.t0) / width);
        } else {
            view_.t0 = t - overview_grab_;
        }
        goal_.t0 = view_.t0;
        goal_.spp = view_.spp;
        zoom_x_anchored_ = false;
        return;
    }
    if (drag_ == Drag::Pan) {
        view_.t0 = drag_view_.t0 - static_cast<double>(dx) * view_.spp;
        view_.top = drag_view_.top + static_cast<double>(dy) / view_.row;
        goal_.t0 = view_.t0;
        goal_.top = view_.top;
        zoom_x_anchored_ = false;
        zoom_y_anchored_ = false;
        return;
    }
    if (drag_ == Drag::Marquee) {
        if (ctx.edit == nullptr || !drag_started_) {
            return;
        }
        const double t1 = t_of_x(l, m.x);
        const double midi1 = midi_of_y(l, m.y);
        const double ta = std::min(marquee_t_, t1);
        const double tb = std::max(marquee_t_, t1);
        const double lo = std::min(marquee_midi_, midi1);
        const double hi = std::max(marquee_midi_, midi1);
        selected_ = marquee_base_;
        for (const tune::EditNote& n : ctx.edit->notes) {
            const double a = (n.start_s - ctx.map.offset_s) / ctx.map.rate;
            const double b = (n.end_s - ctx.map.offset_s) / ctx.map.rate;
            const double p = ctx.heard(n);
            if (b > ta && a < tb && p + 0.5 > lo && p - 0.5 < hi && !is_selected(n.id)) {
                selected_.push_back(n.id);
            }
        }
        return;
    }
    if (drag_ == Drag::AddSpan) {
        return; // drawn by draw_unpitched, added on release
    }
    if (!drag_started_ || drag_base_ == nullptr) {
        return;
    }
    const tune::PitchEdit& base = *drag_base_;
    const tune::EditNote* anchor = base.find(drag_note_);
    if (anchor == nullptr) {
        return;
    }
    const bool free = io.KeyAlt || io.KeyShift;
    tune::PitchEdit next = base;
    // Time snapping: a quarter of a beat when zoomed out, finer when zoomed in.
    const auto snap_time = [&](double source_s) {
        if (snap_ == tune::SnapMode::Off || free) {
            return source_s;
        }
        const double beat = ctx.map.beat_at_source(ctx.tempo, source_s);
        const double px_per_beat = 60.0 / ctx.tempo.bpm_at(beat) / view_.spp;
        const double grid = px_per_beat > 240.0 ? 0.0625 : (px_per_beat > 90.0 ? 0.125 : 0.25);
        const double snapped = ctx.map.source_at_beat(ctx.tempo, std::round(beat / grid) * grid);
        // Only near a grid line, so notes can still be placed freely.
        return std::fabs(snapped - source_s) / ctx.map.rate / view_.spp < 8.0 * l.scale ? snapped : source_s;
    };
    if (drag_ == Drag::PitchMove) {
        double delta = static_cast<double>(-dy) / view_.row;
        if (io.KeyShift) {
            delta *= 0.2; // fine
        }
        std::vector<tune::EditNote> originals;
        for (const tune::EditNote& n : base.notes) {
            if (n.id == drag_note_ || is_selected(n.id)) {
                originals.push_back(n);
            }
        }
        for (const tune::EditNote& n : tune::drag_pitch(originals, drag_note_, delta,
                                                        free ? tune::SnapMode::Off : snap_, base.scale,
                                                        ctx.map.transpose_semitones)) {
            if (tune::EditNote* dst = next.find(n.id)) {
                *dst = n;
            }
        }
        if (const tune::EditNote* moved = next.find(drag_note_); moved != nullptr) {
            // A new pitch: every step when snapping, every quarter tone when dragging freely.
            const double heard = tune::target_midi(*moved, base.scale, ctx.map.transpose_semitones) +
                                 ctx.map.transpose_semitones;
            if (std::fabs(heard - preview_pitch_) >= (free || snap_ == tune::SnapMode::Off ? 0.5 : 0.01)) {
                preview_note_ = drag_note_;
            }
        }
    } else if (drag_ == Drag::TimeMove) {
        std::vector<std::uint32_t> ids = selected_;
        if (!is_selected(drag_note_)) {
            ids.push_back(drag_note_);
        }
        double delta = static_cast<double>(dx) * view_.spp * ctx.map.rate;
        delta = snap_time(anchor->start_s + delta) - anchor->start_s;
        // Notes that play inside the clip stay inside it.
        for (const std::uint32_t id : ids) {
            if (const tune::EditNote* n = base.find(id)) {
                delta = std::clamp(delta, std::min(0.0, ctx.map.window_start() - n->start_s),
                                   std::max(0.0, ctx.map.window_end() - n->end_s));
            }
        }
        (void)tune::move_notes(next, ids, delta);
    } else if (drag_ == Drag::BoundaryStart || drag_ == Drag::BoundaryEnd) {
        // The note takes in or gives back the audio next to it: nothing is stretched.
        const bool at_start = drag_ == Drag::BoundaryStart;
        const double from = at_start ? anchor->start_s : anchor->end_s;
        double target = from + static_cast<double>(dx) * view_.spp * ctx.map.rate;
        target = std::clamp(target, std::min(from, ctx.map.window_start()), std::max(from, ctx.map.window_end()));
        (void)tune::set_note_boundary(next, drag_note_, at_start ? tune::NoteEdge::Start : tune::NoteEdge::End,
                                      target, ctx.contour());
    } else {
        const bool at_start = drag_ == Drag::StartEdge;
        const double from = at_start ? anchor->start_s : anchor->end_s;
        double target = from + static_cast<double>(dx) * view_.spp * ctx.map.rate;
        target = snap_time(target);
        target = std::clamp(target, std::min(from, ctx.map.window_start()), std::max(from, ctx.map.window_end()));
        if (at_start) {
            (void)tune::set_note_start(next, drag_note_, target);
        } else {
            (void)tune::set_note_end(next, drag_note_, target);
        }
    }
    if (bus_.edit_pitch(track_id_, clip_id_, drag_base_, "Edit Pitch Notes",
                        [&](tune::PitchEdit& edit) {
                            edit = next;
                            return true;
                        },
                        core::CommandBus::PitchGesture::Notes)) {
        drag_changed_ = true;
    }
}

void PitchEditorView::handle_grid_input(Context& ctx, const Layout& l) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 m = io.MousePos;
    const bool hovered = ImGui::IsItemHovered();
    handle_view_input(ctx, l);

    if (drag_ != Drag::None) {
        const bool held = drag_ == Drag::Pan ? ImGui::IsMouseDown(ImGuiMouseButton_Middle)
                                             : ImGui::IsMouseDown(ImGuiMouseButton_Left);
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            cancel_drag();
        } else if (held) {
            update_drag(ctx, l);
        } else {
            if (drag_ == Drag::AddSpan && drag_started_) {
                add_note_over(ctx, add_from_s_, source_of_x(ctx, l, m.x), add_midi_);
            }
            end_drag();
        }
    }

    int part = 0;
    const std::uint32_t under = drag_ == Drag::None && hovered ? hit_note(ctx, l, m, part) : 0U;
    if (drag_ == Drag::None) {
        hover_time_ = under != 0 && under == hover_note_ &&
                              std::fabs(io.MouseDelta.x) + std::fabs(io.MouseDelta.y) < 1.0F
                          ? hover_time_ + io.DeltaTime
                          : 0.0F;
        hover_note_ = under;
        hover_part_ = part;
        hover_source_s_ = hovered && l.grid.contains(m) ? source_of_x(ctx, l, m.x) : -1.0;
    }
    if (!hovered && drag_ == Drag::None) {
        return;
    }

    // Cursor shape.
    const Drag active = drag_;
    const int block_under = drag_ == Drag::None && hovered && under == 0 ? hit_block(ctx, l, m) : -1;
    if (active == Drag::None && tool_ == Tool::Add && l.grid.contains(m)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    } else if (active == Drag::AddSpan) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    } else if (active == Drag::BoundaryStart || active == Drag::BoundaryEnd ||
               (active == Drag::None && under != 0 && tool_ == Tool::Boundary)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    } else if (active == Drag::None && block_under >= 0 && tool_ != Tool::Split) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    } else if (active == Drag::StartEdge || active == Drag::EndEdge || active == Drag::TimeMove ||
        (active == Drag::None && under != 0 && part != 0 && tool_ != Tool::Split) ||
        (active == Drag::None && under != 0 && tool_ == Tool::Time)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    } else if (active == Drag::PitchMove || (active == Drag::None && under != 0 && tool_ == Tool::Pitch)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    } else if (active == Drag::Pan) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    }

    if (drag_ != Drag::None || !hovered) {
        return;
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
        begin_drag(ctx, l, Drag::Pan, 0);
        return;
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && (l.grid.contains(m) || l.wave.contains(m))) {
        menu_note_ = under;
        menu_source_s_ = source_of_x(ctx, l, m.x);
        if (under != 0 && !is_selected(under)) {
            select_only(under);
        }
        ImGui::OpenPopup("##pitch_menu");
        return;
    }
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        return;
    }
    if (l.overview.contains(m)) {
        const double left = view_.t0 / ctx.length_s;
        const double right = (view_.t0 + static_cast<double>(l.grid.w()) * view_.spp) / ctx.length_s;
        const float xl = l.overview.x0 + static_cast<float>(left) * l.overview.w();
        const float xr = l.overview.x0 + static_cast<float>(right) * l.overview.w();
        const double t = static_cast<double>((m.x - l.overview.x0) / l.overview.w()) * ctx.length_s;
        overview_mode_ = std::fabs(m.x - xl) < 6.0F * l.scale ? -1 : (std::fabs(m.x - xr) < 6.0F * l.scale ? 1 : 0);
        if (overview_mode_ == 0 && (m.x < xl || m.x > xr)) {
            overview_grab_ = static_cast<double>(l.grid.w()) * view_.spp * 0.5; // jump: centre here
        } else {
            overview_grab_ = t - view_.t0;
        }
        begin_drag(ctx, l, Drag::Overview, 0);
        update_drag(ctx, l);
        return;
    }
    if (l.ruler.contains(m) || l.wave.contains(m)) {
        solo_ = false;
        engine_.stop_audition();
        begin_drag(ctx, l, Drag::Seek, 0);
        update_drag(ctx, l);
        return;
    }
    if (!l.grid.contains(m) || ctx.edit == nullptr) {
        return;
    }
    if (tool_ == Tool::Add && !ctx.frozen) {
        // Drag over audio to add a note there (at the pitch where the drag starts).
        add_from_s_ = source_of_x(ctx, l, m.x);
        add_midi_ = midi_of_y(l, m.y);
        begin_drag(ctx, l, Drag::AddSpan, 0);
        return;
    }
    if (under == 0 && block_under >= 0 && !ctx.frozen) {
        // Audio without a note: stored on first touch, then moved like a note (one undo step).
        const double at = source_of_x(ctx, l, m.x);
        begin_drag(ctx, l, Drag::TimeMove, 0);
        const std::uint32_t id = store_block(ctx, block_under);
        if (id == 0) {
            cancel_drag();
            return;
        }
        select_only(id);
        drag_base_ = ctx.edit;
        drag_note_ = id;
        if (tool_ == Tool::Split) {
            end_drag();
            split_at(ctx, id, at);
        }
        return;
    }
    if (under == 0) {
        if (!io.KeyCtrl && !io.KeyShift) {
            selected_.clear();
        }
        marquee_base_ = selected_;
        marquee_t_ = t_of_x(l, m.x);
        marquee_midi_ = midi_of_y(l, m.y);
        begin_drag(ctx, l, Drag::Marquee, 0);
        return;
    }
    if (ctx.frozen) {
        select_only(under);
        return;
    }
    if (tool_ == Tool::Split) {
        split_at(ctx, under, source_of_x(ctx, l, m.x));
        return;
    }
    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && tool_ == Tool::Pitch && part == 0) {
        select_only(under);
        const tune::EditNote* n = ctx.edit->find(under);
        correct_selection(ctx, n != nullptr && n->correction >= 1.0F ? 0.0F : 1.0F);
        return;
    }
    if (io.KeyCtrl) {
        toggle_selected(under);
        if (!is_selected(under)) {
            return;
        }
    } else if (io.KeyShift && !is_selected(under)) {
        selected_.push_back(under);
    } else if (!is_selected(under)) {
        select_only(under);
    }
    Drag mode = tool_ == Tool::Time ? Drag::TimeMove : Drag::PitchMove;
    const tune::EditNote* grabbed = ctx.edit->find(under);
    if (grabbed != nullptr && grabbed->unpitched && mode == Drag::PitchMove) {
        mode = Drag::TimeMove; // no pitch to drag: an unpitched block moves in time
    }
    if (tool_ == Tool::Boundary) {
        // The nearest edge of the note moves; no audio moves with it.
        if (part == 0 && grabbed != nullptr) {
            const float mid = 0.5F * (x_of_source(ctx, l, grabbed->start_s) + x_of_source(ctx, l, grabbed->end_s));
            part = m.x < mid ? -1 : 1;
        }
        mode = part < 0 ? Drag::BoundaryStart : Drag::BoundaryEnd;
    } else if (part < 0) {
        mode = Drag::StartEdge;
    } else if (part > 0) {
        mode = Drag::EndEdge;
    }
    begin_drag(ctx, l, mode, under);
}

void PitchEditorView::note_context_menu(Context& ctx) {
    if (!ImGui::BeginPopup("##pitch_menu")) {
        return;
    }
    const tune::EditNote* note = ctx.edit != nullptr ? ctx.edit->find(menu_note_) : nullptr;
    if (note != nullptr) {
        ImGui::TextDisabled("%s%s", tune::note_name(ctx.heard(*note), true).c_str(),
                            selected_.size() > 1 ? "  (+ selection)" : "");
        ImGui::Separator();
        const bool inside = menu_source_s_ > note->start_s && menu_source_s_ < note->end_s;
        if (ImGui::MenuItem("Split here", nullptr, false, inside && !ctx.frozen)) {
            split_at(ctx, menu_note_, menu_source_s_);
        }
        if (ImGui::MenuItem("Merge selected notes", "Ctrl+J", false, selected_.size() > 1 && !ctx.frozen)) {
            merge_selection(ctx);
        }
        if (note->unpitched && ImGui::MenuItem("Convert to note", nullptr, false, !ctx.frozen)) {
            convert_selection(ctx);
        }
        if (ImGui::MenuItem("Correct to scale (100 %)", "Ctrl+U", false, !ctx.frozen)) {
            correct_selection(ctx, 1.0F);
        }
        if (ImGui::BeginMenu("Style", !ctx.frozen)) {
            draw_style_items(ctx);
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Reset selected notes", "Del", false, ctx.clip.pitch_edit != nullptr && !ctx.frozen)) {
            reset_selection(ctx);
        }
        if (ImGui::MenuItem("Hear", "Enter")) {
            hear_selection(ctx);
        }
        ImGui::Separator();
    }
    if (ImGui::MenuItem("Split at playhead", "Ctrl+B", false, ctx.edit != nullptr && !ctx.frozen)) {
        split_at_playhead(ctx);
    }
    if (ImGui::MenuItem("Select all", "Ctrl+A", false, ctx.edit != nullptr)) {
        selected_.clear();
        for (const tune::EditNote& n : ctx.edit->notes) {
            if (ctx.in_clip(n)) {
                selected_.push_back(n.id);
            }
        }
    }
    if (ImGui::MenuItem("Zoom to fit", "Ctrl+0")) {
        fit_pending_ = true;
    }
    ImGui::EndPopup();
}

void PitchEditorView::handle_shortcuts(Context& ctx) {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::GetIO().WantTextInput ||
        drag_ != Drag::None || harmony_.is_open()) {
        return;
    }
    const ImGuiInputFlags repeat = ImGuiInputFlags_Repeat;
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_1)) {
        tool_ = Tool::Pitch;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_2)) {
        tool_ = Tool::Time;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_3)) {
        tool_ = Tool::Split;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_4)) {
        tool_ = Tool::Boundary;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_5)) {
        tool_ = Tool::Add;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_0)) {
        fit_pending_ = true;
    }
    if (ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_Enter)) {
        play_in_mix(ctx);
    } else if (ImGui::Shortcut(ImGuiKey_Enter)) {
        hear_selection(ctx);
    }
    if (ctx.edit == nullptr) {
        return;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_A)) {
        selected_.clear();
        for (const tune::EditNote& n : ctx.edit->notes) {
            if (ctx.in_clip(n)) {
                selected_.push_back(n.id);
            }
        }
    }
    if (ImGui::Shortcut(ImGuiKey_Escape)) {
        selected_.clear();
    }
    if (ImGui::Shortcut(ImGuiKey_LeftArrow, repeat)) {
        select_neighbour(ctx, -1);
    }
    if (ImGui::Shortcut(ImGuiKey_RightArrow, repeat)) {
        select_neighbour(ctx, 1);
    }
    if (ctx.frozen) {
        return;
    }
    // One edit per frame: the context is stale after it.
    if (ImGui::Shortcut(ImGuiKey_UpArrow, repeat)) {
        transpose_selection(ctx, 1, false);
    } else if (ImGui::Shortcut(ImGuiKey_DownArrow, repeat)) {
        transpose_selection(ctx, -1, false);
    } else if (ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_UpArrow, repeat)) {
        transpose_selection(ctx, 1, true);
    } else if (ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_DownArrow, repeat)) {
        transpose_selection(ctx, -1, true);
    } else if (ImGui::Shortcut(ImGuiMod_Alt | ImGuiKey_LeftArrow, repeat)) {
        nudge_selection(ctx, -0.01 * ctx.map.rate);
    } else if (ImGui::Shortcut(ImGuiMod_Alt | ImGuiKey_RightArrow, repeat)) {
        nudge_selection(ctx, 0.01 * ctx.map.rate);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_B)) {
        split_at_playhead(ctx);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_J)) {
        merge_selection(ctx);
    } else if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_U)) {
        correct_selection(ctx, 1.0F);
    } else if (ImGui::Shortcut(ImGuiKey_Delete) || ImGui::Shortcut(ImGuiKey_Backspace)) {
        reset_selection(ctx);
    }
}

// ---------------------------------------------------------------------------------------------
// Drawing the canvas
// ---------------------------------------------------------------------------------------------

namespace {

/// Calls `line(beat, level)` for the visible grid: 2 = bar, 1 = beat, 0 = subdivision.
template <typename Fn>
void for_each_grid_beat(const core::TempoMap& tempo, double beat_from, double beat_to, double px_per_beat,
                        const Fn& line) {
    int bar = tempo.bar_at(std::max(0.0, beat_from)).bar;
    for (int guard = 0; guard < 4000; ++guard, ++bar) {
        const double start = tempo.beat_of_bar(bar);
        if (start > beat_to) {
            break;
        }
        const double next = tempo.beat_of_bar(bar + 1);
        const auto pos = tempo.bar_at(start + 1e-6);
        const double step = 4.0 / std::max<int>(1, pos.den);
        const double bar_px = (next - start) * px_per_beat;
        // Zoomed far out, only every few bars get a line.
        const int every = bar_px >= 18.0 ? 1 : (bar_px >= 5.0 ? 4 : 16);
        if ((bar - 1) % every == 0) {
            line(start, 2);
        }
        if (step * px_per_beat < 12.0) {
            continue;
        }
        const double sub = step * px_per_beat >= 90.0 ? step / 4.0 : step;
        for (double b = start + sub; b < next - 1e-6; b += sub) {
            if (b >= beat_from && b <= beat_to) {
                const double rem = std::fmod(b - start + 1e-9, step);
                line(b, rem < 1e-6 ? 1 : 0);
            }
        }
    }
}

} // namespace

void PitchEditorView::draw_ruler(const Context& ctx, const Layout& l) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(l.ruler.min(), l.ruler.max(), tokens().window);
    dl->PushClipRect(l.ruler.min(), l.ruler.max(), true);
    const double beat_from = ctx.tempo.beat_at_seconds(std::max(0.0, ctx.map.clip_start_s + t_of_x(l, l.grid.x0)));
    const double beat_to = ctx.tempo.beat_at_seconds(std::max(0.0, ctx.map.clip_start_s + t_of_x(l, l.grid.x1)));
    const double px_per_beat = 60.0 / ctx.tempo.bpm_at(beat_from) / view_.spp;
    for_each_grid_beat(ctx.tempo, beat_from - 8.0, beat_to, px_per_beat, [&](double beat, int level) {
        const float x = std::floor(x_of_t(l, ctx.tempo.seconds_at(beat) - ctx.map.clip_start_s)) + 0.5F;
        if (level == 2) {
            dl->AddLine(ImVec2(x, l.ruler.y0 + 3.0F * l.scale), ImVec2(x, l.ruler.y1), ink(110));
            char text[16];
            std::snprintf(text, sizeof text, "%d", ctx.tempo.bar_at(beat + 1e-6).bar);
            text_at(dl, ImVec2(x + 4.0F * l.scale, l.ruler.y0 + 3.0F * l.scale), kTextBright(), text, 0.88F);
        } else if (level == 1) {
            dl->AddLine(ImVec2(x, l.ruler.y1 - 7.0F * l.scale), ImVec2(x, l.ruler.y1), ink(60));
            if (px_per_beat > 52.0) {
                const auto pos = ctx.tempo.bar_at(beat + 1e-6);
                char text[16];
                std::snprintf(text, sizeof text, "%d.%d", pos.bar,
                              static_cast<int>(pos.beat_in_bar * pos.den / 4.0 + 1e-6) + 1);
                text_at(dl, ImVec2(x + 4.0F * l.scale, l.ruler.y0 + 4.0F * l.scale), kTextDim(), text, 0.78F);
            }
        } else {
            dl->AddLine(ImVec2(x, l.ruler.y1 - 4.0F * l.scale), ImVec2(x, l.ruler.y1), ink(30));
        }
    });
    // The clip on the timeline.
    const float a = x_of_t(l, 0.0);
    const float b = x_of_t(l, ctx.length_s);
    dl->AddRectFilled(ImVec2(a, l.ruler.y1 - 3.0F * l.scale), ImVec2(b, l.ruler.y1), with_alpha(ctx.track_color, 210));
    dl->PopClipRect();
}

void PitchEditorView::draw_grid(const Context& ctx, const Layout& l) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const tune::Scale scale = ctx.edit != nullptr ? ctx.edit->scale : tune::Scale{};
    const bool chromatic = scale.type == tune::ScaleType::Chromatic;
    dl->AddRectFilled(l.grid.min(), l.grid.max(), kCanvasBg());
    dl->PushClipRect(l.grid.min(), l.grid.max(), true);
    const int top = static_cast<int>(std::ceil(view_.top)) + 1;
    const int bottom = static_cast<int>(std::floor(midi_of_y(l, l.grid.y1))) - 1;
    for (int midi = std::max(0, bottom); midi <= std::min(127, top); ++midi) {
        const float y0 = y_of_midi(l, midi + 0.5);
        const float y1 = y_of_midi(l, midi - 0.5);
        ImU32 col = kRowInScale();
        if (chromatic) {
            col = is_black_key(midi) ? kRowOutScale() : kRowInScale();
        } else if (((midi - scale.key) % 12 + 12) % 12 == 0) {
            col = kRowRoot();
        } else if (!scale.contains(midi)) {
            col = kRowOutScale();
        }
        dl->AddRectFilled(ImVec2(l.grid.x0, y0), ImVec2(l.grid.x1, y1), col);
        const bool octave = midi % 12 == 0;
        dl->AddLine(ImVec2(l.grid.x0, std::floor(y1) + 0.5F), ImVec2(l.grid.x1, std::floor(y1) + 0.5F),
                    octave ? kOctaveLine() : kRowLine());
    }
    const double beat_from = ctx.tempo.beat_at_seconds(std::max(0.0, ctx.map.clip_start_s + t_of_x(l, l.grid.x0)));
    const double beat_to = ctx.tempo.beat_at_seconds(std::max(0.0, ctx.map.clip_start_s + t_of_x(l, l.grid.x1)));
    const double px_per_beat = 60.0 / ctx.tempo.bpm_at(beat_from) / view_.spp;
    for_each_grid_beat(ctx.tempo, beat_from, beat_to, px_per_beat, [&](double beat, int level) {
        const float x = std::floor(x_of_t(l, ctx.tempo.seconds_at(beat) - ctx.map.clip_start_s)) + 0.5F;
        dl->AddLine(ImVec2(x, l.grid.y0), ImVec2(x, l.grid.y1),
                    level == 2 ? kBarLine() : (level == 1 ? kBeatLine() : kSubLine()));
    });
    dl->PopClipRect();
}

void PitchEditorView::draw_clip_edges(const Context& ctx, const Layout& l) {
    // Outside the clip nothing plays: shade it, notes included.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(l.grid.min(), l.grid.max(), true);
    const float a = x_of_t(l, 0.0);
    const float b = x_of_t(l, ctx.length_s);
    if (a > l.grid.x0) {
        dl->AddRectFilled(l.grid.min(), ImVec2(a, l.grid.y1), kOutsideClip());
        dl->AddLine(ImVec2(a, l.grid.y0), ImVec2(a, l.grid.y1), with_alpha(ctx.track_color, 170));
    }
    if (b < l.grid.x1) {
        dl->AddRectFilled(ImVec2(b, l.grid.y0), l.grid.max(), kOutsideClip());
        dl->AddLine(ImVec2(b, l.grid.y0), ImVec2(b, l.grid.y1), with_alpha(ctx.track_color, 170));
    }
    dl->PopClipRect();
}

void PitchEditorView::draw_keys(const Context& ctx, const Layout& l) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const tune::Scale scale = ctx.edit != nullptr ? ctx.edit->scale : tune::Scale{};
    const bool chromatic = scale.type == tune::ScaleType::Chromatic;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    // The row being pointed at, or where the dragged note will land.
    int focus = -1;
    if (drag_ == Drag::PitchMove && ctx.edit != nullptr) {
        if (const tune::EditNote* n = ctx.edit->find(drag_note_)) {
            focus = static_cast<int>(std::lround(ctx.heard(*n)));
        }
    } else if ((l.grid.contains(mouse) || l.keys.contains(mouse)) && ImGui::IsWindowHovered()) {
        focus = static_cast<int>(std::lround(midi_of_y(l, mouse.y)));
    }
    dl->PushClipRect(l.keys.min(), l.keys.max(), true);
    dl->AddRectFilled(l.keys.min(), l.keys.max(), mix(tokens().key_white, tokens().key_black, 0.12F));
    const int top = static_cast<int>(std::ceil(view_.top)) + 1;
    const int bottom = static_cast<int>(std::floor(midi_of_y(l, l.keys.y1))) - 1;
    const float font_h = ImGui::GetFontSize();
    for (int midi = std::max(0, bottom); midi <= std::min(127, top); ++midi) {
        const float y0 = y_of_midi(l, midi + 0.5);
        const float y1 = y_of_midi(l, midi - 0.5);
        const bool black = is_black_key(midi);
        ImU32 col = black ? tokens().key_black : tokens().key_white;
        if (!chromatic && !scale.contains(midi)) {
            col = black ? mix(tokens().key_black, tokens().canvas, 0.35F) : mix(tokens().key_white, tokens().key_black, 0.4F);
        }
        if (midi == focus) {
            col = black ? mix(tokens().accent, tokens().key_black, 0.2F) : tokens().accent_hi;
        }
        dl->AddRectFilled(ImVec2(l.keys.x0, y0), ImVec2(l.keys.x1, y1), col);
        dl->AddLine(ImVec2(l.keys.x0, std::floor(y1) + 0.5F), ImVec2(l.keys.x1, std::floor(y1) + 0.5F),
                    with_alpha(tokens().key_black, midi % 12 == 0 || midi % 12 == 5 ? 150 : 70));
        if (!chromatic && scale.contains(midi)) {
            const bool root = ((midi - scale.key) % 12 + 12) % 12 == 0;
            dl->AddRectFilled(ImVec2(l.keys.x1 - (root ? 7.0F : 4.0F) * l.scale, y0 + 1.0F),
                              ImVec2(l.keys.x1, y1 - 1.0F), root ? tokens().accent : tokens().accent_lo);
        }
        const float row = y1 - y0;
        if (midi % 12 == 0 ? row >= 7.0F * l.scale : (row >= 13.0F * l.scale || midi == focus)) {
            const std::string name = tune::note_name(midi);
            const float size = std::min(0.82F, std::max(0.6F, row / font_h));
            text_at(dl, ImVec2(l.keys.x0 + 5.0F * l.scale, 0.5F * (y0 + y1) - font_h * size * 0.5F),
                    text_on(col), name.c_str(),
                    size);
        }
    }
    dl->AddLine(ImVec2(l.keys.x1 - 0.5F, l.keys.y0), ImVec2(l.keys.x1 - 0.5F, l.keys.y1), edge(200));
    dl->PopClipRect();
}

void PitchEditorView::draw_notes(const Context& ctx, const Layout& l) {
    if (ctx.edit == nullptr) {
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(l.grid.min(), l.grid.max(), true);
    static std::vector<float> xs;
    static std::vector<float> halves;
    static std::vector<float> env;
    const float hmax = blob_half_height(l);

    // The outline of a note between output positions x0..x1, shaped by the loudness of its source.
    const auto shape = [&](const tune::EditNote& n, float x0, float x1, float gain_scale) {
        xs.clear();
        halves.clear();
        env.clear();
        const float from = std::max(x0, l.grid.x0 - 8.0F);
        const float to = std::min(x1, l.grid.x1 + 8.0F);
        if (to - from < 0.5F || x1 - x0 < 0.5F) {
            return false;
        }
        const int cols = std::clamp(static_cast<int>((to - from) / (2.0F * l.scale)) + 2, 4, 700);
        const float taper = std::clamp((x1 - x0) * 0.3F, 1.5F, 11.0F * l.scale);
        const double source_per_px = n.source_duration_s() / static_cast<double>(x1 - x0);
        // Look at a window of at least 25 ms, so the outline stays smooth when zoomed in.
        const double reach = std::max(0.0125, source_per_px * 1.5 * l.scale);
        for (int i = 0; i < cols; ++i) {
            // Extra columns near the ends keep the rounded caps smooth.
            const float x = from + (to - from) * static_cast<float>(i) / static_cast<float>(cols - 1);
            const double s = n.source_start_s + static_cast<double>(x - x0) * source_per_px;
            const double lo = std::max(n.source_start_s, s - reach);
            const double hi = std::min(n.source_end_s, std::max(lo, s + reach));
            env.push_back(peak_between(lo / ctx.map.buffer_scale, hi / ctx.map.buffer_scale));
            xs.push_back(x);
        }
        for (int pass = 0; pass < 2; ++pass) {
            float prev = env.front();
            for (std::size_t i = 1; i + 1 < env.size(); ++i) {
                const float here = env[i];
                env[i] = 0.25F * prev + 0.5F * here + 0.25F * env[i + 1];
                prev = here;
            }
        }
        const auto half_at = [&](float x, float e) {
            float h = hmax * (0.17F + 0.83F * std::pow(std::clamp(e, 0.0F, 1.0F), 0.8F)) * gain_scale;
            const float d = std::min(x - x0, x1 - x);
            if (d < taper) {
                const float u = 1.0F - std::max(0.0F, d) / taper;
                h *= std::sqrt(std::max(0.0F, 1.0F - u * u));
            }
            return std::max(h, 0.8F * l.scale);
        };
        for (std::size_t i = 0; i < xs.size(); ++i) {
            halves.push_back(half_at(xs[i], env[i]));
        }
        // Insert points inside the two caps.
        for (const float edge : {x0, x1}) {
            for (const float frac : {0.08F, 0.25F, 0.5F, 0.75F}) {
                const float x = edge == x0 ? x0 + taper * frac : x1 - taper * frac;
                if (x <= xs.front() || x >= xs.back()) {
                    continue;
                }
                const auto it = std::upper_bound(xs.begin(), xs.end(), x);
                const auto at = it - xs.begin();
                const float e = env[static_cast<std::size_t>(at) - 1];
                xs.insert(it, x);
                env.insert(env.begin() + at, e);
                halves.insert(halves.begin() + at, half_at(x, e));
            }
        }
        return true;
    };

    // 1. Ghosts: where an edited note was found.
    for (const tune::EditNote& n : ctx.edit->notes) {
        const double heard = ctx.heard(n);
        // An unpitched block has no detected pitch to show: its ghost only marks a move in time.
        const double detected = n.unpitched ? heard : n.detected_midi + ctx.map.transpose_semitones;
        if (!n.is_moved() && std::fabs(heard - detected) < 0.005) {
            continue;
        }
        const float x0 = x_of_source(ctx, l, n.source_start_s);
        const float x1 = x_of_source(ctx, l, n.source_end_s);
        const float cy = y_of_midi(l, detected);
        if (shape(n, x0, x1, 1.0F)) {
            fill_blob(dl, xs, halves, cy, {kGhostFill(), kGhostFill(), kGhostFill(), kGhostRim()});
            stroke_blob(dl, xs, halves, cy, kGhostRim(), 1.0F * l.scale);
        }
        // A dotted line from the old place to the new one.
        const float mx = 0.5F * (x0 + x1);
        const float nmx = 0.5F * (x_of_source(ctx, l, n.start_s) + x_of_source(ctx, l, n.end_s));
        const float ny = y_of_midi(l, heard);
        const float length = std::hypot(nmx - mx, ny - cy);
        for (float d = 0.0F; d < length; d += 6.0F * l.scale) {
            const float u = d / length;
            dl->AddCircleFilled(ImVec2(mx + (nmx - mx) * u, cy + (ny - cy) * u), 1.1F * l.scale,
                                ink(120), 6);
        }
    }

    // 2. Blobs, the selection on top.
    for (const bool selected_pass : {false, true}) {
        for (const tune::EditNote& n : ctx.edit->notes) {
            const bool sel = is_selected(n.id);
            if (sel != selected_pass) {
                continue;
            }
            const float x0 = x_of_source(ctx, l, n.start_s);
            const float x1 = x_of_source(ctx, l, n.end_s);
            const float cy = y_of_midi(l, ctx.heard(n));
            if (x1 < l.grid.x0 || x0 > l.grid.x1 || cy < l.grid.y0 - hmax * 2.0F || cy > l.grid.y1 + hmax * 2.0F) {
                continue;
            }
            note_rects_.emplace_back(n.id, ImVec4(x0, cy, x1, hmax));
            const bool muted = n.gain_db <= tune::kMinNoteGainDb;
            const float gain_scale = muted ? 0.6F : std::clamp(std::pow(10.0F, n.gain_db / 40.0F), 0.4F, 1.5F);
            // A one pixel gap separates touching notes.
            if (!shape(n, x0 + 0.5F * l.scale, std::max(x0 + 2.0F, x1 - 0.5F * l.scale), gain_scale)) {
                continue;
            }
            BlobColors c = muted ? kBlobMuted() : (sel ? kBlobSelected() : kBlobNormal());
            if (n.unpitched) {
                c = sel ? kBlobSelected() : kBlobUnpitched();
            }
            if (!ctx.in_clip(n)) {
                c = {with_alpha(c.top, 70), with_alpha(c.middle, 70), with_alpha(c.bottom, 70), with_alpha(c.rim, 90)};
            }
            if (hover_note_ == n.id || (drag_ != Drag::None && drag_note_ == n.id)) {
                c = {lighten(c.top, 0.18F), lighten(c.middle, 0.18F), lighten(c.bottom, 0.18F), c.rim};
            }
            if (sel) {
                stroke_blob(dl, xs, halves, cy, with_alpha(kSea(), 55), 7.0F * l.scale);
            }
            fill_blob(dl, xs, halves, cy, c);
            stroke_blob(dl, xs, halves, cy, with_alpha(c.rim, sel ? 255 : 200), (sel ? 1.6F : 1.1F) * l.scale);
            if (n.unpitched) {
                hatch(dl, x0, x1, cy, hmax * 0.7F, ink(70), l.scale);
            }
            // Edge handles of the hovered note.
            const bool boundary = tool_ == Tool::Boundary || drag_ == Drag::BoundaryStart || drag_ == Drag::BoundaryEnd;
            if ((hover_note_ == n.id && drag_ == Drag::None && tool_ != Tool::Split && tool_ != Tool::Add) ||
                ((drag_ == Drag::StartEdge || drag_ == Drag::EndEdge || drag_ == Drag::BoundaryStart ||
                  drag_ == Drag::BoundaryEnd) &&
                 drag_note_ == n.id)) {
                for (const int side : {-1, 1}) {
                    const bool hot = (drag_ == Drag::None && hover_part_ == side) ||
                                     ((drag_ == Drag::StartEdge || drag_ == Drag::BoundaryStart) && side < 0) ||
                                     ((drag_ == Drag::EndEdge || drag_ == Drag::BoundaryEnd) && side > 0);
                    const float x = side < 0 ? x0 + 2.0F * l.scale : x1 - 2.0F * l.scale;
                    if (boundary) {
                        // A full-height bracket in the selection colour: the edge moves, the audio stays.
                        const ImU32 col = hot || drag_ != Drag::None ? kSea() : with_alpha(kSea(), 150);
                        const float t = (hot ? 2.5F : 1.8F) * l.scale;
                        const float hook = 4.0F * l.scale * static_cast<float>(-side);
                        dl->AddLine(ImVec2(x, cy - hmax * 1.25F), ImVec2(x, cy + hmax * 1.25F), col, t);
                        dl->AddLine(ImVec2(x, cy - hmax * 1.25F), ImVec2(x + hook, cy - hmax * 1.25F), col, t);
                        dl->AddLine(ImVec2(x, cy + hmax * 1.25F), ImVec2(x + hook, cy + hmax * 1.25F), col, t);
                    } else {
                        dl->AddLine(ImVec2(x, cy - hmax * 0.8F), ImVec2(x, cy + hmax * 0.8F),
                                    hot ? ink(255) : ink(110), (hot ? 2.5F : 1.5F) * l.scale);
                    }
                }
            }
        }
    }
    dl->PopClipRect();
}

void PitchEditorView::draw_unpitched(const Context& ctx, const Layout& l) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(l.grid.min(), l.grid.max(), true);
    const float hmax = blob_half_height(l) * 0.7F;
    // Audio the analysis gave no note: a dashed, hatched block on the melody's line.
    for (const tune::UnpitchedBlock& b : ctx.blocks) {
        if (b.stored) {
            continue; // drawn with the notes
        }
        const float x0 = x_of_source(ctx, l, b.start_s);
        const float x1 = std::max(x0 + 3.0F * l.scale, x_of_source(ctx, l, b.end_s));
        const float cy = y_of_midi(l, ctx.lane_midi(0.5 * (b.start_s + b.end_s)));
        if (x1 < l.grid.x0 || x0 > l.grid.x1) {
            continue;
        }
        block_rects_.emplace_back(x0, cy, x1, hmax);
        const bool hot = drag_ == Drag::None && hover_note_ == 0 && ImGui::IsItemHovered() &&
                         ImGui::GetIO().MousePos.x >= x0 && ImGui::GetIO().MousePos.x < x1 &&
                         std::fabs(ImGui::GetIO().MousePos.y - cy) <= hmax;
        dl->AddRectFilled(ImVec2(x0, cy - hmax), ImVec2(x1, cy + hmax), with_alpha(tokens().text_dim, hot ? 70 : 40),
                          4.0F * l.scale);
        hatch(dl, x0, x1, cy, hmax, ink(hot ? 90 : 55), l.scale);
        // Dashed outline: not part of the edit yet.
        const ImU32 rim = with_alpha(tokens().text_dim, hot ? 230 : 150);
        for (float x = x0; x < x1; x += 6.0F * l.scale) {
            const float xe = std::min(x1, x + 3.0F * l.scale);
            dl->AddLine(ImVec2(x, cy - hmax), ImVec2(xe, cy - hmax), rim, 1.0F * l.scale);
            dl->AddLine(ImVec2(x, cy + hmax), ImVec2(xe, cy + hmax), rim, 1.0F * l.scale);
        }
        dl->AddLine(ImVec2(x0, cy - hmax), ImVec2(x0, cy + hmax), rim, 1.0F * l.scale);
        dl->AddLine(ImVec2(x1, cy - hmax), ImVec2(x1, cy + hmax), rim, 1.0F * l.scale);
        if (x1 - x0 > 70.0F * l.scale) {
            text_at(dl, ImVec2(x0 + 5.0F * l.scale, cy - ImGui::GetFontSize() * 0.4F), rim, "no pitch", 0.8F);
        }
    }
    // The Add tool's span while dragging.
    if (drag_ == Drag::AddSpan && drag_started_) {
        const float xa = x_of_source(ctx, l, add_from_s_);
        const float xb = ImGui::GetIO().MousePos.x;
        const double midi = snap_ == tune::SnapMode::Off ? add_midi_ : std::round(add_midi_);
        const float cy = y_of_midi(l, midi);
        const float h = blob_half_height(l);
        dl->AddRectFilled(ImVec2(std::min(xa, xb), cy - h), ImVec2(std::max(xa, xb), cy + h),
                          with_alpha(kSea(), 60), 5.0F * l.scale);
        dl->AddRect(ImVec2(std::min(xa, xb), cy - h), ImVec2(std::max(xa, xb), cy + h), kSea(), 5.0F * l.scale, 1.5F * l.scale);
        text_at(dl, ImVec2(std::min(xa, xb) + 4.0F * l.scale, cy - h - ImGui::GetFontSize()), kTextBright(),
                tune::note_name(midi).c_str(), 0.85F);
    }
    dl->PopClipRect();
}

void PitchEditorView::draw_curves(const Context& ctx, const Layout& l) {
    if (ctx.edit == nullptr) {
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(l.grid.min(), l.grid.max(), true);
    const tune::PitchContour* contour = ctx.contour();
    if (!curve_.empty() && contour != nullptr && contour->hop_s > 0.0) {
        const double hop = contour->hop_s;
        const double transpose = ctx.map.transpose_semitones;
        const double from = source_of_x(ctx, l, l.grid.x0 - 4.0F);
        const double to = source_of_x(ctx, l, l.grid.x1 + 4.0F);
        const auto step = static_cast<std::size_t>(std::max(1.0, std::floor(view_.spp * ctx.map.rate / hop)));
        static std::vector<ImVec2> line;
        const auto flush = [&](ImU32 col, float thickness, bool shadow) {
            if (line.size() > 1) {
                if (shadow) {
                    dl->AddPolyline(line.data(), static_cast<int>(line.size()), kCurveShadow(), thickness + 2.0F * l.scale);
                }
                dl->AddPolyline(line.data(), static_cast<int>(line.size()), col, thickness);
            }
            line.clear();
        };
        // The detected curve of edited notes, where the audio really is.
        for (const tune::EditNote& n : ctx.edit->notes) {
            const bool changed = n.is_moved() || std::fabs(ctx.heard(n) - n.detected_midi - transpose) > 0.005 ||
                                 n.hard || n.drift_scale != 1.0F || n.vibrato_scale != 1.0F;
            if (!changed || n.source_end_s < from || n.source_start_s > to) {
                continue;
            }
            line.clear();
            const auto first = static_cast<std::size_t>(std::max(0.0, std::ceil(n.source_start_s / hop)));
            for (std::size_t i = first; i < curve_.size() && curve_[i].source_s < n.source_end_s; i += step) {
                const tune::EditFrame& f = curve_[i];
                if (!f.voiced) {
                    flush(kCurveOriginal(), 1.0F * l.scale, false);
                    continue;
                }
                line.emplace_back(x_of_source(ctx, l, f.source_s),
                                  y_of_midi(l, static_cast<double>(f.source_midi) + transpose));
            }
            flush(kCurveOriginal(), 1.0F * l.scale, false);
        }
        // What will be heard: the edited curve inside notes, the untouched transitions between them.
        const auto lower = std::lower_bound(curve_.begin(), curve_.end(), from,
                                            [](const tune::EditFrame& f, double v) { return f.output_s < v; });
        auto i = static_cast<std::size_t>(lower - curve_.begin());
        i -= i % step;
        std::uint32_t note = 0;
        line.clear();
        const auto finish = [&]() {
            if (note != 0) {
                flush(kCurveEdited(), 1.5F * l.scale, true);
            } else {
                flush(kCurveBetween(), 1.0F * l.scale, false);
            }
        };
        for (; i < curve_.size(); i += step) {
            const tune::EditFrame& f = curve_[i];
            if (f.output_s > to) {
                break;
            }
            if (!f.voiced || f.note_id != note) {
                finish();
                note = f.note_id;
                if (!f.voiced) {
                    continue;
                }
            }
            line.emplace_back(x_of_source(ctx, l, f.output_s),
                              y_of_midi(l, static_cast<double>(f.source_midi + f.shift_semitones) + transpose));
        }
        finish();
    }
    // Labels: note name and how far it is from the semitone.
    const float hmax = blob_half_height(l);
    for (const tune::EditNote& n : ctx.edit->notes) {
        const float x0 = x_of_source(ctx, l, n.start_s);
        const float x1 = x_of_source(ctx, l, n.end_s);
        if (x1 - x0 < 30.0F * l.scale || x1 < l.grid.x0 || x0 > l.grid.x1 || !ctx.in_clip(n)) {
            continue;
        }
        const double heard = ctx.heard(n);
        const std::string name = tune::note_name(heard);
        const auto cents = static_cast<int>(std::lround((heard - std::round(heard)) * 100.0));
        const float size = 0.82F;
        const float ty = y_of_midi(l, heard) - hmax - ImGui::GetFontSize() * size - 1.0F * l.scale;
        const float tx = std::max(x0 + 3.0F * l.scale, l.grid.x0 + 3.0F * l.scale);
        const bool sel = is_selected(n.id);
        text_at(dl, ImVec2(tx + 1.0F, ty + 1.0F), with_alpha(tokens().canvas, 200), name.c_str(), size);
        text_at(dl, ImVec2(tx, ty), sel ? mix(kTextBright(), kSea(), 0.3F) : kTextBright(), name.c_str(), size);
        const float after = text_size(name.c_str(), size).x + 5.0F * l.scale;
        if (cents != 0 && x1 - tx > after + 24.0F * l.scale) {
            char text[16];
            std::snprintf(text, sizeof text, "%+d", cents);
            const ImU32 col = std::abs(cents) <= 10 ? mix(tokens().success, tokens().text, 0.3F)
                              : std::abs(cents) <= 25 ? mix(tokens().warning, tokens().text, 0.3F)
                                                      : mix(tokens().danger, tokens().text, 0.3F);
            text_at(dl, ImVec2(tx + after + 1.0F, ty + 1.0F), with_alpha(tokens().canvas, 200), text, size);
            text_at(dl, ImVec2(tx + after, ty), col, text, size);
        }
    }
    // The cut line of the split tool and the marquee.
    const ImVec2 m = ImGui::GetIO().MousePos;
    if (tool_ == Tool::Split && hover_note_ != 0 && drag_ == Drag::None) {
        if (const tune::EditNote* n = ctx.edit->find(hover_note_)) {
            const float cy = y_of_midi(l, ctx.heard(*n));
            dl->AddLine(ImVec2(m.x, cy - hmax - 4.0F * l.scale), ImVec2(m.x, cy + hmax + 4.0F * l.scale),
                        ink(240), 1.5F * l.scale);
        }
    }
    if (drag_ == Drag::Marquee && drag_started_) {
        const ImVec2 a(x_of_t(l, marquee_t_), y_of_midi(l, marquee_midi_));
        const ImVec2 lo(std::min(a.x, m.x), std::min(a.y, m.y));
        const ImVec2 hi(std::max(a.x, m.x), std::max(a.y, m.y));
        dl->AddRectFilled(lo, hi, with_alpha(kSea(), 34));
        dl->AddRect(lo, hi, with_alpha(kSea(), 210));
    }
    dl->PopClipRect();
}

void PitchEditorView::draw_wave_lane(const Context& ctx, const Layout& l) {
    if (l.wave.h() <= 4.0F) {
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(l.keys.x0, l.wave.y0), l.wave.max(), tokens().window);
    text_at(dl, ImVec2(l.keys.x0 + 6.0F * l.scale, l.wave.y0 + 4.0F * l.scale), kTextDim(), "Audio", 0.78F);
    dl->PushClipRect(l.wave.min(), l.wave.max(), true);
    const float mid = 0.5F * (l.wave.y0 + l.wave.y1);
    const float half = 0.46F * l.wave.h();
    const float column = std::max(1.0F, std::floor(1.5F * l.scale));
    std::size_t note = 0;
    for (float x = l.wave.x0; x < l.wave.x1; x += column) {
        const double a = source_of_x(ctx, l, x);
        const double b = source_of_x(ctx, l, x + column);
        if (b < 0.0 || a > ctx.map.source_duration_s) {
            continue;
        }
        const float peak = peak_between(a / ctx.map.buffer_scale, b / ctx.map.buffer_scale);
        ImU32 col = mix(tokens().accent, tokens().canvas, 0.4F);
        if (ctx.edit != nullptr) {
            while (note < ctx.edit->notes.size() && ctx.edit->notes[note].source_end_s < a) {
                ++note;
            }
            if (note < ctx.edit->notes.size() && ctx.edit->notes[note].source_start_s <= a) {
                col = is_selected(ctx.edit->notes[note].id) ? kSea() : tokens().accent;
            }
        }
        if (a < ctx.map.window_start() || a > ctx.map.window_end()) {
            col = with_alpha(col, 70);
        }
        const float h = std::max(0.5F, std::min(1.0F, peak) * half);
        dl->AddRectFilled(ImVec2(x, mid - h), ImVec2(x + std::max(1.0F, column - 0.5F), mid + h), col);
    }
    if (ctx.edit != nullptr) {
        for (const tune::EditNote& n : ctx.edit->notes) {
            const float x = std::floor(x_of_source(ctx, l, n.source_start_s)) + 0.5F;
            dl->AddLine(ImVec2(x, l.wave.y0), ImVec2(x, l.wave.y1), ink(34));
        }
    }
    dl->PopClipRect();
    dl->AddLine(ImVec2(l.keys.x0, l.wave.y0), ImVec2(l.wave.x1, l.wave.y0), edge(255), 2.0F);
}

void PitchEditorView::draw_overview(const Context& ctx, const Layout& l) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(l.keys.x0, l.overview.y0), l.overview.max(), tokens().canvas);
    text_at(dl, ImVec2(l.keys.x0 + 6.0F * l.scale, l.overview.y0 + 4.0F * l.scale), kTextDim(), "Clip", 0.78F);
    dl->PushClipRect(l.overview.min(), l.overview.max(), true);
    const float mid = 0.5F * (l.overview.y0 + l.overview.y1);
    const double per_px = ctx.length_s / std::max(1.0F, l.overview.w());
    for (float x = l.overview.x0; x < l.overview.x1; x += 2.0F) {
        const double t = static_cast<double>(x - l.overview.x0) * per_px;
        const double a = (ctx.map.offset_s + t * ctx.map.rate) / ctx.map.buffer_scale;
        const double b = a + 2.0 * per_px * ctx.map.rate / ctx.map.buffer_scale;
        const float h = std::max(0.5F, std::min(1.0F, peak_between(a, b)) * 0.42F * l.overview.h());
        dl->AddRectFilled(ImVec2(x, mid - h), ImVec2(x + 1.0F, mid + h), tokens().text_faint);
    }
    if (ctx.edit != nullptr) {
        double lo = 200.0;
        double hi = -1.0;
        for (const tune::EditNote& n : ctx.edit->notes) {
            if (ctx.in_clip(n)) {
                lo = std::min(lo, ctx.heard(n));
                hi = std::max(hi, ctx.heard(n));
            }
        }
        for (const tune::EditNote& n : ctx.edit->notes) {
            if (!ctx.in_clip(n)) {
                continue;
            }
            const double u = hi > lo ? (ctx.heard(n) - lo) / (hi - lo) : 0.5;
            const float y = l.overview.y1 - 4.0F * l.scale -
                            static_cast<float>(u) * (l.overview.h() - 8.0F * l.scale);
            const auto x_at = [&](double source) {
                return l.overview.x0 +
                       static_cast<float>((source - ctx.map.offset_s) / ctx.map.rate / ctx.length_s) * l.overview.w();
            };
            dl->AddRectFilled(ImVec2(x_at(n.start_s), y - 1.5F * l.scale),
                              ImVec2(std::max(x_at(n.start_s) + 2.0F, x_at(n.end_s) - 1.0F), y + 1.5F * l.scale),
                              is_selected(n.id) ? kSea() : tokens().accent, 1.5F);
        }
    }
    // The visible range.
    const float xl = l.overview.x0 + static_cast<float>(view_.t0 / ctx.length_s) * l.overview.w();
    const float xr = l.overview.x0 + static_cast<float>((view_.t0 + l.grid.w() * view_.spp) / ctx.length_s) *
                                         l.overview.w();
    const float a = std::max(xl, l.overview.x0);
    const float b = std::min(xr, l.overview.x1);
    dl->AddRectFilled(ImVec2(l.overview.x0, l.overview.y0), ImVec2(a, l.overview.y1), with_alpha(tokens().canvas, 110));
    dl->AddRectFilled(ImVec2(b, l.overview.y0), l.overview.max(), with_alpha(tokens().canvas, 110));
    dl->AddRect(ImVec2(a, l.overview.y0 + 0.5F), ImVec2(std::max(a + 4.0F, b), l.overview.y1 - 0.5F),
                ink(150), 3.0F * l.scale);
    for (const float x : {a + 2.5F * l.scale, std::max(a + 4.0F, b) - 2.5F * l.scale}) {
        dl->AddLine(ImVec2(x, mid - 4.0F * l.scale), ImVec2(x, mid + 4.0F * l.scale), ink(170),
                    1.5F * l.scale);
    }
    dl->PopClipRect();
}

void PitchEditorView::draw_playhead(const Context& ctx, const Layout& l) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const double t = playhead_t(ctx);
    const float x = std::floor(x_of_t(l, t)) + 0.5F;
    if (x >= l.grid.x0 && x <= l.grid.x1) {
        dl->AddLine(ImVec2(x, l.ruler.y1 - 2.0F), ImVec2(x, l.wave.h() > 4.0F ? l.wave.y1 : l.grid.y1), kPlayhead(),
                    1.5F * l.scale);
        dl->AddTriangleFilled(ImVec2(x - 6.0F * l.scale, l.ruler.y1 - 10.0F * l.scale),
                              ImVec2(x + 6.0F * l.scale, l.ruler.y1 - 10.0F * l.scale),
                              ImVec2(x, l.ruler.y1 - 1.0F), kPlayhead());
    }
    if (t >= 0.0 && t <= ctx.length_s) {
        const float ox = l.overview.x0 + static_cast<float>(t / ctx.length_s) * l.overview.w();
        dl->AddLine(ImVec2(ox, l.overview.y0), ImVec2(ox, l.overview.y1), kPlayhead(), 1.0F);
    }
}

void PitchEditorView::draw_analysis_card(const Context& ctx, const Layout& l) {
    const audio::TuneState state = ctx.status.state;
    if (state == audio::TuneState::Ready) {
        if (ctx.edit != nullptr && ctx.edit->notes.empty()) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const char* text = "No pitched notes found (Baccan Tune works on single melodies: voice, bass, leads).";
            const ImVec2 size = text_size(text);
            text_at(dl, ImVec2(0.5F * (l.grid.x0 + l.grid.x1) - size.x * 0.5F, l.grid.y0 + 20.0F * l.scale), kTextDim(),
                    text);
        }
        return;
    }
    const bool busy = state == audio::TuneState::Queued || state == audio::TuneState::Running;
    // With stored notes the editor works while the pitch curve is loading: a small chip is enough.
    const bool compact = ctx.edit != nullptr;
    const float w = std::min((compact ? 250.0F : 380.0F) * l.scale, l.grid.w() - 16.0F);
    const float h = (compact ? 58.0F : 112.0F) * l.scale;
    const ImVec2 pos = compact ? ImVec2(l.grid.x1 - w - 10.0F * l.scale, l.grid.y0 + 10.0F * l.scale)
                               : ImVec2(0.5F * (l.grid.x0 + l.grid.x1) - w * 0.5F,
                                        0.5F * (l.grid.y0 + l.grid.y1) - h * 0.5F);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(pos.x, pos.y + 4.0F), ImVec2(pos.x + w, pos.y + h + 4.0F), tokens().shadow,
                      8.0F * l.scale);
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), with_alpha(tokens().card, 248), 8.0F * l.scale);
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), ink(30), 8.0F * l.scale);
    const float pad = (compact ? 10.0F : 18.0F) * l.scale;
    ImGui::SetCursorScreenPos(ImVec2(pos.x + pad, pos.y + pad * 0.7F));
    ImGui::BeginGroup();
    ImGui::PushID("##analysis");
    if (busy) {
        ImGui::TextUnformatted(compact ? "Loading the pitch curve..." : "Analysing the pitch...");
        char label[16];
        std::snprintf(label, sizeof label, "%.0f %%", static_cast<double>(ctx.status.progress) * 100.0);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, tokens().accent_lo);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, tokens().frame);
        ImGui::ProgressBar(ctx.status.progress, ImVec2(w - pad * 2.0F, compact ? 12.0F * l.scale : 0.0F),
                           compact ? "" : label);
        ImGui::PopStyleColor(2);
        if (!compact) {
            if (ImGui::Button("Cancel")) {
                (void)service_.cancel(ctx.clip.audio_buffer, ctx.map.buffer_scale);
            }
            ImGui::SetItemTooltip("Stop the analysis (nothing in the project changes)");
        }
    } else {
        ImGui::TextUnformatted(state == audio::TuneState::Failed      ? "The analysis failed"
                               : state == audio::TuneState::Cancelled ? "Analysis cancelled"
                                                                      : "This clip could not be analysed");
        if (!compact && state == audio::TuneState::Failed) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w - pad * 2.0F);
            ImGui::TextDisabled("%s", ctx.status.error.c_str());
            ImGui::PopTextWrapPos();
        }
        if (ImGui::Button("Analyse again")) {
            (void)service_.request(ctx.clip.audio_buffer, ctx.map.buffer_scale, true);
        }
    }
    ImGui::PopID();
    ImGui::EndGroup();
}

void PitchEditorView::draw_canvas(Context& ctx, ImVec2 size) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    Layout l;
    l.scale = scale;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    l.all = {origin.x, origin.y, origin.x + size.x, origin.y + size.y};
    const float key_w = 50.0F * scale;
    const float ruler_h = 24.0F * scale;
    const float overview_h = 30.0F * scale;
    const float wave_h = size.y > 260.0F * scale ? std::clamp(size.y * 0.11F, 40.0F * scale, 78.0F * scale) : 0.0F;
    const float x = l.all.x0 + key_w;
    l.ruler = {x, l.all.y0, l.all.x1, l.all.y0 + ruler_h};
    l.overview = {x, l.all.y1 - overview_h, l.all.x1, l.all.y1};
    l.wave = {x, l.overview.y0 - wave_h - (wave_h > 0.0F ? 3.0F : 0.0F), l.all.x1,
              l.overview.y0 - (wave_h > 0.0F ? 3.0F : 0.0F)};
    l.grid = {x, l.ruler.y1, l.all.x1, l.wave.y0};
    l.keys = {l.all.x0, l.grid.y0, x, l.grid.y1};

    if (fit_pending_ && l.grid.w() > 40.0F && l.grid.h() > 40.0F) {
        // A newly opened clip appears already framed; later fits glide there.
        fit_view(ctx, l, view_ready_);
        fit_pending_ = ctx.edit == nullptr; // fit again when the notes arrive
        view_ready_ = ctx.edit != nullptr;
    }

    if (reveal_pending_ && !fit_pending_ && ctx.edit != nullptr && l.grid.w() > 40.0F) {
        reveal_selection(ctx, l);
        reveal_pending_ = false;
    }

    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##pitch_canvas", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    handle_grid_input(ctx, l);
    note_context_menu(ctx);
    // Show this frame's edit at once: dragging must feel direct.
    (void)build_context(ctx);
    follow_playhead(ctx, l);
    animate_view(ctx, l);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(l.all.min(), l.all.max(), kCanvasBg());
    dl->AddRectFilled(l.all.min(), ImVec2(l.keys.x1, l.ruler.y1), tokens().window);
    note_rects_.clear();
    block_rects_.clear();
    grid_rect_ = ImVec4(l.grid.x0, l.grid.y0, l.grid.x1, l.grid.y1);
    draw_grid(ctx, l);
    draw_unpitched(ctx, l);
    draw_notes(ctx, l);
    draw_curves(ctx, l);
    draw_clip_edges(ctx, l);
    draw_keys(ctx, l);
    draw_ruler(ctx, l);
    draw_wave_lane(ctx, l);
    draw_overview(ctx, l);
    draw_playhead(ctx, l);
    dl->AddRect(l.all.min(), l.all.max(), edge(200));

    // Values next to the mouse while dragging; details of a note the mouse rests on.
    if (ctx.edit != nullptr && drag_started_ && drag_base_ != nullptr &&
        (drag_ == Drag::PitchMove || drag_ == Drag::TimeMove || drag_ == Drag::StartEdge || drag_ == Drag::EndEdge)) {
        const tune::EditNote* now = ctx.edit->find(drag_note_);
        const tune::EditNote* was = drag_base_->find(drag_note_);
        if (now != nullptr && was != nullptr) {
            if (drag_ == Drag::PitchMove) {
                const double before = tune::target_midi(*was, drag_base_->scale, ctx.map.transpose_semitones) +
                                      ctx.map.transpose_semitones;
                ImGui::SetTooltip("%s\n%+.0f cents", tune::note_name(ctx.heard(*now), true).c_str(),
                                  (ctx.heard(*now) - before) * 100.0);
            } else {
                ImGui::SetTooltip("Start %.3f s\nLength %.0f ms",
                                  (now->start_s - ctx.map.offset_s) / ctx.map.rate,
                                  now->duration_s() / ctx.map.rate * 1000.0);
            }
        }
    } else if (ctx.edit != nullptr && drag_ == Drag::None && hover_note_ != 0 && hover_time_ > 0.55F &&
               ImGui::IsItemHovered()) {
        if (const tune::EditNote* n = ctx.edit->find(hover_note_)) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(tune::note_name(ctx.heard(*n), true).c_str());
            ImGui::TextDisabled("Detected %s",
                                tune::note_name(n->detected_midi + ctx.map.transpose_semitones, true).c_str());
            ImGui::TextDisabled("%.0f ms", n->duration_s() / ctx.map.rate * 1000.0);
            if (n->vibrato_rate_hz > 0.0F) {
                ImGui::TextDisabled("Vibrato %.1f Hz, %.0f cents", static_cast<double>(n->vibrato_rate_hz),
                                    static_cast<double>(n->vibrato_depth_cents));
            }
            ImGui::TextDisabled(tool_ == Tool::Split ? "Click to split here"
                                : tool_ == Tool::Time
                                    ? "Drag to move in time, edges to stretch"
                                    : "Drag up / down (Shift fine, Alt free)\nDouble-click: correct to scale");
            ImGui::EndTooltip();
        }
    }
    draw_analysis_card(ctx, l);
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + size.y));
    ImGui::Dummy(ImVec2(0.0F, 0.0F));
}

// ---------------------------------------------------------------------------------------------
// Controls, banner and inspector
// ---------------------------------------------------------------------------------------------

void PitchEditorView::draw_toolbar() {
    Context ctx;
    if (!build_context(ctx)) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Baccan Tune");
        return;
    }
    const float scale = ImGui::GetStyle().FontScaleDpi;
    ImGui::AlignTextToFramePadding();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(
        ImVec2(p.x, p.y + 4.0F * scale), ImVec2(p.x + 4.0F * scale, p.y + ImGui::GetFrameHeight() - 4.0F * scale),
        ctx.track_color, 2.0F);
    ImGui::Dummy(ImVec2(6.0F * scale, 0.0F));
    ImGui::SameLine();
    ImGui::TextDisabled("%s  /", ctx.track_name.c_str());
    ImGui::SameLine();
    ImGui::TextUnformatted(ctx.clip.name.c_str());
    ImGui::SameLine();
    if (ctx.edit != nullptr) {
        std::size_t notes = 0;
        std::size_t edited = 0;
        for (const tune::EditNote& n : ctx.edit->notes) {
            if (ctx.in_clip(n)) {
                ++notes;
                edited += n.is_unedited() ? 0U : 1U;
            }
        }
        ImGui::TextDisabled("   %zu notes, %zu edited", notes, edited);
    } else if (ctx.status.state == audio::TuneState::Queued || ctx.status.state == audio::TuneState::Running) {
        ImGui::TextDisabled("   analysing %.0f %%", static_cast<double>(ctx.status.progress) * 100.0);
    } else {
        ImGui::TextDisabled("   not analysed");
    }
    ImGui::SameLine(0.0F, 16.0F * scale);
    draw_render_notice(ctx);
    if (pending_detection_.has_value()) {
        const audio::TuneStatus s = service_.status(ctx.clip.audio_buffer, ctx.map.buffer_scale, *pending_detection_);
        ImGui::SameLine(0.0F, 12.0F * scale);
        ImGui::TextDisabled("Analysing with %s detection %.0f %%",
                            tune::detection_preset_name(tune::preset_of(*pending_detection_)),
                            static_cast<double>(s.progress) * 100.0);
    }
    if (!notice_.empty() && std::chrono::steady_clock::now() - notice_since_ < std::chrono::seconds(8)) {
        ImGui::SameLine(0.0F, 12.0F * scale);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kTextBright()), "%s", notice_.c_str());
    }
}

void PitchEditorView::draw_controls(Context& ctx) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float gap = 14.0F * scale;

    const bool playing_mix = own_transport_ && engine_.transport().is_playing();
    if (transport_button("##mix", "Play", false, playing_mix)) {
        play_in_mix(ctx);
    }
    ImGui::SetItemTooltip("Play the clip in the mix, from its start or the selected note (Shift+Enter).\n"
                          "Space starts and stops the transport.");
    ImGui::SameLine(0.0F, 3.0F * scale);
    if (transport_button("##solo", "Solo", false, solo_)) {
        hear_selection(ctx);
    }
    ImGui::SetItemTooltip("Hear the selected notes, or the whole clip, on their own (Enter),\n"
                          "with their edits and without the track's effects.");
    ImGui::SameLine(0.0F, 3.0F * scale);
    if (transport_button("##stop", "", true, false)) {
        stop_playback();
        engine_.submit_command(audio::EngineCommand::make_play(false));
    }
    ImGui::SetItemTooltip("Stop");
    {
        static constexpr std::array<const char*, 3> kModes{"Preview: off", "Preview: voice", "Preview: tone"};
        ImGui::SameLine(0.0F, 8.0F * scale);
        ImGui::SetNextItemWidth(ImGui::CalcTextSize(kModes[1]).x + ImGui::GetFrameHeight() + 16.0F * scale);
        if (ImGui::BeginCombo("##preview", kModes[static_cast<std::size_t>(preview_mode_)])) {
            for (std::size_t i = 0; i < kModes.size(); ++i) {
                if (ImGui::Selectable(kModes[i], static_cast<std::size_t>(preview_mode_) == i)) {
                    preview_mode_ = static_cast<PreviewMode>(i);
                    if (preview_changed_) {
                        preview_changed_(preview_mode_);
                    }
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("What you hear when you click or drag a note up and down:\n"
                              "the voice itself at its new pitch, a plain reference tone, or nothing.");
    }

    {
        static const char* const kTools[] = {"Pitch", "Time", "Split", "Boundary", "Add"};
        static const char* const kTips[] = {
            "Pitch tool (Ctrl+1): drag notes up and down; edges change start and end",
            "Time tool (Ctrl+2): drag notes left and right; edges stretch them",
            "Split tool (Ctrl+3): click a note to cut it in two",
            "Boundary tool (Ctrl+4): drag where a note starts or ends WITHOUT moving audio, e.g. to give a\n"
            "syllable its consonant. The edge two notes share moves for both. Nothing is stretched.",
            "Add tool (Ctrl+5): drag over audio that has no note to add one, at the pitch where you start.\n"
            "Where the audio has no reliable pitch you get an unpitched block (time and level only).",
        };
        flow(button_width("Pitch") + button_width("Time") + button_width("Split") + button_width("Boundary") +
                 button_width("Add") + 4.0F,
             gap);
        int tool = static_cast<int>(tool_);
        if (segmented("tool", kTools, kTips, 5, tool)) {
            tool_ = static_cast<Tool>(tool);
        }
    }
    {
        static const char* const kSnaps[] = {"Free", "Semitone", "Scale"};
        static const char* const kTips[] = {
            "No snapping: notes move by cents (and freely in time)",
            "Dragged notes land on semitones (Shift: fine, Alt: free)",
            "Dragged notes land on notes of the chosen scale (Shift: fine, Alt: free)",
        };
        const float width = ImGui::CalcTextSize("Snap").x + button_width("Free") + button_width("Semitone") +
                            button_width("Scale") + 8.0F * scale;
        flow(width, gap);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Snap");
        ImGui::SameLine(0.0F, 6.0F * scale);
        int snap = static_cast<int>(snap_);
        if (segmented("snap", kSnaps, kTips, 3, snap)) {
            snap_ = static_cast<tune::SnapMode>(snap);
        }
    }
    {
        // Note detection: Sensitivity presets and the Advanced settings, per clip.
        char label[64];
        std::snprintf(label, sizeof label, "Detection: %s%s###detection",
                      tune::detection_preset_name(tune::preset_of(ctx.detection)),
                      pending_detection_.has_value() ? "..." : "");
        flow(button_width(label) - ImGui::CalcTextSize("###detection").x, gap);
        if (ImGui::Button(label)) {
            ImGui::OpenPopup("##detection");
        }
        ImGui::SetItemTooltip("How notes are found in this clip: Strict, Normal or Sensitive, and Advanced settings.\n"
                              "Sensitive finds short, quiet and half-spoken words too. Saved with the project.");
        draw_detection_popup(ctx);
        draw_detection_confirm(ctx);
    }
    const tune::Scale current = ctx.edit != nullptr ? ctx.edit->scale : tune::Scale{};
    ImGui::BeginDisabled(ctx.edit == nullptr || ctx.frozen);
    {
        flow(ImGui::GetFontSize() * 17.0F, gap);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Key");
        ImGui::SameLine(0.0F, 6.0F * scale);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 3.8F);
        tune::Scale chosen = current;
        bool changed = false;
        if (ImGui::BeginCombo("##key", tune::pitch_class_name(current.key))) {
            for (int k = 0; k < 12; ++k) {
                if (ImGui::Selectable(tune::pitch_class_name(k), current.key == k)) {
                    chosen.key = static_cast<std::uint8_t>(k);
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Root of the scale used by pitch correction and scale snapping");
        ImGui::SameLine(0.0F, 3.0F * scale);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.5F);
        if (ImGui::BeginCombo("##scale", tune::scale_type_name(current.type), ImGuiComboFlags_HeightLargest)) {
            for (int i = 0; i < tune::kScaleTypeCount; ++i) {
                const auto type = static_cast<tune::ScaleType>(i);
                if (ImGui::Selectable(tune::scale_type_name(type), current.type == type)) {
                    chosen.type = type;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Scale: highlighted in the grid; \"Correct pitch\" pulls notes onto it");
        if (changed) {
            (void)bus_.set_pitch_scale(track_id_, clip_id_, ctx.seed, chosen);
        }
    }
    {
        // "Correct pitch": the selection, or every note.
        float amount = 0.0F;
        int count = 0;
        if (ctx.edit != nullptr) {
            for (const tune::EditNote& n : ctx.edit->notes) {
                if (selected_.empty() ? ctx.in_clip(n) : is_selected(n.id)) {
                    amount += n.correction;
                    ++count;
                }
            }
        }
        amount = count > 0 ? amount * 100.0F / static_cast<float>(count) : 0.0F;
        flow(ImGui::CalcTextSize("Correct pitch").x + 150.0F * scale, gap);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Correct pitch");
        ImGui::SameLine(0.0F, 6.0F * scale);
        ImGui::SetNextItemWidth(140.0F * scale);
        std::vector<std::uint32_t> ids = selected_;
        if (ids.empty() && ctx.edit != nullptr) {
            for (const tune::EditNote& n : ctx.edit->notes) {
                if (ctx.in_clip(n)) {
                    ids.push_back(n.id);
                }
            }
        }
        if (ImGui::SliderFloat("##correct", &amount, 0.0F, 100.0F, selected_.empty() ? "%.0f %% (all)" : "%.0f %% (sel.)") &&
            !ids.empty()) {
            (void)bus_.correct_pitch(track_id_, clip_id_, ctx.seed, ids, amount / 100.0F, std::nullopt, std::nullopt,
                                     true);
        }
        if (ImGui::IsItemDeactivated()) {
            bus_.break_coalescing();
        }
        ImGui::SetItemTooltip("Pull the notes towards the nearest note of the scale: 0 %% as sung, 100 %% on pitch.\n"
                              "Applies to the selected notes, or to all of them. Vibrato is kept.");
    }
    {
        // Ready-made sounds, from natural correction to the robotic autotune effect.
        flow(button_width("Style..."), gap);
        if (ImGui::Button("Style...")) {
            ImGui::OpenPopup("##pitch_style");
        }
        ImGui::SetItemTooltip("Natural, tight or robotic (hard tune) correction and voice colour,\n"
                              "for the selected notes or all of them. Set Key and scale first.");
        if (ImGui::BeginPopup("##pitch_style")) {
            ImGui::TextDisabled(selected_.empty() ? "All notes" : "Selected notes");
            ImGui::Separator();
            draw_style_items(ctx);
            ImGui::EndPopup();
        }
    }
    ImGui::EndDisabled();
    {
        // Harmony voices (stage 5). It only adds tracks, so a frozen source is fine.
        flow(button_width("Harmony..."), gap);
        if (ImGui::Button("Harmony...")) {
            harmony_.open();
        }
        const ImVec2 a = ImGui::GetItemRectMin();
        const ImVec2 b = ImGui::GetItemRectMax();
        harmony_rect_ = ImVec4(a.x, a.y, b.x, b.y);
        ImGui::SetItemTooltip("Make extra voices (third, fifth, octave...) from this melody,\n"
                              "each on its own new track: \"Create harmony track\".");
    }
    {
        // 0.2: the corrected notes drive a Baccan Vocoder that speaks with this voice. Only adds
        // or updates a track, so a frozen source is fine.
        flow(button_width("Vocoder..."), gap);
        if (ImGui::Button("Vocoder...")) {
            vocoder_message_.clear();
            ImGui::OpenPopup("##pitch_vocoder");
        }
        ImGui::SetItemTooltip("Send the notes as you corrected them to a Baccan Vocoder:\n"
                              "its synth sings this melody with this voice, no MIDI keyboard needed.");
        if (ImGui::BeginPopup("##pitch_vocoder")) {
            ImGui::TextUnformatted("Send notes to vocoder");
            ImGui::TextDisabled("A track with a Baccan Vocoder plays these notes; this voice shapes them.\n"
                                "Send again after more edits: the same track is updated.");
            ImGui::Separator();
            ImGui::Checkbox("Mute this voice (hear only the vocoder)", &vocoder_mute_voice_);
            ImGui::SetNextItemWidth(160.0F * scale);
            ImGui::SliderInt("Octave", &vocoder_octave_, -2, 2, "%+d");
            ImGui::BeginDisabled(ctx.edit == nullptr);
            if (ImGui::Button("Send notes to vocoder")) {
                ai::VocoderRequest request;
                request.mute_voice = vocoder_mute_voice_;
                request.octave = vocoder_octave_;
                const ai::VocoderResult sent = ai::send_to_vocoder(bus_, track_id_, clip_id_, ctx.seed, request);
                if (sent.ok()) {
                    const core::TrackModel* made = bus_.model().find_track(sent.track_id);
                    vocoder_message_ = std::to_string(sent.notes) + " notes " + (sent.created ? "sent to the new track \"" : "updated on \"") +
                                       (made != nullptr ? made->name : std::string("vocoder")) + "\".";
                } else {
                    vocoder_message_ = sent.error;
                }
            }
            ImGui::EndDisabled();
            if (ctx.edit == nullptr) {
                ImGui::TextDisabled("Analyse the clip first.");
            }
            if (!vocoder_message_.empty()) {
                ImGui::TextWrapped("%s", vocoder_message_.c_str());
            }
            ImGui::EndPopup();
        }
    }
    {
        flow(button_width("Fit") + button_width("Follow") + button_width("Inspector") + 6.0F * scale, gap);
        if (ImGui::Button("Fit")) {
            fit_pending_ = true;
        }
        ImGui::SetItemTooltip("Zoom to the whole clip (Ctrl+0).\nWheel: scroll; Shift+wheel: sideways; "
                              "Ctrl+wheel: zoom time;\nCtrl+Shift or Alt+wheel: zoom pitch; middle drag: pan.");
        const auto toggle = [&](const char* label, bool& on, const char* tip) {
            ImGui::SameLine(0.0F, 3.0F * scale);
            const bool was = on;
            if (was) {
                ImGui::PushStyleColor(ImGuiCol_Button, tokens().accent_lo);
            }
            if (ImGui::Button(label)) {
                on = !on;
            }
            if (was) {
                ImGui::PopStyleColor();
            }
            ImGui::SetItemTooltip("%s", tip);
        };
        toggle("Follow", follow_, "Scroll with the playhead while playing");
        toggle("Inspector", show_inspector_, "Show the note inspector");
    }
}

void PitchEditorView::draw_render_notice(const Context& ctx) {
    // A chip in the header row, only when it has something to say: the track is frozen, or what
    // plays is not (yet) the current edit.
    render_notice_.clear();
    std::string strong;
    std::string rest;
    std::string tip;
    bool failed = false;
    if (ctx.frozen) {
        strong = "Track frozen";
        rest = "read only";
        tip = "Unfreeze the track to edit its notes.";
    } else if (renderer_ != nullptr) {
        const audio::TuneRenderStatus status = renderer_->status(track_id_, clip_id_);
        // Quick renders (a dragged note) finish before the chip would show: no flicker.
        if (status.pending() && status.pending_ms > 150.0) {
            const int percent = static_cast<int>(std::lround(static_cast<double>(status.progress) * 100.0));
            strong = status.state == audio::TuneRenderState::Analysing ? "Preparing" : "Rendering";
            rest = (status.state == audio::TuneRenderState::Analysing ? "analysing " : "") + std::to_string(percent) +
                   " %";
            tip = "Your edits are being rendered. Playback does not wait: it plays the newest finished\n"
                  "audio, and a preview around the playhead comes first.";
        } else if (status.state == audio::TuneRenderState::Failed) {
            failed = true;
            strong = "Edits not rendered";
            rest = status.error.empty() ? std::string("playing the previous audio") : status.error;
            tip = "The newest edits could not be rendered. Change a note to try again.";
        }
    }
    if (strong.empty()) {
        // Harmony voices made here, rendered one after the other.
        if (std::string voices = harmony_.progress_text(bus_, renderer_); !voices.empty()) {
            strong = "Rendering harmony";
            rest = std::move(voices);
            tip = "The new voices are rendered one after the other. Until a voice is ready it plays\n"
                  "the melody unchanged.";
        }
    }
    if (strong.empty()) {
        ImGui::Dummy(ImVec2(1.0F, ImGui::GetFrameHeight())); // the header keeps its height
        return;
    }
    render_notice_ = strong + " " + rest;
    const float scale = ImGui::GetStyle().FontScaleDpi;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // The header's Float / Dock button needs its room on the right.
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x - 80.0F * scale;
    const float pad = 9.0F * scale;
    const float full = text_size(strong.c_str()).x + text_size(rest.c_str()).x + pad * 3.0F;
    const float brief = text_size(strong.c_str()).x + pad * 2.0F;
    const float h = ImGui::GetFrameHeight();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float room = right - pos.x;
    const float w = room >= full ? full : std::min(brief, std::max(room, 40.0F * scale));
    ImGui::Dummy(ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    const ImU32 fill = failed ? mix(tokens().danger, tokens().canvas, 0.75F) : mix(tokens().accent, tokens().canvas, 0.75F);
    const ImU32 line = failed ? with_alpha(tokens().danger, 200) : with_alpha(tokens().accent, 170);
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), fill, h * 0.5F);
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), line, h * 0.5F);
    dl->PushClipRect(pos, ImVec2(pos.x + w - pad * 0.5F, pos.y + h), true);
    const float y = pos.y + (h - ImGui::GetFontSize()) * 0.5F;
    text_at(dl, ImVec2(pos.x + pad, y), failed ? mix(tokens().danger, tokens().text, 0.4F) : mix(tokens().accent_hi, tokens().text, 0.25F),
            strong.c_str());
    if (w >= full) {
        text_at(dl, ImVec2(pos.x + pad * 2.0F + text_size(strong.c_str()).x, y), mix(tokens().text, tokens().accent, 0.3F),
                rest.c_str());
    }
    dl->PopClipRect();
    if (hovered) {
        ImGui::SetTooltip("%s", tip.c_str());
    }
}

void PitchEditorView::draw_inspector_selection(Context& ctx) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const tune::EditNote* first = ctx.edit->find(selected_.front());
    if (first == nullptr) {
        return;
    }
    const tune::EditNote n = *first;
    const double transpose = ctx.map.transpose_semitones;
    const double heard = ctx.heard(n);
    const bool multi = selected_.size() > 1;

    if (n.unpitched && !multi) {
        // Audio with no reliable pitch: time and level only, until it is converted to a note.
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.7F);
        ImGui::TextUnformatted("No pitch");
        ImGui::PopFont();
        ImGui::PushTextWrapPos(0.0F);
        ImGui::TextDisabled("Audio the analysis gave no note (a short or spoken word, a consonant, a breath). Drag it "
                            "in time, split it, or change its level; it is never re-pitched.");
        ImGui::PopTextWrapPos();
        ImGui::Text("%.0f ms", n.duration_s() / ctx.map.rate * 1000.0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Level");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        float gain = n.gain_db;
        ImGui::BeginDisabled(ctx.frozen);
        if (ImGui::SliderFloat("##block_gain", &gain, tune::kMinNoteGainDb, 12.0F, "%+.1f dB",
                               ImGuiSliderFlags_AlwaysClamp)) {
            edit_selected(ctx, [&](tune::EditNote& note) { note.gain_db = gain; });
        }
        if (ImGui::IsItemDeactivated()) {
            bus_.break_coalescing();
        }
        const bool pitched = ctx.contour() != nullptr &&
                             tune::reliable_pitch(*ctx.contour(), n.source_start_s, n.source_end_s).has_value();
        ImGui::BeginDisabled(!pitched);
        if (ImGui::Button("Convert to note")) {
            convert_selection(ctx);
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("%s", pitched ? "Make it a note at the pitch found in it, so it can be re-pitched."
                                            : "No reliable pitch in this audio: it can only be moved, split and "
                                              "changed in level. A Sensitive detection may find more.");
        ImGui::EndDisabled();
        return;
    }

    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.7F);
    if (multi) {
        ImGui::Text("%zu notes", selected_.size());
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(mix(tokens().text, tokens().info, 0.6F)), "%s", tune::note_name(heard).c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%+.0f c", (heard - std::round(heard)) * 100.0);
    }
    ImGui::PopFont();

    const float label_w = ImGui::CalcTextSize("Tracking").x + 16.0F * scale;
    const auto row = [&](const char* label) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", label);
        ImGui::SameLine(label_w);
        ImGui::SetNextItemWidth(-FLT_MIN);
    };
    // A slider that edits every selected note; right-click offers reset and typing a value.
    const auto slider = [&](const char* label, float value, float lo, float hi, float def, const char* format,
                            const char* tip, const auto& apply) {
        row(label);
        ImGui::PushID(label);
        float v = value;
        if (ImGui::SliderFloat("##v", &v, lo, hi, format, ImGuiSliderFlags_AlwaysClamp)) {
            edit_selected(ctx, [&](tune::EditNote& note) { apply(note, v); });
        }
        if (ImGui::IsItemDeactivated()) {
            bus_.break_coalescing();
        }
        ImGui::SetItemTooltip("%s", tip);
        const auto hooks = widgets::number_hooks(format);
        if (widgets::value_context_menu("##menu", &v, lo, hi, def, &hooks)) {
            bus_.break_coalescing();
            edit_selected(ctx, [&](tune::EditNote& note) { apply(note, v); });
            bus_.break_coalescing();
        }
        ImGui::PopID();
    };

    ImGui::BeginDisabled(ctx.frozen);
    ImGui::SeparatorText("Pitch");
    {
        row("Offset");
        float offset = n.offset_cents;
        if (ImGui::DragFloat("##offset", &offset, 1.0F, -tune::kMaxOffsetCents, tune::kMaxOffsetCents, "%+.0f cents",
                             ImGuiSliderFlags_AlwaysClamp)) {
            const float delta = offset - n.offset_cents;
            edit_selected(ctx, [&](tune::EditNote& note) { note.offset_cents += delta; });
        }
        if (ImGui::IsItemDeactivated()) {
            bus_.break_coalescing();
        }
        ImGui::SetItemTooltip("Shift from the detected pitch (drag, or double-click to type)");
        const float bw = (ImGui::GetContentRegionAvail().x - 3.0F * 3.0F * scale) / 4.0F;
        const auto step = [&](const char* label, int steps, bool cents, const char* tip) {
            if (ImGui::Button(label, ImVec2(bw, 0.0F))) {
                transpose_selection(ctx, steps, cents);
            }
            ImGui::SetItemTooltip("%s", tip);
        };
        step("-1", -1, false, "Down one step (Down arrow)");
        ImGui::SameLine(0.0F, 3.0F * scale);
        step("-10c", -1, true, "Down 10 cents (Shift+Down)");
        ImGui::SameLine(0.0F, 3.0F * scale);
        step("+10c", 1, true, "Up 10 cents (Shift+Up)");
        ImGui::SameLine(0.0F, 3.0F * scale);
        step("+1", 1, false, "Up one step (Up arrow)");
    }
    slider("Correct", n.correction * 100.0F, 0.0F, 100.0F, 0.0F, "%.0f %%", "Pull towards the scale",
           [](tune::EditNote& note, float v) { note.correction = v / 100.0F; });
    {
        bool hard = n.hard;
        row("Robotic");
        if (ImGui::Checkbox("##hard", &hard)) {
            bus_.break_coalescing();
            edit_selected(ctx, [hard](tune::EditNote& note) {
                note.hard = hard;
                note.correction = hard ? 1.0F : note.correction;
            });
        }
        ImGui::SetItemTooltip("Hard tune: the pitch is held exactly on the note and jumps to the next one\n"
                              "(the autotune effect). Drift and vibrato are ignored.");
    }
    ImGui::BeginDisabled(n.hard);
    slider("Drift", n.drift_scale * 100.0F, 0.0F, 200.0F, 100.0F, "%.0f %%",
           "Slow pitch drift: 0 % flat, 100 % as sung", [](tune::EditNote& note, float v) { note.drift_scale = v / 100.0F; });
    slider("Vibrato", n.vibrato_scale * 100.0F, 0.0F, 200.0F, 100.0F, "%.0f %%",
           "Vibrato depth: 0 % none, 100 % as sung, 200 % twice",
           [](tune::EditNote& note, float v) { note.vibrato_scale = v / 100.0F; });
    ImGui::EndDisabled();

    ImGui::SeparatorText("Voice");
    slider("Formant", n.formant_cents / 100.0F, -12.0F, 12.0F, 0.0F, "%+.1f st",
           "Formant shift: the voice's character, independent of the pitch",
           [](tune::EditNote& note, float v) { note.formant_cents = v * 100.0F; });
    slider("Level", std::max(n.gain_db, -24.0F), -24.0F, 12.0F, 0.0F, "%+.1f dB", "Level of the note",
           [](tune::EditNote& note, float v) { note.gain_db = v; });
    {
        bool muted = n.gain_db <= tune::kMinNoteGainDb;
        row("");
        if (ImGui::Checkbox("Mute", &muted)) {
            bus_.break_coalescing();
            edit_selected(ctx, [&](tune::EditNote& note) { note.gain_db = muted ? tune::kMinNoteGainDb : 0.0F; });
            bus_.break_coalescing();
        }
    }

    if (!multi) {
        ImGui::SeparatorText("Timing");
        const auto time_field = [&](const char* label, double value, bool is_start) {
            row(label);
            float v = static_cast<float>(value);
            ImGui::PushID(label);
            if (ImGui::DragFloat("##t", &v, 0.002F, 0.0F, 36000.0F, "%.3f s")) {
                const double seconds = static_cast<double>(v) * ctx.map.rate; // source seconds
                const std::uint32_t id = n.id;
                (void)bus_.edit_pitch(
                    track_id_, clip_id_, ctx.seed, "Edit Note Timing",
                    [&](tune::PitchEdit& edit) {
                        if (is_start) {
                            return tune::set_note_start(edit, id, ctx.map.offset_s + seconds);
                        }
                        const tune::EditNote* note = edit.find(id);
                        return note != nullptr && tune::set_note_end(edit, id, note->start_s + seconds);
                    },
                    core::CommandBus::PitchGesture::Notes);
            }
            if (ImGui::IsItemDeactivated()) {
                bus_.break_coalescing();
            }
            ImGui::SetItemTooltip(is_start ? "Where the note starts, from the start of the clip"
                                           : "How long the note lasts");
            ImGui::PopID();
        };
        time_field("Start", (n.start_s - ctx.map.offset_s) / ctx.map.rate, true);
        time_field("Length", n.duration_s() / ctx.map.rate, false);
    }
    ImGui::EndDisabled();

    if (!multi) {
        ImGui::SeparatorText("Detected");
        const auto info = [&](const char* label, const std::string& value) {
            ImGui::TextDisabled("%s", label);
            ImGui::SameLine(label_w);
            ImGui::TextUnformatted(value.c_str());
        };
        char text[64];
        info("Pitch", tune::note_name(n.detected_midi + transpose, true));
        if (n.vibrato_rate_hz > 0.0F) {
            std::snprintf(text, sizeof text, "%.1f Hz, %.0f c", static_cast<double>(n.vibrato_rate_hz),
                          static_cast<double>(n.vibrato_depth_cents));
        } else {
            std::snprintf(text, sizeof text, "none");
        }
        info("Vibrato", text);
        std::snprintf(text, sizeof text, "%+.0f cents%s", static_cast<double>(n.drift_cents),
                      n.is_glide ? " (glide)" : "");
        info("Drift", text);
        std::snprintf(text, sizeof text, "%.0f %% sure", static_cast<double>(n.confidence) * 100.0);
        info("Tracking", text);
    }

    ImGui::Spacing();
    const float bw = (ImGui::GetContentRegionAvail().x - 3.0F * scale) / 2.0F;
    if (ImGui::Button("Hear", ImVec2(bw, 0.0F))) {
        hear_selection(ctx);
    }
    ImGui::SetItemTooltip("Hear the selection on its own, with its edits (Enter)");
    ImGui::SameLine(0.0F, 3.0F * scale);
    ImGui::BeginDisabled(ctx.frozen);
    if (ImGui::Button("Split", ImVec2(bw, 0.0F))) {
        split_at_playhead(ctx);
    }
    ImGui::SetItemTooltip("Split at the playhead (Ctrl+B); or use the Split tool and click");
    ImGui::BeginDisabled(!multi);
    if (ImGui::Button("Merge", ImVec2(bw, 0.0F))) {
        merge_selection(ctx);
    }
    ImGui::SetItemTooltip("Join neighbouring notes into one (Ctrl+J)");
    ImGui::EndDisabled();
    ImGui::SameLine(0.0F, 3.0F * scale);
    ImGui::BeginDisabled(ctx.clip.pitch_edit == nullptr);
    if (ImGui::Button("Reset", ImVec2(bw, 0.0F))) {
        reset_selection(ctx);
    }
    ImGui::SetItemTooltip("Back to the detected pitch and timing (Delete)");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
}

void PitchEditorView::draw_inspector_clip(Context& ctx) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.3F);
    ImGui::TextUnformatted("Whole clip");
    ImGui::PopFont();
    ImGui::TextDisabled("%.2f s of %.2f s source", ctx.length_s, ctx.map.source_duration_s);
    if (ctx.map.rate != 1.0) {
        ImGui::TextDisabled("Speed x%.3f%s", ctx.map.rate,
                            ctx.map.transpose_semitones != 0.0 ? " (varispeed)" : "");
    }
    ImGui::BeginDisabled(ctx.edit == nullptr || ctx.frozen);
    ImGui::SeparatorText("Pitch drift");
    {
        float removal = 0.0F;
        int count = 0;
        std::vector<std::uint32_t> ids;
        if (ctx.edit != nullptr) {
            for (const tune::EditNote& n : ctx.edit->notes) {
                if (ctx.in_clip(n)) {
                    removal += std::clamp(1.0F - n.drift_scale, 0.0F, 1.0F);
                    ids.push_back(n.id);
                    ++count;
                }
            }
        }
        removal = count > 0 ? removal * 100.0F / static_cast<float>(count) : 0.0F;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::SliderFloat("##drift_all", &removal, 0.0F, 100.0F, "remove %.0f %%") && !ids.empty()) {
            (void)bus_.correct_pitch(track_id_, clip_id_, ctx.seed, ids, std::nullopt, removal / 100.0F, std::nullopt,
                                     true);
        }
        if (ImGui::IsItemDeactivated()) {
            bus_.break_coalescing();
        }
        ImGui::SetItemTooltip("Flatten the slow pitch drift inside every note (vibrato is kept)");
    }
    ImGui::SeparatorText("Edits");
    ImGui::BeginDisabled(ctx.clip.pitch_edit == nullptr);
    if (ImGui::Button("Reset all edits", ImVec2(-FLT_MIN, 0.0F))) {
        (void)bus_.clear_pitch_edit(track_id_, clip_id_);
        selected_.clear();
    }
    ImGui::SetItemTooltip("Remove every pitch edit of this clip, including splits (undo restores them)");
    ImGui::EndDisabled();
    if (ImGui::Button("Detect notes again", ImVec2(-FLT_MIN, 0.0F))) {
        (void)bus_.clear_pitch_edit(track_id_, clip_id_);
        selected_.clear();
        (void)service_.request(ctx.clip.audio_buffer, ctx.map.buffer_scale, true);
    }
    ImGui::SetItemTooltip("Analyse the audio again; this discards the clip's edits (undoable)");
    ImGui::EndDisabled();

    ImGui::SeparatorText("How to");
    static constexpr std::array<std::array<const char*, 2>, 10> kHelp{{
        {"Drag", "pitch (Shift fine)"},
        {"Edges", "note start / end"},
        {"2x click", "correct to scale"},
        {"Up / Down", "move a step"},
        {"Ctrl+B", "split at playhead"},
        {"Ctrl+J", "merge"},
        {"Del", "reset notes"},
        {"Enter", "hear selection"},
        {"Ctrl+wheel", "zoom time"},
        {"Ctrl+0", "fit"},
    }};
    for (const auto& [key, what] : kHelp) {
        ImGui::TextUnformatted(key);
        ImGui::SameLine(ImGui::CalcTextSize("Ctrl+wheel").x + 14.0F * scale);
        ImGui::TextDisabled("%s", what);
    }
}

void PitchEditorView::draw_inspector(Context& ctx) {
    if (ctx.edit != nullptr && !selected_.empty()) {
        draw_inspector_selection(ctx);
    } else {
        draw_inspector_clip(ctx);
    }
}

void PitchEditorView::draw() {
    Context ctx;
    const float scale = ImGui::GetStyle().FontScaleDpi;
    if (!build_context(ctx)) {
        end_drag();
        stop_playback();
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 c(origin.x + avail.x * 0.5F, origin.y + avail.y * 0.42F);
        // A few blobs as an emblem.
        for (int i = 0; i < 5; ++i) {
            const float x = c.x + static_cast<float>(i - 2) * 34.0F * scale;
            static constexpr std::array<float, 5> kUp{6.0F, -8.0F, -20.0F, -4.0F, -12.0F};
            const float y = c.y - 34.0F * scale + kUp[static_cast<std::size_t>(i)] * scale;
            dl->AddRectFilled(ImVec2(x - 15.0F * scale, y - 6.0F * scale), ImVec2(x + 15.0F * scale, y + 6.0F * scale),
                              i == 2 ? kBlobSelected().middle : kBlobNormal().middle, 6.0F * scale);
        }
        const char* title = has_target_ ? "The clip is no longer there" : "No clip to edit";
        const char* help = has_target_ ? "Undo, or choose Edit pitch... on another audio clip."
                                       : "Right-click an audio clip on the Timeline and choose Edit pitch...";
        text_at(dl, ImVec2(c.x - text_size(title, 1.25F).x * 0.5F, c.y), kTextBright(), title, 1.25F);
        text_at(dl, ImVec2(c.x - text_size(help).x * 0.5F, c.y + ImGui::GetFontSize() * 1.9F), kTextDim(), help);
        return;
    }
    update_playback(ctx);
    update_preview(ctx);
    draw_controls(ctx);
    (void)build_context(ctx);
    harmony_.draw(bus_, renderer_, {track_id_, clip_id_, ctx.edit, ctx.seed});
    (void)build_context(ctx);

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    if (avail.x < 160.0F * scale || avail.y < 120.0F * scale) {
        return;
    }
    const bool inspector = show_inspector_ && avail.x > 560.0F * scale;
    const float inspector_w = inspector ? std::clamp(avail.x * 0.22F, 224.0F * scale, 272.0F * scale) : 0.0F;
    const float gap = 6.0F * scale;
    draw_canvas(ctx, ImVec2(avail.x - (inspector ? inspector_w + gap : 0.0F), avail.y));
    if (inspector) {
        ImGui::SetCursorScreenPos(ImVec2(origin.x + avail.x - inspector_w, origin.y));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, tokens().card);
        if (ImGui::BeginChild("##inspector", ImVec2(inspector_w, avail.y),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
            (void)build_context(ctx);
            draw_inspector(ctx);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }
    (void)build_context(ctx);
    handle_shortcuts(ctx);
}

} // namespace baccan::ui

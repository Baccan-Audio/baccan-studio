#pragma once

#include <imgui.h>

#include <span>
#include <string>
#include <string_view>

/// The Baccan widget kit (docs/UI_DESIGN.md): the few controls every panel is built from, drawn
/// with the theme tokens (ui/theme.hpp) and the bundled fonts (ui/fonts.hpp).
///
/// Overflow rule: no kit widget draws outside the room it is given. Text that does not fit is
/// elided ("…") with the full text in a tooltip; rows of controls wrap with `same_line_or_wrap`;
/// choices that do not fit as a row turn into a drop-down (`segmented`, `adaptive_tabs`).
/// The knob and the level meter live in ui/widgets.hpp and follow the same rules.
namespace baccan::ui::kit {

// ---- Layout ---------------------------------------------------------------------------------

/// The UI scale (display content scale times the user's UI scale): multiply design pixels by it.
[[nodiscard]] float scale() noexcept;

/// Puts the next item on the current line if `next_width` still fits there (with the usual item
/// spacing, or `spacing` when >= 0); otherwise starts a new line. Use instead of a bare
/// `ImGui::SameLine()` before anything in a toolbar.
void same_line_or_wrap(float next_width, float spacing = -1.0F);

/// Width of a framed button showing `label` (text + frame padding).
[[nodiscard]] float button_width(const char* label) noexcept;
/// Width of an icon button.
[[nodiscard]] float icon_button_width() noexcept;

/// `text` shortened with "…" so it is at most `max_width` pixels wide (whole UTF-8 characters).
[[nodiscard]] std::string elide(std::string_view text, float max_width);

/// Text that never runs past `max_width` (<= 0: the room left on the line); elided text shows
/// the whole of it in a tooltip. `color` 0 = the theme's text colour.
void text_fit(std::string_view text, float max_width = 0.0F, ImU32 color = 0);

/// Width of the slot `readout` gives `text`: that of `widest`, or its own if it is ever longer.
[[nodiscard]] float readout_width(const char* text, const char* widest) noexcept;

/// A value that changes while it is shown (a load, a position, a rate) in a slot as wide as
/// `widest` (a sample such as "000.0.000"), so what follows it on the row stays where it is.
/// `color` 0 = the theme's text colour.
void readout(const char* text, const char* widest, ImU32 color = 0);

// ---- Typography -----------------------------------------------------------------------------

/// A section caption: small, upper case, dimmed (one per group of controls).
void caption(const char* text);
/// A title in the strong weight.
void title(const char* text);

// ---- Buttons and toggles ------------------------------------------------------------------

/// A square button showing a Lucide icon (`icons::k...`) with a tooltip. `active` paints it in
/// the accent colour (or `active_color`), for toggles.
bool icon_button(const char* id, const char* icon, const char* tooltip, bool active = false,
                 ImU32 active_color = 0);

/// A framed text button that elides its label to `width` (0 = its natural width, but never
/// wider than the room left on the line).
bool button(const char* label, float width = 0.0F);

/// A rounded toggle ("pill"): filled with `on_color` (default: the accent) when `on`. Returns
/// true when clicked. `width` 0 = fits the label.
bool toggle_pill(const char* label, bool on, ImU32 on_color = 0, float width = 0.0F);

/// A small rounded badge with a coloured dot (read-only status: "Loading", "Frozen", ...).
void pill(const char* text, ImU32 color);

// ---- Choices --------------------------------------------------------------------------------

/// One choice of a segmented control or of `adaptive_tabs`.
struct Choice {
    const char* label = "";
    const char* icon = nullptr;    ///< optional Lucide icon, used when the labels do not fit
    const char* tooltip = nullptr; ///< optional
};

/// A row of mutually exclusive buttons. When the row does not fit in `width` (0 = the room left)
/// it becomes a drop-down of the same choices. Returns true when `*index` changed.
bool segmented(const char* id, int* index, std::span<const Choice> choices, float width = 0.0F);

/// Tabs that never hide: full labels when they fit, icons (with tooltips) when only those fit,
/// otherwise a drop-down. Returns true when `*index` changed. Draw the selected page after it.
bool adaptive_tabs(const char* id, int* index, std::span<const Choice> choices);

// ---- Editor toolbars ------------------------------------------------------------------------

/// One step of a grid snap.
struct SnapStep {
    const char* label = "";
    double beats = 0.0;
};

/// Grid snap as a magnet toggle (on / off, remembering the step) and a small drop-down for the
/// step. `*step_beats` 0 = off; `*last_step` keeps the step to come back to. Returns true when
/// `*step_beats` changed.
bool snap_control(const char* id, double* step_beats, double* last_step, std::span<const SnapStep> steps);
[[nodiscard]] float snap_control_width(std::span<const SnapStep> steps);

/// Zoom out / zoom in icon buttons that scale `*value` by 1.25 within [min, max]. `what` names
/// the zoom in the tooltips ("horizontal zoom"). Returns true when `*value` changed.
bool zoom_buttons(const char* id, float* value, float min_value, float max_value, const char* what);
[[nodiscard]] float zoom_buttons_width();

// ---- Containers ---------------------------------------------------------------------------

/// A card: a rounded child region with a caption bar. `size` as for ImGui::BeginChild (0 = fill
/// / fit). Always pair with end_card(), whatever it returns.
bool begin_card(const char* id, const char* caption_text, ImVec2 size = ImVec2(0.0F, 0.0F));
void end_card();

// ---- Value controls -----------------------------------------------------------------------

/// A vertical fader with a cap, in dB between `min_db` and `max_db` (0 dB mark drawn). Drag to
/// move (Shift: fine); double-click resets to 0 dB. Returns true when the value changed; check
/// ImGui::IsItemDeactivatedAfterEdit() for the end of a drag.
bool fader(const char* id, float* value_db, float min_db, float max_db, ImVec2 size);

/// Position (0..1) of `value_db` on a fader: 0 dB sits at about 3/4 of the travel.
[[nodiscard]] float fader_position(float value_db, float min_db, float max_db) noexcept;
[[nodiscard]] float fader_value(float position, float min_db, float max_db) noexcept;

} // namespace baccan::ui::kit

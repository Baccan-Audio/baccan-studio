#pragma once

#include <imgui.h>

#include <cstdint>
#include <optional>
#include <string_view>

namespace baccan::ui {

/// The two interface themes (docs/UI_DESIGN.md). Only a light / dark choice for now.
enum class ThemeId : std::uint8_t {
    Graphite, ///< dark, warm amber accent (the default)
    Daylight, ///< light
};

/// "graphite" / "daylight" (the value of the `theme` setting).
[[nodiscard]] std::string_view theme_name(ThemeId id) noexcept;
/// Reads a `theme` setting value; std::nullopt for anything else.
[[nodiscard]] std::optional<ThemeId> parse_theme(std::string_view name) noexcept;

/// Design tokens: every colour the interface draws comes from here, so both themes work
/// everywhere (ImGui widgets, custom drawing, the first-party editors). Read them with
/// `tokens()`; never hard-code a colour in a panel.
struct Tokens {
    bool dark = true;

    // ---- Surfaces, darkest (canvas) to brightest in Graphite; inverted steps in Daylight ----
    ImU32 canvas;       ///< timeline / editor backgrounds, child windows
    ImU32 window;       ///< panel background
    ImU32 frame;        ///< input fields, sliders, inactive pills
    ImU32 raised;       ///< buttons, cards' headers, hovered rows
    ImU32 raised_hi;    ///< pressed / hovered buttons
    ImU32 card;         ///< cards and strips (a step above the panel)
    ImU32 hairline;     ///< 1 px separators and card borders
    ImU32 shadow;       ///< soft drop shadows (stacked translucent rects)

    // ---- Text -------------------------------------------------------------------------------
    ImU32 text;         ///< body text and values
    ImU32 text_dim;     ///< labels, captions, units
    ImU32 text_faint;   ///< placeholders, disabled
    ImU32 on_accent;    ///< text on an accent fill

    // ---- Accent: "active / on / selected" only ----------------------------------------------
    ImU32 accent;
    ImU32 accent_hi;    ///< hovered accent
    ImU32 accent_lo;    ///< pressed accent, selected-but-unfocused
    ImU32 accent_soft;  ///< translucent accent wash (selection, drop targets)

    // ---- Meaning ----------------------------------------------------------------------------
    ImU32 record;       ///< record / arm
    ImU32 mute;         ///< mute toggles
    ImU32 solo;         ///< solo toggles
    ImU32 danger;
    ImU32 warning;
    ImU32 success;
    ImU32 info;         ///< secondary hue (sends, aux, links)

    // ---- Tracks (SPEC UI-5: shared by Timeline and Mixer) ---------------------------------
    ImU32 track_source;
    ImU32 track_aux;
    ImU32 track_group;
    ImU32 track_master;

    // ---- Timeline and editors ---------------------------------------------------------------
    ImU32 grid_bar;     ///< bar lines
    ImU32 grid_beat;    ///< beat lines
    ImU32 grid_minor;   ///< subdivisions
    ImU32 playhead;
    ImU32 loop_region;  ///< translucent loop range
    ImU32 selection;    ///< translucent selection fill
    ImU32 waveform;     ///< audio drawn on a neutral background
    ImU32 key_white;    ///< piano keyboard
    ImU32 key_black;

    // ---- Meters -----------------------------------------------------------------------------
    ImU32 meter_bg;
    ImU32 meter_low;
    ImU32 meter_mid;
    ImU32 meter_high;

    ImVec4 clear_color; ///< what the renderer clears the window with
};

/// The tokens of the current theme.
[[nodiscard]] const Tokens& tokens() noexcept;
[[nodiscard]] ThemeId current_theme() noexcept;

/// The current tokens faded by the current ImGui style alpha (inside BeginDisabled() it is lower):
/// custom-drawn widgets use these so a disabled control looks disabled.
[[nodiscard]] Tokens live_tokens() noexcept;

/// The tokens of `id` (for tests and previews; does not change the current theme).
[[nodiscard]] const Tokens& tokens_for(ThemeId id) noexcept;

/// `tokens().text` (or another colour) at `alpha` (0..255): grid lines, hairlines and overlays
/// that must read on both a dark and a light background.
[[nodiscard]] ImU32 ink(int alpha) noexcept;
[[nodiscard]] ImU32 with_alpha(ImU32 color, float alpha01) noexcept;
/// Linear blend of two colours (t = 0 gives `a`).
[[nodiscard]] ImU32 mix(ImU32 a, ImU32 b, float t) noexcept;
/// A track or clip colour adapted to the theme's background: in Daylight it is lifted towards
/// white for fills (`fill = true`) so text stays readable; in Graphite it is darkened.
[[nodiscard]] ImU32 tint_for_fill(ImU32 color) noexcept;
/// Readable text colour (dark or light) on a fill of `background`.
[[nodiscard]] ImU32 text_on(ImU32 background) noexcept;

/// Applies the Baccan style for `theme` to the current ImGui context (SPEC UI-9) and makes it the
/// current theme. `dpi_scale` is the display content scale; sizes are scaled accordingly. The
/// style is rebuilt from scratch, so calling it again never compounds the scaling.
void apply_theme(float dpi_scale, ThemeId theme = current_theme());

} // namespace baccan::ui

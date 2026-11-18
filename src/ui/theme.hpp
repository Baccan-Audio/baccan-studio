#pragma once

#include <imgui.h>

namespace baccan::ui {

/// Shared palette. Track-kind colours are reused by Timeline and Mixer (SPEC UI-5).
namespace palette {
inline constexpr ImU32 kAccent = IM_COL32(224, 160, 48, 255); // brass
inline constexpr ImU32 kAccentDim = IM_COL32(150, 106, 32, 255);
inline constexpr ImU32 kSourceTrack = IM_COL32(224, 160, 48, 255); // Instrument/Audio
inline constexpr ImU32 kAuxTrack = IM_COL32(64, 140, 230, 255);    // Aux / Return
inline constexpr ImU32 kMaster = IM_COL32(220, 70, 70, 255);       // Master bus
inline constexpr ImU32 kGridMajor = IM_COL32(255, 255, 255, 40);
inline constexpr ImU32 kGridMinor = IM_COL32(255, 255, 255, 14);
inline constexpr ImU32 kMeterLow = IM_COL32(70, 200, 110, 255);
inline constexpr ImU32 kMeterMid = IM_COL32(230, 200, 60, 255);
inline constexpr ImU32 kMeterHigh = IM_COL32(230, 70, 60, 255);
inline constexpr ImU32 kPanelBg = IM_COL32(18, 19, 22, 255);
} // namespace palette

/// Applies the Baccan dark high-contrast style to the current ImGui context (SPEC UI-9).
/// `dpi_scale` is the display content scale; sizes are scaled accordingly.
void apply_theme(float dpi_scale);

/// Loads the UI font. Tries common system sans-serif fonts and falls back to the ImGui default.
/// Returns the path of the loaded font, or nullptr for the built-in one.
const char* load_fonts(float base_size_px);

} // namespace baccan::ui

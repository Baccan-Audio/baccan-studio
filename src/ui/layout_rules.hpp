#pragma once

namespace baccan::ui {

/// Size classes of the main window (docs/UI_DESIGN.md, "Responsive rules"), in design pixels
/// (window pixels divided by the UI scale).
enum class LayoutClass {
    Wide,    ///< >= 1300: Browser on the left, Inspector on the right, Mixer under the arrangement
    Narrow,  ///< 760..1300: no Browser column; the Browser is a tab beside the Inspector
    Compact, ///< < 760: the arrangement on top; Mixer, Loudness, Inspector and Browser as tabs under it
};

inline constexpr float kWideLayoutMin = 1300.0F;
inline constexpr float kNarrowLayoutMin = 760.0F;

/// The size class of a window `width_px` wide at UI scale `scale`.
[[nodiscard]] LayoutClass layout_class_for(float width_px, float scale) noexcept;

} // namespace baccan::ui

#pragma once

#include <imgui.h>

namespace baccan::ui::fonts {

/// Type scale (unscaled pixels; ImGui applies the UI scale and the display's content scale).
inline constexpr float kBody = 15.0F;    ///< body text, values, buttons
inline constexpr float kCaption = 11.5F; ///< section captions (upper case), units, hints
inline constexpr float kTitle = 16.0F;   ///< panel and card titles (strong weight)
inline constexpr float kReadout = 24.0F; ///< big numeric readouts (loudness, position)

/// Loads the bundled UI fonts into the current ImGui context: Inter Regular and SemiBold, each
/// with the Lucide icons merged in (so `icons::k...` strings draw inline with text) and a system
/// sans-serif merged after them for scripts Inter lacks. All ten digits are equally wide, so a
/// changing value does not move. Returns false only if nothing could be loaded (the ImGui default
/// font is used then).
bool load(float base_size_px = kBody);

/// The regular weight (the default font). Never null after load().
[[nodiscard]] ImFont* regular() noexcept;
/// The strong (SemiBold) weight, for titles and emphasis. Falls back to regular().
[[nodiscard]] ImFont* strong() noexcept;

/// RAII: draws with `font` at `size_px` (unscaled) until it goes out of scope.
class Scoped {
public:
    Scoped(ImFont* font, float size_px) { ImGui::PushFont(font, size_px); }
    ~Scoped() { ImGui::PopFont(); }
    Scoped(const Scoped&) = delete;
    Scoped& operator=(const Scoped&) = delete;
    Scoped(Scoped&&) = delete;
    Scoped& operator=(Scoped&&) = delete;
};

} // namespace baccan::ui::fonts

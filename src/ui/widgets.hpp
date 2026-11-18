#pragma once

#include <imgui.h>

namespace baccan::ui::widgets {

/// Rotary knob. Drag vertically to change; double-click resets to `default_value`.
/// Returns true when the value changed.
bool knob(const char* label, float* value, float min_value, float max_value, float default_value,
          const char* format = "%.2f", float diameter = 36.0F);

/// Vertical level meter. Levels are linear amplitudes (1.0 = 0 dBFS).
void level_meter(const char* id, float peak, float rms, ImVec2 size);

/// Maps a linear amplitude to a 0..1 meter position over a -60..+6 dB range.
float meter_position(float linear);

} // namespace baccan::ui::widgets

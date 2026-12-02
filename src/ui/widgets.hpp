#pragma once

#include <imgui.h>

#include <cstddef>
#include <functional>

namespace baccan::ui::widgets {

/// How a control shows and reads its value for the right-click menu ("Type value...").
struct ValueMenuHooks {
    /// Text shown for `value` (default: the number). Used for the default-value label and as the
    /// starting text of the "Type value..." field.
    std::function<void(float value, char* buf, std::size_t size)> format;
    /// Reads typed text into `*value` (default: a plain number, clamped). False = cannot read it.
    std::function<bool(const char* text, float* value)> parse;
    /// Extra menu items drawn below the standard ones (e.g. MIDI learn).
    std::function<void()> menu_extra;
};

/// Right-click menu for the item just submitted: **Reset to default** and **Type value...**.
/// Returns true when the value was changed by the menu (never while dragging), so the caller can
/// make it one undo step (not coalesced with a previous drag).
bool value_context_menu(const char* popup_id, float* value, float min_value, float max_value,
                        float default_value, const ValueMenuHooks* hooks = nullptr);

/// Hooks that show `value` with a printf format (e.g. "%.1f dB") and read any number back
/// (extra text such as a unit is ignored; "-inf" gives the minimum).
ValueMenuHooks number_hooks(const char* printf_format);

/// Extra inputs / outputs of `knob`.
struct KnobExtras {
    ValueMenuHooks hooks;
    /// Set to true when the last change was a discrete edit (double-click reset, menu reset or
    /// typed value) rather than a drag; the caller then records a separate undo step.
    bool committed = false;
    /// Width of the control (knob centred in it, label elided to it); 0 = the knob's diameter
    /// plus the item spacing. Give the grid cell's width so longer labels fit.
    float width = 0.0F;
    /// No label line under the knob (the label is still its tooltip and ID).
    bool no_label = false;
};

/// Rotary knob. Drag vertically to change; double-click or the right-click menu resets to
/// `default_value`; the right-click menu can also type a value. Returns true when the value changed.
bool knob(const char* label, float* value, float min_value, float max_value, float default_value,
          const char* format = "%.2f", float diameter = 36.0F, KnobExtras* extras = nullptr);

/// Vertical level meter. Levels are linear amplitudes (1.0 = 0 dBFS).
void level_meter(const char* id, float peak, float rms, ImVec2 size);

/// Maps a linear amplitude to a 0..1 meter position over a -60..+6 dB range.
float meter_position(float linear);

} // namespace baccan::ui::widgets

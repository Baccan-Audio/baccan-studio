#pragma once

#include "audio/devices/device.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace baccan::ui::widgets {

/// A knob bound to a device parameter, with its value in words below, in a cell of fixed width.
/// `set` receives a new value; `gesture` is true while it belongs to a drag (merged into one undo
/// step). `finished` ends the current drag or discrete edit.
void param_knob(const audio::AudioDevice& device, std::uint32_t id, const char* label, float value,
                const std::function<void(float value, const char* name, bool gesture)>& set,
                const std::function<void()>& finished);

} // namespace baccan::ui::widgets

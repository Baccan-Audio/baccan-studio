#pragma once

#include "core/command_bus.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace baccan::core {

/// Sets several parameters of one device as one undo step, for editor gestures that move more than
/// one value at once (dragging an equalizer node changes frequency and gain). With `coalesce`,
/// consecutive calls that name the same parameters of the same device merge into one step, until
/// `CommandBus::break_coalescing()` (the mouse button is released). The automation recorder hears
/// about every value, as with single parameter edits. `slot_index` -1 is the instrument slot, track
/// 0 the Master. False when there is no device there or the track is frozen.
bool set_device_params_gesture(CommandBus& bus, std::uint32_t track_id, int slot_index,
                               std::span<const std::pair<std::uint32_t, float>> params, std::string description,
                               bool coalesce);

} // namespace baccan::core

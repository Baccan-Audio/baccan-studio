#include "core/device_gesture.hpp"

#include <algorithm>
#include <optional>
#include <vector>

namespace baccan::core {

namespace {

std::optional<DeviceInstanceModel>* find_slot(ProjectModel& project, std::uint32_t track_id, int slot_index) {
    if (track_id == 0) {
        return slot_index >= 0 && std::cmp_less(slot_index, MasterModel::kMaxInserts)
                   ? &project.master.inserts[static_cast<std::size_t>(slot_index)]
                   : nullptr;
    }
    TrackModel* track = project.find_track(track_id);
    if (track == nullptr) {
        return nullptr;
    }
    if (slot_index == -1) {
        return &track->instrument;
    }
    return slot_index >= 0 && std::cmp_less(slot_index, TrackModel::kMaxInserts)
               ? &track->inserts[static_cast<std::size_t>(slot_index)]
               : nullptr;
}

/// A key of its own (tag 0xE1) for the device and the set of parameters.
std::uint64_t gesture_key(std::uint32_t track_id, int slot_index,
                          std::span<const std::pair<std::uint32_t, float>> params) {
    std::uint32_t hash = 2166136261U; // FNV-1a over the parameter ids
    for (const auto& [id, value] : params) {
        hash = (hash ^ id) * 16777619U;
    }
    return (std::uint64_t{0xE1} << 56U) | (static_cast<std::uint64_t>(track_id & 0xFFFFFFU) << 32U) |
           (static_cast<std::uint64_t>((slot_index + 1) & 0xFF) << 24U) | (hash & 0xFFFFFFU);
}

} // namespace

bool set_device_params_gesture(CommandBus& bus, std::uint32_t track_id, int slot_index,
                               std::span<const std::pair<std::uint32_t, float>> params, std::string description,
                               bool coalesce) {
    if (params.empty()) {
        return false;
    }
    std::vector<std::pair<std::uint32_t, float>> values(params.begin(), params.end());
    for (auto& [id, value] : values) {
        value = std::clamp(value, 0.0F, 1.0F);
    }
    const bool done = bus.execute(
        std::move(description),
        [&](ProjectModel& project) {
            std::optional<DeviceInstanceModel>* slot = find_slot(project, track_id, slot_index);
            if (slot == nullptr || !slot->has_value()) {
                return false;
            }
            auto& stored = (*slot)->params;
            for (const auto& [id, value] : values) {
                const auto it = std::ranges::find_if(stored, [id](const auto& p) { return p.first == id; });
                if (it != stored.end()) {
                    it->second = value;
                } else {
                    stored.emplace_back(id, value);
                }
            }
            return true;
        },
        coalesce ? gesture_key(track_id, slot_index, values) : 0);
    if (done) {
        for (const auto& [id, value] : values) {
            bus.notify_edit(AutomationTargetKind::DeviceParam, track_id, slot_index, id, value);
        }
    }
    return done;
}

} // namespace baccan::core

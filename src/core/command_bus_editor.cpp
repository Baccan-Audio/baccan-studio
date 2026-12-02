// The editor frame's project changes (docs/UI_DESIGN.md, stage 3): bypassing an effect insert and the
// A/B compare of a device's settings. Each is one undo step, refused on a frozen track by the freeze
// lock like any other device change.

#include "core/command_bus.hpp"

#include <utility>

namespace baccan::core {

namespace {

std::optional<DeviceInstanceModel>* insert_or_instrument(ProjectModel& project, std::uint32_t track_id,
                                                         int slot_index) {
    if (track_id == 0) {
        if (slot_index >= 0 && std::cmp_less(slot_index, MasterModel::kMaxInserts)) {
            return &project.master.inserts[static_cast<std::size_t>(slot_index)];
        }
        return nullptr;
    }
    TrackModel* track = project.find_track(track_id);
    if (track == nullptr) {
        return nullptr;
    }
    if (slot_index == -1) {
        return &track->instrument;
    }
    if (slot_index >= 0 && std::cmp_less(slot_index, TrackModel::kMaxInserts)) {
        return &track->inserts[static_cast<std::size_t>(slot_index)];
    }
    return nullptr;
}

} // namespace

bool CommandBus::set_device_bypass(std::uint32_t track_id, int slot_index, bool bypassed) {
    if (slot_index < 0) {
        return false; // an instrument has no input to pass through
    }
    return execute(bypassed ? "Bypass Effect" : "Turn Effect On", [=](ProjectModel& proj) {
        std::optional<DeviceInstanceModel>* slot = insert_or_instrument(proj, track_id, slot_index);
        if (slot == nullptr || !slot->has_value() || (*slot)->bypassed == bypassed) {
            return false;
        }
        (*slot)->bypassed = bypassed;
        return true;
    });
}

bool CommandBus::compare_switch(std::uint32_t track_id, int slot_index,
                                const std::vector<std::pair<std::uint32_t, float>>& current_full) {
    return execute("Compare A/B", [&](ProjectModel& proj) {
        std::optional<DeviceInstanceModel>* slot = insert_or_instrument(proj, track_id, slot_index);
        if (slot == nullptr || !slot->has_value()) {
            return false;
        }
        DeviceInstanceModel& dev = **slot;
        std::vector<std::pair<std::uint32_t, float>> now = current_full.empty() ? dev.params : current_full;
        if (dev.compare_params.empty()) {
            dev.compare_params = now; // the other setting starts as a copy of this one
        }
        dev.params = std::exchange(dev.compare_params, std::move(now));
        dev.compare_slot = dev.compare_slot == 'A' ? 'B' : 'A';
        return true;
    });
}

bool CommandBus::compare_copy(std::uint32_t track_id, int slot_index,
                              const std::vector<std::pair<std::uint32_t, float>>& current_full) {
    return execute("Copy Setting to the Other", [&](ProjectModel& proj) {
        std::optional<DeviceInstanceModel>* slot = insert_or_instrument(proj, track_id, slot_index);
        if (slot == nullptr || !slot->has_value()) {
            return false;
        }
        DeviceInstanceModel& dev = **slot;
        std::vector<std::pair<std::uint32_t, float>> now = current_full.empty() ? dev.params : current_full;
        if (dev.compare_params == now) {
            return false;
        }
        dev.compare_params = std::move(now);
        return true;
    });
}

} // namespace baccan::core

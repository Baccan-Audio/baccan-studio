// A preset put on a track in one step (docs/AI_LAYER.md): the plugin, its parameters and its
// state go into the slot together, so that one undo takes all of it away again.

#include "core/command_bus.hpp"

#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace baccan::core {

namespace detail {
std::uint32_t append_instrument_track(ProjectModel& project, const std::string& name,
                                      std::string_view instrument_id); // command_bus.cpp
} // namespace detail

namespace {

/// The slot `slot_index` of a track (-1 = instrument) or of the Master (track 0); null if there is none.
template <typename Project>
auto* device_slot(Project& project, std::uint32_t track_id, int slot_index) {
    using Slot = std::remove_reference_t<decltype(project.master.inserts[0])>;
    Slot* slot = nullptr;
    if (track_id == 0) {
        if (slot_index >= 0 && std::cmp_less(slot_index, MasterModel::kMaxInserts)) {
            slot = &project.master.inserts[static_cast<std::size_t>(slot_index)];
        }
    } else if (auto* track = project.find_track(track_id); track != nullptr) {
        if (slot_index == -1) {
            slot = &track->instrument;
        } else if (slot_index >= 0 && std::cmp_less(slot_index, TrackModel::kMaxInserts)) {
            slot = &track->inserts[static_cast<std::size_t>(slot_index)];
        }
    }
    return slot;
}

} // namespace

std::vector<std::pair<std::uint32_t, float>> CommandBus::device_params(std::uint32_t track_id,
                                                                       int slot_index) const {
    const auto* slot = device_slot(model_, track_id, slot_index);
    return slot != nullptr && slot->has_value() ? (*slot)->params
                                                : std::vector<std::pair<std::uint32_t, float>>{};
}

bool CommandBus::replace_device_params(std::uint32_t track_id, int slot_index,
                                       std::vector<std::pair<std::uint32_t, float>> params,
                                       std::string description) {
    return execute(std::move(description), [&](ProjectModel& project) {
        auto* slot = device_slot(project, track_id, slot_index);
        if (slot == nullptr || !slot->has_value()) {
            return false;
        }
        (*slot)->params = params;
        return true;
    });
}

std::optional<std::uint32_t> CommandBus::install_device(std::uint32_t track_id, int slot_index,
                                                        const std::string& plugin_id,
                                                        std::vector<std::pair<std::uint32_t, float>> params,
                                                        std::string state_b64, const std::string& description,
                                                        const std::string& new_track_name) {
    if (plugin_id.empty()) {
        return std::nullopt;
    }
    std::uint32_t target = track_id;
    const bool ok = execute(description, [&](ProjectModel& project) {
        const auto device = [&]() {
            return DeviceInstanceModel{project.next_instance_id++, plugin_id, params, state_b64};
        };
        if (track_id == 0 && !new_track_name.empty()) {
            if (slot_index != -1) {
                return false; // a new track is an instrument track: its instrument slot only
            }
            target = detail::append_instrument_track(project, new_track_name, plugin_id);
            TrackModel* created = project.find_track(target);
            if (created == nullptr) {
                return false;
            }
            created->instrument = device();
            return true;
        }
        if (track_id == 0) { // the Master's inserts
            if (slot_index < 0 || std::cmp_greater_equal(slot_index, MasterModel::kMaxInserts)) {
                return false;
            }
            project.master.inserts[static_cast<std::size_t>(slot_index)] = device();
            return true;
        }
        TrackModel* track = project.find_track(track_id);
        if (track == nullptr || track->frozen) {
            return false;
        }
        if (slot_index == -1) {
            if (track->kind != TrackCategory::Instrument) {
                return false;
            }
            track->instrument = device();
            return true;
        }
        if (slot_index < 0 || std::cmp_greater_equal(slot_index, TrackModel::kMaxInserts)) {
            return false;
        }
        track->inserts[static_cast<std::size_t>(slot_index)] = device();
        return true;
    });
    return ok ? std::optional<std::uint32_t>(target) : std::nullopt;
}

} // namespace baccan::core

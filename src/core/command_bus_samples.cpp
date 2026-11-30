// Sample slots (drum pads), ROADMAP M29.

#include "core/command_bus.hpp"
#include "core/sample_processing.hpp"

#include <algorithm>

namespace baccan::core {
namespace {

/// The drum machine on `track_id`, or null when the track cannot take a pad sample.
DeviceInstanceModel* drum_instrument(ProjectModel& project, std::uint32_t track_id) {
    TrackModel* track = project.find_track(track_id);
    if (track == nullptr || track->frozen || !track->instrument.has_value() ||
        !has_drum_sample_slots(*track->instrument)) {
        return nullptr;
    }
    return &*track->instrument;
}

} // namespace

bool CommandBus::set_sample_slot(std::uint32_t track_id, SampleSlotModel sample) {
    if (sample.slot >= kDrumSampleSlots || sample.audio_path.empty() || sample.missing()) {
        return false;
    }
    sanitize_credit(sample.credit);
    return execute("Load Pad Sample", [&](ProjectModel& project) {
        DeviceInstanceModel* device = drum_instrument(project, track_id);
        if (device == nullptr) {
            return false;
        }
        const auto at = std::ranges::lower_bound(device->samples, sample.slot, {},
                                                 &SampleSlotModel::slot);
        if (at != device->samples.end() && at->slot == sample.slot) {
            *at = sample;
        } else {
            device->samples.insert(at, sample);
        }
        return true;
    });
}

bool CommandBus::clear_sample_slot(std::uint32_t track_id, std::uint32_t slot) {
    return execute("Clear Pad Sample", [&](ProjectModel& project) {
        DeviceInstanceModel* device = drum_instrument(project, track_id);
        if (device == nullptr) {
            return false;
        }
        return std::erase_if(device->samples,
                             [slot](const SampleSlotModel& s) { return s.slot == slot; }) > 0;
    });
}

} // namespace baccan::core

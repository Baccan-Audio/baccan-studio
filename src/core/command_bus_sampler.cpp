// Baccan Sampler zones (docs/SAMPLER.md, D-025).

#include "core/command_bus.hpp"
#include "core/sample_processing.hpp"
#include "core/sampler_zones.hpp"

#include <algorithm>

namespace baccan::core {

namespace detail {
std::uint32_t append_instrument_track(ProjectModel& project, const std::string& name,
                                      std::string_view instrument_id); // command_bus.cpp
} // namespace detail

namespace {

/// The sampler on `track_id`, or null when the track cannot take zones.
DeviceInstanceModel* sampler_instrument(ProjectModel& project, std::uint32_t track_id) {
    TrackModel* track = project.find_track(track_id);
    if (track == nullptr || track->frozen || !track->instrument.has_value() || !is_sampler(*track->instrument)) {
        return nullptr;
    }
    return &*track->instrument;
}

bool usable(const SampleSlotModel& zone) {
    return !zone.audio_path.empty() && !zone.missing();
}

/// A zone as the project stores it: sampler zones play the file as it is.
void settle(SampleSlotModel& zone) {
    zone.processing = {};
    if (zone.source != nullptr) {
        zone.buffer = zone.source;
    }
    sanitize_zone(zone.zone, zone.buffer != nullptr ? zone.buffer->frame_count() : 0);
    sanitize_credit(zone.credit);
}

void append_midi_clip(ProjectModel& project, std::uint32_t track_id, const SamplerMidiClip& midi) {
    TrackModel* track = project.find_track(track_id);
    ClipModel clip;
    clip.clip_id = project.next_clip_id++;
    clip.kind = ClipKind::Midi;
    clip.name = midi.name;
    clip.start_beat = std::max(0.0, midi.start_beat);
    clip.length_beats = std::max(0.25, midi.length_beats);
    for (MidiNote note : midi.notes) {
        note.note_id = project.next_note_id++;
        clip.notes.push_back(note);
    }
    track->clips.push_back(std::move(clip));
}

/// Replaces every zone of `device`. A zone keeps its id when it has a valid, unused one; the others
/// (new zones) get the lowest free ids in the order given. A zone whose audio is missing may stay,
/// but a new one must have audio.
bool replace_zones(DeviceInstanceModel& device, std::vector<SampleSlotModel> zones) {
    if (zones.size() > kSamplerMaxZones) {
        return false;
    }
    std::vector<bool> taken(kSamplerMaxZones, false);
    std::vector<SampleSlotModel*> unnumbered;
    for (SampleSlotModel& zone : zones) {
        if (zone.slot < kSamplerMaxZones && !taken[zone.slot]) {
            if (zone.audio_path.empty()) {
                return false;
            }
            taken[zone.slot] = true;
        } else {
            if (!usable(zone)) {
                return false;
            }
            unnumbered.push_back(&zone);
        }
        settle(zone);
    }
    std::uint32_t id = 0;
    for (SampleSlotModel* zone : unnumbered) {
        while (taken[id]) {
            ++id;
        }
        zone->slot = id;
        taken[id] = true;
    }
    std::ranges::sort(zones, {}, &SampleSlotModel::slot);
    device.samples = std::move(zones);
    return true;
}

} // namespace

std::optional<std::uint32_t> CommandBus::set_sampler_zone(std::uint32_t track_id, SampleSlotModel zone,
                                                          std::uint64_t coalesce_key) {
    const bool adding = zone.slot == kNewZone;
    if (adding ? !usable(zone) : zone.slot >= kSamplerMaxZones || zone.audio_path.empty()) {
        return std::nullopt;
    }
    std::uint32_t id = zone.slot;
    const bool ok = execute(
        adding ? "Add Sampler Zone" : "Edit Sampler Zone",
        [&](ProjectModel& project) {
            DeviceInstanceModel* device = sampler_instrument(project, track_id);
            if (device == nullptr) {
                return false;
            }
            SampleSlotModel next = zone;
            if (adding) {
                const auto free = free_zone_id(*device);
                if (!free.has_value()) {
                    return false;
                }
                next.slot = *free;
            }
            id = next.slot;
            settle(next);
            const auto at = std::ranges::lower_bound(device->samples, next.slot, {}, &SampleSlotModel::slot);
            if (at != device->samples.end() && at->slot == next.slot) {
                if (*at == next && at->buffer == next.buffer) {
                    return false; // nothing changes: no empty undo step
                }
                *at = std::move(next);
            } else if (adding) {
                device->samples.insert(at, std::move(next));
            } else {
                return false; // no zone with that id
            }
            return true;
        },
        coalesce_key);
    return ok ? std::optional<std::uint32_t>(id) : std::nullopt;
}

bool CommandBus::remove_sampler_zone(std::uint32_t track_id, std::uint32_t zone_id) {
    return execute("Remove Sampler Zone", [&](ProjectModel& project) {
        DeviceInstanceModel* device = sampler_instrument(project, track_id);
        if (device == nullptr) {
            return false;
        }
        return std::erase_if(device->samples,
                             [zone_id](const SampleSlotModel& s) { return s.slot == zone_id; }) > 0;
    });
}

bool CommandBus::set_sampler_zones(std::uint32_t track_id, std::vector<SampleSlotModel> zones,
                                   std::string description, const std::optional<SamplerMidiClip>& midi,
                                   std::uint64_t coalesce_key) {
    return execute(std::move(description), [&](ProjectModel& project) {
        DeviceInstanceModel* device = sampler_instrument(project, track_id);
        if (device == nullptr || (zones.empty() && device->samples.empty() && !midi.has_value())) {
            return false;
        }
        if (!replace_zones(*device, std::move(zones))) {
            return false;
        }
        if (midi.has_value()) {
            append_midi_clip(project, track_id, *midi);
        }
        return true;
    }, coalesce_key);
}

bool CommandBus::set_sample_credits(std::uint32_t track_id, const std::vector<std::uint32_t>& slots,
                                    SampleCredit credit) {
    sanitize_credit(credit);
    return execute("Edit Sample Credits", [&](ProjectModel& project) {
        TrackModel* track = project.find_track(track_id);
        if (track == nullptr || track->frozen || !track->instrument.has_value()) {
            return false;
        }
        bool changed = false;
        for (SampleSlotModel& sample : track->instrument->samples) {
            if (std::ranges::find(slots, sample.slot) != slots.end() && sample.credit != credit) {
                sample.credit = credit;
                changed = true;
            }
        }
        return changed;
    });
}

std::uint32_t CommandBus::create_sampler_track(std::string name, std::vector<SampleSlotModel> zones,
                                               const std::optional<SamplerMidiClip>& midi) {
    std::uint32_t created = 0;
    const bool ok = execute("Create Sampler Track", [&](ProjectModel& project) {
        created = detail::append_instrument_track(project, name, kSamplerId);
        DeviceInstanceModel* device = sampler_instrument(project, created);
        if (device == nullptr || !replace_zones(*device, std::move(zones))) {
            return false;
        }
        if (midi.has_value()) {
            append_midi_clip(project, created, *midi);
        }
        return true;
    });
    return ok ? created : 0;
}

} // namespace baccan::core

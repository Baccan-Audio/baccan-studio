// Loading instruments into the preset player (docs/PLAYER.md).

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

/// Marks the undo step of a track's sound, so that picks in a row share it ("PL" + track id).
constexpr std::uint64_t kSoundPickKey = 0x504C'0000'0000'0000ULL;

/// The zones as the project keeps them; null when there are none, too many, or one has no file.
SoundBank make_bank(std::vector<SampleSlotModel> zones) {
    if (zones.empty() || zones.size() > kPlayerMaxZones) {
        return nullptr;
    }
    std::uint32_t id = 0;
    for (SampleSlotModel& zone : zones) {
        if (zone.audio_path.empty()) {
            return nullptr;
        }
        zone.slot = id++;
        zone.processing = {};
        if (zone.source != nullptr) {
            zone.buffer = zone.source;
        }
        sanitize_zone(zone.zone, zone.buffer != nullptr ? zone.buffer->frame_count() : 0);
        sanitize_credit(zone.credit);
    }
    return std::make_shared<const std::vector<SampleSlotModel>>(std::move(zones));
}

bool install(ProjectModel& project, std::uint32_t track_id, const SoundBank& bank, const SoundReference& sound,
             const std::vector<std::pair<std::uint32_t, float>>& params) {
    TrackModel* track = project.find_track(track_id);
    if (track == nullptr || track->frozen || !track->instrument.has_value() || !is_player(*track->instrument)) {
        return false;
    }
    DeviceInstanceModel& device = *track->instrument;
    device.bank = bank;
    device.samples.clear();
    device.sound = sound;
    device.params.clear();
    for (const auto& [id, value] : params) {
        device.params.emplace_back(id, std::clamp(value, 0.0F, 1.0F));
    }
    return true;
}

} // namespace

bool CommandBus::set_player_instrument(std::uint32_t track_id, std::vector<SampleSlotModel> zones,
                                       SoundReference sound,
                                       const std::vector<std::pair<std::uint32_t, float>>& params) {
    sanitize_sound(sound);
    const SoundBank bank = make_bank(std::move(zones));
    if (bank == nullptr) {
        return false;
    }
    // Trying sounds one after another is one step back to what was there before, so that the undo
    // history does not keep the audio of every sound passed over. Any other edit ends the run.
    return execute(
        "Load Sound: " + sound.instrument_name,
        [&](ProjectModel& project) { return install(project, track_id, bank, sound, params); },
        kSoundPickKey | track_id);
}

std::uint32_t CommandBus::create_player_track(std::string name, std::vector<SampleSlotModel> zones,
                                              SoundReference sound,
                                              const std::vector<std::pair<std::uint32_t, float>>& params) {
    sanitize_sound(sound);
    const SoundBank bank = make_bank(std::move(zones));
    if (bank == nullptr) {
        return 0;
    }
    std::uint32_t created = 0;
    const bool ok = execute("Create Player Track", [&](ProjectModel& project) {
        created = detail::append_instrument_track(project, name, kPlayerId);
        return install(project, created, bank, sound, params);
    });
    return ok ? created : 0;
}

} // namespace baccan::core

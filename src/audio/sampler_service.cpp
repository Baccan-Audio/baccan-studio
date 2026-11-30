#include "audio/sampler_service.hpp"

#include "audio/track_render.hpp"
#include "audio/tune_render.hpp"
#include "core/sample_library.hpp"
#include "core/sampler_zones.hpp"
#include "core/sfz_import.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <system_error>
#include <utility>

namespace baccan::audio::sampler {
namespace {

Result failure(std::string why) {
    Result r;
    r.error = std::move(why);
    return r;
}

std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

/// "Recording 2026-11-25 14.03.59"
std::string timestamped(const char* what) {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char text[32] = {};
    std::strftime(text, sizeof text, " %Y-%m-%d %H.%M.%S", &local);
    return std::string(what) + text;
}

/// Why zones cannot be put on `track_id` (0 = a new track is fine); empty when they can.
std::string refusal(const core::ProjectModel& project, std::uint32_t track_id) {
    if (track_id == 0) {
        return {};
    }
    const core::TrackModel* track = project.find_track(track_id);
    if (track == nullptr) {
        return "No such track";
    }
    if (!track->instrument.has_value() || !core::is_sampler(*track->instrument)) {
        return "The track's instrument is not Baccan Sampler (load baccan.sampler on it first)";
    }
    if (track->frozen) {
        return "The track is frozen: unfreeze it first";
    }
    return {};
}

std::string root_text(const std::optional<core::RootEstimate>& root) {
    if (!root.has_value()) {
        return "no pitch detected, root C4";
    }
    const int cents = static_cast<int>(std::lround(root->cents));
    return "root " + core::note_name(root->key) +
           (cents != 0 ? std::string(cents > 0 ? " +" : " ") + std::to_string(cents) + " ct" : std::string{});
}

/// Classic mode with a zone whose audio is loaded.
Result install(core::CommandBus& bus, std::uint32_t track_id, core::SampleSlotModel zone,
               const ImportOptions& options, const std::string& description) {
    Result r;
    r.file = zone.audio_path;
    const std::string track_name = std::filesystem::path(zone.name).stem().string();
    r.root = prepare_zone(zone, options);
    core::overlay_credit(zone.credit, options.credit);
    const std::string name = zone.name;
    if (track_id == 0) {
        r.track_id = bus.create_sampler_track(track_name, {std::move(zone)});
        if (r.track_id == 0) {
            return failure("A sampler track could not be created");
        }
    } else {
        r.track_id = track_id;
        if (!bus.set_sampler_zones(track_id, {std::move(zone)}, description)) {
            return failure("The sample could not be loaded");
        }
    }
    r.ok = true;
    r.zone_ids = {0};
    r.message = "Loaded " + name + (options.detect_root ? " (" + root_text(r.root) + ")" : std::string{});
    return r;
}

} // namespace

const core::DeviceInstanceModel* find_sampler(const core::ProjectModel& project, std::uint32_t track_id) noexcept {
    const core::TrackModel* track = project.find_track(track_id);
    return track != nullptr && track->instrument.has_value() && core::is_sampler(*track->instrument)
               ? &*track->instrument
               : nullptr;
}

std::optional<core::RootEstimate> prepare_zone(core::SampleSlotModel& zone, const ImportOptions& options) {
    if (options.auto_trim) {
        (void)core::auto_trim_zone(zone, options.trim_db);
    }
    if (!options.detect_root || zone.buffer == nullptr) {
        return std::nullopt;
    }
    if (core::apply_root_from_file(zone)) { // what the file says about itself comes before analysis
        return core::RootEstimate{zone.zone.root_key, 0.0F - zone.zone.tune_cents, 1.0F};
    }
    const core::ZonePoints points = core::resolve_zone_points(zone.zone, zone.buffer->frame_count());
    const auto root = core::detect_root_key(*zone.buffer, points.start, points.end);
    if (root.has_value()) {
        zone.zone.root_key = static_cast<std::uint8_t>(root->key);
        zone.zone.tune_cents = 0.0F - std::round(root->cents); // never "-0"
    }
    return root;
}

Result load_sample(core::CommandBus& bus, std::uint32_t track_id, const std::filesystem::path& file,
                   const ImportOptions& options) {
    if (std::string why = refusal(bus.model(), track_id); !why.empty()) {
        return failure(std::move(why));
    }
    core::SampleSlotModel zone = core::make_sampler_zone(file);
    if (zone.missing()) {
        return failure("Cannot read audio from " + file.string());
    }
    return install(bus, track_id, std::move(zone), options, "Load Sample");
}

Result add_samples(core::CommandBus& bus, std::uint32_t track_id, const std::vector<std::filesystem::path>& files,
                   const ImportOptions& options, bool spread) {
    if (std::string why = refusal(bus.model(), track_id); !why.empty()) {
        return failure(std::move(why));
    }
    if (files.empty()) {
        return failure("No files given");
    }
    std::vector<core::SampleSlotModel> zones;
    core::SampleCache cache;
    if (const core::DeviceInstanceModel* device = find_sampler(bus.model(), track_id)) {
        zones = device->samples;
        cache.adopt(*device);
    }
    const std::size_t existing = zones.size();
    std::string unread;
    std::vector<std::string> unread_files;
    int unpitched_key = 60;
    for (const std::filesystem::path& file : files) {
        core::SampleSlotModel zone = core::make_sampler_zone(file, &cache);
        if (zone.missing()) {
            unread += (unread.empty() ? "" : ", ") + file.filename().string();
            unread_files.push_back(file.string());
            continue;
        }
        if (!prepare_zone(zone, options).has_value()) { // keys from C4 upwards for unpitched files
            zone.zone.root_key = static_cast<std::uint8_t>(std::min(127, unpitched_key++));
        }
        if (!spread) {
            zone.zone.key_low = zone.zone.key_high = zone.zone.root_key;
        }
        core::overlay_credit(zone.credit, options.credit);
        zones.push_back(std::move(zone));
    }
    if (zones.size() == existing) {
        return failure("Cannot read audio from " + unread);
    }
    if (zones.size() > core::kSamplerMaxZones) {
        return failure("A sampler holds at most " + std::to_string(core::kSamplerMaxZones) + " zones");
    }
    if (spread) {
        core::spread_key_ranges(zones);
    }
    const std::size_t added = zones.size() - existing;
    Result r;
    if (track_id == 0) {
        const std::string name = std::filesystem::path(zones.front().name).stem().string();
        r.track_id = bus.create_sampler_track(name, std::move(zones));
        if (r.track_id == 0) {
            return failure("A sampler track could not be created");
        }
    } else {
        r.track_id = track_id;
        if (!bus.set_sampler_zones(track_id, std::move(zones), "Add Samples")) {
            return failure("The samples could not be added");
        }
    }
    const core::DeviceInstanceModel* device = find_sampler(bus.model(), r.track_id);
    for (std::size_t i = existing; i < device->samples.size(); ++i) {
        r.zone_ids.push_back(device->samples[i].slot);
    }
    r.ok = true;
    r.message = "Added " + std::to_string(added) + (added == 1 ? " zone" : " zones") +
                (unread.empty() ? std::string{} : "; could not read " + unread);
    r.unread = std::move(unread_files);
    return r;
}

Result load_buffer(core::CommandBus& bus, std::uint32_t track_id, const core::AudioClipBuffer& buffer,
                   const std::string& name, const std::filesystem::path& directory, const ImportOptions& options) {
    if (std::string why = refusal(bus.model(), track_id); !why.empty()) {
        return failure(std::move(why));
    }
    std::string error;
    const std::filesystem::path file = core::save_sample(buffer, directory, name, &error);
    if (file.empty()) {
        return failure(error);
    }
    return load_sample(bus, track_id, file, options);
}

Result send_clip(core::CommandBus& bus, std::uint32_t clip_track_id, std::uint32_t clip_id,
                 std::uint32_t target_track_id, const std::filesystem::path& directory,
                 const ImportOptions& options) {
    const core::ProjectModel& project = bus.model();
    const core::ClipModel* clip = project.find_clip(clip_track_id, clip_id);
    if (clip == nullptr || clip->kind != core::ClipKind::Audio || clip->audio_buffer == nullptr) {
        return failure("No such audio clip (or its audio is missing)");
    }
    if (std::string why = refusal(project, target_track_id); !why.empty()) {
        return failure(std::move(why));
    }
    const auto tuned = tuned_clip(*clip, project.transport.tempo_map());
    const auto sample = tuned.has_value() ? core::render_clip_sample(*tuned, project.transport) : nullptr;
    if (sample == nullptr) {
        return failure("The clip has no audio to send");
    }
    const std::string name = clip->name.empty() ? std::string("Clip") : clip->name;
    ImportOptions credited = options;
    if (credited.credit.empty()) { // what is known about the clip's audio goes with it
        credited.credit = core::credit_of_file(project, clip->audio_path);
        if (credited.credit.empty() && !clip->audio_path.empty()) { // a clip of a library file
            std::filesystem::path file(clip->audio_path);
            if (file.is_relative() && !project.source_dir.empty()) {
                file = std::filesystem::path(project.source_dir) / file;
            }
            credited.credit = core::library_credit(file);
        }
        if (credited.credit.empty()) {
            credited.credit.source = "Audio clip \"" + name + "\"";
        }
    }
    return load_buffer(bus, target_track_id, *sample, name, directory, credited);
}

Result slice(core::CommandBus& bus, std::uint32_t track_id, const SliceRequest& request) {
    if (track_id == 0) {
        return failure("No sampler track given");
    }
    if (std::string why = refusal(bus.model(), track_id); !why.empty()) {
        return failure(std::move(why));
    }
    const core::DeviceInstanceModel* device = find_sampler(bus.model(), track_id);
    const core::SampleSlotModel* found = device->find_sample(request.zone_id);
    if (found == nullptr || found->buffer == nullptr) {
        return failure("No such zone, or its audio is missing");
    }
    const core::SampleSlotModel source = *found;
    const std::uint64_t frames = source.buffer->frame_count();
    core::ZonePoints span = core::resolve_zone_points(source.zone, frames);
    if (core::sampler_layout(*device) == core::SamplerLayout::Slices) { // slicing again: the whole span
        for (const core::SampleSlotModel& other : device->samples) {
            const core::ZonePoints p = core::resolve_zone_points(other.zone, frames);
            span.start = std::min(span.start, p.start);
            span.end = std::max(span.end, p.end);
        }
    }
    const core::TempoMap tempo = bus.model().transport.tempo_map();
    const double project_bpm = tempo.bpm_at(std::max(0.0, request.at_beat));
    core::SliceOptions slicing = request.slicing;
    if (slicing.method == core::SliceMethod::Beats && !(slicing.bpm > 0.0)) {
        slicing.bpm = request.source_bpm > 0.0 ? request.source_bpm : project_bpm;
    }
    const int base = std::clamp(request.zones.base_key, 0, 127);
    const auto room = static_cast<std::size_t>(128 - base);
    const std::vector<std::uint64_t> starts =
        core::find_slices(*source.buffer, span.start, span.end, slicing, room);
    if (starts.empty() || (slicing.method == core::SliceMethod::Transients && starts.size() < 2)) {
        return failure(slicing.method == core::SliceMethod::Transients
                           ? "No onsets found: raise the sensitivity, or slice by beats or in equal parts"
                           : "There is nothing to slice");
    }
    core::SliceZoneOptions zone_options = request.zones;
    zone_options.base_key = base;
    std::vector<core::SampleSlotModel> zones = core::make_slice_zones(source, starts, span.end, zone_options);
    // "break 3" and not "break 3 1" when an already sliced sampler is sliced again.
    std::optional<core::SamplerMidiClip> midi;
    const std::string stem = std::filesystem::path(source.audio_path).stem().string();
    for (std::size_t i = 0; i < zones.size(); ++i) {
        zones[i].name = stem + " " + std::to_string(i + 1);
    }
    if (request.write_midi) {
        const double bpm = request.source_bpm > 0.0 ? request.source_bpm
                           : request.slicing.bpm > 0.0 ? request.slicing.bpm
                                                       : project_bpm;
        midi = core::make_slice_clip(zones, bpm, request.at_beat, stem + " slices");
    }
    const std::size_t count = zones.size();
    if (!bus.set_sampler_zones(track_id, std::move(zones), "Slice Sample", midi)) {
        return failure("The sample could not be sliced");
    }
    Result r;
    r.ok = true;
    r.track_id = track_id;
    r.file = source.audio_path;
    for (std::uint32_t i = 0; i < count; ++i) {
        r.zone_ids.push_back(i);
    }
    if (midi.has_value()) {
        r.clip_id = bus.model().find_track(track_id)->clips.back().clip_id;
    }
    r.message = std::to_string(count) + " slices on " + core::note_name(base) + " to " +
                core::note_name(base + static_cast<int>(count) - 1) +
                (midi.has_value() ? ", MIDI clip written" : "");
    return r;
}

bool Recorder::start(RecordSource source, int input, bool stereo, std::string* error) {
    if (recording_ || engine_.is_capturing_audio()) {
        if (error != nullptr) {
            *error = "A recording is already running";
        }
        return false;
    }
    AudioEngine::CaptureTarget target;
    target.track_id = 0;
    target.first_input = source == RecordSource::Master ? 0 : input;
    target.stereo = source == RecordSource::Master || stereo;
    if (!engine_.begin_recording({target}, engine_.transport().beat_position(),
                                 source == RecordSource::Master ? AudioEngine::CaptureSource::Master
                                                                : AudioEngine::CaptureSource::Inputs)) {
        if (error != nullptr) {
            *error = "Recording could not start";
        }
        return false;
    }
    recording_ = true;
    source_ = source;
    input_ = target.first_input;
    started_ms_ = now_ms();
    return true;
}

double Recorder::seconds() const {
    return recording_ ? static_cast<double>(now_ms() - started_ms_) * 0.001 : 0.0;
}

Result Recorder::stop(core::CommandBus& bus, std::uint32_t target_track_id, const std::filesystem::path& directory,
                      bool auto_trim, bool detect_root) {
    if (!recording_) {
        return failure("The sampler is not recording");
    }
    recording_ = false;
    auto takes = engine_.stop_recording();
    if (takes.empty() || takes.front().buffer == nullptr || takes.front().buffer->frame_count() == 0) {
        return failure("Nothing was recorded (is the audio engine running?)");
    }
    core::AudioClipBuffer& take = *takes.front().buffer;
    const auto longest = static_cast<std::size_t>(kMaxRecordSeconds * take.sample_rate);
    if (take.frame_count() > longest) {
        take.samples_l.resize(longest);
        take.samples_r.resize(longest);
    }
    // A silent take must not replace the sample that is loaded.
    if (!core::signal_bounds(take, 0, take.frame_count(), kRecordTrimDb).has_value()) {
        return failure("The recording is silent: check the source and its level");
    }
    ImportOptions options{auto_trim, detect_root, kRecordTrimDb};
    if (source_ == RecordSource::Master) { // the mix holds everything that played: credit it all
        options.credit = core::combined_credit(bus.model(), {}, "Recorded from the Master in Baccan Studio");
    } else {
        options.credit.source = "Recorded in Baccan Studio (input " + std::to_string(input_ + 1) + ")";
    }
    return load_buffer(bus, target_track_id, take,
                       timestamped(source_ == RecordSource::Master ? "Resample" : "Recording"), directory, options);
}

void Recorder::cancel() {
    if (recording_) {
        recording_ = false;
        (void)engine_.stop_recording();
    }
}

Result resample(core::CommandBus& bus, std::uint32_t source_track_id, double start_beat, double end_beat,
                std::uint32_t target_track_id, const std::filesystem::path& directory, std::uint32_t sample_rate,
                const ImportOptions& options) {
    const core::ProjectModel& project = bus.model();
    const core::TrackModel* source = source_track_id == 0 ? nullptr : project.find_track(source_track_id);
    if (source_track_id != 0 && source == nullptr) {
        return failure("No such source track");
    }
    if (source_track_id != 0 && source_track_id == target_track_id) {
        return failure("Resample into another track: the sampler cannot take its own track");
    }
    if (std::string why = refusal(project, target_track_id); !why.empty()) {
        return failure(std::move(why));
    }
    if (!std::isfinite(start_beat) || !std::isfinite(end_beat) || start_beat < 0.0 || end_beat <= start_beat) {
        return failure("The range to resample is empty");
    }
    const core::TempoMap tempo = project.transport.tempo_map();
    if (tempo.seconds_between(start_beat, end_beat) > kMaxRecordSeconds) {
        return failure("The range to resample is longer than ten minutes");
    }
    const std::vector<CapturedTrack> captured = capture_tracks(project, {source_track_id}, TapPoint::PostFader,
                                                               start_beat, end_beat, sample_rate);
    if (captured.empty() || captured.front().buffer == nullptr || captured.front().buffer->frame_count() == 0) {
        return failure("The range could not be rendered");
    }
    const core::AudioClipBuffer& take = *captured.front().buffer;
    if (!core::signal_bounds(take, 0, take.frame_count(), options.trim_db).has_value()) {
        return failure("That range is silent");
    }
    const std::string name = "Resample " + (source != nullptr ? source->name : std::string("Master"));
    ImportOptions credited = options;
    if (credited.credit.empty()) {
        const std::vector<std::uint32_t> tracks =
            source != nullptr ? std::vector<std::uint32_t>{source_track_id} : std::vector<std::uint32_t>{};
        credited.credit = core::combined_credit(project, tracks, "Resampled in Baccan Studio");
    }
    return load_buffer(bus, target_track_id, take, name, directory, credited);
}

} // namespace baccan::audio::sampler

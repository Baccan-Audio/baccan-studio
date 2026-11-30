#include "audio/track_render.hpp"

#include "audio/audio_engine.hpp"
#include "core/wav_io.hpp"
#include "plugins/plugin_scanner.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>

namespace baccan::audio {

namespace {

constexpr std::uint32_t kBlockFrames = 256;

std::string safe_file_stem(std::string name) {
    std::ranges::replace_if(
        name, [](char c) { return c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' ||
                                  c == '<' || c == '>' || c == '|'; },
        '_');
    if (name.empty()) {
        name = "track";
    }
    return name;
}

} // namespace

bool renders_off_main_thread(const core::ProjectModel& project) {
    const auto own = [](const std::optional<core::DeviceInstanceModel>& slot) {
        if (!slot.has_value() || slot->plugin_id.empty()) {
            return true;
        }
        const auto desc = plugins::PluginScanner::global().find_descriptor(slot->plugin_id);
        // Unknown ids are created as built-in devices (legacy ids) or not at all.
        return !desc.has_value() || desc->format == plugins::PluginFormat::Builtin;
    };
    for (const core::TrackModel& t : project.tracks) {
        if (!own(t.instrument) || !std::ranges::all_of(t.inserts, own)) {
            return false;
        }
    }
    return std::ranges::all_of(project.master.inserts, own);
}

std::vector<CapturedTrack> capture_tracks(const core::ProjectModel& project,
                                          const std::vector<std::uint32_t>& track_ids, TapPoint tap,
                                          double start_beat, double end_beat,
                                          std::uint32_t sample_rate) {
    std::vector<CapturedTrack> result;
    if (sample_rate < 8000 || end_beat <= start_beat || start_beat < 0.0 || track_ids.empty()) {
        return result;
    }
    AudioEngine offline;
    offline.transport().set_sample_rate(static_cast<double>(sample_rate));
    offline.graph().prepare(static_cast<double>(sample_rate), kBlockFrames);
    offline.sync_from_project(project);
    (void)offline.graph().poll_latency_changes(); // plugins may report their latency only once active
    offline.transport().set_loop(false, 0.0, end_beat);
    offline.transport().set_metronome_enabled(false);
    offline.transport().set_sample_position(offline.transport().beats_to_samples(start_beat));
    offline.transport().set_playing(true);

    const std::uint64_t start_frames = offline.transport().beats_to_samples(start_beat);
    const std::uint64_t end_frames = offline.transport().beats_to_samples(end_beat);
    if (end_frames <= start_frames) {
        return result;
    }
    const std::uint64_t total = end_frames - start_frames;
    if (total > static_cast<std::uint64_t>(sample_rate) * 3600ULL) {
        return result; // more than one hour: refuse (memory)
    }

    struct Slot {
        std::uint32_t id = 0;
        ChannelStrip* strip = nullptr;
        std::unique_ptr<StripCapture> capture;
        std::uint64_t latency = 0;
        CapturedTrack out;
    };
    std::vector<Slot> slots;
    std::uint64_t max_latency = 0;
    for (const std::uint32_t id : track_ids) {
        ChannelStrip* strip = offline.graph().find_strip(id);
        if (strip == nullptr) {
            return {};
        }
        Slot s;
        s.id = id;
        s.strip = strip;
        s.capture = std::make_unique<StripCapture>(ChannelStrip::kDefaultMaxFrames);
        s.latency = offline.graph().output_latency_of(id);
        max_latency = std::max(max_latency, s.latency);
        s.out.track_id = id;
        if (const core::TrackModel* tm = project.find_track(id)) {
            s.out.name = tm->name;
        } else {
            s.out.name = "Master";
        }
        s.out.buffer = std::make_shared<core::AudioClipBuffer>();
        s.out.buffer->sample_rate = sample_rate;
        s.out.buffer->samples_l.reserve(static_cast<std::size_t>(total));
        s.out.buffer->samples_r.reserve(static_cast<std::size_t>(total));
        strip->set_capture(s.capture.get());
        slots.push_back(std::move(s));
    }

    std::vector<float> dump_l(kBlockFrames, 0.0F);
    std::vector<float> dump_r(kBlockFrames, 0.0F);
    std::uint64_t pos = 0; // frames rendered so far (timeline time + plugin delay compensation)
    const std::uint64_t to_render = total + max_latency;
    while (pos < to_render) {
        const auto chunk = static_cast<std::uint32_t>(std::min<std::uint64_t>(kBlockFrames, to_render - pos));
        offline.process_block(dump_l.data(), dump_r.data(), chunk);
        for (Slot& s : slots) {
            const StripCapture& cap = *s.capture;
            const float* l = tap == TapPoint::PreFader ? cap.pre_l.data() : cap.post_l.data();
            const float* r = tap == TapPoint::PreFader ? cap.pre_r.data() : cap.post_r.data();
            // Keep the frames of this block that fall into [latency, latency + total).
            const std::uint64_t first = std::max<std::uint64_t>(pos, s.latency);
            const std::uint64_t last = std::min<std::uint64_t>(pos + chunk, s.latency + total);
            for (std::uint64_t g = first; g < last; ++g) {
                s.out.buffer->samples_l.push_back(l[g - pos]);
                s.out.buffer->samples_r.push_back(r[g - pos]);
            }
        }
        pos += chunk;
    }
    for (Slot& s : slots) {
        s.strip->set_capture(nullptr);
    }
    offline.graveyard().drain();
    for (Slot& s : slots) {
        result.push_back(std::move(s.out));
    }
    return result;
}

std::optional<core::ClipModel> render_track_clip(const core::ProjectModel& project,
                                                 std::uint32_t track_id,
                                                 const std::filesystem::path& directory,
                                                 std::uint32_t sample_rate, double tail_beats,
                                                 const std::vector<std::uint32_t>& clip_ids) {
    // A part of the track: render a copy of the project in which the track holds only that part.
    core::ProjectModel part;
    if (!clip_ids.empty()) {
        part = project;
        core::TrackModel* only = part.find_track(track_id);
        if (only == nullptr || only->frozen) {
            return std::nullopt;
        }
        for (const std::uint32_t id : clip_ids) {
            if (part.find_clip(track_id, id) == nullptr) {
                return std::nullopt;
            }
        }
        std::erase_if(only->clips, [&clip_ids](const core::ClipModel& c) {
            return std::ranges::find(clip_ids, c.clip_id) == clip_ids.end();
        });
    }
    const core::ProjectModel& source = clip_ids.empty() ? project : part;
    const core::TrackModel* trk = source.find_track(track_id);
    if (trk == nullptr || !trk->is_source()) {
        return std::nullopt;
    }
    double start = 0.0;
    double end = 0.0;
    bool any = false;
    for (const core::ClipModel& c : trk->clips) {
        if (c.muted) {
            continue;
        }
        start = any ? std::min(start, c.start_beat) : c.start_beat;
        end = std::max(end, c.start_beat + c.length_beats);
        any = true;
    }
    if (!any) {
        return std::nullopt;
    }
    start = std::max(0.0, start);
    end += std::max(0.0, tail_beats);

    auto captured = capture_tracks(source, {track_id}, TapPoint::PreFader, start, end, sample_rate);
    if (captured.size() != 1 || captured[0].buffer == nullptr || captured[0].buffer->frame_count() == 0) {
        return std::nullopt;
    }
    const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    const std::string stem = safe_file_stem(trk->name) + " render " + std::to_string(stamp) + "-" +
                             std::to_string(track_id);
    std::filesystem::path wav = directory / (stem + ".wav");
    // Two renders within a second must not share a file: an earlier one may still be in use.
    for (int n = 2; std::filesystem::exists(wav, ec); ++n) {
        wav = directory / (stem + " " + std::to_string(n) + ".wav");
    }
    const core::AudioClipBuffer& buf = *captured[0].buffer;
    if (!core::write_wav_file(wav, buf.samples_l.data(), buf.samples_r.data(), buf.frame_count(),
                              buf.sample_rate, core::WavBitDepth::Float32)) {
        return std::nullopt;
    }
    core::ClipModel clip;
    clip.kind = core::ClipKind::Audio;
    clip.name = trk->name;
    clip.start_beat = start;
    clip.length_beats = end - start;
    clip.audio_path = wav.string();
    clip.audio_buffer = captured[0].buffer;
    clip.unstretched_audio = captured[0].buffer;
    core::follow_project_tempo_from_start(clip, project.transport.tempo_map()); // D-022
    return clip;
}

bool freeze_track(core::CommandBus& bus, std::uint32_t track_id,
                  const std::filesystem::path& directory, std::uint32_t sample_rate,
                  double tail_beats) {
    auto clip = render_track_clip(bus.model(), track_id, directory, sample_rate, tail_beats);
    if (!clip.has_value()) {
        return false;
    }
    clip->name += " (frozen)";
    std::vector<core::ClipModel> clips;
    clips.push_back(std::move(*clip));
    return bus.freeze_track(track_id, std::move(clips));
}

std::uint32_t bounce_track(core::CommandBus& bus, std::uint32_t track_id,
                           const std::filesystem::path& directory, std::uint32_t sample_rate,
                           double tail_beats, const std::vector<std::uint32_t>& clip_ids) {
    // Clips that are muted already are not part of what is rendered (and stay as they are).
    std::vector<std::uint32_t> heard;
    for (const std::uint32_t id : clip_ids) {
        const core::ClipModel* c = bus.model().find_clip(track_id, id);
        if (c == nullptr) {
            return 0;
        }
        if (!c->muted) {
            heard.push_back(id);
        }
    }
    if (!clip_ids.empty() && heard.empty()) {
        return 0;
    }
    auto clip = render_track_clip(bus.model(), track_id, directory, sample_rate, tail_beats, heard);
    if (!clip.has_value()) {
        return 0;
    }
    return bus.bounce_track(track_id, std::move(*clip), heard);
}

std::vector<std::filesystem::path> export_stems(const core::ProjectModel& project,
                                                const std::filesystem::path& directory,
                                                const StemOptions& options) {
    std::vector<std::filesystem::path> written;
    if (!core::audio_export_available(options.format)) {
        return written;
    }
    // Every track is exported whatever its mute / solo state: clear them on a private copy.
    core::ProjectModel copy = project;
    std::vector<std::uint32_t> ids;
    for (core::TrackModel& t : copy.tracks) {
        t.strip.mute = false;
        t.strip.solo = false;
        const bool wanted = t.is_source() || (t.kind == core::TrackCategory::Group && options.include_groups) ||
                            (t.kind == core::TrackCategory::Aux && options.include_aux);
        if (wanted) {
            ids.push_back(t.track_id);
        }
    }
    if (options.include_master) {
        ids.push_back(0U);
    }
    if (ids.empty()) {
        return written;
    }

    double end = 4.0;
    for (const core::TrackModel& t : copy.tracks) {
        // the original clips define the song length (a frozen render adds its own tail)
        for (const core::ClipModel& c : t.clips) {
            end = std::max(end, c.start_beat + c.length_beats);
        }
    }
    end += std::max(0.0, options.tail_beats);

    const auto captured = capture_tracks(copy, ids, TapPoint::PostFader, 0.0, end, options.sample_rate);
    if (captured.size() != ids.size()) {
        return written;
    }
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    const std::string ext = core::audio_export_info(options.format).extension;
    int index = 1;
    for (const CapturedTrack& c : captured) {
        char prefix[16];
        std::snprintf(prefix, sizeof prefix, "%02d - ", index++);
        const std::filesystem::path file =
            directory / (std::string(prefix) + safe_file_stem(c.track_id == 0U ? "Master" : c.name) + ext);
        const core::AudioClipBuffer& buf = *c.buffer;
        if (!core::write_audio_file(file, buf.samples_l.data(), buf.samples_r.data(),
                                    buf.frame_count(), buf.sample_rate, options.format,
                                    options.lossy_kbps)) {
            return {};
        }
        written.push_back(file);
    }
    return written;
}

} // namespace baccan::audio

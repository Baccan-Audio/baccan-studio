#pragma once

#include "core/audio_codecs.hpp"
#include "core/command_bus.hpp"
#include "core/project_model.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace baccan::audio {

/// Where in a strip a track is captured by an offline render (M24).
enum class TapPoint {
    PreFader,  ///< after the instrument and inserts, before fader and pan (bounce, freeze)
    PostFader, ///< after fader and pan (stems)
};

struct CapturedTrack {
    std::uint32_t track_id = 0; ///< 0 = Master
    std::string name;
    std::shared_ptr<core::AudioClipBuffer> buffer;
};

/// Offline (non-RT): plays `project` once from `start_beat` to `end_beat` and returns the signal at
/// each of `track_ids` (0 = the Master mix). Plugin delay compensation is undone per strip so every
/// capture lines up with the timeline: frame 0 of each buffer is `start_beat`. Empty on failure.
[[nodiscard]] std::vector<CapturedTrack> capture_tracks(const core::ProjectModel& project,
                                                        const std::vector<std::uint32_t>& track_ids,
                                                        TapPoint tap, double start_beat,
                                                        double end_beat, std::uint32_t sample_rate);

/// Renders `track_id` (a Source track with clips) after its instrument and inserts, before its
/// fader, from its first clip to its last clip plus `tail_beats` (reverb / release tails), writes a
/// float WAV into `directory` and returns the audio clip describing it; nullopt on failure. Muted
/// clips are not heard and do not count. `clip_ids` not empty: only those clips of the track play
/// (its other clips stay out, the other tracks run as usual for sidechains), over their extent.
[[nodiscard]] std::optional<core::ClipModel> render_track_clip(const core::ProjectModel& project,
                                                               std::uint32_t track_id,
                                                               const std::filesystem::path& directory,
                                                               std::uint32_t sample_rate,
                                                               double tail_beats = 4.0,
                                                               const std::vector<std::uint32_t>& clip_ids = {});

/// True when every device of `project` is one of Baccan's own, so an offline render of it may run
/// off the main thread. CLAP plugins must be created on the main thread, and VST3 / Wine plugins are
/// kept there as their hosts expect: a project holding any of them is rendered on the UI thread.
[[nodiscard]] bool renders_off_main_thread(const core::ProjectModel& project);

/// Freeze: renders the track and locks it to the rendered audio (one undo step); see
/// `CommandBus::freeze_track`.
bool freeze_track(core::CommandBus& bus, std::uint32_t track_id,
                  const std::filesystem::path& directory, std::uint32_t sample_rate,
                  double tail_beats = 4.0);

/// Render in place: renders the track, or only `clip_ids` of it, into an audio clip on a new Audio
/// track below and mutes what was rendered (one undo step, see `CommandBus::bounce_track`);
/// returns the new track's id, 0 on failure.
std::uint32_t bounce_track(core::CommandBus& bus, std::uint32_t track_id,
                           const std::filesystem::path& directory, std::uint32_t sample_rate,
                           double tail_beats = 4.0, const std::vector<std::uint32_t>& clip_ids = {});

struct StemOptions {
    std::uint32_t sample_rate = 48000;
    core::AudioExportFormat format = core::AudioExportFormat::Wav24;
    int lossy_kbps = 0;
    double tail_beats = 2.0;      ///< added after the last clip
    bool include_master = true;   ///< also write the Master mix (after the master inserts)
    bool include_groups = true;   ///< Group stems contain the tracks routed into them
    bool include_aux = true;      ///< Aux return stems (the effect part of every send)
};

/// Writes one file per Source / Group / Aux track into `directory` (created if needed), named
/// "NN - <track name>.<ext>": the strip's post-fader signal (inserts, fader and pan applied, master
/// inserts not), aligned to the timeline, the same length for every file. Mute and solo are
/// ignored so every track is exported. Returns the written files (empty on failure).
std::vector<std::filesystem::path> export_stems(const core::ProjectModel& project,
                                                const std::filesystem::path& directory,
                                                const StemOptions& options);

} // namespace baccan::audio

#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"

#include <cstddef>
#include <filesystem>
#include <string>

/// Recording workflow shared by the transport bar and MCP (M17): arm → (count-in) → record
/// every armed Audio track from its own input → stop → WAV files + audio clips.
namespace baccan::audio {

struct RecordOptions {
    bool count_in = false;       ///< one bar of metronome clicks before the transport starts
    bool punch = false;          ///< keep only the part inside the loop region
};

/// Non-RT state of the current recording (owned by the caller, e.g. the app shell).
struct RecordingSession {
    bool active = false;
    bool punch = false;
    double punch_start = 0.0;
    double punch_end = 0.0;
    bool restore_loop = false; ///< looping was disabled while punch-recording
    std::uint64_t dropped_frames = 0; ///< set by stop_recording_and_commit (0 = clean take)
    std::uint32_t midi_track = 0;      ///< M22: Instrument track whose played notes are recorded
    core::TempoMap tempo{120.0};       ///< D-022: the project tempo the take is played to
};

/// Starts recording all armed Audio tracks (arms / creates "Audio 1" if none is armed) and, since
/// M22, the notes played live on an armed Instrument track (the live MIDI target when it is armed,
/// otherwise the first armed one; an armed Instrument track alone gives a MIDI-only take).
/// Returns the number of tracks being recorded (0 = not started).
std::size_t start_recording(AudioEngine& engine, core::CommandBus& bus, RecordingSession& session,
                            const RecordOptions& options);

/// Stops recording and turns each take into a WAV file in `directory` plus an audio clip on its
/// track (one undo step per take), and the played MIDI notes into a MIDI clip. Applies punch
/// trimming. The audio clips remember the tempo they were recorded at and follow the project tempo
/// (D-022; not when the tempo was edited during the take). Returns the number of clips created.
std::size_t stop_recording_and_commit(AudioEngine& engine, core::CommandBus& bus,
                                      RecordingSession& session,
                                      const std::filesystem::path& directory);

/// `<project folder>/<project name> Recordings`, or `<config>/recordings` for unsaved projects.
[[nodiscard]] std::filesystem::path recordings_directory(const std::filesystem::path& project_file,
                                                         const std::filesystem::path& config_dir);

} // namespace baccan::audio

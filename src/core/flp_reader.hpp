#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

/// Reader for FL Studio project files (`.flp`), FL 12 … FL 26.
///
/// The FLP format is an undocumented TLV event stream: a `FLhd` header chunk followed by a
/// `FLdt` data chunk of events. Event id ranges encode the payload size:
///   0..63 → 1 byte, 64..127 → 2 bytes, 128..191 → 4 bytes, 192..255 → varint length + data.
/// This reader extracts only what Baccan can map (tempo, channels, patterns/notes, playlist,
/// mixer inserts) and ignores everything else. See docs/FLP_IMPORT.md.
namespace baccan::core::flp {

enum class ChannelType : std::uint8_t {
    Sampler = 0,
    Generator = 2, ///< Plugin instrument (native FL plugin or VST via "Fruity Wrapper")
    Layer = 3,
    AudioClip = 4,
    Automation = 5,
    Unknown = 255,
};

struct Channel {
    int iid = -1;
    ChannelType type = ChannelType::Unknown;
    std::string name;            ///< Display name (event 203 / 192)
    std::string plugin_internal; ///< Internal plugin name, e.g. "Fruity Wrapper", "FLEX", "FPC"
    std::string sample_path;     ///< Raw (Windows) sample path, e.g. "%FLStudioFactoryData%\…"
    int mixer_insert = -1;       ///< Target mixer insert (-1 = unknown)
    std::uint32_t volume = 10000; ///< 0..12800, FL default 10000 (78 %)
    std::int32_t pan = 6400;      ///< 0..12800, centre 6400
    std::uint32_t color_bgr = 0x5F5F5F;
    bool has_color = false;
    bool enabled = true;
    /// Sampler / audio clip: time-stretch mode (event 215 @108; 0 = resample, -2 = unknown).
    int stretch_mode = -2;
    int root_note = 60; ///< Sampler root key (event 135), FL default C5 = MIDI 60
    /// Automation clip channels (type 5): (beat, value 0..1) points, beats from clip start.
    std::vector<std::pair<double, double>> automation_points;
};

/// Link between an automation clip channel and the parameter it drives (event 227).
/// `destination` upper nibble: 0 = channel (low 12 bits = channel iid), 2 = mixer
/// (bits 6-11 insert, bits 0-5 slot), 4 = global (tempo…). `parameter`: 0x8000|n = plugin
/// parameter n; mixer: 0x1F00|id (0xC0 volume, 0xC1 pan, 0x01 slot mix, 0x00 slot state);
/// channel: 0 volume, 1 pan; global: 5 tempo.
struct RemoteController {
    int source_channel = -1;
    std::uint16_t parameter = 0;
    std::uint16_t destination = 0;
};

struct Note {
    int channel = 0;            ///< Channel iid
    std::uint32_t position = 0; ///< Ticks from pattern start
    std::uint32_t length = 0;   ///< Ticks
    std::uint8_t key = 60;      ///< MIDI note number
    std::uint8_t velocity = 100; ///< 0..128
    std::uint8_t pan = 64;
};

struct Pattern {
    int id = 0;
    std::string name;
    std::vector<Note> notes;
};

struct PlaylistItem {
    std::uint32_t position = 0; ///< Ticks
    std::uint32_t length = 0;   ///< Ticks
    bool is_pattern = true;
    int ref = 0;   ///< Pattern id (is_pattern) or channel iid (audio clip)
    int track = 0; ///< Playlist track index (0 = top)
    bool muted = false;
    /// Pattern items: start offset in ticks (or -1). Audio items: start offset in ms (or < 0).
    double start_offset = -1.0;
    double end_offset = -1.0;
};

struct InsertSlot {
    int slot = 0;
    std::string plugin_internal;
    std::string name;
};

struct Insert {
    int index = 0;
    std::string name;
    std::int32_t volume = 12800; ///< FL insert fader: 12800 = 0 dB
    std::int32_t pan = 0;        ///< -6400..6400
    std::vector<InsertSlot> slots;
};

/// Playlist time marker. FL stores the marker kind in bits 24-27 of the position
/// (0 = marker, 8 = time signature, others = action markers such as loop / pause).
struct TimeMarker {
    std::uint32_t position = 0; ///< Ticks (kind bits stripped)
    std::uint32_t kind = 0;
    std::string name;
};

/// Playlist track header (events 238 / 239), first arrangement only.
struct PlaylistTrack {
    std::string name;
    bool enabled = true;
};

struct Project {
    std::string fl_version; ///< e.g. "26.1.6.5639"
    int fl_major = 0;
    std::uint16_t ppq = 96;
    double tempo = 140.0;
    int time_sig_num = 4;
    int time_sig_den = 4;
    std::string title;
    std::vector<Channel> channels;
    std::vector<Pattern> patterns;
    std::vector<PlaylistItem> playlist;
    std::vector<Insert> inserts; ///< index 0 = Master
    std::vector<TimeMarker> markers; ///< First arrangement only
    std::vector<RemoteController> remotes;
    std::vector<PlaylistTrack> playlist_tracks; ///< index = PlaylistItem::track
    std::size_t event_count = 0;

    [[nodiscard]] const Channel* find_channel(int iid) const noexcept;
    [[nodiscard]] const Pattern* find_pattern(int id) const noexcept;
    [[nodiscard]] const Insert* find_insert(int index) const noexcept;
};

/// Parses an in-memory FLP file. Returns std::nullopt (and sets `error_out`) on malformed input.
std::optional<Project> parse_flp(std::span<const std::uint8_t> data,
                                 std::string* error_out = nullptr);

/// Reads and parses an FLP file from disk.
std::optional<Project> read_flp_file(const std::filesystem::path& path,
                                     std::string* error_out = nullptr);

} // namespace baccan::core::flp

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::audio {

/// Macro categories of a capture source, as offered in the input pickers (M26).
enum class SourceCategory : std::uint8_t {
    Hardware,      ///< microphones, audio interfaces, line inputs (ALSA / USB / PCI / Bluetooth)
    OutputMonitor, ///< "what the computer plays" (monitor of an output device): loopback
    Application,   ///< another JACK / PipeWire program's output
    Video,         ///< webcams and capture cards (v4l2)
    Virtual,       ///< PipeWire helper nodes (splits, filters): hidden unless asked for
};

[[nodiscard]] const char* source_category_label(SourceCategory c, bool playback = false) noexcept;

/// One capture port described for humans.
struct SourcePort {
    std::string port;          ///< full JACK port name: what is stored in the settings
    std::string device_id;     ///< groups the channels of one device (the node name)
    std::string device_label;  ///< "Scarlett Solo USB", "Monitor of Built-in Audio"
    std::string channel_label; ///< "Left", "Right", "Mono", "Input 3"
    SourceCategory category = SourceCategory::Hardware;
    int channel_index = 0; ///< order inside the device (Left 0, Right 1, ...)
};

/// A device with its channels, ready to show as a tree node.
struct SourceDevice {
    std::string device_id;
    std::string label;
    SourceCategory category = SourceCategory::Hardware;
    std::vector<SourcePort> channels; ///< sorted by `channel_index`
    /// True when the first two channels are a left / right pair that can be recorded as stereo.
    [[nodiscard]] bool has_stereo_pair() const noexcept;
};

/// Describes one JACK / PipeWire audio port from its name and alias (`alias` may be empty).
[[nodiscard]] SourcePort describe_port(std::string_view name, std::string_view alias);

/// Groups ports by device and sorts them by category, then by label. Labels of devices that would
/// read the same get " (2)", " (3)"... appended.
[[nodiscard]] std::vector<SourceDevice> group_ports(const std::vector<SourcePort>& ports);

/// Short text for a settings value: "Scarlett Solo USB · Left" (or the raw name if unknown).
[[nodiscard]] std::string short_port_label(std::string_view name, std::string_view alias);

// ---- ALSA (direct backend) ----------------------------------------------------------------

enum class AlsaKind : std::uint8_t {
    SystemDefault, ///< default, pipewire, pulse, jack: "whatever the system routes"
    Card,          ///< one physical sound card (hw: / plughw:)
    Advanced,      ///< everything else (dsnoop, front, surround, iec958, ...): hidden by default
    Hidden,        ///< not a real device (null, rate converters, usbstream, oss, ...)
};

struct AlsaChoice {
    std::string name;  ///< PCM name to open
    std::string label; ///< what the user reads
    AlsaKind kind = AlsaKind::Advanced;
    std::string card;  ///< card id for grouping ("USB", "Generic_1"), empty if none
};

/// Classifies an ALSA PCM hint (`name` + the `DESC` text of `snd_device_name_hint`).
[[nodiscard]] AlsaChoice describe_alsa_pcm(std::string_view name, std::string_view description);

/// Keeps one entry per card (`plughw:`; `hw:` only when no plughw exists) plus the system
/// defaults, drops the hidden ones. `include_advanced` keeps the rest after them.
[[nodiscard]] std::vector<AlsaChoice> simplify_alsa_list(const std::vector<AlsaChoice>& all, bool include_advanced);

} // namespace baccan::audio

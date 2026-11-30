#pragma once

#include "audio/audio_engine.hpp"

#include <array>
#include <string>
#include <vector>

namespace baccan::ui {

/// UI state of a grouped port picker (search text and the "Microphones only / All" filter).
struct PortPickerState {
    std::array<char, 64> search{};
    bool show_all = false; ///< false: only real devices (microphones / speakers); true: everything
};

enum class PickerDirection : std::uint8_t { Capture, Playback };

/// Draws the picker body inside an open combo or popup: a search box, the filter toggle and the
/// devices grouped by category with their channels. Returns true when the user chose something;
/// `picked` then holds one port (a channel) or two (a stereo pair, only when `offer_stereo`).
/// `current` highlights the ports in use. Ports of Baccan itself are not in `ports`.
bool draw_port_picker_body(PortPickerState& state, const std::vector<audio::AudioEngine::PortInfo>& ports,
                           PickerDirection direction, bool offer_stereo, const std::vector<std::string>& current,
                           std::vector<std::string>& picked);

/// A combo that selects one port by its full JACK name ("" = automatic). Returns true on change.
bool port_picker_combo(const char* label, std::string& value, const std::vector<audio::AudioEngine::PortInfo>& ports,
                       PortPickerState& state, PickerDirection direction);

/// Human text for a stored port name, using the alias found in `ports` when there is one.
std::string port_display_name(const std::string& port, const std::vector<audio::AudioEngine::PortInfo>& ports);

} // namespace baccan::ui

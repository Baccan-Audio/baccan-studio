#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace baccan::core {

/// Formats a normalized value (0..1) of one parameter the way the UI shows it ("3200 Hz", "-6.0 dB").
using ParamFormatFn = std::function<void(float normalized, char* buf, std::size_t size)>;

/// The slug of a parameter name, as MCP, the CLI and sound packs write it: "Velocity to Tone" ->
/// "velocity_to_tone".
[[nodiscard]] std::string param_slug(std::string_view name);

/// What happened to a typed value besides being read.
struct ParamTextReport {
    bool clamped = false;      ///< the number is outside the parameter's range: the nearest end was taken
    bool foreign_unit = false; ///< refused: the unit is not one the parameter displays ("-6 dB" on a frequency)
};

/// "Type value": turns text typed by the user into a normalized value by searching the formatter
/// (the inverse of what the parameter displays). Understands plain numbers, a unit suffix with a
/// scale ("1.2 kHz" vs "1200 Hz", "500 ms" vs "0.5 s"), percentages, "-inf", pan letters ("L30",
/// "30 R", "C") and enum names ("Saw", "On"). Out-of-range numbers clamp to the nearest end.
/// A number with a unit of another kind is not read. Returns false if the text cannot be interpreted
/// for this parameter.
bool parse_param_text(const ParamFormatFn& format, std::string_view text, float& normalized_out,
                      ParamTextReport* report = nullptr);

/// The numeric value of a displayed text in base units (kHz → ×1000, ms → ×0.001, L/R → ∓) for
/// comparing a typed number with what a formatter produces. False when there is no number.
bool param_text_number(std::string_view text, double& value_out);

} // namespace baccan::core

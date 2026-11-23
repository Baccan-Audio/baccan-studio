#pragma once

#include <cstddef>
#include <functional>
#include <string_view>

namespace baccan::core {

/// Formats a normalized value (0..1) of one parameter the way the UI shows it ("3200 Hz", "-6.0 dB").
using ParamFormatFn = std::function<void(float normalized, char* buf, std::size_t size)>;

/// "Type value": turns text typed by the user into a normalized value by searching the formatter
/// (the inverse of what the parameter displays). Understands plain numbers, a unit suffix with a
/// scale ("1.2 kHz" vs "1200 Hz", "500 ms" vs "0.5 s"), percentages, "-inf", pan letters ("L30",
/// "30 R", "C") and enum names ("Saw", "On"). Out-of-range numbers clamp to the nearest end.
/// Returns false if the text cannot be interpreted for this parameter.
bool parse_param_text(const ParamFormatFn& format, std::string_view text, float& normalized_out);

/// The numeric value of a displayed text in base units (kHz → ×1000, ms → ×0.001, L/R → ∓) for
/// comparing a typed number with what a formatter produces. False when there is no number.
bool param_text_number(std::string_view text, double& value_out);

} // namespace baccan::core

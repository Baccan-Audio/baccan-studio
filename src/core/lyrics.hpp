#pragma once

#include "core/project_model.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace baccan::core {

/// 0.2 Teleprompter helpers (docs/LYRICS.md). Pure functions over `ProjectModel::lyrics`.

/// The lines of a pasted song text: one per non-empty line, trimmed, with Windows line ends and
/// tabs handled. Blank lines (verse breaks) are dropped.
[[nodiscard]] std::vector<std::string> split_lyrics_text(std::string_view text);

/// The project's lyrics as text, one line per line (what the Teleprompter's text box shows).
[[nodiscard]] std::string lyrics_text(const std::vector<LyricLineModel>& lines);

/// Index of the line on screen at `beat`: the last line that has started and not yet ended, or -1
/// in a gap. `lines` must be sorted by start_beat.
[[nodiscard]] int lyric_line_at(const std::vector<LyricLineModel>& lines, double beat) noexcept;

/// Index of the first line starting after `beat` (the one to sing next), or -1 when none is left.
[[nodiscard]] int next_lyric_line(const std::vector<LyricLineModel>& lines, double beat) noexcept;

/// Replaces the text of `lines` with `new_text`, keeping the timing of the lines that stay: lines
/// whose text is unchanged keep their place, and a changed line takes the place of the old line it
/// replaces, so fixing a typo, adding or removing a line never moves the others. An added line goes
/// right after the line before it (or at `start_beat` when it is first), `line_beats` long; lines
/// missing from the new text are dropped. Ids of new lines come from `next_id` (advanced). Returns the new list,
/// sorted by start_beat.
[[nodiscard]] std::vector<LyricLineModel> retext_lyrics(const std::vector<LyricLineModel>& lines,
                                                        const std::vector<std::string>& new_text,
                                                        double start_beat, double line_beats,
                                                        std::uint32_t& next_id);

/// Sorts by start and cleans values coming from files or the outside (non-finite or negative
/// starts, lengths under 1/16 beat). Returns true if anything changed.
bool sanitize_lyrics(std::vector<LyricLineModel>& lines);

} // namespace baccan::core

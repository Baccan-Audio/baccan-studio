#include "core/lyrics.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>

namespace baccan::core {

namespace {

constexpr double kMinLineBeats = 1.0 / 16.0;

std::string_view trim(std::string_view s) noexcept {
    const auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; };
    while (!s.empty() && is_space(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && is_space(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

/// How alike two lines are: the share of words they have in common (0 = none, 1 = same words).
double line_similarity(std::string_view a, std::string_view b) {
    const auto words = [](std::string_view s) {
        std::vector<std::string> out;
        std::string w;
        for (const char c : s) {
            const auto u = static_cast<unsigned char>(c);
            if (std::isalnum(u) != 0 || u >= 0x80) {
                w += static_cast<char>(std::tolower(u));
            } else if (!w.empty()) {
                out.push_back(std::move(w));
                w.clear();
            }
        }
        if (!w.empty()) {
            out.push_back(std::move(w));
        }
        std::ranges::sort(out);
        return out;
    };
    const std::vector<std::string> wa = words(a);
    const std::vector<std::string> wb = words(b);
    if (wa.empty() || wb.empty()) {
        return 0.0;
    }
    std::vector<std::string> common;
    std::ranges::set_intersection(wa, wb, std::back_inserter(common));
    return static_cast<double>(common.size()) / static_cast<double>(std::max(wa.size(), wb.size()));
}

} // namespace

std::vector<std::string> split_lyrics_text(std::string_view text) {
    std::vector<std::string> out;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = trim(text.substr(pos, end - pos));
        if (!line.empty()) {
            std::string s(line);
            std::ranges::replace(s, '\t', ' ');
            out.push_back(std::move(s));
        }
        pos = end + 1;
    }
    return out;
}

std::string lyrics_text(const std::vector<LyricLineModel>& lines) {
    std::string out;
    for (const LyricLineModel& l : lines) {
        out += l.text;
        out += '\n';
    }
    return out;
}

int lyric_line_at(const std::vector<LyricLineModel>& lines, double beat) noexcept {
    int found = -1;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const LyricLineModel& l = lines[i];
        if (l.start_beat > beat) {
            break;
        }
        if (beat < l.start_beat + l.length_beats) {
            found = static_cast<int>(i); // a later start wins over an overlapping earlier line
        }
    }
    return found;
}

int next_lyric_line(const std::vector<LyricLineModel>& lines, double beat) noexcept {
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].start_beat > beat) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::vector<LyricLineModel> retext_lyrics(const std::vector<LyricLineModel>& lines,
                                          const std::vector<std::string>& new_text, double start_beat,
                                          double line_beats, std::uint32_t& next_id) {
    line_beats = std::isfinite(line_beats) ? std::max(kMinLineBeats, line_beats) : 4.0;
    start_beat = std::isfinite(start_beat) ? std::max(0.0, start_beat) : 0.0;
    const std::size_t n_old = lines.size();
    const std::size_t n_new = new_text.size();

    // Lines whose text did not change keep their place (longest common subsequence), so adding,
    // removing or fixing a line never moves the others.
    std::vector<std::vector<std::uint32_t>> lcs(n_old + 1, std::vector<std::uint32_t>(n_new + 1, 0));
    for (std::size_t i = n_old; i-- > 0;) {
        for (std::size_t j = n_new; j-- > 0;) {
            lcs[i][j] = lines[i].text == new_text[j] ? lcs[i + 1][j + 1] + 1 : std::max(lcs[i + 1][j], lcs[i][j + 1]);
        }
    }
    std::vector<std::pair<std::size_t, std::size_t>> anchors; // (old, new) pairs with equal text
    for (std::size_t i = 0, j = 0; i < n_old && j < n_new;) {
        if (lines[i].text == new_text[j]) {
            anchors.emplace_back(i, j);
            ++i;
            ++j;
        } else if (lcs[i + 1][j] >= lcs[i][j + 1]) {
            ++i;
        } else {
            ++j;
        }
    }
    anchors.emplace_back(n_old, n_new); // sentinel

    std::vector<LyricLineModel> out;
    out.reserve(n_new);
    double cursor = start_beat; // where a line with no old timing goes: after the previous one
    if (n_old > 0 && anchors.front().first == 0 && anchors.front().second > 0) {
        // Lines added above the first one end where it starts.
        cursor = std::max(0.0, lines.front().start_beat - static_cast<double>(anchors.front().second) * line_beats);
    }
    std::size_t old_i = 0;
    std::size_t new_j = 0;
    const auto add_new = [&](const std::string& text) {
        LyricLineModel l;
        l.line_id = next_id++;
        l.start_beat = cursor;
        l.length_beats = line_beats;
        l.text = text;
        cursor = l.start_beat + l.length_beats;
        out.push_back(std::move(l));
    };
    const auto keep = [&](const LyricLineModel& old, const std::string& text) {
        LyricLineModel l = old;
        l.text = text;
        cursor = l.start_beat + l.length_beats;
        out.push_back(std::move(l));
    };
    for (const auto& [anchor_old, anchor_new] : anchors) {
        // The gap before this anchor. With as many lines as before, each changed line replaces the
        // old one in its place; otherwise a changed line takes over the timing of the old line it
        // is most like (shared words, in order) and lines with no such partner are new or gone.
        const std::size_t go = anchor_old - old_i;
        const std::size_t gn = anchor_new - new_j;
        std::vector<std::vector<double>> best(go + 1, std::vector<double>(gn + 1, 0.0));
        for (std::size_t a = go; a-- > 0;) {
            for (std::size_t b = gn; b-- > 0;) {
                const double sim = line_similarity(lines[old_i + a].text, new_text[new_j + b]);
                best[a][b] = std::max({best[a + 1][b], best[a][b + 1], sim > 0.0 ? sim + best[a + 1][b + 1] : 0.0});
            }
        }
        if (go == gn) { // as many lines as before: each replaces the one in its place
            for (std::size_t k = 0; k < gn; ++k) {
                keep(lines[old_i + k], new_text[new_j + k]);
            }
        }
        for (std::size_t a = 0, b = 0; go != gn && b < gn;) {
            const double sim = a < go ? line_similarity(lines[old_i + a].text, new_text[new_j + b]) : 0.0;
            if (a < go && sim > 0.0 && best[a][b] == sim + best[a + 1][b + 1]) {
                keep(lines[old_i + a], new_text[new_j + b]);
                ++a;
                ++b;
            } else if (a < go && best[a][b] == best[a + 1][b]) {
                ++a; // an old line that is gone
            } else {
                add_new(new_text[new_j + b]);
                ++b;
            }
        }
        if (anchor_new < n_new) {
            keep(lines[anchor_old], new_text[anchor_new]);
        }
        old_i = anchor_old + 1;
        new_j = anchor_new + 1;
    }
    std::ranges::stable_sort(out, {}, &LyricLineModel::start_beat);
    return out;
}

bool sanitize_lyrics(std::vector<LyricLineModel>& lines) {
    bool changed = false;
    for (LyricLineModel& l : lines) {
        if (!std::isfinite(l.start_beat) || l.start_beat < 0.0) {
            l.start_beat = 0.0;
            changed = true;
        }
        if (!std::isfinite(l.length_beats) || l.length_beats < kMinLineBeats) {
            l.length_beats = std::isfinite(l.length_beats) ? kMinLineBeats : 4.0;
            changed = true;
        }
    }
    if (!std::ranges::is_sorted(lines, {}, &LyricLineModel::start_beat)) {
        std::ranges::stable_sort(lines, {}, &LyricLineModel::start_beat);
        changed = true;
    }
    return changed;
}

} // namespace baccan::core

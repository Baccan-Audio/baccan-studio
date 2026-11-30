#include "tune/note_segmenter.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace baccan::tune {

double Note::pitch_hz(double reference_hz) const noexcept {
    return reference_hz * std::exp2((pitch_midi - 69.0) / 12.0);
}

namespace {

struct Seg {
    std::size_t a = 0, b = 0; // frames [a, b)
    bool locked_left = false; // forced boundary (level dip): never merged with the previous segment
    bool glide = false;
    double slope = 0.0; // cents per second on the smoothed contour
};

double median_of(std::vector<double>& v) {
    if (v.empty()) return 0.0;
    const std::size_t mid = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(mid), v.end());
    double m = v[mid];
    if (v.size() % 2 == 0) {
        const double lo = *std::max_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(mid));
        m = 0.5 * (m + lo);
    }
    return m;
}

/// Optimal partition into constant-level pieces (penalised sum of squared errors), every piece at
/// least `min_len` long and at most `max_len`.
std::vector<std::pair<std::size_t, std::size_t>> partition(const std::vector<double>& s, std::size_t min_len,
                                                            std::size_t max_len, double lambda) {
    const std::size_t n = s.size();
    std::vector<std::pair<std::size_t, std::size_t>> out;
    if (n == 0) return out;
    if (n < 2 * min_len) {
        out.emplace_back(0, n);
        return out;
    }
    std::vector<double> p1(n + 1, 0.0), p2(n + 1, 0.0);
    const double base = s[0];
    for (std::size_t i = 0; i < n; ++i) {
        const double v = s[i] - base;
        p1[i + 1] = p1[i] + v;
        p2[i + 1] = p2[i] + v * v;
    }
    auto sse = [&](std::size_t i, std::size_t j) {
        const double len = static_cast<double>(j - i);
        const double sum = p1[j] - p1[i];
        return std::max(0.0, (p2[j] - p2[i]) - sum * sum / len);
    };
    const double inf = std::numeric_limits<double>::infinity();
    std::vector<double> best(n + 1, inf);
    std::vector<std::size_t> from(n + 1, 0);
    best[0] = 0.0;
    for (std::size_t j = min_len; j <= n; ++j) {
        const std::size_t i_lo = (j > max_len) ? j - max_len : 0;
        const std::size_t i_hi = j - min_len;
        for (std::size_t i = i_lo; i <= i_hi; ++i) {
            if (best[i] == inf) continue;
            const double c = best[i] + sse(i, j) + lambda;
            if (c < best[j]) {
                best[j] = c;
                from[j] = i;
            }
        }
    }
    for (std::size_t j = n; j > 0; j = from[j]) out.emplace_back(from[j], j);
    std::reverse(out.begin(), out.end());
    return out;
}

double slope_per_second(const std::vector<double>& s, std::size_t a, std::size_t b, double hop) {
    const std::size_t n = b - a;
    if (n < 2) return 0.0;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (std::size_t i = a; i < b; ++i) {
        const double x = static_cast<double>(i - a) * hop;
        sx += x;
        sy += s[i];
        sxx += x * x;
        sxy += x * s[i];
    }
    const double nn = static_cast<double>(n);
    const double den = nn * sxx - sx * sx;
    return den > 1e-18 ? (nn * sxy - sx * sy) / den : 0.0;
}

struct VibratoResult {
    float rate = 0.0f, depth = 0.0f;
    bool found = false;
};

/// Looks for a regular oscillation of the (linearly detrended) pitch contour with a Schmitt trigger.
VibratoResult find_vibrato(const std::vector<double>& t, const std::vector<double>& cents) {
    VibratoResult res;
    const std::size_t n = t.size();
    if (n < 12) return res;
    // Linear detrend.
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (std::size_t i = 0; i < n; ++i) {
        sx += t[i];
        sy += cents[i];
        sxx += t[i] * t[i];
        sxy += t[i] * cents[i];
    }
    const double nn = static_cast<double>(n);
    const double den = nn * sxx - sx * sx;
    const double slope = den > 1e-18 ? (nn * sxy - sx * sy) / den : 0.0;
    const double icpt = (sy - slope * sx) / nn;
    std::vector<double> r(n);
    for (std::size_t i = 0; i < n; ++i) r[i] = cents[i] - (icpt + slope * t[i]);
    // 3-point smoothing against frame jitter.
    std::vector<double> sm(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t lo = i == 0 ? 0 : i - 1, hi = std::min(n - 1, i + 1);
        double acc = 0;
        for (std::size_t k = lo; k <= hi; ++k) acc += r[k];
        sm[i] = acc / static_cast<double>(hi - lo + 1);
    }
    constexpr double kHyst = 8.0;
    std::vector<double> ups, downs, peaks;
    int state = 0;
    double last_up = 0, last_down = 0, lobe_peak = 0;
    bool have_up = false, have_down = false, lobe_valid = false;
    for (std::size_t i = 1; i < n; ++i) {
        // Zero crossing (linear interpolation) between sample i - 1 and i.
        if ((sm[i - 1] < 0.0) != (sm[i] < 0.0)) {
            const double f = sm[i - 1] / (sm[i - 1] - sm[i]);
            const double tz = t[i - 1] + f * (t[i] - t[i - 1]);
            if (sm[i] > sm[i - 1]) {
                last_up = tz;
                have_up = true;
            } else {
                last_down = tz;
                have_down = true;
            }
        }
        const double v = sm[i];
        if (state == 1) lobe_peak = std::max(lobe_peak, v);
        if (state == -1) lobe_peak = std::max(lobe_peak, -v);
        const int next = v > kHyst ? 1 : (v < -kHyst ? -1 : state);
        if (next != state) {
            if (state != 0 && lobe_valid) peaks.push_back(lobe_peak); // the lobe we just left is complete
            if (next == 1 && have_up) ups.push_back(last_up);
            if (next == -1 && have_down) downs.push_back(last_down);
            lobe_valid = state != 0; // the new lobe has a known start only after an opposite one
            lobe_peak = std::abs(v);
            state = next;
        }
    }
    std::vector<double> periods;
    for (std::size_t i = 1; i < ups.size(); ++i) periods.push_back(ups[i] - ups[i - 1]);
    for (std::size_t i = 1; i < downs.size(); ++i) periods.push_back(downs[i] - downs[i - 1]);
    if (periods.size() < 2 || peaks.size() < 2) return res;
    std::vector<double> tmp = periods;
    const double med = median_of(tmp);
    if (!(med > 0.0)) return res;
    std::size_t consistent = 0;
    for (double p : periods)
        if (p > 0.65 * med && p < 1.35 * med) ++consistent;
    if (consistent * 10 < periods.size() * 7) return res;
    const double rate = 1.0 / med;
    if (rate < 3.0 || rate > 10.0) return res;
    const double depth = median_of(peaks);
    if (depth < 12.0) return res;
    res.rate = static_cast<float>(rate);
    res.depth = static_cast<float>(depth);
    res.found = true;
    return res;
}

} // namespace

NoteSegmenter::NoteSegmenter(NoteSegmenterSettings settings) : settings_(settings) {}

std::vector<Note> NoteSegmenter::segment(const std::vector<PitchFrame>& frames, double hop_seconds) const {
    std::vector<Note> notes;
    const NoteSegmenterSettings& cfg = settings_;
    const std::size_t n = frames.size();
    if (n == 0 || !(hop_seconds > 0.0)) return notes;

    const auto to_frames = [&](double seconds) {
        return static_cast<std::size_t>(std::max(0.0, std::round(seconds / hop_seconds)));
    };
    const std::size_t min_len = std::max<std::size_t>(2, to_frames(cfg.min_note_seconds));
    const std::size_t max_gap = to_frames(cfg.max_gap_seconds);
    const std::size_t max_seg = std::max<std::size_t>(min_len * 2, to_frames(5.0));
    const double lambda = 0.5 * static_cast<double>(min_len) * cfg.split_cents * cfg.split_cents;

    // Pitch in cents per frame; `real[i]` marks frames that carry a measured pitch.
    std::vector<double> cents(n, 0.0);
    std::vector<char> real(n, 0);
    for (std::size_t i = 0; i < n; ++i)
        if (frames[i].voiced) {
            cents[i] = static_cast<double>(frames[i].midi) * 100.0;
            real[i] = 1;
        }

    // ---- voiced runs, bridging short gaps where the pitch continues ------------------------
    struct Run {
        std::size_t a, b; // [a, b)
    };
    std::vector<Run> runs;
    for (std::size_t i = 0; i < n;) {
        if (!real[i]) {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < n && real[j]) ++j;
        if (!runs.empty() && i - runs.back().b <= max_gap) {
            // pitch just before the gap vs just after it
            auto edge_mean = [&](std::size_t from, std::size_t to) {
                double acc = 0;
                std::size_t c = 0;
                for (std::size_t k = from; k < to; ++k)
                    if (real[k]) {
                        acc += cents[k];
                        ++c;
                    }
                return c ? acc / static_cast<double>(c) : 0.0;
            };
            const std::size_t pa = runs.back().b >= 3 ? runs.back().b - 3 : 0;
            const double before = edge_mean(std::max(pa, runs.back().a), runs.back().b);
            const double after = edge_mean(i, std::min(j, i + 3));
            if (std::abs(before - after) < 100.0) {
                // interpolate the gap contour
                const std::size_t g0 = runs.back().b, g1 = i;
                const double c0 = cents[g0 - 1], c1 = cents[g1];
                for (std::size_t k = g0; k < g1; ++k) {
                    const double f = static_cast<double>(k - g0 + 1) / static_cast<double>(g1 - g0 + 1);
                    cents[k] = c0 + f * (c1 - c0);
                }
                runs.back().b = j;
                i = j;
                continue;
            }
        }
        runs.push_back({i, j});
        i = j;
    }

    std::vector<Seg> all_segs; // final segments of all runs, in order

    for (const Run& run : runs) {
        const std::size_t len = run.b - run.a;
        if (len < 3) continue; // too short to measure; the note length limit is applied to the finished notes

        // contour: 5-frame median, then moving average over smooth_seconds
        std::vector<double> c(len), med5(len), s(len);
        for (std::size_t i = 0; i < len; ++i) c[i] = cents[run.a + i];
        for (std::size_t i = 0; i < len; ++i) {
            const std::size_t lo = i < 2 ? 0 : i - 2, hi = std::min(len - 1, i + 2);
            std::vector<double> w(c.begin() + static_cast<std::ptrdiff_t>(lo), c.begin() + static_cast<std::ptrdiff_t>(hi) + 1);
            med5[i] = median_of(w);
        }
        std::vector<double> pre(len + 1, 0.0);
        for (std::size_t i = 0; i < len; ++i) pre[i + 1] = pre[i] + med5[i];
        const std::size_t half = std::max<std::size_t>(1, to_frames(cfg.smooth_seconds) / 2);
        for (std::size_t i = 0; i < len; ++i) {
            const std::size_t h = std::min({half, i, len - 1 - i});
            s[i] = (pre[i + h + 1] - pre[i - h]) / static_cast<double>(2 * h + 1);
        }

        // level dips (re-articulation) -> forced boundaries
        std::vector<std::size_t> forced; // local frame indices where a new part starts
        {
            std::vector<double> e(len);
            for (std::size_t i = 0; i < len; ++i) e[i] = frames[run.a + i].rms_db;
            std::vector<double> es(len);
            for (std::size_t i = 0; i < len; ++i) {
                const std::size_t lo = i == 0 ? 0 : i - 1, hi = std::min(len - 1, i + 1);
                double acc = 0;
                for (std::size_t k = lo; k <= hi; ++k) acc += e[k];
                es[i] = acc / static_cast<double>(hi - lo + 1);
            }
            const std::size_t w = std::max<std::size_t>(4, to_frames(0.25));
            std::size_t last_split = 0;
            for (std::size_t i = min_len; i + min_len <= len; ++i) {
                if (i < last_split + min_len) continue;
                bool is_min = true;
                for (std::size_t k = (i >= 2 ? i - 2 : 0); k <= std::min(len - 1, i + 2); ++k)
                    if (es[k] < es[i]) is_min = false;
                if (!is_min) continue;
                double left = -1e9, right = -1e9;
                for (std::size_t k = (i > w ? i - w : 0); k < i; ++k) left = std::max(left, es[k]);
                for (std::size_t k = i + 1; k <= std::min(len - 1, i + w); ++k) right = std::max(right, es[k]);
                if (std::min(left, right) - es[i] >= cfg.energy_split_db) {
                    forced.push_back(i);
                    last_split = i;
                }
            }
        }

        std::vector<Seg> segs;
        {
            std::vector<std::size_t> bounds{0};
            for (std::size_t f : forced) bounds.push_back(f);
            bounds.push_back(len);
            for (std::size_t p = 0; p + 1 < bounds.size(); ++p) {
                const std::size_t pa = bounds[p], pb = bounds[p + 1];
                std::vector<double> sub(s.begin() + static_cast<std::ptrdiff_t>(pa), s.begin() + static_cast<std::ptrdiff_t>(pb));
                const auto parts = partition(sub, min_len, max_seg, lambda);
                bool first = true;
                for (const auto& [x, y] : parts) {
                    Seg g;
                    g.a = pa + x;
                    g.b = pa + y;
                    g.locked_left = first && p > 0;
                    first = false;
                    g.slope = slope_per_second(med5, g.a, g.b, hop_seconds);
                    segs.push_back(g);
                }
            }
        }

        // ---- glides: chains of steep segments are one slide or just a transition -----------
        {
            std::vector<Seg> out;
            std::size_t i = 0;
            auto steep = [&](const Seg& g) { return std::abs(g.slope) >= cfg.glide_cents_per_second; };
            while (i < segs.size()) {
                if (!steep(segs[i])) {
                    out.push_back(segs[i]);
                    ++i;
                    continue;
                }
                std::size_t j = i;
                while (j + 1 < segs.size() && steep(segs[j + 1]) && !segs[j + 1].locked_left &&
                       (segs[j + 1].slope > 0) == (segs[i].slope > 0))
                    ++j;
                Seg chain = segs[i];
                chain.b = segs[j].b;
                const double dur = static_cast<double>(chain.b - chain.a) * hop_seconds;
                const double net = s[chain.b - 1] - s[chain.a];
                const bool has_left = !out.empty() && !segs[i].locked_left;
                const bool has_right = j + 1 < segs.size() && !segs[j + 1].locked_left;
                if (dur >= cfg.min_glide_seconds && std::abs(net) >= 100.0) {
                    chain.glide = true;
                    chain.slope = slope_per_second(med5, chain.a, chain.b, hop_seconds);
                    out.push_back(chain);
                } else if (has_left && has_right) {
                    const std::size_t mid = chain.a + (chain.b - chain.a) / 2;
                    out.back().b = mid;
                    segs[j + 1].a = mid;
                } else if (has_left) {
                    out.back().b = chain.b;
                } else if (has_right) {
                    segs[j + 1].a = chain.a;
                } else {
                    chain.slope = slope_per_second(med5, chain.a, chain.b, hop_seconds);
                    out.push_back(chain);
                }
                i = j + 1;
            }
            // Absorbing may have emptied a neighbour (cannot happen with min_len, but stay safe).
            segs.clear();
            for (const Seg& g : out)
                if (g.b > g.a) segs.push_back(g);
        }

        // ---- hysteresis merge of neighbours -------------------------------------------------
        auto seg_median = [&](const Seg& g) {
            std::vector<double> v;
            for (std::size_t i = g.a; i < g.b; ++i)
                if (real[run.a + i]) v.push_back(c[i]);
            return median_of(v);
        };
        for (;;) {
            double best_d = cfg.merge_cents;
            std::size_t best_i = segs.size();
            for (std::size_t i = 0; i + 1 < segs.size(); ++i) {
                if (segs[i + 1].locked_left || segs[i].glide || segs[i + 1].glide) continue;
                const double d = std::abs(seg_median(segs[i]) - seg_median(segs[i + 1]));
                if (d < best_d) {
                    best_d = d;
                    best_i = i;
                }
            }
            if (best_i == segs.size()) break;
            segs[best_i].b = segs[best_i + 1].b;
            segs.erase(segs.begin() + static_cast<std::ptrdiff_t>(best_i) + 1);
        }

        for (Seg g : segs) {
            g.a += run.a;
            g.b += run.a;
            all_segs.push_back(g);
        }
    }

    // ---- notes from segments ---------------------------------------------------------------
    const std::size_t ext_max = to_frames(cfg.edge_extend_seconds);
    std::size_t floor_frame = 0; // first frame the next note may extend back to
    for (std::size_t si = 0; si < all_segs.size(); ++si) {
        const Seg& g = all_segs[si];
        // first / last voiced frame of the segment
        std::size_t fa = g.a, fb = g.b - 1;
        while (fa < fb && !real[fa]) ++fa;
        while (fb > fa && !real[fb]) --fb;
        if (!real[fa]) continue;

        std::vector<double> t, cs, lv;
        double conf = 0, level = 0;
        std::size_t cnt = 0;
        for (std::size_t i = fa; i <= fb; ++i) {
            if (!real[i]) continue;
            t.push_back(frames[i].time_s);
            cs.push_back(cents[i]);
            lv.push_back(frames[i].rms_db);
            conf += frames[i].voiced_prob;
            level += frames[i].rms_db;
            ++cnt;
        }
        if (cnt < 2) continue;
        std::vector<double> tmp = cs;
        const double med = median_of(tmp);
        double var = 0;
        for (double v : cs) var += (v - med) * (v - med);
        const double dev = std::sqrt(var / static_cast<double>(cnt));

        // linear trend
        double sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (std::size_t i = 0; i < cnt; ++i) {
            sx += t[i];
            sy += cs[i];
            sxx += t[i] * t[i];
            sxy += t[i] * cs[i];
        }
        const double nn = static_cast<double>(cnt);
        const double den = nn * sxx - sx * sx;
        const double slope = den > 1e-18 ? (nn * sxy - sx * sy) / den : 0.0;

        Note note;
        note.pitch_midi = med / 100.0;
        note.deviation_cents = static_cast<float>(dev);
        note.drift_cents = static_cast<float>(slope * (t.back() - t.front()));
        note.is_glide = g.glide;
        note.level_db = static_cast<float>(level / nn);
        note.confidence = static_cast<float>(conf / nn);
        note.first_frame = static_cast<std::uint32_t>(fa);
        note.last_frame = static_cast<std::uint32_t>(fb);
        if (!g.glide) {
            const VibratoResult vib = find_vibrato(t, cs);
            note.has_vibrato = vib.found;
            note.vibrato_rate_hz = vib.rate;
            note.vibrato_depth_cents = vib.depth;
        }

        // onset / release: grow into quiet-but-not-silent unvoiced frames next to the note
        std::vector<double> lvl = lv;
        const double ref_level = median_of(lvl);
        const double limit = ref_level - cfg.edge_level_db;
        std::size_t ea = fa, eb = fb;
        const bool prev_adjacent = si > 0 && all_segs[si - 1].b == g.a;
        const bool next_adjacent = si + 1 < all_segs.size() && all_segs[si + 1].a == g.b;
        if (!prev_adjacent) {
            std::size_t grown = 0;
            while (ea > floor_frame && grown < ext_max && frames[ea - 1].rms_db >= limit) {
                --ea;
                ++grown;
            }
        }
        if (!next_adjacent) {
            std::size_t grown = 0;
            while (eb + 1 < n && grown < ext_max && frames[eb + 1].rms_db >= limit &&
                   (si + 1 >= all_segs.size() || eb + 1 < all_segs[si + 1].a)) {
                ++eb;
                ++grown;
            }
        }
        floor_frame = eb + 1;
        // Frame k covers [t_k - hop/2, t_k + hop/2).
        note.start_s = std::max(0.0, frames[ea].time_s - 0.5 * hop_seconds);
        note.end_s = frames[eb].time_s + 0.5 * hop_seconds;
        if (prev_adjacent && !notes.empty()) {
            // shared boundary: halfway between the last frame of one and the first of the next
            const double boundary = 0.5 * (frames[notes.back().last_frame].time_s + frames[fa].time_s);
            notes.back().end_s = boundary;
            note.start_s = boundary;
        }
        notes.push_back(note);
    }
    // Minimum length, measured after onset / release growth (a 90 ms note is tracked as ~60 ms of voiced frames).
    std::erase_if(notes, [&](const Note& n) { return n.duration_s() < cfg.min_note_seconds - 0.5 * hop_seconds; });
    return notes;
}

} // namespace baccan::tune

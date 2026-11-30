#include "core/param_text.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace baccan::core {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string trim(std::string_view s) {
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])) != 0) {
        ++a;
    }
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])) != 0) {
        --b;
    }
    return std::string(s.substr(a, b - a));
}

/// Scale of a unit token relative to the base unit of its family.
double unit_scale(const std::string& unit) {
    if (unit == "khz" || unit == "k") {
        return 1000.0;
    }
    if (unit == "ms") {
        return 0.001;
    }
    if (unit == "us") {
        return 0.000001;
    }
    return 1.0;
}

/// The kind of unit a typed or displayed number carries: "hz" for Hz and kHz, "s" for s and ms, "pan"
/// for L, R and C... Empty for a bare number.
std::string unit_family(std::string_view text) {
    std::string unit = lower(text);
    if (const std::size_t inf = unit.find("inf"); inf != std::string::npos) {
        unit.erase(inf, 3);
    }
    std::erase_if(unit, [](char c) { return std::isalpha(static_cast<unsigned char>(c)) == 0 && c != '%'; });
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 28> kAliases{{
        {"k", "hz"},        {"hz", "hz"},         {"khz", "hz"},        {"hertz", "hz"},    {"s", "s"},
        {"ms", "s"},        {"us", "s"},          {"sec", "s"},         {"secs", "s"},      {"second", "s"},
        {"seconds", "s"},   {"db", "db"},         {"dbfs", "db"},       {"decibels", "db"}, {"percent", "%"},
        {"l", "pan"},       {"r", "pan"},         {"c", "pan"},         {"left", "pan"},    {"right", "pan"},
        {"center", "pan"},  {"centre", "pan"},    {"semi", "st"},       {"semitone", "st"}, {"semitones", "st"},
        {"cent", "ct"},     {"cents", "ct"},      {"octaves", "oct"},
    }};
    for (const auto& [alias, family] : kAliases) {
        if (unit == alias) {
            return std::string(family);
        }
    }
    return unit;
}

} // namespace

std::string param_slug(std::string_view name) {
    std::string slug;
    slug.reserve(name.size());
    bool prev_underscore = true;
    for (const char c : name) {
        const auto uc = static_cast<unsigned char>(c);
        if ((uc >= 'a' && uc <= 'z') || (uc >= '0' && uc <= '9')) {
            slug.push_back(c);
            prev_underscore = false;
        } else if (uc >= 'A' && uc <= 'Z') {
            slug.push_back(static_cast<char>(uc - 'A' + 'a'));
            prev_underscore = false;
        } else if (!prev_underscore) {
            slug.push_back('_');
            prev_underscore = true;
        }
    }
    if (!slug.empty() && slug.back() == '_') {
        slug.pop_back();
    }
    return slug;
}

bool param_text_number(std::string_view text, double& value_out) {
    const std::string t = lower(trim(text));
    if (t.empty()) {
        return false;
    }
    // minus infinity ("-inf dB")
    if (t.find("inf") != std::string::npos) {
        value_out = t.find('-') != std::string::npos ? -1.0e6 : 1.0e6;
        return true;
    }
    // first number: optional sign, digits, optional decimals ("," accepted as decimal separator)
    const auto is_digit = [&](std::size_t k) {
        return k < t.size() && std::isdigit(static_cast<unsigned char>(t[k])) != 0;
    };
    std::size_t start = std::string::npos;
    for (std::size_t i = 0; i < t.size(); ++i) {
        if (is_digit(i) || ((t[i] == '.' || t[i] == ',') && is_digit(i + 1)) ||
            ((t[i] == '-' || t[i] == '+') && (is_digit(i + 1) || ((t[i + 1 < t.size() ? i + 1 : i] == '.') && is_digit(i + 2))))) {
            start = i;
            break;
        }
    }
    if (start == std::string::npos) {
        if (t == "c" || t == "center" || t == "centre") { // pan centre
            value_out = 0.0;
            return true;
        }
        return false;
    }
    std::string number_text;
    std::size_t end = start;
    if (t[end] == '-' || t[end] == '+') {
        number_text.push_back(t[end++]);
    }
    while (end < t.size() && (is_digit(end) || t[end] == '.' || t[end] == ',')) {
        number_text.push_back(t[end] == ',' ? '.' : t[end]);
        ++end;
    }
    char* parsed_end = nullptr;
    double v = std::strtod(number_text.c_str(), &parsed_end);
    if (parsed_end == number_text.c_str()) {
        return false;
    }
    // letters outside the number: unit ("khz") or pan side ("l", "r")
    std::string letters;
    for (std::size_t i = 0; i < t.size(); ++i) {
        if ((i < start || i >= end) && std::isalpha(static_cast<unsigned char>(t[i])) != 0) {
            letters.push_back(t[i]);
        }
    }
    if (letters == "l" || letters == "left") {
        value_out = -std::fabs(v);
    } else if (letters == "r" || letters == "right") {
        value_out = std::fabs(v);
    } else {
        value_out = v * unit_scale(letters);
    }
    return true;
}

bool parse_param_text(const ParamFormatFn& format, std::string_view text, float& normalized_out,
                      ParamTextReport* report) {
    const std::string typed = trim(text);
    if (typed.empty() || !format) {
        return false;
    }
    constexpr int kSamples = 256;
    std::array<std::string, kSamples + 1> shown;
    std::array<double, kSamples + 1> number{};
    std::array<bool, kSamples + 1> numeric{};
    int numeric_count = 0;
    for (int i = 0; i <= kSamples; ++i) {
        char buf[96] = {};
        format(static_cast<float>(i) / static_cast<float>(kSamples), buf, sizeof buf);
        shown[static_cast<std::size_t>(i)] = trim(buf);
        numeric[static_cast<std::size_t>(i)] = param_text_number(buf, number[static_cast<std::size_t>(i)]);
        numeric_count += numeric[static_cast<std::size_t>(i)] ? 1 : 0;
    }

    // Exactly what the parameter displays at one of the sampled positions: take that position
    // (the middle of the run), which also settles ties such as "+0.0 dB" vs "-0.0 dB".
    {
        const std::string want = lower(typed);
        int first = -1;
        int last = -1;
        for (int i = 0; i <= kSamples; ++i) {
            if (lower(shown[static_cast<std::size_t>(i)]) == want) {
                if (first < 0) {
                    first = i;
                }
                last = i;
            }
        }
        if (first >= 0) {
            normalized_out = static_cast<float>(first + last) * 0.5F / static_cast<float>(kSamples);
            return true;
        }
    }

    double target = 0.0;
    const bool typed_numeric = param_text_number(typed, target);
    const bool param_numeric = numeric_count > kSamples / 2;

    if (!(typed_numeric && param_numeric)) {
        // Enum / on-off style: match the typed text against what the parameter displays.
        const std::string want = lower(typed);
        const auto pick = [&](auto&& matches) -> bool {
            int first = -1;
            int last = -1;
            for (int i = 0; i <= kSamples; ++i) {
                if (matches(lower(shown[static_cast<std::size_t>(i)]))) {
                    if (first < 0) {
                        first = i;
                    }
                    last = i;
                }
            }
            if (first < 0) {
                return false;
            }
            normalized_out = static_cast<float>(first + last) * 0.5F / static_cast<float>(kSamples);
            return true;
        };
        return pick([&](const std::string& s) { return s == want; }) ||
               pick([&](const std::string& s) { return s.rfind(want, 0) == 0; }) ||
               pick([&](const std::string& s) { return s.find(want) != std::string::npos; });
    }

    // A unit the parameter never shows means the number was meant for something else. A parameter that
    // shows bare numbers takes no frequency, time or level either.
    if (const std::string unit = unit_family(typed); !unit.empty()) {
        bool shows_units = false;
        bool shows_this = false;
        for (int i = 0; i <= kSamples; ++i) {
            const auto a = static_cast<std::size_t>(i);
            if (numeric[a]) {
                const std::string theirs = unit_family(shown[a]);
                shows_units = shows_units || !theirs.empty();
                shows_this = shows_this || theirs == unit;
            }
        }
        if (!shows_this && (shows_units || unit == "hz" || unit == "s" || unit == "db")) {
            if (report != nullptr) {
                report->foreign_unit = true;
            }
            return false;
        }
    }
    if (report != nullptr) {
        // "-inf" stands for itself where the parameter shows it.
        constexpr double kInfinity = 1.0e6;
        double lo = kInfinity;
        double hi = -kInfinity;
        bool minus_inf = false;
        bool plus_inf = false;
        for (int i = 0; i <= kSamples; ++i) {
            const auto a = static_cast<std::size_t>(i);
            if (!numeric[a]) {
                continue;
            }
            if (number[a] <= -kInfinity) {
                minus_inf = true;
            } else if (number[a] >= kInfinity) {
                plus_inf = true;
            } else {
                lo = std::min(lo, number[a]);
                hi = std::max(hi, number[a]);
            }
        }
        const bool below = target < lo - 1e-9 && !(minus_inf && target <= -kInfinity);
        const bool above = target > hi + 1e-9 && !(plus_inf && target >= kInfinity);
        report->clamped = below || above;
    }

    // Numeric: find where the displayed number crosses the target, then refine.
    int best = -1;
    double best_err = 1e300;
    for (int i = 0; i < kSamples; ++i) {
        const auto a = static_cast<std::size_t>(i);
        if (!numeric[a] || !numeric[a + 1]) {
            continue;
        }
        const double lo = std::min(number[a], number[a + 1]);
        const double hi = std::max(number[a], number[a + 1]);
        if (target >= lo - 1e-9 && target <= hi + 1e-9) {
            // inside this bracket: the error is how far the nearest end is (0 when exact)
            const double err = std::min(std::fabs(number[a] - target), std::fabs(number[a + 1] - target));
            if (err < best_err) {
                best_err = err;
                best = i;
            }
        }
    }
    if (best < 0) {
        // Outside the range: clamp to the nearest end sample.
        int nearest = 0;
        double nearest_err = 1e300;
        for (int i = 0; i <= kSamples; ++i) {
            const auto a = static_cast<std::size_t>(i);
            if (numeric[a] && std::fabs(number[a] - target) < nearest_err) {
                nearest_err = std::fabs(number[a] - target);
                nearest = i;
            }
        }
        normalized_out = static_cast<float>(nearest) / static_cast<float>(kSamples);
        return true;
    }
    // Bisection inside the bracket on the real formatter (monotonic between two samples).
    float lo_n = static_cast<float>(best) / static_cast<float>(kSamples);
    float hi_n = static_cast<float>(best + 1) / static_cast<float>(kSamples);
    const double v_lo = number[static_cast<std::size_t>(best)];
    const bool increasing = number[static_cast<std::size_t>(best) + 1] >= v_lo;
    for (int it = 0; it < 24; ++it) {
        const float mid = 0.5F * (lo_n + hi_n);
        char buf[96] = {};
        format(mid, buf, sizeof buf);
        double v = 0.0;
        if (!param_text_number(buf, v)) {
            break;
        }
        const bool below = increasing ? v < target : v > target;
        (below ? lo_n : hi_n) = mid;
    }
    // choose the end whose display is closest to the typed value
    char b1[96] = {};
    char b2[96] = {};
    format(lo_n, b1, sizeof b1);
    format(hi_n, b2, sizeof b2);
    double v1 = 0.0;
    double v2 = 0.0;
    const bool ok1 = param_text_number(b1, v1);
    const bool ok2 = param_text_number(b2, v2);
    normalized_out = (ok1 && (!ok2 || std::fabs(v1 - target) <= std::fabs(v2 - target))) ? lo_n : hi_n;
    return true;
}

} // namespace baccan::core

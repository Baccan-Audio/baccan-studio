#include "core/sfz_import.hpp"

#include "core/sample_processing.hpp"
#include "core/sampler_zones.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <system_error>

namespace baccan::core {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr std::size_t kMaxFileBytes = 16U << 20U;
constexpr std::size_t kMaxExpandedBytes = 64U << 20U;
constexpr int kMaxIncludeDepth = 16;
constexpr int kMaxIncludes = 20000;
// What one program may hold once read (AUDIT_2 H3, H4). Across the 889 programs of the local CC0
// libraries the most are 48946 opcodes (2.1 MB), 8902 regions seeing 621140 opcodes in all, and 72
// #define values of 149 bytes in all.
constexpr std::size_t kMaxOpcodes = 1U << 20U;           ///< stored opcodes, every level
constexpr std::size_t kMaxOpcodeBytes = 64U << 20U;      ///< their names, values and places
constexpr std::size_t kMaxRegionOpcodes = 16U << 20U;    ///< all regions together, inherited ones included
constexpr std::size_t kMaxExpandedLine = 64U << 10U;     ///< a line or #define value after expansion
constexpr std::size_t kMaxDefineBytes = 1U << 20U;       ///< all #define values together
constexpr std::size_t kMaxDefines = 4096;

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string_view trimmed(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    return s;
}

bool word_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '$'; }

/// Finds files by SFZ paths: backslashes, wrong letter case, and nothing far outside the library.
class Files {
public:
    explicit Files(const fs::path& program) {
        std::error_code ec;
        folder_ = fs::absolute(program, ec).parent_path().lexically_normal();
        limit_ = folder_;
        for (int i = 0; i < kSfzMaxLevelsUp && limit_.has_relative_path(); ++i) {
            limit_ = limit_.parent_path();
        }
        canonical_limit_ = fs::weakly_canonical(limit_, ec);
    }

    /// The file named `relative` to the program's folder; empty when there is none to be had.
    fs::path find(std::string relative) {
        std::ranges::replace(relative, '\\', '/');
        const fs::path wanted(relative);
        if (relative.empty() || wanted.is_absolute() || (relative.size() > 1 && relative[1] == ':')) {
            return {};
        }
        const fs::path target = (folder_ / wanted).lexically_normal();
        const auto [end, at] = std::mismatch(limit_.begin(), limit_.end(), target.begin(), target.end());
        if (end != limit_.end()) {
            return {};
        }
        const auto contained = [this](const fs::path& candidate) {
            std::error_code ec;
            const fs::path real = fs::weakly_canonical(candidate, ec);
            return !ec && !canonical_limit_.empty() &&
                   std::mismatch(canonical_limit_.begin(), canonical_limit_.end(), real.begin(), real.end()).first ==
                       canonical_limit_.end() &&
                   fs::is_regular_file(real, ec);
        };
        std::error_code ec;
        if (fs::is_regular_file(target, ec)) {
            return contained(target) ? target : fs::path{};
        }
        fs::path found = limit_;
        for (auto part = at; part != target.end(); ++part) {
            const fs::path exact = found / *part;
            if (fs::exists(exact, ec)) {
                found = exact;
                continue;
            }
            const auto& names = listing(found);
            const auto it = names.find(lower(part->string()));
            if (it == names.end()) {
                return {};
            }
            found /= it->second;
        }
        return contained(found) ? found : fs::path{};
    }

private:
    const std::map<std::string, std::string>& listing(const fs::path& folder) {
        const auto [it, added] = listings_.try_emplace(folder.string());
        if (added) {
            std::error_code ec;
            for (fs::directory_iterator entry(folder, ec), last; !ec && entry != last; entry.increment(ec)) {
                const std::string name = entry->path().filename().string();
                it->second.emplace(lower(name), name);
            }
        }
        return it->second;
    }

    fs::path folder_;
    fs::path limit_;
    fs::path canonical_limit_;
    std::map<std::string, std::map<std::string, std::string>> listings_;
};

class Issues {
public:
    void add(SfzIssue::Kind kind, const std::string& what, const std::string& where) {
        SfzIssue& issue = issues_[{kind, what}];
        if (issue.count++ == 0) {
            issue.kind = kind;
            issue.what = what;
            issue.first = where;
        }
    }
    std::vector<SfzIssue> list() const {
        std::vector<SfzIssue> out;
        for (const auto& [key, issue] : issues_) {
            out.push_back(issue);
        }
        return out;
    }

private:
    std::map<std::pair<SfzIssue::Kind, std::string>, SfzIssue> issues_;
};

struct Value {
    std::string text;
    std::string where;
};
using Opcodes = std::map<std::string, Value>;

enum class Level { None, Control, Global, Master, Group, Region, Other };

/// "lfo01_freq_oncc117" -> "lfoN_freq_onccN"
std::string folded(const std::string& opcode) {
    std::string out;
    for (const char c : opcode) {
        if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
            out += c;
        } else if (out.empty() || out.back() != 'N') {
            out += 'N';
        }
    }
    return out;
}

std::optional<double> number(std::string_view text) {
    text = trimmed(text);
    if (!text.empty() && text.front() == '+') {
        text.remove_prefix(1);
    }
    double v = 0.0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
    if (ec != std::errc{} || end != text.data() + text.size() || !std::isfinite(v)) {
        return std::nullopt;
    }
    return v;
}

/// A key number or a note name (c4 = 60).
std::optional<int> key_of(std::string_view text) {
    text = trimmed(text);
    if (const auto v = number(text)) {
        return *v >= 0.0 && *v <= 127.0 ? std::optional<int>(static_cast<int>(*v)) : std::nullopt;
    }
    return parse_note(text);
}

class Importer {
public:
    Importer(const fs::path& file, Issues& issues) : file_(file), files_(file), issues_(issues) {}

    bool run(std::string& error) {
        std::error_code ec;
        if (!fs::is_regular_file(file_, ec)) {
            error = "No such file: " + file_.string();
            return false;
        }
        if (!read(file_, 0)) {
            error = error_.empty() ? "Cannot read " + file_.filename().string() : error_;
            return false;
        }
        finish_region();
        choose_regions();
        return true;
    }

    std::size_t regions = 0;
    std::vector<InstrumentZone> zones;

private:
    // ---- Reading -------------------------------------------------------------------------------

    /// The text with its $names replaced. A replacement that would make it longer than
    /// kMaxExpandedLine is not made (the rest of the text keeps its $names).
    std::string expand(std::string_view text) {
        std::string out(text);
        if (out.find('$') == std::string::npos || defines_.empty()) {
            return out;
        }
        if (order_.empty()) { // longest names first, so that $KEY does not eat $KEY2
            for (const auto& d : defines_) {
                order_.push_back(&d);
            }
            std::ranges::stable_sort(order_,
                                     [](const auto* a, const auto* b) { return a->first.size() > b->first.size(); });
        }
        for (const auto* d : order_) {
            for (std::size_t at = out.find(d->first); at != std::string::npos;
                 at = out.find(d->first, at + d->second.size())) {
                if (out.size() - d->first.size() + d->second.size() > kMaxExpandedLine) {
                    truncated_ = true;
                    break;
                }
                out.replace(at, d->first.size(), d->second);
            }
        }
        return out;
    }

    bool read(const fs::path& file, int depth) {
        std::error_code ec;
        const auto size = fs::file_size(file, ec);
        if (ec || size > kMaxFileBytes || (expanded_ += size) > kMaxExpandedBytes) {
            error_ = file.filename().string() + " is too large";
            return false;
        }
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            return false;
        }
        std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        // Comments out, line breaks kept. "//" counts at the start of a line or after a space only,
        // since sample paths may hold a doubled slash.
        bool block = false;
        std::size_t line_number = 0;
        std::size_t from = 0;
        while (from <= text.size()) {
            const std::size_t to = std::min(text.find('\n', from), text.size());
            ++line_number;
            std::string line;
            for (std::size_t i = from; i < to; ++i) {
                if (block) {
                    if (text[i] == '*' && i + 1 < to && text[i + 1] == '/') {
                        block = false;
                        ++i;
                    }
                } else if (text[i] == '/' && i + 1 < to && text[i + 1] == '*') {
                    block = true;
                    ++i;
                } else if (text[i] == '/' && i + 1 < to && text[i + 1] == '/' &&
                           (line.empty() || std::isspace(static_cast<unsigned char>(line.back())) != 0 ||
                            line.back() == '>')) {
                    break;
                } else {
                    line += text[i];
                }
            }
            const std::string where = file.filename().string() + " line " + std::to_string(line_number);
            if (!directives(line, where, depth)) {
                return false;
            }
            if (truncated_) {
                truncated_ = false;
                issues_.add(SfzIssue::Kind::NotReproduced, "#define values making a line too long", where);
            }
            if (full_) {
                error_ = file_.filename().string() + " holds too many opcodes";
                return false;
            }
            from = to + 1;
        }
        return true;
    }

    /// A line may mix text with #define and #include.
    bool directives(std::string_view line, const std::string& where, int depth) {
        while (!line.empty()) {
            const std::size_t def = line.find("#define");
            const std::size_t inc = line.find("#include");
            const std::size_t at = std::min(def, inc);
            if (at == std::string_view::npos) {
                content(expand(line), where);
                return true;
            }
            content(expand(line.substr(0, at)), where);
            line.remove_prefix(at);
            if (def == at) {
                line.remove_prefix(7);
                line = trimmed(line);
                const std::size_t name_end = line.find_first_of(" \t");
                if (name_end == std::string_view::npos || line.empty() || line.front() != '$') {
                    issues_.add(SfzIssue::Kind::NotReproduced, "#define", where);
                    return true;
                }
                const std::string name(line.substr(0, name_end));
                line = trimmed(line.substr(name_end));
                const std::size_t value_end = std::min(line.find_first_of(" \t"), line.size());
                std::string value = expand(line.substr(0, value_end));
                const auto old = defines_.find(name);
                const std::size_t before = old == defines_.end() ? 0 : old->second.size();
                if ((old != defines_.end() || defines_.size() < kMaxDefines) &&
                    define_bytes_ - before + value.size() <= kMaxDefineBytes) {
                    define_bytes_ = define_bytes_ - before + value.size();
                    defines_[name] = std::move(value);
                    order_.clear();
                } else {
                    issues_.add(SfzIssue::Kind::LeftOut, "#define beyond the limit", where);
                }
                line.remove_prefix(value_end);
            } else {
                const std::size_t open = line.find('"');
                const std::size_t close = open == std::string_view::npos ? open : line.find('"', open + 1);
                if (close == std::string_view::npos) {
                    issues_.add(SfzIssue::Kind::NotReproduced, "#include", where);
                    return true;
                }
                const std::string name = expand(line.substr(open + 1, close - open - 1));
                line.remove_prefix(close + 1);
                const fs::path found = files_.find(name);
                if (found.empty() || depth >= kMaxIncludeDepth || ++includes_ > kMaxIncludes) {
                    issues_.add(SfzIssue::Kind::LeftOut, "include not loaded: " + name, where);
                } else if (!read(found, depth + 1)) {
                    return false;
                }
            }
        }
        return true;
    }

    /// Headers and opcodes. A value runs to the next opcode or header, spaces included.
    void content(const std::string& text, const std::string& where) {
        // Where every "name=" starts.
        std::vector<std::pair<std::size_t, std::size_t>> names; // [start, '=')
        for (std::size_t eq = text.find('='); eq != std::string::npos; eq = text.find('=', eq + 1)) {
            std::size_t start = eq;
            while (start > 0 && word_char(text[start - 1])) {
                --start;
            }
            if (start < eq && (start == 0 || std::isspace(static_cast<unsigned char>(text[start - 1])) != 0 ||
                               text[start - 1] == '>')) {
                names.emplace_back(start, eq);
            }
        }
        std::size_t at = 0;
        std::size_t next = 0;
        std::size_t angle = text.find('<');
        std::size_t close = text.find('>');
        while (at < text.size()) {
            if (std::isspace(static_cast<unsigned char>(text[at])) != 0) {
                ++at;
                continue;
            }
            if (text[at] == '<') {
                if (close < at) {
                    close = text.find('>', at);
                }
                if (close != std::string::npos) {
                    header(lower(text.substr(at + 1, close - at - 1)), where);
                    at = close + 1;
                    continue;
                }
            }
            while (next < names.size() && names[next].first < at) {
                ++next;
            }
            if (next < names.size() && names[next].first == at) {
                const std::size_t value_from = names[next].second + 1;
                std::size_t value_to = next + 1 < names.size() ? names[next + 1].first : text.size();
                // Reuse the next header boundary instead of rescanning the entire tail for
                // every opcode (notably lines with thousands of opcodes and no further header).
                if (angle < value_from) {
                    angle = text.find('<', value_from);
                }
                value_to = std::min(value_to, angle);
                opcode(lower(text.substr(at, names[next].second - at)),
                       std::string(trimmed(std::string_view(text).substr(value_from, value_to - value_from))), where);
                at = value_to;
                continue;
            }
            const std::size_t word_end = std::min(text.find_first_of(" \t\r<", at + 1), text.size());
            issues_.add(SfzIssue::Kind::NotReproduced, "text outside any opcode", where);
            at = word_end;
        }
    }

    // ---- Structure -----------------------------------------------------------------------------

    void header(const std::string& name, const std::string& where) {
        finish_region();
        if (name == "region") {
            level_ = Level::Region;
            region_.clear();
            region_where_ = where;
        } else if (name == "group") {
            level_ = Level::Group;
            group_ = std::make_shared<Opcodes>(); // regions read so far keep the old ones
        } else if (name == "master") {
            level_ = Level::Master;
            master_ = std::make_shared<Opcodes>();
            group_ = std::make_shared<Opcodes>();
        } else if (name == "global") {
            level_ = Level::Global;
            global_ = std::make_shared<Opcodes>();
            master_ = std::make_shared<Opcodes>();
            group_ = std::make_shared<Opcodes>();
        } else if (name == "control") {
            level_ = Level::Control;
        } else {
            level_ = Level::Other;
            issues_.add(SfzIssue::Kind::NotReproduced, "<" + name + ">", where);
        }
    }

    void opcode(const std::string& name, std::string value, const std::string& where) {
        Opcodes* level = nullptr;
        switch (level_) {
        case Level::Control: control(name, value, where); break;
        case Level::Global: level = global_.get(); break;
        case Level::Master: level = master_.get(); break;
        case Level::Group: level = group_.get(); break;
        case Level::Region: level = &region_; break;
        case Level::None: issues_.add(SfzIssue::Kind::NotReproduced, "opcode before any header", where); break;
        case Level::Other: break; // reported with its header
        }
        if (level == nullptr || full_) {
            return;
        }
        opcode_bytes_ += name.size() + value.size() + where.size();
        if (++opcodes_ > kMaxOpcodes || opcode_bytes_ > kMaxOpcodeBytes) {
            full_ = true; // reading stops at the end of this line
            return;
        }
        (*level)[name] = {std::move(value), where};
    }

    void control(const std::string& name, const std::string& value, const std::string& where) {
        if (name == "default_path") {
            default_path_ = value;
        } else if (name.starts_with("set_cc") || name.starts_with("set_hdcc")) {
            const bool high = name.starts_with("set_hdcc");
            const auto cc = number(std::string_view(name).substr(high ? 8 : 6));
            const auto v = number(value);
            if (cc && *cc >= 0.0 && *cc <= 127.0 && v) {
                controllers_[static_cast<int>(*cc)] = high ? *v * 127.0 : *v;
            }
        } else if (name == "note_offset" || name == "octave_offset") {
            // A larger magnitude would saturate the final offset anyway. Clamp before converting.
            const int step = static_cast<int>(std::clamp(number(value).value_or(0.0), -255.0, 255.0));
            key_offset_ = std::clamp(key_offset_ + (name == "note_offset" ? step : 12 * step), -127, 127);
        } else if (name.starts_with("label_") || name.starts_with("hint_")) {
            issues_.add(SfzIssue::Kind::NoEffect, folded(name), where);
        } else {
            issues_.add(SfzIssue::Kind::NotReproduced, folded(name), where);
        }
    }

    /// A region, with what it inherits, waiting for `choose_regions`.
    struct Pending {
        Opcodes ops; ///< the region's own
        /// What it inherits, closer level first (group, master, global): shared by every region of
        /// that level, never changed once a region holds it.
        std::array<std::shared_ptr<const Opcodes>, 3> parents;
        std::string where;
        std::string default_path;
        int key_offset = 0;

        [[nodiscard]] const Value* find(const std::string& name) const {
            if (const auto it = ops.find(name); it != ops.end()) {
                return &it->second;
            }
            for (const auto& parent : parents) {
                if (const auto it = parent->find(name); it != parent->end()) {
                    return &it->second;
                }
            }
            return nullptr;
        }
        /// Every opcode the region sees (the closer level wins), in name order.
        [[nodiscard]] std::vector<std::pair<const std::string*, const Value*>> all() const {
            std::vector<std::pair<const std::string*, const Value*>> out;
            for (const auto& [name, value] : ops) {
                out.emplace_back(&name, &value);
            }
            for (std::size_t level = 0; level < parents.size(); ++level) {
                for (const auto& [name, value] : *parents[level]) {
                    bool hidden = ops.contains(name);
                    for (std::size_t closer = 0; closer < level && !hidden; ++closer) {
                        hidden = parents[closer]->contains(name);
                    }
                    if (!hidden) {
                        out.emplace_back(&name, &value);
                    }
                }
            }
            std::ranges::sort(out, [](const auto& a, const auto& b) { return *a.first < *b.first; });
            return out;
        }
    };

    void finish_region() {
        if (level_ != Level::Region) {
            return;
        }
        level_ = Level::None;
        ++regions;
        if (pending_.size() >= 8U * kPlayerMaxZones) {
            issues_.add(SfzIssue::Kind::LeftOut, "too many regions", region_where_);
            return;
        }
        const std::size_t seen = region_.size() + group_->size() + master_->size() + global_->size();
        if (region_opcodes_ + seen > kMaxRegionOpcodes) {
            issues_.add(SfzIssue::Kind::LeftOut, "regions beyond the opcode limit", region_where_);
            return;
        }
        region_opcodes_ += seen;
        pending_.push_back(Pending{std::move(region_), {group_, master_, global_}, region_where_, default_path_,
                                   key_offset_});
        region_.clear();
    }

    // ---- Regions -------------------------------------------------------------------------------

    void choose_regions() {
        // The articulation that sounds before any keyswitch is pressed.
        std::optional<int> articulation;
        for (const Pending& p : pending_) {
            if (const Value* v = p.find("sw_default")) {
                articulation = key_of(v->text);
                break;
            }
        }
        for (const Pending& p : pending_) {
            if (articulation.has_value()) {
                break;
            }
            if (const Value* v = p.find("sw_last")) {
                articulation = key_of(v->text);
            }
        }
        for (const Pending& p : pending_) {
            region(p, articulation);
        }
    }

    void region(const Pending& p, std::optional<int> articulation) {
        using Kind = SfzIssue::Kind;
        std::set<std::string> used;
        const std::vector<std::pair<const std::string*, const Value*>> ops = p.all();
        const auto find = [&](const char* name) -> const Value* {
            const Value* v = p.find(name);
            if (v != nullptr) {
                used.insert(name);
            }
            return v;
        };
        const auto leave = [&](const std::string& why) { issues_.add(Kind::LeftOut, why, p.where); };
        const auto real = [&](const char* name, double fallback) {
            const Value* v = find(name);
            if (v == nullptr) {
                return fallback;
            }
            const auto n = number(v->text);
            if (!n) {
                issues_.add(Kind::NotReproduced, std::string(name) + " with an unreadable value", v->where);
            }
            return n.value_or(fallback);
        };

        // Conditions first: a region that would not sound at the start is not loaded.
        if (const Value* v = find("trigger"); v != nullptr && lower(v->text) != "attack") {
            return leave("regions with trigger=" + lower(v->text));
        }
        if (const Value* v = find("sw_last")) {
            if (articulation != key_of(v->text)) {
                return leave("regions of other keyswitch articulations");
            }
            issues_.add(Kind::AsDefault, "keyswitches: the starting articulation only", p.where);
        }
        for (const char* name : {"sw_down", "sw_previous"}) {
            if (find(name) != nullptr) {
                return leave(std::string("regions that need a key switch held or played (") + name + ")");
            }
        }
        for (const char* name : {"sw_default", "sw_lokey", "sw_hikey"}) {
            (void)find(name);
        }
        std::map<int, std::pair<double, double>> conditions;
        for (const auto& [name_of, value_of] : ops) {
            const std::string& name = *name_of;
            const Value& value = *value_of;
            const bool low = name.starts_with("locc") || name.starts_with("lohdcc");
            const bool high = name.starts_with("hicc") || name.starts_with("hihdcc");
            if (!low && !high) {
                continue;
            }
            const bool fine = name.find("hdcc") != std::string::npos;
            const auto cc = number(std::string_view(name).substr(fine ? 6 : 4));
            const auto v = number(value.text);
            if (!cc || *cc < 0.0 || *cc > 127.0 || !v) {
                continue;
            }
            used.insert(name);
            auto [it, added] = conditions.try_emplace(static_cast<int>(*cc), std::pair{0.0, 127.0});
            (low ? it->second.first : it->second.second) = fine ? *v * 127.0 : *v;
        }
        for (const auto& [cc, range] : conditions) {
            const auto set = controllers_.find(cc);
            const double start = set != controllers_.end() ? set->second
                                 : (cc == 7 ? 100.0 : (cc == 10 ? 64.0 : (cc == 11 ? 127.0 : 0.0)));
            if (start < range.first || start > range.second) {
                return leave("regions waiting for controller " + std::to_string(cc));
            }
            issues_.add(Kind::AsDefault, "controller " + std::to_string(cc) + ": loaded as at its starting value",
                        p.where);
        }
        const double bend_low = real("lobend", -8192.0);
        const double bend_high = real("hibend", 8192.0);
        if (bend_low > 0.0 || bend_high < 0.0) {
            return leave("regions that need the pitch wheel moved");
        }

        const Value* sample = find("sample");
        if (sample == nullptr || sample->text.empty()) {
            return leave("regions without a sample");
        }
        if (sample->text.front() == '*') {
            return leave("built-in generators (sample=" + sample->text + ")");
        }
        const double end = real("end", 0.0);
        if (end < 0.0) {
            return leave("regions switched off (end=-1)");
        }

        InstrumentZone zone;
        SampleZone& z = zone.zone;
        const auto key = [&](const char* name) -> std::optional<int> {
            const Value* v = find(name);
            if (v == nullptr) {
                return std::nullopt;
            }
            const auto k = key_of(v->text);
            if (!k) {
                issues_.add(Kind::NotReproduced, std::string(name) + " with an unreadable value", v->where);
                return std::nullopt;
            }
            return std::clamp(*k + p.key_offset, 0, 127);
        };
        const std::optional<int> all = key("key");
        const int key_low = key("lokey").value_or(all.value_or(0));
        const int key_high = key("hikey").value_or(all.value_or(127));
        z.root_key = static_cast<std::uint8_t>(all.value_or(60));
        if (const Value* v = find("pitch_keycenter")) {
            if (lower(v->text) == "sample") {
                zone.root_from_file = true;
            } else if (const auto k = key_of(v->text)) {
                z.root_key = static_cast<std::uint8_t>(std::clamp(*k + p.key_offset, 0, 127));
            } else {
                issues_.add(Kind::NotReproduced, "pitch_keycenter with an unreadable value", v->where);
            }
        }
        const double velocity_low = real("lovel", 1.0);
        const double velocity_high = real("hivel", 127.0);
        if (key_low > key_high || velocity_high < 1.0 || velocity_low > velocity_high) {
            return leave("regions that no note can reach");
        }
        z.key_low = static_cast<std::uint8_t>(key_low);
        z.key_high = static_cast<std::uint8_t>(key_high);
        z.velocity_low = static_cast<std::uint8_t>(std::clamp(velocity_low, 1.0, 127.0));
        z.velocity_high = static_cast<std::uint8_t>(std::clamp(velocity_high, 1.0, 127.0));

        const double keytrack = real("pitch_keytrack", 100.0);
        z.key_track = keytrack != 0.0;
        if (keytrack != 0.0 && keytrack != 100.0) {
            issues_.add(Kind::NotReproduced, "pitch_keytrack other than 0 or 100", p.where);
        }
        z.tune_cents = static_cast<float>(real("tune", real("pitch", 0.0)) + 100.0 * real("transpose", 0.0));
        double gain = real("volume", 0.0) + real("group_volume", 0.0) + real("master_volume", 0.0) +
                      real("global_volume", 0.0);
        const double amplitude = real("amplitude", 100.0);
        gain += 20.0 * std::log10(std::max(amplitude, 0.001) / 100.0);
        if (gain > static_cast<double>(kZoneGainCeilingDb)) {
            issues_.add(Kind::NotReproduced, "volume above +64 dB", p.where);
        }
        z.gain_db = static_cast<float>(gain);
        z.pan = static_cast<float>(real("pan", 0.0) / 100.0);

        z.start = static_cast<std::uint64_t>(std::clamp(real("offset", 0.0), 0.0, 4.0e9));
        z.end = end > 0.0 ? static_cast<std::uint64_t>(std::min(end, 4.0e9)) + 1U : 0U; // inclusive in SFZ
        const double loop_start = real("loop_start", real("loopstart", 0.0));
        const double loop_end = real("loop_end", real("loopend", 0.0));
        z.loop_start = static_cast<std::uint64_t>(std::clamp(loop_start, 0.0, 4.0e9));
        z.loop_end = loop_end > 0.0 ? static_cast<std::uint64_t>(std::min(loop_end, 4.0e9)) + 1U : 0U;
        const Value* mode = find("loop_mode");
        if (mode == nullptr) {
            mode = find("loopmode");
        }
        if (mode == nullptr) {
            zone.loop_from_file = true;
        } else {
            const std::string m = lower(mode->text);
            if (m == "loop_continuous") {
                z.loop = ZoneLoop::Forward;
            } else if (m == "loop_sustain") {
                z.loop = ZoneLoop::UntilRelease;
            } else if (m == "one_shot") {
                z.one_shot = true;
            } else if (m != "no_loop") {
                issues_.add(Kind::NotReproduced, "loop_mode=" + m, mode->where);
            }
        }
        z.crossfade_ms = static_cast<float>(real("loop_crossfade", 0.0) * 1000.0);

        ZoneEnvelope env;
        env.attack_s = static_cast<float>(real("ampeg_attack", 0.0));
        env.hold_s = static_cast<float>(real("ampeg_hold", 0.0));
        env.decay_s = static_cast<float>(real("ampeg_decay", 0.0));
        env.sustain = static_cast<float>(real("ampeg_sustain", 100.0) / 100.0);
        env.release_s = static_cast<float>(real("ampeg_release", 0.001));
        z.envelope = env;
        const double track = real("amp_veltrack", 100.0);
        if (track < 0.0) {
            issues_.add(Kind::NotReproduced, "negative amp_veltrack", p.where);
        }
        z.velocity_track = static_cast<float>(std::clamp(track / 100.0, 0.0, 1.0));

        z.sequence_length = static_cast<std::uint16_t>(std::clamp(real("seq_length", 1.0), 1.0, 128.0));
        z.sequence_position = static_cast<std::uint16_t>(std::clamp(real("seq_position", 1.0), 1.0, 128.0));
        z.random_low = static_cast<float>(real("lorand", 0.0));
        z.random_high = static_cast<float>(real("hirand", 1.0));
        z.group = static_cast<std::uint32_t>(std::clamp(real("group", 0.0), 0.0, 4.0e9));
        z.off_by = static_cast<std::uint32_t>(std::clamp(real("off_by", real("offby", 0.0)), 0.0, 4.0e9));
        if (const Value* v = find("off_mode")) {
            const std::string m = lower(v->text);
            z.off_release = m == "normal";
            if (m != "normal" && m != "fast") {
                issues_.add(Kind::NotReproduced, "off_mode=" + m, v->where);
            }
        }

        zone.file = files_.find(p.default_path + sample->text);
        if (zone.file.empty()) {
            issues_.add(Kind::LeftOut, "samples that are not there", p.where + " (" + sample->text + ")");
            return;
        }
        if (zones.size() >= kPlayerMaxZones) {
            return leave("regions beyond the player's " + std::to_string(kPlayerMaxZones));
        }
        // Everything else the region says is reported.
        for (const auto& [name_of, value_of] : ops) {
            const std::string& name = *name_of;
            const Value& value = *value_of;
            if (used.contains(name)) {
                continue;
            }
            const bool no_effect = name.ends_with("_label") || name.starts_with("label_") ||
                                   name.starts_with("hint_") || name == "ampeg_dynamic" || name == "sample_quality";
            issues_.add(no_effect ? Kind::NoEffect : Kind::NotReproduced, folded(name), value.where);
        }
        zones.push_back(std::move(zone));
    }

    fs::path file_;
    Files files_;
    Issues& issues_;
    std::string error_;
    std::map<std::string, std::string> defines_;
    std::vector<const std::pair<const std::string, std::string>*> order_; ///< defines_, longest first
    std::size_t define_bytes_ = 0;
    bool truncated_ = false; ///< a line was not fully expanded
    std::size_t expanded_ = 0;
    int includes_ = 0;
    std::size_t opcodes_ = 0;
    std::size_t opcode_bytes_ = 0;
    std::size_t region_opcodes_ = 0;
    bool full_ = false; ///< kMaxOpcodes or kMaxOpcodeBytes reached

    Level level_ = Level::None;
    std::shared_ptr<Opcodes> global_ = std::make_shared<Opcodes>();
    std::shared_ptr<Opcodes> master_ = std::make_shared<Opcodes>();
    std::shared_ptr<Opcodes> group_ = std::make_shared<Opcodes>();
    Opcodes region_;
    std::string region_where_;
    std::string default_path_;
    int key_offset_ = 0;
    std::map<int, double> controllers_;
    std::vector<Pending> pending_;
};

std::optional<json> read_json(const fs::path& file) {
    // These files sit beside samples other people made: no links (one to a device or /proc file
    // reads as an error), and a read that fails is just a file without credits.
    std::error_code ec;
    if (fs::symlink_status(file, ec).type() != fs::file_type::regular || fs::file_size(file, ec) > (1U << 20U) || ec) {
        return std::nullopt;
    }
    std::string text;
    try {
        std::ifstream in(file, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    } catch (const std::exception&) {
        return std::nullopt;
    }
    if (std::ranges::count(text, '[') + std::ranges::count(text, '{') > 10000) {
        return std::nullopt;
    }
    json j = json::parse(text, nullptr, false);
    return j.is_object() ? std::optional<json>(std::move(j)) : std::nullopt;
}

} // namespace

const SfzIssue* SfzReport::find(std::string_view what) const noexcept {
    for (const SfzIssue& issue : issues) {
        if (issue.what == what) {
            return &issue;
        }
    }
    return nullptr;
}

std::vector<std::string> SfzReport::lines() const {
    std::vector<std::string> out;
    for (const SfzIssue& i : issues) {
        const char* head = i.kind == SfzIssue::Kind::NotReproduced ? "Not reproduced: "
                           : i.kind == SfzIssue::Kind::LeftOut     ? "Left out: "
                           : i.kind == SfzIssue::Kind::AsDefault   ? "Fixed: "
                                                                   : "No effect here: ";
        out.push_back(head + i.what + " (" + std::to_string(i.count) + "x, first " + i.first + ")");
    }
    return out;
}

SoundReference find_library_credits(const fs::path& file) {
    SoundReference ref;
    std::error_code ec;
    const fs::path absolute = fs::absolute(file, ec).lexically_normal();
    const auto fill = [](std::string& field, const json& j, const char* key) {
        const auto it = j.find(key);
        if (field.empty() && it != j.end() && it->is_string()) {
            field = it->get<std::string>();
        }
    };
    const auto fill_list = [](std::vector<std::string>& list, const json& j, const char* key) {
        const auto it = j.find(key);
        if (!list.empty() || it == j.end()) {
            return;
        }
        if (it->is_string()) {
            list.push_back(it->get<std::string>());
        } else if (it->is_array()) {
            for (const json& v : *it) {
                if (v.is_string()) {
                    list.push_back(v.get<std::string>());
                }
            }
        }
    };
    fs::path child;
    fs::path folder = absolute.parent_path();
    for (int level = 0; level <= 10 && !folder.empty(); ++level) {
        if (const auto own = read_json(folder / "credits.json")) {
            fill_list(ref.authors, *own, "authors");
            fill(ref.source, *own, "source");
            fill(ref.source_version, *own, "version");
            fill(ref.licence, *own, "licence");
            fill_list(ref.requests, *own, "requests");
        }
        if (const auto source = read_json(folder / "SOURCE.json")) {
            fill(ref.pack_name, *source, "name");
            fill(ref.source, *source, "repository");
            fill(ref.source_version, *source, "commit");
        }
        if (const auto list = read_json(folder / "CREDITS.json"); list && !child.empty()) {
            if (const auto libraries = list->find("libraries"); libraries != list->end() && libraries->is_array()) {
                for (const json& library : *libraries) {
                    std::string name;
                    if (library.is_object()) {
                        fill(name, library, "folder");
                    }
                    if (name != child.filename().string()) {
                        continue;
                    }
                    if (ref.pack_name.empty()) {
                        ref.pack_name = name;
                    }
                    fill_list(ref.authors, library, "authors");
                    fill(ref.source, library, "url");
                    fill(ref.source_version, library, "commit");
                    fill(ref.licence, library, "licence");
                    fill(ref.licence, *list, "licence");
                    fill_list(ref.requests, library, "requests");
                }
            }
        }
        if (!ref.authors.empty() && !ref.licence.empty()) {
            break;
        }
        child = folder;
        if (!folder.has_relative_path()) {
            break;
        }
        folder = folder.parent_path();
    }
    sanitize_sound(ref);
    return ref;
}

SampleCredit credit_of_reference(const SoundReference& reference) {
    SampleCredit credit;
    for (const std::string& author : reference.authors) {
        credit.author += (credit.author.empty() ? "" : ", ") + author;
    }
    credit.source = reference.source.empty() || reference.source_version.empty()
                        ? reference.source
                        : reference.source + " (version " + reference.source_version + ")";
    credit.licence = reference.licence;
    sanitize_credit(credit);
    return credit;
}

SampleCredit library_credit(const fs::path& file) {
    return credit_of_reference(find_library_credits(file));
}

std::optional<InstrumentData> import_sfz(const fs::path& file, SfzReport* report, std::string* error) {
    std::error_code ec;
    const fs::path absolute = fs::absolute(file, ec).lexically_normal();
    Issues issues;
    Importer importer(absolute, issues);
    std::string why;
    const bool ok = importer.run(why);
    SfzReport result{importer.regions, importer.zones.size(), issues.list()};
    if (report != nullptr) {
        *report = result;
    }
    if (!ok || importer.zones.empty()) {
        if (error != nullptr) {
            *error = !why.empty() ? why
                                  : (importer.regions == 0 ? file.filename().string() + " has no regions"
                                                           : "none of the regions of " + file.filename().string() +
                                                                 " can be played");
        }
        return std::nullopt;
    }
    InstrumentData data;
    data.reference = find_library_credits(absolute);
    SoundReference& ref = data.reference;
    ref.origin = "sfz";
    ref.instrument_id = absolute.stem().string();
    ref.instrument_name = absolute.stem().string();
    ref.path = absolute.string();
    ref.notes = result.lines();
    sanitize_sound(ref);
    const SampleCredit credit = credit_of_reference(ref);
    data.zones = std::move(importer.zones);
    for (InstrumentZone& zone : data.zones) {
        zone.credit = credit;
    }
    return data;
}

} // namespace baccan::core

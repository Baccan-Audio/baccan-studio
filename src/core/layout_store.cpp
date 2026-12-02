#include "core/layout_store.hpp"

#include "core/atomic_file.hpp"
#include "core/utf8.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>

namespace baccan::core {

namespace {

using nlohmann::json;

constexpr std::uintmax_t kMaxLayoutFileBytes = 4U << 20U;
constexpr std::size_t kMaxIniBytes = 2U << 20U;
constexpr std::size_t kMaxStemLength = 40;
constexpr const char* kFormat = "baccan-layout";

char fold(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool less_ignoring_case(const std::string& a, const std::string& b) {
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
                                        [](char x, char y) { return fold(x) < fold(y); });
}

float size_value(const json& obj, const char* key) {
    if (!obj.is_object() || !obj.contains(key) || !obj[key].is_number()) {
        return 0.0F;
    }
    const double v = obj[key].get<double>();
    return std::isfinite(v) && v > 0.0 && v <= 32768.0 ? static_cast<float>(v) : 0.0F;
}

std::optional<std::string> read_small_file(const std::filesystem::path& file, std::string& why) {
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(file, ec);
    if (ec) {
        why = "cannot be read: " + ec.message();
        return std::nullopt;
    }
    if (size > kMaxLayoutFileBytes) {
        why = "is larger than 4 MB, which no layout is";
        return std::nullopt;
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        why = "cannot be opened";
        return std::nullopt;
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

std::string in_quotes(std::string_view name) {
    return "\"" + std::string(name) + "\"";
}

} // namespace

std::optional<std::string> clean_layout_name(std::string_view raw, std::string* why) {
    const auto fail = [why](std::string reason) -> std::optional<std::string> {
        if (why != nullptr) {
            *why = std::move(reason);
        }
        return std::nullopt;
    };
    if (raw.size() > kMaxLayoutNameLength * 4U + 64U) { // more bytes than any allowed name can have
        return fail("a layout name has at most " + std::to_string(kMaxLayoutNameLength) + " characters");
    }
    const auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    while (!raw.empty() && is_space(raw.front())) {
        raw.remove_prefix(1);
    }
    while (!raw.empty() && is_space(raw.back())) {
        raw.remove_suffix(1);
    }
    if (raw.empty()) {
        return fail("give the layout a name");
    }
    if (!is_valid_utf8(raw)) {
        return fail("the name is not valid text (UTF-8)");
    }
    std::size_t characters = 0;
    for (std::size_t i = 0; i < raw.size();) {
        const std::size_t n = utf8_sequence_length(raw, i);
        const auto first = static_cast<unsigned char>(raw[i]);
        const auto second = n > 1 ? static_cast<unsigned char>(raw[i + 1]) : 0U;
        if (first < 0x20U || first == 0x7FU || (first == 0xC2U && second >= 0x80U && second <= 0x9FU)) {
            return fail("a layout name cannot hold control characters (such as tabs or line breaks)");
        }
        if (first == '/' || first == '\\') {
            return fail("a layout name cannot hold / or \\");
        }
        ++characters;
        i += n;
    }
    if (characters > kMaxLayoutNameLength) {
        return fail("a layout name has at most " + std::to_string(kMaxLayoutNameLength) + " characters (this one has " +
                    std::to_string(characters) + ")");
    }
    return std::string(raw);
}

bool same_layout_name(std::string_view a, std::string_view b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return fold(x) == fold(y); });
}

std::string layout_file_stem(std::string_view name) {
    std::string stem;
    for (const char c : name) {
        const char f = fold(c);
        if ((f >= 'a' && f <= 'z') || (f >= '0' && f <= '9')) {
            stem.push_back(f);
        } else if (!stem.empty() && stem.back() != '-') {
            stem.push_back('-');
        }
        if (stem.size() >= kMaxStemLength) {
            break;
        }
    }
    while (!stem.empty() && stem.back() == '-') {
        stem.pop_back();
    }
    return stem.empty() ? std::string("layout") : stem;
}

std::string layout_to_json(const SavedLayout& layout) {
    AppSettings carrier; // the panels are written as settings.json writes them
    carrier.panels = layout.panels;
    const json panels = json::parse(to_json(carrier)).value("panels", json::object());
    const json doc = {
        {"format", kFormat},
        {"format_version", kLayoutFormatVersion},
        {"name", layout.name},
        {"saved_at", layout.saved_at},
        {"window", {{"width", layout.window_width}, {"height", layout.window_height}}},
        {"work_area", {{"width", layout.work_width}, {"height", layout.work_height}}},
        {"panels", panels},
        {"imgui_ini", layout.imgui_ini},
    };
    return doc.dump(2) + "\n";
}

std::optional<SavedLayout> layout_from_json(std::string_view text, std::string* why) {
    const auto fail = [why](std::string reason) -> std::optional<SavedLayout> {
        if (why != nullptr) {
            *why = std::move(reason);
        }
        return std::nullopt;
    };
    const json doc = json::parse(text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        return fail("is not valid JSON");
    }
    if (doc.value("format", json()) != kFormat) {
        return fail("is not a Baccan Studio layout (no \"format\": \"baccan-layout\")");
    }
    const json version = doc.value("format_version", json());
    if (!version.is_number_integer() || version.get<int>() < 1) {
        return fail("has no valid format_version");
    }
    if (version.get<int>() > kLayoutFormatVersion) {
        return fail("was written by a newer Baccan Studio (layout format " + std::to_string(version.get<int>()) + ")");
    }
    const json name = doc.value("name", json());
    if (!name.is_string()) {
        return fail("has no name");
    }
    std::string name_why;
    const auto clean = clean_layout_name(name.get<std::string>(), &name_why);
    if (!clean) {
        return fail("has a name that cannot be used: " + name_why);
    }
    const json ini = doc.value("imgui_ini", json());
    if (!ini.is_string() || ini.get<std::string>().size() > kMaxIniBytes) {
        return fail("has no panel arrangement (imgui_ini)");
    }
    SavedLayout layout;
    layout.name = *clean;
    layout.imgui_ini = ini.get<std::string>();
    if (const json at = doc.value("saved_at", json()); at.is_number_integer()) {
        layout.saved_at = at.get<std::int64_t>();
    }
    const json window = doc.value("window", json::object());
    layout.window_width = static_cast<int>(size_value(window, "width"));
    layout.window_height = static_cast<int>(size_value(window, "height"));
    const json work = doc.value("work_area", json::object());
    layout.work_width = size_value(work, "width");
    layout.work_height = size_value(work, "height");
    if (const json panels = doc.value("panels", json()); panels.is_object()) {
        layout.panels = settings_from_json(json{{"panels", panels}}.dump()).panels;
    }
    return layout;
}

LayoutStore::LayoutStore(std::filesystem::path dir)
    : dir_(std::move(dir)) {
}

LayoutListing LayoutStore::list() const {
    LayoutListing out;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir_, ec)) {
        return out;
    }
    std::vector<std::filesystem::path> files;
    for (std::filesystem::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_ec;
        if (it->path().extension() == ".json" && it->is_regular_file(type_ec)) {
            files.push_back(it->path());
        }
    }
    std::ranges::sort(files);
    for (const std::filesystem::path& file : files) {
        const std::string file_name = file.filename().string();
        std::string why;
        const std::optional<std::string> text = read_small_file(file, why);
        std::optional<SavedLayout> layout = text ? layout_from_json(*text, &why) : std::nullopt;
        if (!layout) {
            out.unreadable.push_back({file_name, file_name + " " + why});
            continue;
        }
        const auto twin = std::ranges::find_if(out.layouts, [&](const SavedLayout& l) { return same_layout_name(l.name, layout->name); });
        if (twin != out.layouts.end()) {
            out.unreadable.push_back({file_name, file_name + " has the same name as " + twin->file + " (" +
                                                     in_quotes(twin->name) + ")"});
            continue;
        }
        layout->file = file_name;
        out.layouts.push_back(std::move(*layout));
    }
    std::ranges::stable_sort(out.layouts, [](const SavedLayout& a, const SavedLayout& b) { return less_ignoring_case(a.name, b.name); });
    return out;
}

std::optional<SavedLayout> LayoutStore::find(std::string_view name, std::string* why) const {
    LayoutListing listing = list();
    for (SavedLayout& l : listing.layouts) {
        if (same_layout_name(l.name, name)) {
            return std::move(l);
        }
    }
    if (why != nullptr) {
        std::string names;
        for (const SavedLayout& l : listing.layouts) {
            names += (names.empty() ? "" : ", ") + in_quotes(l.name);
        }
        *why = "there is no layout named " + in_quotes(name) + "; " +
               (names.empty() ? std::string("none is saved yet") : "saved: " + names);
    }
    return std::nullopt;
}

std::string LayoutStore::free_file_name(std::string_view name, const LayoutListing& listing, std::string_view keep) const {
    std::set<std::string> taken;
    for (const SavedLayout& l : listing.layouts) {
        taken.insert(l.file);
    }
    for (const UnreadableLayout& u : listing.unreadable) {
        taken.insert(u.file); // a damaged file is left for the person to look at
    }
    const std::string stem = layout_file_stem(name);
    for (int n = 1;; ++n) {
        const std::string candidate = n == 1 ? stem + ".json" : stem + "-" + std::to_string(n) + ".json";
        std::error_code ec;
        if (candidate == keep || (!taken.contains(candidate) && !std::filesystem::exists(dir_ / candidate, ec))) {
            return candidate;
        }
    }
}

bool LayoutStore::save(const SavedLayout& layout, bool replace, std::string* why, SavedLayout* saved) {
    const auto fail = [why](std::string reason) {
        if (why != nullptr) {
            *why = std::move(reason);
        }
        return false;
    };
    std::string name_why;
    const auto name = clean_layout_name(layout.name, &name_why);
    if (!name) {
        return fail(name_why);
    }
    const LayoutListing listing = list();
    const auto existing = std::ranges::find_if(listing.layouts, [&](const SavedLayout& l) { return same_layout_name(l.name, *name); });
    if (existing != listing.layouts.end() && !replace) {
        return fail("a layout named " + in_quotes(existing->name) + " exists: replace it, or choose another name");
    }
    if (existing == listing.layouts.end() && listing.layouts.size() >= kMaxLayouts) {
        return fail("there are already " + std::to_string(kMaxLayouts) +
                    " layouts, the most that are kept: delete one first");
    }
    SavedLayout out = layout;
    out.name = *name;
    out.file = existing != listing.layouts.end() ? existing->file : free_file_name(*name, listing);
    if (out.saved_at == 0) {
        out.saved_at = static_cast<std::int64_t>(std::time(nullptr));
    }
    std::error_code ec;
    std::filesystem::create_directories(dir_, ec);
    std::string write_error;
    if (!write_file_atomically(dir_ / out.file, layout_to_json(out), &write_error)) {
        return fail("the layout could not be saved: " + write_error);
    }
    if (saved != nullptr) {
        *saved = std::move(out);
    }
    return true;
}

bool LayoutStore::rename(std::string_view from, std::string_view to, std::string* why, SavedLayout* renamed) {
    const auto fail = [why](std::string reason) {
        if (why != nullptr) {
            *why = std::move(reason);
        }
        return false;
    };
    std::optional<SavedLayout> layout = find(from, why);
    if (!layout) {
        return false;
    }
    std::string name_why;
    const auto name = clean_layout_name(to, &name_why);
    if (!name) {
        return fail(name_why);
    }
    const LayoutListing listing = list();
    const auto other = std::ranges::find_if(listing.layouts, [&](const SavedLayout& l) {
        return l.file != layout->file && same_layout_name(l.name, *name);
    });
    if (other != listing.layouts.end()) {
        return fail("a layout named " + in_quotes(other->name) + " exists: choose another name");
    }
    const std::string old_file = layout->file;
    layout->name = *name;
    layout->file = free_file_name(*name, listing, old_file);
    std::string write_error;
    if (!write_file_atomically(dir_ / layout->file, layout_to_json(*layout), &write_error)) {
        return fail("the layout could not be renamed: " + write_error);
    }
    if (layout->file != old_file) {
        std::error_code ec;
        std::filesystem::remove(dir_ / old_file, ec);
        if (ec) {
            std::filesystem::remove(dir_ / layout->file, ec); // no layout twice
            return fail("the layout could not be renamed: " + old_file + " cannot be removed");
        }
    }
    if (renamed != nullptr) {
        *renamed = std::move(*layout);
    }
    return true;
}

bool LayoutStore::remove(std::string_view name, std::string* why) {
    const std::optional<SavedLayout> layout = find(name, why);
    if (!layout) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::remove(dir_ / layout->file, ec) || ec) {
        if (why != nullptr) {
            *why = "the layout could not be deleted: " + (ec ? ec.message() : std::string("its file is gone"));
        }
        return false;
    }
    return true;
}

} // namespace baccan::core

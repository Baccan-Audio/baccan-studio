#include "core/sound_pack.hpp"

#include "core/sample_processing.hpp"
#include "core/sampler_zones.hpp"
#include "core/zone_json.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <system_error>

namespace baccan::core {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

/// What a zone of a manifest may say.
constexpr std::array<std::string_view, 30> kZoneKeys{
    "sample",        "credits",         "key_low",     "key_high",        "root_key",
    "velocity_low",  "velocity_high",   "key_track",   "tune_cents",      "gain_db",
    "pan",           "start",           "end",         "loop",            "loop_start",
    "loop_end",      "crossfade_ms",    "one_shot",    "reverse",         "choke_group",
    "rr_group",      "envelope",        "group",       "off_by",          "off_release",
    "sequence_length", "sequence_position", "velocity_track", "random_low",      "random_high"};

/// A problem that refuses the pack; the message names what is wrong.
struct Refusal {
    std::string why;
};

std::string text_of(const json& holder, const char* key) {
    const auto it = holder.find(key);
    return it != holder.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

std::string required(const json& holder, const char* key, const std::string& where) {
    std::string value = text_of(holder, key);
    if (value.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw Refusal{where + " has no \"" + key + "\""};
    }
    return value;
}

/// A string or a list of strings.
std::vector<std::string> strings_of(const json& holder, const char* key) {
    std::vector<std::string> out;
    const auto it = holder.find(key);
    if (it == holder.end()) {
        return out;
    }
    const auto add = [&out](const json& v) {
        if (v.is_string() && v.get_ref<const std::string&>().find_first_not_of(" \t\r\n") != std::string::npos) {
            out.push_back(v.get<std::string>());
        }
    };
    if (it->is_array()) {
        std::ranges::for_each(*it, add);
    } else {
        add(*it);
    }
    return out;
}

PackCredits credits_of(const json& j, const std::string& where) {
    if (!j.is_object()) {
        throw Refusal{where + " is not an object"};
    }
    PackCredits c;
    c.authors = strings_of(j, "authors");
    if (c.authors.empty()) {
        throw Refusal{where + " names no author (\"authors\")"};
    }
    c.source = required(j, "source", where);
    c.version = required(j, "version", where);
    c.licence = required(j, "licence", where);
    c.requests = strings_of(j, "requests");
    return c;
}

struct ParsedInstrument {
    PackInstrumentInfo info;
    InstrumentData data;
};

struct ParsedPack {
    PackInfo info;
    std::vector<ParsedInstrument> instruments;
};

class Reader {
public:
    explicit Reader(const fs::path& directory) : root_(directory) {}

    ParsedPack read() {
        const json manifest = load(root_ / kPackManifest);
        if (!manifest.contains("format") || manifest["format"] != kPackFormat) {
            throw Refusal{"pack.json: \"format\" must be " + std::to_string(kPackFormat)};
        }
        ParsedPack pack;
        pack.info.directory = root_;
        pack.info.id = required(manifest, "id", "pack.json");
        pack.info.name = required(manifest, "name", "pack.json");
        pack.info.version = required(manifest, "version", "pack.json");
        pack.info.description = text_of(manifest, "description");
        if (const auto it = manifest.find("sources"); it != manifest.end()) {
            if (!it->is_object()) {
                throw Refusal{"pack.json: \"sources\" is not an object"};
            }
            for (const auto& [key, value] : it->items()) {
                sources_.emplace(key, credits_of(value, "source \"" + key + "\""));
            }
        }
        const PackCredits* common = nullptr;
        if (const auto it = manifest.find("credits"); it != manifest.end()) {
            common = &resolve(*it, "pack.json credits", common_);
            pack.info.credits = *common;
        }
        const auto list = manifest.find("instruments");
        if (list == manifest.end() || !list->is_array() || list->empty()) {
            throw Refusal{"pack.json lists no instruments"};
        }
        if (list->size() > kPackMaxInstruments) {
            throw Refusal{"pack.json lists too many instruments"};
        }
        for (const json& entry : *list) {
            ParsedInstrument instrument = read_instrument(entry, pack.info, common);
            for (const ParsedInstrument& other : pack.instruments) {
                if (other.info.id == instrument.info.id) {
                    throw Refusal{"two instruments have the id \"" + instrument.info.id + "\""};
                }
            }
            pack.info.instruments.push_back(instrument.info);
            pack.instruments.push_back(std::move(instrument));
        }
        if (common == nullptr) { // shown for the pack: those of its first instrument
            const SoundReference& r = pack.instruments.front().data.reference;
            pack.info.credits = {r.authors, r.source, r.source_version, r.licence, r.requests};
        }
        return pack;
    }

private:
    /// A file of the pack, by its relative path: never outside the folder, not even through a link.
    fs::path inside(const std::string& relative, const std::string& where) const {
        const fs::path p(relative);
        if (relative.empty() || p.is_absolute() || relative.find('\0') != std::string::npos ||
            std::ranges::any_of(p, [](const fs::path& part) { return part == ".."; })) {
            throw Refusal{where + ": \"" + relative + "\" is not a path inside the pack"};
        }
        std::error_code ec;
        const fs::path base = fs::weakly_canonical(root_, ec);
        const fs::path full = fs::weakly_canonical(root_ / p, ec);
        const auto [end, at] = std::mismatch(base.begin(), base.end(), full.begin(), full.end());
        if (ec || end != base.end()) {
            throw Refusal{where + ": \"" + relative + "\" leads outside the pack"};
        }
        if (!fs::is_regular_file(full, ec)) {
            throw Refusal{where + ": \"" + relative + "\" is missing"};
        }
        return full;
    }

    /// An instrument file. All of them together, each time it is named, stay within the size of a
    /// manifest (AUDIT_2 H5: 2000 instruments naming one 32 MB file were each parsed again).
    json load_instrument_file(const fs::path& file) {
        std::error_code ec;
        const auto size = fs::file_size(file, ec);
        instrument_bytes_ += ec ? 0 : size;
        if (instrument_bytes_ > kPackMaxManifestBytes) {
            throw Refusal{"the pack's instrument files are too large together"};
        }
        return load(file);
    }

    static json load(const fs::path& file) {
        std::error_code ec;
        const auto size = fs::file_size(file, ec);
        if (ec) {
            throw Refusal{"no " + file.filename().string() + " in the folder"};
        }
        if (size > kPackMaxManifestBytes) {
            throw Refusal{file.filename().string() + " is too large"};
        }
        std::ifstream in(file, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        // Reject absurd nesting before the parser builds it.
        int depth = 0;
        int deepest = 0;
        for (const char c : text) {
            depth += c == '[' || c == '{' ? 1 : (c == ']' || c == '}' ? -1 : 0);
            deepest = std::max(deepest, depth);
        }
        json j = deepest > 256 ? json() : json::parse(text, nullptr, false);
        if (!j.is_object()) {
            throw Refusal{file.filename().string() + " is not valid JSON"};
        }
        return j;
    }

    /// A credits block: the name of an entry of "sources", or written out (then kept in `local`).
    const PackCredits& resolve(const json& j, const std::string& where, PackCredits& local) const {
        if (j.is_string()) {
            const auto it = sources_.find(j.get<std::string>());
            if (it == sources_.end()) {
                throw Refusal{where + " names an unknown source \"" + j.get<std::string>() + "\""};
            }
            return it->second;
        }
        local = credits_of(j, where);
        return local;
    }

    ParsedInstrument read_instrument(const json& entry, const PackInfo& pack, const PackCredits* common) {
        if (!entry.is_object()) {
            throw Refusal{"an instrument is not an object"};
        }
        ParsedInstrument out;
        out.info.id = required(entry, "id", "an instrument");
        const std::string where = "instrument \"" + out.info.id + "\"";
        json body = entry;
        if (const std::string file = text_of(entry, "file"); !file.empty()) {
            body = load_instrument_file(inside(file, where));
            for (const auto& [key, value] : entry.items()) {
                body[key] = value; // what the manifest says wins
            }
        }
        out.info.name = required(body, "name", where);
        out.info.category = text_of(body, "category");
        const PackCredits* own = common;
        PackCredits own_written;
        if (const auto it = body.find("credits"); it != body.end()) {
            own = &resolve(*it, where + " credits", own_written);
        }
        const auto zones = body.find("zones");
        if (zones == body.end() || !zones->is_array() || zones->empty()) {
            throw Refusal{where + " has no zones"};
        }
        if (zones->size() > kPlayerMaxZones) {
            throw Refusal{where + " has more than " + std::to_string(kPlayerMaxZones) + " zones"};
        }
        total_zones_ += zones->size();
        if (total_zones_ > 20U * kPlayerMaxZones) {
            throw Refusal{"the pack has too many zones"};
        }
        out.info.zones = zones->size();
        SoundReference& ref = out.data.reference;
        ref.origin = "pack";
        ref.pack_id = pack.id;
        ref.pack_name = pack.name;
        ref.pack_version = pack.version;
        ref.instrument_id = out.info.id;
        ref.instrument_name = out.info.name;
        ref.category = out.info.category;
        ref.path = root_.string();
        // Every credits block is taken into the instrument's lists once, and its zone credit made
        // once; a list keeps a value once (AUDIT_2 H5: this was quadratic in the number of authors).
        struct Lists {
            std::vector<std::string> items;
            std::set<std::string> seen;
            void add(const std::string& value) {
                if (seen.insert(value).second) {
                    items.push_back(value);
                }
            }
        };
        Lists authors;
        Lists requests;
        Lists sources;
        Lists versions;
        Lists licences;
        std::map<const PackCredits*, SampleCredit> taken;
        const auto take = [&](const PackCredits& credits) -> const SampleCredit& {
            const auto [it, added] = taken.try_emplace(&credits);
            if (added) {
                std::ranges::for_each(credits.authors, [&](const std::string& a) { authors.add(a); });
                std::ranges::for_each(credits.requests, [&](const std::string& r) { requests.add(r); });
                sources.add(credits.source);
                versions.add(credits.version);
                licences.add(credits.licence);
                it->second = {joined(credits.authors), credits.source + " (version " + credits.version + ")",
                              credits.licence};
                sanitize_credit(it->second);
            }
            return it->second;
        };
        PackCredits zone_written;
        std::size_t index = 0;
        for (const json& z : *zones) {
            const std::string at = where + ", zone " + std::to_string(++index);
            if (!z.is_object()) {
                throw Refusal{at + " is not an object"};
            }
            for (const auto& [key, value] : z.items()) {
                if (std::ranges::find(kZoneKeys, key) == kZoneKeys.end()) {
                    throw Refusal{at + ": unknown field \"" + key + "\""};
                }
                const bool fits = key == "sample"     ? value.is_string()
                                  : key == "credits"  ? value.is_string() || value.is_object()
                                  : key == "envelope" ? value.is_object()
                                  : key == "loop"     ? value.is_string() || value.is_number_unsigned()
                                  : key == "key_track" || key == "one_shot" || key == "reverse" || key == "off_release"
                                      ? value.is_boolean()
                                      : value.is_number();
                if (!fits) {
                    throw Refusal{at + ": \"" + key + "\" has the wrong type"};
                }
            }
            InstrumentZone zone;
            const std::string sample = required(z, "sample", at);
            zone.file = inside(sample, at);
            const PackCredits* credits =
                z.contains("credits") ? &resolve(z["credits"], at + " credits", zone_written) : own;
            if (credits == nullptr) {
                throw Refusal{"sample \"" + sample + "\" has no credits: author, source, version and licence are required"};
            }
            json fields = z;
            if (const auto loop = z.find("loop"); loop != z.end() && loop->is_string()) {
                const std::string name = loop->get<std::string>();
                if (name != "off" && name != "forward" && name != "until_release") {
                    throw Refusal{at + ": \"loop\" is off, forward or until_release"};
                }
                fields["loop"] = name == "off" ? 0 : (name == "forward" ? 1 : 2);
            }
            zone.zone = zone_from_json(fields);
            if (!z.contains("velocity_track")) {
                zone.zone.velocity_track = 1.0F;
            }
            if (!zone.zone.envelope.has_value()) { // the instrument's, or a short release
                const auto e = body.find("envelope");
                zone.zone.envelope =
                    e != body.end() && e->is_object()
                        ? zone_from_json(json{{"envelope", *e}}).envelope
                        : std::optional<ZoneEnvelope>(ZoneEnvelope{});
            }
            zone.loop_from_file = !z.contains("loop");
            zone.root_from_file = !z.contains("root_key");
            zone.credit = take(*credits);
            if (credits == &zone_written) {
                taken.erase(credits); // written in this zone only: the next zone's may differ
            }
            out.data.zones.push_back(std::move(zone));
        }
        ref.authors = std::move(authors.items);
        ref.requests = std::move(requests.items);
        ref.source = joined(sources.items);
        ref.source_version = joined(versions.items);
        ref.licence = joined(licences.items);
        out.data.defaults = values_of(body, "defaults", where);
        if (const auto presets = body.find("presets"); presets != body.end() && presets->is_array()) {
            for (const json& p : *presets) {
                if (p.is_object()) {
                    out.data.presets.emplace_back(required(p, "name", where + " preset"),
                                                  values_of(p, "params", where + " preset"));
                }
            }
        }
        return out;
    }

    static std::string joined(const std::vector<std::string>& parts) {
        std::string out;
        for (const std::string& p : parts) {
            out += (out.empty() ? "" : ", ") + p;
        }
        return out;
    }

    static NamedValues values_of(const json& holder, const char* key, const std::string& where) {
        NamedValues out;
        const auto it = holder.find(key);
        if (it == holder.end()) {
            return out;
        }
        if (!it->is_object()) {
            throw Refusal{where + ": \"" + key + "\" is not an object"};
        }
        for (const auto& [name, value] : it->items()) {
            if (!value.is_number()) {
                throw Refusal{where + ": the value of \"" + name + "\" is not a number"};
            }
            out.emplace_back(name, static_cast<float>(std::clamp(value.get<double>(), 0.0, 1.0)));
        }
        return out;
    }

    fs::path root_;
    std::map<std::string, PackCredits> sources_;
    PackCredits common_; ///< the manifest's own credits block, when written out
    std::size_t total_zones_ = 0;
    std::size_t instrument_bytes_ = 0;
};

std::optional<ParsedPack> parse(const fs::path& directory, std::string* error) {
    try {
        std::error_code ec;
        const fs::path absolute = fs::absolute(directory, ec);
        return Reader(ec ? directory : absolute).read();
    } catch (const Refusal& refusal) {
        if (error != nullptr) {
            *error = refusal.why;
        }
    } catch (const std::exception& e) { // a malformed value the checks above did not foresee
        if (error != nullptr) {
            *error = std::string("pack.json cannot be read: ") + e.what();
        }
    }
    return std::nullopt;
}

} // namespace

std::optional<PackInfo> read_pack_info(const fs::path& directory, std::string* error) {
    auto pack = parse(directory, error);
    return pack.has_value() ? std::optional<PackInfo>(std::move(pack->info)) : std::nullopt;
}

std::optional<InstrumentData> read_pack_instrument(const fs::path& directory, std::string_view instrument_id,
                                                   std::string* error) {
    auto pack = parse(directory, error);
    if (!pack.has_value()) {
        return std::nullopt;
    }
    for (ParsedInstrument& instrument : pack->instruments) {
        if (instrument.info.id == instrument_id || instrument_id.empty()) {
            return std::move(instrument.data);
        }
    }
    if (error != nullptr) {
        *error = "the pack has no instrument \"" + std::string(instrument_id) + "\"";
    }
    return std::nullopt;
}

} // namespace baccan::core

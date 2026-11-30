#include "core/zone_json.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace baccan::core {

using nlohmann::json;

nlohmann::json zone_to_json(const SampleZone& z) {
    json out{{"key_low", z.key_low},
                {"key_high", z.key_high},
                {"root_key", z.root_key},
                {"velocity_low", z.velocity_low},
                {"velocity_high", z.velocity_high},
                {"key_track", z.key_track},
                {"tune_cents", z.tune_cents},
                {"gain_db", z.gain_db},
                {"pan", z.pan},
                {"start", z.start},
                {"end", z.end},
                {"loop", static_cast<int>(z.loop)},
                {"loop_start", z.loop_start},
                {"loop_end", z.loop_end},
                {"crossfade_ms", z.crossfade_ms},
                {"one_shot", z.one_shot},
                {"reverse", z.reverse},
                {"choke_group", z.choke_group},
                {"rr_group", z.rr_group}};
    // What instruments from packs add is written only where used.
    const SampleZone plain;
    if (z.envelope.has_value()) {
        out["envelope"] = json{{"attack", z.envelope->attack_s},
                               {"hold", z.envelope->hold_s},
                               {"decay", z.envelope->decay_s},
                               {"sustain", z.envelope->sustain},
                               {"release", z.envelope->release_s}};
    }
    if (z.group != plain.group) {
        out["group"] = z.group;
    }
    if (z.off_by != plain.off_by) {
        out["off_by"] = z.off_by;
    }
    if (z.off_release) {
        out["off_release"] = true;
    }
    if (z.sequence_length != plain.sequence_length) {
        out["sequence_length"] = z.sequence_length;
        out["sequence_position"] = z.sequence_position;
    }
    if (z.random_low != plain.random_low || z.random_high != plain.random_high) {
        out["random_low"] = z.random_low;
        out["random_high"] = z.random_high;
    }
    if (z.velocity_track >= 0.0F) {
        out["velocity_track"] = z.velocity_track;
    }
    return out;
}

SampleZone zone_from_json(const nlohmann::json& j) {
    SampleZone z;
    if (!j.is_object()) {
        return z;
    }
    const auto byte = [&j](const char* key, std::uint8_t& out, int high) {
        if (const auto it = j.find(key); it != j.end() && it->is_number()) {
            const double v = it->get<double>();
            if (v >= 0.0 && v <= high) {
                out = static_cast<std::uint8_t>(v);
            }
        }
    };
    const auto frames = [&j](const char* key, std::uint64_t& out) {
        if (const auto it = j.find(key); it != j.end() && it->is_number_unsigned()) {
            out = it->get<std::uint64_t>();
        }
    };
    const auto real = [&j](const char* key, float& out) {
        if (const auto it = j.find(key); it != j.end() && it->is_number()) {
            out = static_cast<float>(std::clamp(it->get<double>(), -1.0e9, 1.0e9));
        }
    };
    const auto flag = [&j](const char* key, bool& out) {
        if (const auto it = j.find(key); it != j.end() && it->is_boolean()) {
            out = it->get<bool>();
        }
    };
    byte("key_low", z.key_low, 127);
    byte("key_high", z.key_high, 127);
    byte("root_key", z.root_key, 127);
    byte("velocity_low", z.velocity_low, 127);
    byte("velocity_high", z.velocity_high, 127);
    flag("key_track", z.key_track);
    real("tune_cents", z.tune_cents);
    real("gain_db", z.gain_db);
    real("pan", z.pan);
    frames("start", z.start);
    frames("end", z.end);
    std::uint8_t loop = 0;
    byte("loop", loop, 2);
    z.loop = static_cast<ZoneLoop>(loop);
    frames("loop_start", z.loop_start);
    frames("loop_end", z.loop_end);
    real("crossfade_ms", z.crossfade_ms);
    flag("one_shot", z.one_shot);
    flag("reverse", z.reverse);
    byte("choke_group", z.choke_group, 255);
    byte("rr_group", z.rr_group, 255);
    const auto whole = [&j](const char* key, auto& out) {
        using T = std::remove_reference_t<decltype(out)>;
        if (const auto it = j.find(key); it != j.end() && it->is_number_unsigned() &&
                                         it->template get<std::uint64_t>() <= std::numeric_limits<T>::max()) {
            out = it->template get<T>();
        }
    };
    if (const auto e = j.find("envelope"); e != j.end() && e->is_object()) {
        ZoneEnvelope env;
        const auto time = [&e](const char* key, float& out) {
            if (const auto it = e->find(key); it != e->end() && it->is_number()) {
                out = static_cast<float>(std::clamp(it->get<double>(), 0.0, 1000.0));
            }
        };
        time("attack", env.attack_s);
        time("hold", env.hold_s);
        time("decay", env.decay_s);
        time("sustain", env.sustain);
        time("release", env.release_s);
        z.envelope = env;
    }
    whole("group", z.group);
    whole("off_by", z.off_by);
    flag("off_release", z.off_release);
    whole("sequence_length", z.sequence_length);
    whole("sequence_position", z.sequence_position);
    real("random_low", z.random_low);
    real("random_high", z.random_high);
    real("velocity_track", z.velocity_track);
    return z;
}

} // namespace baccan::core

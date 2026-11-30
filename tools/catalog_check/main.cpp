// baccan-catalog-check: loads every SFZ program of some sound folders the way the preset player does
// and, with --render, plays each of its presets offline and measures the result. It is how the sound
// catalogue is built and verified (tools/sound_catalog.py, docs/PLAYER.md). Offline only: no audio
// device is opened.
//
//   baccan-catalog-check [--catalog FILE] [--render] [--only TEXT] --work DIR FOLDER...
//
// One JSON object per program is written to standard output, one per line.

#include "audio/player_service.hpp"
#include "audio/track_render.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"
#include "core/sha256.hpp"
#include "core/sound_catalog.hpp"
#include "core/sound_library.hpp"
#include "core/wav_io.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace core = baccan::core;
namespace audio = baccan::audio;
using nlohmann::json;

constexpr std::uint8_t kVelocity = 110;

/// Four keys spread over the zones that answer a hard note.
std::vector<int> test_keys(const std::vector<core::SampleSlotModel>& zones) {
    std::set<int> centres;
    for (const core::SampleSlotModel& s : zones) {
        if (s.zone.velocity_low <= kVelocity && s.zone.velocity_high >= kVelocity) {
            centres.insert((s.zone.key_low + s.zone.key_high) / 2);
        }
    }
    const std::vector<int> all(centres.begin(), centres.end());
    std::vector<int> keys;
    for (std::size_t i = 1; i <= 4 && !all.empty(); ++i) {
        const int key = all[std::min(all.size() - 1, all.size() * i / 5)];
        if (std::ranges::find(keys, key) == keys.end()) {
            keys.push_back(key);
        }
    }
    return keys;
}

/// What the program plays: programs with equal digests are the same instrument.
std::string digest(const std::vector<core::SampleSlotModel>& zones) {
    std::vector<std::string> lines;
    lines.reserve(zones.size());
    for (const core::SampleSlotModel& s : zones) {
        std::ostringstream line;
        line << s.audio_path << ' ' << int(s.zone.key_low) << ' ' << int(s.zone.key_high) << ' '
             << int(s.zone.velocity_low) << ' ' << int(s.zone.velocity_high) << ' ' << int(s.zone.root_key) << ' '
             << s.zone.start << ' ' << s.zone.end;
        lines.push_back(line.str());
    }
    std::ranges::sort(lines);
    std::string all;
    for (const std::string& line : lines) {
        all += line + '\n';
    }
    return core::sha256_hex(all);
}

double decibels(double linear) {
    return linear > 1e-9 ? 20.0 * std::log10(linear) : -180.0;
}

/// Four single notes, then the four together, with the player set to `params`.
json render(const audio::player::Prepared& prepared, const std::vector<std::pair<std::uint32_t, float>>& params,
            const std::vector<int>& keys, const fs::path& work) {
    core::CommandBus bus{core::make_empty_project()};
    audio::player::Prepared copy = prepared;
    copy.params = params;
    const audio::player::Status applied = audio::player::apply(bus, 0, std::move(copy));
    if (applied.state != audio::player::State::Done) {
        return {{"error", applied.message}};
    }
    std::vector<core::MidiNote> notes;
    const auto add = [&notes](int key, double start, double length) {
        core::MidiNote n;
        n.pitch = static_cast<std::uint8_t>(key);
        n.velocity = kVelocity;
        n.start_beat = start;
        n.length_beats = length;
        notes.push_back(n);
    };
    for (std::size_t i = 0; i < keys.size(); ++i) {
        add(keys[i], static_cast<double>(i), 0.9);
        add(keys[i], 4.0, 2.0);
    }
    (void)bus.create_midi_clip(applied.track_id, "check", 0.0, 6.0, std::move(notes));
    // The player alone, so that its stem is the only file.
    std::vector<std::uint32_t> others;
    for (const core::TrackModel& other : bus.model().tracks) {
        if (other.track_id != applied.track_id) {
            others.push_back(other.track_id);
        }
    }
    for (const std::uint32_t id : others) {
        (void)bus.remove_track(id);
    }
    audio::StemOptions options;
    options.format = core::AudioExportFormat::WavFloat32;
    options.tail_beats = 2.0;
    options.include_master = false;
    options.include_groups = false;
    options.include_aux = false;
    fs::remove_all(work);
    const std::vector<fs::path> files = audio::export_stems(bus.model(), work, options);
    if (files.size() != 1) {
        return {{"error", "the render wrote no file"}};
    }
    const auto buffer = core::load_wav_file(files.front());
    if (buffer == nullptr) {
        return {{"error", "the render cannot be read back"}};
    }
    double peak = 0.0;
    double sum = 0.0;
    bool finite = true;
    for (const auto* channel : {&buffer->samples_l, &buffer->samples_r}) {
        for (const float v : *channel) {
            finite = finite && std::isfinite(v);
            peak = std::max(peak, std::abs(static_cast<double>(v)));
            sum += static_cast<double>(v) * static_cast<double>(v);
        }
    }
    const double count = 2.0 * static_cast<double>(std::max<std::size_t>(1, buffer->frame_count()));
    if (!finite) {
        return {{"error", "the render holds values that are not numbers"}};
    }
    return {{"peak_db", decibels(peak)}, {"rms_db", decibels(std::sqrt(sum / count))}};
}

} // namespace

int main(int argc, char** argv) {
    fs::path catalog_file;
    fs::path work;
    std::string only;
    bool rendering = false;
    std::vector<fs::path> folders;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--catalog" && i + 1 < argc) {
            catalog_file = argv[++i];
        } else if (arg == "--work" && i + 1 < argc) {
            work = argv[++i];
        } else if (arg == "--only" && i + 1 < argc) {
            only = argv[++i];
        } else if (arg == "--render") {
            rendering = true;
        } else if (!arg.starts_with("--")) {
            folders.emplace_back(arg);
        } else {
            std::fprintf(stderr, "unknown option %s\n", arg.c_str());
            return 2;
        }
    }
    if (folders.empty() || (rendering && work.empty())) {
        std::fputs("usage: baccan-catalog-check [--catalog FILE] [--render --work DIR] [--only TEXT] FOLDER...\n",
                   stderr);
        return 2;
    }
    core::SoundCatalog catalog;
    if (!catalog_file.empty()) {
        std::ifstream in(catalog_file);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string why;
        auto parsed = core::SoundCatalog::parse(text, &why);
        if (!parsed.has_value()) {
            std::fprintf(stderr, "%s: %s\n", catalog_file.string().c_str(), why.c_str());
            return 1;
        }
        catalog = std::move(*parsed);
    }
    // Every program, whatever a catalogue would hide.
    const core::LibraryScan scan = core::scan_sound_folders(folders, nullptr, core::SoundCatalog{});
    for (const core::LibraryItem& item : scan.items) {
        if (!item.sfz || (!only.empty() && item.path.string().find(only) == std::string::npos)) {
            continue;
        }
        json out{{"path", item.path.string()}};
        audio::player::Prepared prepared;
        std::string error;
        if (!audio::player::prepare({item.path, {}}, prepared, error, nullptr, catalog)) {
            out["ok"] = false;
            out["error"] = error;
        } else {
            out["ok"] = true;
            out["name"] = prepared.sound.instrument_name;
            out["category"] = prepared.sound.category;
            out["version"] = prepared.sound.source_version;
            out["zones"] = prepared.zones.size();
            out["missing"] = prepared.zones_without_audio;
            out["memory_mb"] = static_cast<double>(prepared.memory_bytes) / 1.0e6;
            int low = 127;
            int high = 0;
            for (const core::SampleSlotModel& s : prepared.zones) {
                low = std::min(low, static_cast<int>(s.zone.key_low));
                high = std::max(high, static_cast<int>(s.zone.key_high));
            }
            out["key_low"] = low;
            out["key_high"] = high;
            out["digest"] = digest(prepared.zones);
            if (rendering) {
                const std::vector<int> keys = test_keys(prepared.zones);
                out["keys"] = keys;
                json presets = json::array();
                for (const core::InstrumentPreset& preset : prepared.sound.presets) {
                    json measured = render(prepared, preset.params, keys, work);
                    measured["name"] = preset.name;
                    presets.push_back(std::move(measured));
                }
                out["presets"] = std::move(presets);
            }
        }
        std::cout << out.dump(-1, ' ', false, json::error_handler_t::replace) << std::endl;
    }
    return 0;
}

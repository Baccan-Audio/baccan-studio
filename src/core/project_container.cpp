#include "core/utf8.hpp"
#include "core/asset_cache.hpp"
#include "core/project_io.hpp"
#include "core/wav_io.hpp"
#include "core/zip_archive.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <string_view>
#include <vector>

namespace baccan::core {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string sanitize_stem(const std::string& stem) {
    std::string out;
    for (const char c : stem) {
        const auto u = static_cast<unsigned char>(c);
        out.push_back((std::isalnum(u) != 0 || c == '-' || c == '_' || c == ' ' || c == '.' || u >= 0x80U) ? c : '_');
    }
    if (!is_valid_utf8(out)) {
        for (char& c : out) {
            if (static_cast<unsigned char>(c) >= 0x80U) {
                c = '_'; // the entry name goes into project.json
            }
        }
    }
    truncate_utf8(out, 60);
    return out.empty() ? std::string("audio") : out;
}

/// True if the file starts like a container or stream that holds audio. Used for sources this build
/// could not decode, so that a project naming any other file never gets it copied into a save.
bool looks_like_audio(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::array<char, 16> head{};
    in.read(head.data(), head.size());
    if (in.gcount() < 12) {
        return false;
    }
    const std::string_view h(head.data(), static_cast<std::size_t>(in.gcount()));
    const auto at = [&h](std::size_t pos, std::string_view tag) { return h.substr(pos, tag.size()) == tag; };
    const auto first = static_cast<unsigned char>(h[0]);
    const auto second = static_cast<unsigned char>(h[1]);
    return ((at(0, "RIFF") || at(0, "RF64")) && (at(8, "WAVE") || at(8, "AVI "))) ||
           (at(0, "FORM") && (at(8, "AIFF") || at(8, "AIFC"))) || at(0, "fLaC") || at(0, "OggS") ||
           at(0, "ID3") || at(0, "caff") || at(4, "ftyp") || at(0, "\x1A\x45\xDF\xA3") ||
           at(0, "\x30\x26\xB2\x75") || (first == 0xFFU && (second & 0xE0U) == 0xE0U);
}

struct EmbeddedSource {
    std::string entry;                                  ///< "audio/003-kick.wav"
    fs::path file;                                      ///< file to copy (empty for RAM-only clips)
    std::shared_ptr<const AudioClipBuffer> buffer;      ///< RAM-only clip: written as WAV
};

} // namespace

bool save_project_container(const ProjectModel& project, const fs::path& file_path,
                            std::string* error_out) {
    const auto fail = [&](const std::string& message) {
        if (error_out != nullptr) {
            *error_out = message;
        }
        return false;
    };

    std::vector<EmbeddedSource> sources;
    std::map<std::string, std::string> entry_by_key; // dedupe: same source file / buffer → one entry
    const AudioPathMapper mapper = [&](const ClipModel& clp) -> std::string {
        std::error_code ec;
        std::string key;
        fs::path file;
        fs::path candidate(clp.audio_path);
        if (candidate.is_relative() && !project.source_dir.empty() && !candidate.empty()) {
            candidate = project.source_dir / candidate; // relative to the folder it was loaded from
        }
        if (!candidate.empty() && fs::is_regular_file(candidate, ec) &&
            (clp.audio_buffer != nullptr || looks_like_audio(candidate))) {
            file = fs::weakly_canonical(candidate, ec);
            key = "f:" + file.string();
        } else if (clp.audio_buffer != nullptr && clp.audio_buffer->frame_count() > 0) {
            char ptr[32];
            std::snprintf(ptr, sizeof ptr, "%p", static_cast<const void*>(clp.audio_buffer.get()));
            key = std::string("b:") + ptr;
        } else {
            return clp.audio_path; // nothing to embed (missing file): keep the reference
        }
        if (const auto it = entry_by_key.find(key); it != entry_by_key.end()) {
            return it->second;
        }
        std::string idx = std::to_string(sources.size() + 1);
        if (idx.size() < 3) {
            idx.insert(0, 3 - idx.size(), '0');
        }
        std::string stem = file.empty() ? (clp.name.empty() ? std::string("clip") : clp.name)
                                        : file.stem().string();
        std::string ext = file.empty() ? std::string(".wav") : file.extension().string();
        EmbeddedSource src;
        src.entry = std::string("audio/") + idx + "-" + sanitize_stem(stem) + ext;
        src.file = file;
        src.buffer = file.empty() ? clp.audio_buffer : nullptr;
        entry_by_key.emplace(key, src.entry);
        sources.push_back(std::move(src));
        return sources.back().entry;
    };
    const std::string text = project_to_json_string(project, mapper);

    ZipWriter zip;
    if (!zip.open(file_path)) {
        return fail(zip.error());
    }
    if (!zip.add_data("project.json", text, /*deflate=*/true)) {
        return fail(zip.error());
    }
    std::vector<fs::path> temp_files;
    bool ok = true;
    for (const EmbeddedSource& src : sources) {
        fs::path from = src.file;
        if (from.empty()) {
            // RAM-only clip (generated or recorded without a file): store it as a float WAV.
            std::error_code ec;
            const fs::path dir = cache_root() / "tmp";
            fs::create_directories(dir, ec);
            from = dir / ("embed-" + std::to_string(temp_files.size()) + "-" +
                          std::to_string(reinterpret_cast<std::uintptr_t>(src.buffer.get())) + ".wav");
            if (!write_wav_file(from, src.buffer->samples_l.data(), src.buffer->samples_r.data(),
                                src.buffer->frame_count(), src.buffer->sample_rate,
                                WavBitDepth::Float32)) {
                ok = false;
                break;
            }
            temp_files.push_back(from);
        }
        if (!zip.add_file(src.entry, from)) {
            ok = false;
            break;
        }
    }
    for (const fs::path& t : temp_files) {
        std::error_code ec;
        fs::remove(t, ec);
    }
    if (!ok) {
        const std::string msg = zip.error();
        zip.abort();
        return fail(msg.empty() ? "Cannot embed the audio files" : msg);
    }
    if (!zip.close()) {
        return fail(zip.error());
    }
    return true;
}

std::optional<ProjectModel> load_project_container(const fs::path& file_path,
                                                   std::string* error_out) {
    const auto fail = [&](const std::string& message) -> std::optional<ProjectModel> {
        if (error_out != nullptr) {
            *error_out = message;
        }
        return std::nullopt;
    };
    ZipReader zip;
    if (!zip.open(file_path)) {
        return fail(zip.error());
    }
    const ZipReader::Entry* manifest = zip.find("project.json");
    if (manifest == nullptr) {
        return fail("Not a Baccan project (no project.json inside)");
    }
    std::string text;
    if (!zip.read(*manifest, text, 256ULL << 20)) {
        return fail(zip.error());
    }
    json doc = json::parse(text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        return fail("Invalid JSON syntax");
    }
    // Extract the embedded audio (content-addressed cache) and point the clips at the files.
    std::map<std::string, std::string> extracted;
    std::string problem;
    // Rewrites an embedded "audio/..." reference of a clip or a pad sample to the extracted file.
    const auto extract_ref = [&](json& holder) {
        if (!holder.is_object() || !holder.contains("audio_path") || !holder["audio_path"].is_string()) {
            return;
        }
        const std::string name = holder["audio_path"].get<std::string>();
        if (name.rfind("audio/", 0) != 0) {
            return; // a plain path (missing source at save time): leave it as is
        }
        auto it = extracted.find(name);
        if (it == extracted.end()) {
            const ZipReader::Entry* entry = zip.find(name);
            fs::path out;
            std::string why;
            if (entry != nullptr) {
                out = extract_asset(zip, *entry, &why);
            }
            if (out.empty() && problem.empty()) {
                problem = entry == nullptr ? "Missing audio inside the project: " + name
                          : why.empty()    ? zip.error()
                                           : why;
            }
            it = extracted.emplace(name, out.string()).first;
        }
        if (!it->second.empty()) {
            holder["audio_path"] = it->second;
        }
    };
    for (const char* key : {"tracks", "aux_tracks"}) {
        if (!doc.contains(key) || !doc[key].is_array()) {
            continue;
        }
        for (json& trk : doc[key]) {
            if (!trk.is_object()) {
                continue;
            }
            // A frozen track holds its rendered audio in "frozen_clips": it is embedded like any
            // other and must come back, or the next save would drop it.
            for (const char* clips_key : {"clips", "frozen_clips"}) {
                if (trk.contains(clips_key) && trk[clips_key].is_array()) {
                    for (json& clp : trk[clips_key]) {
                        extract_ref(clp);
                    }
                }
            }
            if (trk.contains("instrument") && trk["instrument"].is_object() &&
                trk["instrument"].contains("samples") && trk["instrument"]["samples"].is_array()) {
                for (json& sample : trk["instrument"]["samples"]) {
                    extract_ref(sample);
                }
            }
        }
    }
    if (!problem.empty()) {
        return fail(problem);
    }
    return project_from_json_string(doc.dump(), {}, error_out);
}

} // namespace baccan::core

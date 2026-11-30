#include "ai/mcp_drums.hpp"

#include "audio/devices/device.hpp"
#include "core/sample_processing.hpp"
#include "core/sampler_zones.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <utility>
#include <string_view>
#include <system_error>

namespace baccan::ai {

using json = nlohmann::json;

namespace {

/// A drum machine used only to ask for pad names and keys.
const audio::AudioDevice* drum_prototype() {
    static const std::unique_ptr<audio::AudioDevice> proto =
        audio::create_builtin_device(core::kDrumMachineId);
    return proto.get();
}

/// "Closed Hat", "closed_hat" and "closed-hat" all become "closedhat".
std::string squash(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u) != 0) {
            out.push_back(static_cast<char>(std::tolower(u)));
        }
    }
    return out;
}

/// A pad given as its index (0..15), its MIDI note (36..51) or its name.
std::optional<std::uint32_t> parse_pad(const json& value) {
    const audio::AudioDevice* drums = drum_prototype();
    if (drums == nullptr) {
        return std::nullopt;
    }
    const std::uint32_t pads = drums->sample_slot_count();
    const auto from_number = [&](long long n) -> std::optional<std::uint32_t> {
        if (n >= 0 && n < static_cast<long long>(pads)) {
            return static_cast<std::uint32_t>(n);
        }
        for (std::uint32_t pad = 0; pad < pads; ++pad) {
            if (n == drums->sample_slot_key(pad)) {
                return pad;
            }
        }
        return std::nullopt;
    };
    if (value.is_number_integer()) {
        return from_number(value.get<long long>());
    }
    if (!value.is_string()) {
        return std::nullopt;
    }
    const std::string text = value.get<std::string>();
    long long number = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (!text.empty() && ec == std::errc{} && end == text.data() + text.size()) {
        return from_number(number);
    }
    const std::string wanted = squash(text);
    for (std::uint32_t pad = 0; pad < pads; ++pad) {
        if (squash(drums->sample_slot_name(pad)) == wanted) {
            return pad;
        }
    }
    return std::nullopt;
}

json sample_json(const core::SampleSlotModel& sample) {
    json out{
        {"file_name", sample.name},
        {"audio_path", sample.audio_path},
        {"missing", sample.missing()},
        {"credit",
         {{"author", sample.credit.author},
          {"source", sample.credit.source},
          {"licence", sample.credit.licence}}},
        {"processing",
         {{"remove_dc", sample.processing.remove_dc},
          {"trim_silence", sample.processing.trim_silence},
          {"normalize", sample.processing.normalize},
          {"fade", sample.processing.fade}}},
    };
    if (sample.buffer != nullptr) {
        const auto frames = sample.buffer->frame_count();
        out["frames"] = frames;
        out["sample_rate"] = sample.buffer->sample_rate;
        out["duration_s"] = static_cast<double>(frames) /
                            std::max(1.0, static_cast<double>(sample.buffer->sample_rate));
    }
    return out;
}

json pad_json(const core::DeviceInstanceModel& device, std::uint32_t pad) {
    const audio::AudioDevice* drums = drum_prototype();
    json out{
        {"pad", pad},
        {"name", drums->sample_slot_name(pad)},
        {"midi_note", drums->sample_slot_key(pad)},
        {"sample", nullptr},
    };
    if (const core::SampleSlotModel* sample = device.find_sample(pad)) {
        out["sample"] = sample_json(*sample);
    }
    // The playback parameters of this pad, for plugin_set_param.
    json params = json::array();
    for (std::uint32_t i = 0; i < drums->param_count(); ++i) {
        const audio::ParamInfo info = drums->param_info(i);
        if (info.sample_slot == static_cast<int>(pad)) {
            params.push_back({{"param_id", info.id}, {"name", info.name}});
        }
    }
    out["sample_params"] = std::move(params);
    return out;
}

DrumToolResult fail(std::string why) {
    return {json{{"ok", false}, {"error", std::move(why)}}, true};
}

} // namespace

void append_drum_tools(json& tools) {
    const json integer{{"type", "integer"}};
    const json boolean{{"type", "boolean"}};
    const json pad{{"description",
                    "Pad index 0-15, MIDI note 36-51, or pad name such as \"kick\" or \"closed_hat\""}};
    tools.push_back(json{
        {"name", "drums_update_pad"},
        {"description",
         "Changes the clean-up (trim_silence, normalize, remove_dc, fade) or the credits (author, source, licence) "
         "of the sample a pad already holds. One undo step."},
        {"inputSchema",
         {{"type", "object"},
          {"required", json::array({"track_id", "pad"})},
          {"properties",
           {{"track_id", {{"type", "integer"}}},
            {"pad", pad},
            {"trim_silence", {{"type", "boolean"}}},
            {"normalize", {{"type", "boolean"}}},
            {"remove_dc", {{"type", "boolean"}}},
            {"fade", {{"type", "boolean"}}},
            {"author", {{"type", "string"}}},
            {"source", {{"type", "string"}}},
            {"licence", {{"type", "string"}}}}}}},
    });
    tools.push_back(json{
        {"name", "drums_set_pad_sample"},
        {"description",
         "Loads an audio file into one pad of the Baccan Drum Machine on a track: the pad then plays "
         "the file instead of its synth voice. One undo step. The file is saved inside the .baccan "
         "project. Optional clean-up (non-destructive): remove_dc, trim_silence, normalize (-1 dBFS "
         "peak), fade (0.5 ms in, 5 ms out). Shape the playback with plugin_set_param on the pad's "
         "Sample Gain / Tune / Start / Decay. See baccan://drums/pads."},
        {"inputSchema",
         {{"type", "object"},
          {"required", json::array({"track_id", "pad", "audio_path"})},
          {"properties",
           {{"track_id", integer},
            {"pad", pad},
            {"audio_path", {{"type", "string"}, {"description", "Absolute path of the audio file"}}},
            {"remove_dc", boolean},
            {"trim_silence", boolean},
            {"normalize", boolean},
            {"fade", boolean},
            {"author", {{"type", "string"}, {"description", "Who made the sound"}}},
            {"source", {{"type", "string"}, {"description", "Where it comes from: URL or collection"}}},
            {"licence", {{"type", "string"}}}}}}},
    });
    tools.push_back(json{
        {"name", "drums_clear_pad_sample"},
        {"description",
         "Removes the sample from a drum machine pad, so that its synth voice plays again. One undo "
         "step."},
        {"inputSchema",
         {{"type", "object"},
          {"required", json::array({"track_id", "pad"})},
          {"properties", {{"track_id", integer}, {"pad", pad}}}}},
    });
}

std::optional<DrumToolResult> handle_drum_tool(const std::string& tool_name, const json& args,
                                               core::CommandBus& bus) {
    const bool set = tool_name == "drums_set_pad_sample";
    const bool update = tool_name == "drums_update_pad";
    if (!set && !update && tool_name != "drums_clear_pad_sample") {
        return std::nullopt;
    }
    if (!args.is_object() || !args.contains("track_id") || !args["track_id"].is_number_unsigned()) {
        return fail("track_id is required");
    }
    const auto track_id = args["track_id"].get<std::uint32_t>();
    const core::TrackModel* track = bus.model().find_track(track_id);
    if (track == nullptr) {
        return fail("No such track");
    }
    if (!track->instrument.has_value() || !core::has_drum_sample_slots(*track->instrument)) {
        return fail("The track's instrument is not the Baccan Drum Machine (baccan.drums)");
    }
    if (track->frozen) {
        return fail("The track is frozen: unfreeze it first");
    }
    const auto pad = args.contains("pad") ? parse_pad(args["pad"]) : std::nullopt;
    if (!pad.has_value()) {
        std::string names;
        if (const audio::AudioDevice* drums = drum_prototype()) {
            for (std::uint32_t i = 0; i < drums->sample_slot_count(); ++i) {
                names += (names.empty() ? "" : ", ") + std::string(drums->sample_slot_name(i));
            }
        }
        return fail("pad must be a pad index 0-15, a MIDI note 36-51 or a pad name: " + names);
    }

    if (update) { // the loaded sample's clean-up and credits, without reading the file again
        const core::SampleSlotModel* held = track->instrument->find_sample(*pad);
        if (held == nullptr || held->missing()) {
            return fail("That pad holds no sample");
        }
        core::SampleSlotModel next = *held;
        bool any = false;
        for (const auto& [key, flag] : {std::pair{"trim_silence", &next.processing.trim_silence},
                                        std::pair{"normalize", &next.processing.normalize},
                                        std::pair{"remove_dc", &next.processing.remove_dc},
                                        std::pair{"fade", &next.processing.fade}}) {
            if (args.contains(key)) {
                if (!args[key].is_boolean()) {
                    return fail(std::string(key) + " must be true or false");
                }
                *flag = args[key].get<bool>();
                any = true;
            }
        }
        core::SampleCredit credit = next.credit;
        bool credited = false;
        for (const auto& [key, field] : {std::pair{"author", &credit.author}, std::pair{"source", &credit.source},
                                         std::pair{"licence", &credit.licence}}) {
            if (args.contains(key) && args[key].is_string()) {
                *field = args[key].get<std::string>();
                credited = true;
            }
        }
        if (!any && !credited) {
            return fail("give trim_silence, normalize, remove_dc, fade, author, source or licence");
        }
        if (any) {
            next.buffer = core::process_sample(next.source, next.processing);
            next.credit = credit;
            if (!bus.set_sample_slot(track_id, std::move(next))) {
                return fail("The sample could not be changed");
            }
        } else if (!bus.set_sample_credits(track_id, {*pad}, credit)) {
            return fail("The credits are the same already");
        }
    } else if (!set) {
        if (!bus.clear_sample_slot(track_id, *pad)) {
            return fail("That pad holds no sample");
        }
    } else {
        if (!args.contains("audio_path") || !args["audio_path"].is_string() ||
            args["audio_path"].get<std::string>().empty()) {
            return fail("audio_path is required");
        }
        std::error_code ec;
        const std::filesystem::path given(args["audio_path"].get<std::string>());
        std::filesystem::path file = std::filesystem::absolute(given, ec);
        if (ec) {
            file = given;
        }
        core::SampleProcessing processing;
        const auto flag = [&args](const char* key) {
            return args.contains(key) && args[key].is_boolean() && args[key].get<bool>();
        };
        processing.remove_dc = flag("remove_dc");
        processing.trim_silence = flag("trim_silence");
        processing.normalize = flag("normalize");
        processing.fade = flag("fade");
        core::SampleSlotModel sample = core::make_sample_slot(*pad, file, processing);
        const auto text = [&args](const char* key) {
            return args.contains(key) && args[key].is_string() ? args[key].get<std::string>() : std::string{};
        };
        core::overlay_credit(sample.credit, {text("author"), text("source"), text("licence")});
        if (sample.missing()) {
            return fail("Cannot read audio from " + file.string());
        }
        if (!bus.set_sample_slot(track_id, std::move(sample))) {
            return fail("The sample could not be assigned");
        }
    }
    const core::TrackModel* after = bus.model().find_track(track_id);
    return DrumToolResult{
        json{{"ok", true}, {"track_id", track_id}, {"pad", pad_json(*after->instrument, *pad)}}, false};
}

json build_resource_drum_pads(const core::ProjectModel& project) {
    json machines = json::array();
    const audio::AudioDevice* drums = drum_prototype();
    for (const core::TrackModel& track : project.tracks) {
        if (drums == nullptr || !track.instrument.has_value() ||
            !core::has_drum_sample_slots(*track.instrument)) {
            continue;
        }
        json pads = json::array();
        for (std::uint32_t pad = 0; pad < drums->sample_slot_count(); ++pad) {
            pads.push_back(pad_json(*track.instrument, pad));
        }
        machines.push_back({
            {"track_id", track.track_id},
            {"track_name", track.name},
            {"instance_id", track.instrument->instance_id},
            {"frozen", track.frozen},
            {"pads", std::move(pads)},
        });
    }
    return json{{"drum_machines", std::move(machines)}};
}

} // namespace baccan::ai

// MCP tools refuse what they would otherwise have accepted in silence: unknown plugin ids, normalized
// values outside 0..1 (Hz or dB sent by mistake), and limited physical values are reported.

#include "ai/mcp_server.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <string>

using Catch::Approx;
using nlohmann::json;

namespace {

struct Session {
    baccan::audio::AudioEngine engine;
    baccan::core::CommandBus bus{baccan::core::make_empty_project()};
    baccan::ai::McpServer mcp{bus, engine};
    std::uint32_t track = 0;
    std::uint32_t aux = 0;

    Session() {
        bus.set_change_listener([this](const baccan::core::ProjectModel& p) { engine.sync_from_project(p); });
        track = bus.create_track(baccan::core::TrackCategory::Instrument, "Keys");
        aux = bus.create_track(baccan::core::TrackCategory::Aux, "Verb");
        engine.sync_from_project(bus.model());
    }

    /// The whole `result`: `isError` and `structuredContent`.
    json call(const std::string& tool, const json& args) {
        const json req{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
                       {"params", {{"name", tool}, {"arguments", args}}}};
        return json::parse(mcp.handle_jsonrpc_message(req.dump()))["result"];
    }

    /// Expects a refusal that changes nothing; returns the error text.
    std::string refused(const std::string& tool, const json& args) {
        const baccan::core::ProjectModel before = bus.model();
        const auto undo = bus.undo_count();
        const json r = call(tool, args);
        INFO(tool << " " << args.dump() << " -> " << r.dump());
        CHECK(r["isError"].get<bool>());
        CHECK(bus.model() == before);
        CHECK(bus.undo_count() == undo);
        return r["structuredContent"].value("error", std::string{});
    }

    const baccan::core::TrackModel& keys() const { return *bus.model().find_track(track); }
};

bool says(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

} // namespace

TEST_CASE("MCP plugin_load refuses a plugin that does not exist", "[mcp][strict]") {
    Session s;
    const json insert{{"track_id", s.track}, {"slot_role", "insert_fx"}, {"slot_index", 0}};
    json args = insert;
    args["plugin_id"] = "totally.made.up";
    CHECK(says(s.refused("plugin_load", args), "baccan://plugins/catalog"));
    CHECK_FALSE(s.keys().inserts[0].has_value());
    CHECK(says(s.refused("plugin_load", insert), "plugin_id is required")); // missing is not "remove"
    args = {{"track_id", s.track}, {"slot_role", "instrument"}, {"plugin_id", "baccan.nothing"}};
    s.refused("plugin_load", args);

    // current and old built-in ids load; an empty id empties the slot
    for (const char* id : {"baccan.delay", "builtin.reverb"}) {
        args = insert;
        args["plugin_id"] = id;
        args["replace"] = true; // the second one takes the first one's slot
        CHECK_FALSE(s.call("plugin_load", args)["isError"].get<bool>());
        REQUIRE(s.keys().inserts[0].has_value());
        CHECK(s.keys().inserts[0]->plugin_id == id);
    }
    args["plugin_id"] = "";
    CHECK_FALSE(s.call("plugin_load", args)["isError"].get<bool>());
    CHECK_FALSE(s.keys().inserts[0].has_value());
}

TEST_CASE("MCP parameter tools refuse values outside 0..1", "[mcp][strict]") {
    Session s;
    const std::uint32_t instance = s.keys().instrument->instance_id;
    const auto one = [&](const json& value) {
        return json{{"instance_id", instance}, {"param_name", "cutoff"}, {"normalized_value", value}};
    };
    CHECK(says(s.refused("plugin_set_param", one(800)), "800 is outside 0..1"));
    CHECK(says(s.refused("plugin_set_param", one(-0.1)), "outside 0..1"));
    CHECK(says(s.refused("plugin_set_param", one("0.5")), "must be a number"));
    s.refused("plugin_set_param", {{"instance_id", instance}, {"param_name", "cutoff"}}); // no value is not 0
    CHECK_FALSE(s.call("plugin_set_param", one(1.0000001))["isError"].get<bool>()); // rounding noise
    const json ok = s.call("plugin_set_param", one(0.25));
    CHECK_FALSE(ok["isError"].get<bool>());
    CHECK(ok["structuredContent"]["normalized_value"].get<float>() == Approx(0.25F));

    // a batch is all or nothing, in both of its forms
    s.refused("plugin_set_params_batch",
              {{"instance_id", instance}, {"params", {{"cutoff", 0.5}, {"resonance", 3.0}}}});
    s.refused("plugin_set_params_batch",
              {{"instance_id", instance},
               {"params", json::array({{{"param_name", "cutoff"}, {"normalized_value", 0.5}},
                                       {{"param_name", "resonance"}, {"normalized_value", -1}}})}});
    CHECK_FALSE(s.call("plugin_set_params_batch",
                       {{"instance_id", instance}, {"params", {{"cutoff", 0.5}, {"resonance", 0.1}}}})["isError"]
                    .get<bool>());
}

TEST_CASE("MCP automation values are normalized, documented and refused outside the range", "[mcp][strict]") {
    Session s;
    const auto lane = [&](const json& points) {
        return json{{"track_id", s.track}, {"target", "gain_db"}, {"points", points}};
    };
    // a fade written in dB used to become silence at both ends
    const std::string why = s.refused(
        "automation_set_lane", lane(json::array({{{"beat", 12}, {"value", 0}}, {{"beat", 16}, {"value", -60}}})));
    CHECK(says(why, "points[1].value -60"));
    CHECK(says(why, "0.909 = 0 dB"));
    s.refused("automation_set_lane", lane(json::array({{{"beat", 0}}}))); // no value is not 0.5
    CHECK(s.keys().automation_lanes.empty());
    CHECK_FALSE(s.call("automation_set_lane",
                       lane(json::array({{{"beat", 12}, {"value", 60.0 / 66.0}}, {{"beat", 16}, {"value", 0}}})))
                    ["isError"].get<bool>());
    REQUIRE(s.keys().automation_lanes.size() == 1);
    CHECK(baccan::core::automation_norm_to_gain_db(s.keys().automation_lanes[0].points[0].value) ==
          Approx(0.0F).margin(0.01F));

    const json tools = json::parse(s.mcp.handle_jsonrpc_message(R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})"));
    int documented = 0;
    for (const auto& tool : tools["result"]["tools"]) {
        if (tool["name"] == "automation_set_lane") {
            CHECK(says(tool.dump(), "0.909 = 0 dB"));
            CHECK(says(tool.dump(), "send_gain"));
            ++documented;
        }
        if (tool["name"] == "plugin_set_param") {
            CHECK(says(tool.dump(), "not Hz, dB or seconds"));
            ++documented;
        }
    }
    CHECK(documented == 2);
}

TEST_CASE("MCP strip and send values outside their range are limited and reported", "[mcp][strict]") {
    Session s;
    const json strip = s.call("mixer_set_strip", {{"track_id", s.track}, {"gain_db", 20}, {"pan", -3}});
    CHECK_FALSE(strip["isError"].get<bool>());
    CHECK(strip["structuredContent"]["gain_db"].get<float>() == 6.0F);
    CHECK(strip["structuredContent"]["pan"].get<float>() == -1.0F);
    REQUIRE(strip["structuredContent"]["clamped"].size() == 2);
    CHECK(strip["structuredContent"]["clamped"][0]["requested"].get<float>() == 20.0F);
    CHECK(s.keys().strip.gain_db == 6.0F);
    const json fine = s.call("mixer_set_strip", {{"track_id", s.track}, {"gain_db", -4}});
    CHECK_FALSE(fine["structuredContent"].contains("clamped"));

    const json send = s.call("send_set_routing",
                             {{"source_track_id", s.track}, {"aux_track_id", s.aux}, {"gain_db", -90}});
    CHECK_FALSE(send["isError"].get<bool>());
    CHECK(send["structuredContent"]["gain_db"].get<float>() == -60.0F);
    CHECK(send["structuredContent"]["clamped"][0]["argument"] == "gain_db");
}

TEST_CASE("MCP clip_create_midi takes only notes that say what they are", "[mcp][strict]") {
    Session s;
    const auto clip = [&](const json& notes) {
        return json{{"track_id", s.track}, {"start_beat", 0.0}, {"length_beats", 4.0}, {"notes_array", notes}};
    };
    const json good{{"pitch", 60}, {"start_beat", 0.0}, {"length_beats", 1.0}};
    const auto bad = [&](json note) { return clip(json::array({good, std::move(note)})); };
    // what assistants really sent: another key for the pitch, velocity as a fraction, bare numbers
    CHECK(says(s.refused("clip_create_midi", bad({{"note", 36}, {"start_beat", 1}, {"length_beats", 1}})),
               "notes_array[1] has an unknown field \"note\""));
    CHECK(says(s.refused("clip_create_midi",
                         bad({{"pitch", 36}, {"velocity", 0.8}, {"start_beat", 1}, {"length_beats", 1}})),
               "velocity 0.8"));
    CHECK(says(s.refused("clip_create_midi", clip(json::array({good, 142, 15.5}))), "notes_array[1] is 142"));
    CHECK(says(s.refused("clip_create_midi", bad({{"start_beat", 1}, {"length_beats", 1}})), "has no pitch"));
    CHECK(says(s.refused("clip_create_midi", bad({{"pitch", 60}, {"length_beats", 1}})), "has no start_beat"));
    CHECK(says(s.refused("clip_create_midi", bad({{"pitch", 60}, {"start_beat", 1}})), "has no length_beats"));
    s.refused("clip_create_midi", bad({{"pitch", 128}, {"start_beat", 1}, {"length_beats", 1}}));
    s.refused("clip_create_midi", bad({{"pitch", 60.5}, {"start_beat", 1}, {"length_beats", 1}}));
    s.refused("clip_create_midi", bad({{"pitch", "C4"}, {"start_beat", 1}, {"length_beats", 1}}));
    s.refused("clip_create_midi", bad({{"pitch", 60}, {"start_beat", -1}, {"length_beats", 1}}));
    s.refused("clip_create_midi", bad({{"pitch", 60}, {"start_beat", 1}, {"length_beats", 0}}));
    s.refused("clip_create_midi", bad({{"pitch", 60}, {"velocity", 0}, {"start_beat", 1}, {"length_beats", 1}}));
    s.refused("clip_create_midi", {{"track_id", s.track}, {"start_beat", 0.0}, {"length_beats", 4.0}});
    CHECK(says(s.refused("clip_create_midi",
                         {{"track_id", s.track}, {"start_beat", 0.0}, {"length_beats", 4.0}, {"notes", json::array()}}),
               "notes_array"));
    CHECK(s.keys().clips.empty());
    // a clip on a track that cannot hold it says why
    json aux = clip(json::array({good}));
    aux["track_id"] = s.aux;
    CHECK(says(s.refused("clip_create_midi", aux), "instrument tracks"));

    // an empty list is an empty clip; a note as the track resource reports it is accepted
    CHECK_FALSE(s.call("clip_create_midi", clip(json::array()))["isError"].get<bool>());
    const json made = s.call("clip_create_midi",
                             clip(json::array({{{"note_id", 9}, {"pitch", 60.0}, {"velocity", 1}, {"start_beat", 1},
                                                {"length_beats", 0.01}, {"bend_end", 2}}})));
    CHECK_FALSE(made["isError"].get<bool>());
    CHECK(made["structuredContent"]["note_count"] == 1);
    CHECK(made["structuredContent"]["clamped"][0]["applied"].get<double>() == 0.05);
    REQUIRE(s.keys().clips.size() == 2);
    CHECK(s.keys().clips[1].notes[0].velocity == 1);
}

TEST_CASE("MCP track_set_color takes #RRGGBB and refuses a transparent colour", "[mcp][strict]") {
    Session s;
    const auto set = [&](const char* key, const json& value) {
        return s.call("track_set_color", {{"track_id", s.track}, {key, value}});
    };
    CHECK_FALSE(set("color_hex", "#FF0000")["isError"].get<bool>());
    CHECK(s.keys().color_rgba == 0xFF0000FFU);
    CHECK_FALSE(set("color_hex", "2060f080")["isError"].get<bool>());
    CHECK(s.keys().color_rgba == 0x2060F080U);
    CHECK_FALSE(set("color_rgba", 0x336699FFU)["isError"].get<bool>());
    CHECK(s.keys().color_rgba == 0x336699FFU);
    CHECK_FALSE(set("color_rgba", 0x336699FFU)["isError"].get<bool>()); // unchanged is not a failure
    // what assistants really sent: 0xRRGGBB (red) and 0
    for (const std::uint32_t value : {0xFF0000U, 0U}) {
        CHECK(says(s.refused("track_set_color", {{"track_id", s.track}, {"color_rgba", value}}), "#RRGGBB"));
    }
    s.refused("track_set_color", {{"track_id", s.track}, {"color_rgba", -1}});
    s.refused("track_set_color", {{"track_id", s.track}, {"color_rgba", 0x1FFFFFFFFULL}});
    s.refused("track_set_color", {{"track_id", s.track}, {"color_hex", "red"}});
    s.refused("track_set_color", {{"track_id", s.track}, {"color_hex", "#12345"}});
    s.refused("track_set_color", {{"track_id", s.track}});
    s.refused("track_set_color", {{"track_id", s.track}, {"color_hex", "#FF0000"}, {"color_rgba", 0x336699FFU}});
    CHECK(says(s.refused("track_set_color", {{"track_id", 999}, {"color_hex", "#FF0000"}}), "no track 999"));
}

TEST_CASE("MCP plugin_load says which ids exist and why a slot refused", "[mcp][strict]") {
    Session s;
    const std::string why = s.refused(
        "plugin_load",
        {{"track_id", s.track}, {"slot_role", "insert_fx"}, {"slot_index", 0}, {"plugin_id", "baccan.delay_fx"}});
    CHECK(says(why, "baccan.delay,"));
    CHECK_FALSE(says(why, "baccan.drums")); // an instrument is not offered for an effect slot
    const json instruments =
        s.call("plugin_load", {{"track_id", s.track}, {"slot_role", "instrument"}, {"plugin_id", "nope"}});
    CHECK(says(instruments["structuredContent"]["valid_plugin_ids"].dump(), "baccan.drums"));

    CHECK(says(s.refused("plugin_load",
                         {{"track_id", s.aux}, {"slot_role", "instrument"}, {"plugin_id", "baccan.delay"}}),
               "no instrument slot"));
    CHECK(says(s.refused("plugin_load", {{"track_id", s.track}, {"slot_role", "insert_fx"}, {"slot_index", 7},
                                         {"plugin_id", "baccan.delay"}}),
               "slot_index must be"));
    CHECK(says(s.refused("plugin_load", {{"track_id", 999}, {"slot_role", "insert_fx"}, {"plugin_id", "baccan.delay"}}),
               "no track 999"));
    CHECK(says(s.refused("plugin_load", {{"track_id", s.track}, {"slot_role", "insert"}, {"plugin_id", "baccan.delay"}}),
               "slot_role must be"));
}

TEST_CASE("MCP automation_set_lane does nothing in silence", "[mcp][strict]") {
    Session s;
    const json points = json::array({{{"beat", 0}, {"value", 0.5}}});
    CHECK(says(s.refused("automation_set_lane", {{"track_id", s.track}, {"target", "gain_db"}, {"point", points}}),
               "unknown argument \"point\""));
    CHECK(says(s.refused("automation_set_lane", {{"track_id", s.track}, {"target", "gain_db"}}), "points is required"));
    CHECK(says(s.refused("automation_set_lane", {{"track_id", s.track}, {"target", "volume"}, {"points", points}}),
               "target must be"));
    s.refused("automation_set_lane",
              {{"track_id", s.track}, {"target", "gain_db"}, {"points", json::array({{{"value", 0.5}}})}});
    s.refused("automation_set_lane", {{"track_id", s.track}, {"target", "gain_db"},
                                      {"points", json::array({{{"time", 0}, {"beat", 0}, {"value", 0.5}}})}});
    CHECK(says(s.refused("automation_set_lane", {{"track_id", 999}, {"target", "gain_db"}, {"points", points}}),
               "no track 999"));
    CHECK(s.keys().automation_lanes.empty());
    CHECK_FALSE(s.call("automation_set_lane", {{"track_id", s.track}, {"target", "gain_db"}, {"points", points}})
                    ["isError"].get<bool>());
    CHECK(s.keys().automation_lanes.size() == 1);
}

TEST_CASE("MCP clip_split says why it cut nothing", "[mcp][strict]") {
    Session s;
    const json notes = json::array({{{"pitch", 60}, {"start_beat", 0}, {"length_beats", 1}}});
    const json made = s.call("clip_create_midi", {{"track_id", s.track}, {"start_beat", 8}, {"length_beats", 8},
                                                  {"notes_array", notes}})["structuredContent"];
    const std::uint32_t clip = made["clip_id"].get<std::uint32_t>();
    const auto cut = [&](std::uint32_t track, std::uint32_t id, const json& beat) {
        return json{{"track_id", track}, {"clip_id", id}, {"at_beat", beat}};
    };
    // at the end, at the start, a beat counted from the clip's start, past the end
    for (const double beat : {16.0, 8.0, 4.0, 30.0}) {
        const std::string why = s.refused("clip_split", cut(s.track, clip, beat));
        CHECK(says(why, "from beat 8.0 to 16.0"));
        CHECK(says(why, "timeline"));
    }
    CHECK(says(s.refused("clip_split", {{"track_id", s.track}, {"clip_id", clip}}), "at_beat is required"));
    CHECK(says(s.refused("clip_split", cut(s.track, clip, "12")), "at_beat is required"));
    CHECK(says(s.refused("clip_split", cut(999, clip, 12)), "no track 999"));
    const std::string no_clip = s.refused("clip_split", cut(s.track, 0, 12));
    CHECK(says(no_clip, "has no clip 0"));
    CHECK(says(no_clip, (std::to_string(clip) + " (beats 8.0 to 16.0)").c_str()));
    CHECK(says(s.refused("clip_split", cut(s.aux, clip, 12)), "has no clips"));

    REQUIRE(s.bus.freeze_track(s.track, {}));
    CHECK(says(s.refused("clip_split", cut(s.track, clip, 12)), "frozen"));
    REQUIRE(s.bus.unfreeze_track(s.track));

    const json split = s.call("clip_split", cut(s.track, clip, 12));
    CHECK_FALSE(split["isError"].get<bool>());
    CHECK(split["structuredContent"]["new_clip_id"].get<std::uint32_t>() != 0U);
}

TEST_CASE("MCP track_move says why nothing moved and where a track ended up", "[mcp][strict]") {
    Session s; // source tracks: the empty project's, then Keys; aux: Verb
    const auto move = [](std::uint32_t track, const json& index) {
        return json{{"track_id", track}, {"to_index", index}};
    };
    // the case a model met: the only aux track "moved" to 4, meaning to pan it
    const std::string alone = s.refused("track_move", move(s.aux, 4));
    CHECK(says(alone, "already at index 0 of the aux tracks"));
    CHECK(says(alone, "mixer_set_strip"));
    CHECK(says(s.refused("track_move", move(s.track, 1)), "already at index 1 of the source tracks"));
    CHECK(says(s.refused("track_move", move(999, 0)), "no track 999"));
    CHECK(says(s.refused("track_move", move(0, 0)), "Master"));
    CHECK(says(s.refused("track_move", {{"track_id", s.track}}), "to_index"));
    for (const json& bad : {json(-1), json(1.5), json("1")}) {
        CHECK(says(s.refused("track_move", move(s.track, bad)), "whole number"));
    }

    const json first = s.call("track_move", move(s.track, 0));
    CHECK_FALSE(first["isError"].get<bool>());
    CHECK(first["structuredContent"]["index"] == 0);
    CHECK_FALSE(first["structuredContent"].contains("clamped"));
    CHECK(s.bus.model().tracks.front().track_id == s.track);

    const json far = s.call("track_move", move(s.track, 99))["structuredContent"];
    CHECK(far["ok"] == true);
    CHECK(far["index"] == 1);
    CHECK(far["clamped"][0]["argument"] == "to_index");
    CHECK(far["clamped"][0]["applied"] == 1);
}

TEST_CASE("MCP plugin_load never replaces an effect unasked", "[mcp][strict]") {
    Session s;
    const auto on = [&](json args) {
        args["track_id"] = s.track;
        args["slot_role"] = "insert_fx";
        return args;
    };
    const auto load = [&](const json& args) {
        const json r = s.call("plugin_load", args);
        INFO(r.dump());
        CHECK_FALSE(r["isError"].get<bool>());
        return r["structuredContent"];
    };
    // no slot_index: the first free slot, never slot 0 over what is there
    const json chorus = load(on({{"plugin_id", "baccan.chorus"}}));
    CHECK(chorus["slot_index"] == 0);
    CHECK_FALSE(chorus.contains("replaced"));
    CHECK(load(on({{"plugin_id", "baccan.reverb"}}))["slot_index"] == 1);
    CHECK(s.keys().inserts[0]->plugin_id == "baccan.chorus");

    // an occupied slot asked for by number, also for the plugin already in it
    const std::string why = s.refused("plugin_load", on({{"plugin_id", "baccan.delay"}, {"slot_index", 0}}));
    CHECK(says(why, "already holds baccan.chorus"));
    CHECK(says(why, "free: 2, 3"));
    CHECK(says(why, "replace"));
    s.refused("plugin_load", on({{"plugin_id", "baccan.chorus"}, {"slot_index", 0}}));
    s.refused("plugin_load", on({{"plugin_id", "baccan.delay"}, {"slot_index", 0}, {"replace", false}}));
    CHECK(says(s.refused("plugin_load", on({{"plugin_id", "baccan.delay"}, {"slot_index", 0}, {"replace", "yes"}})),
               "replace must be true or false"));

    const json swapped = load(on({{"plugin_id", "baccan.delay"}, {"slot_index", 0}, {"replace", true}}));
    CHECK(swapped["replaced"]["plugin_id"] == "baccan.chorus");
    CHECK(swapped["replaced"]["instance_id"] == chorus["instance_id"]);
    CHECK(s.keys().inserts[0]->plugin_id == "baccan.delay");

    load(on({{"plugin_id", "baccan.chorus"}}));
    load(on({{"plugin_id", "baccan.chorus"}}));
    const std::string full = s.refused("plugin_load", on({{"plugin_id", "baccan.delay"}}));
    CHECK(says(full, "every effect slot"));
    CHECK(says(full, "1 baccan.reverb"));

    // emptying: a slot must be named, and the reply says what left it
    CHECK(says(s.refused("plugin_load", on({{"plugin_id", ""}})), "slot_index is required"));
    const json emptied = load(on({{"plugin_id", ""}, {"slot_index", 1}}));
    CHECK(emptied["replaced"]["plugin_id"] == "baccan.reverb");
    CHECK_FALSE(s.keys().inserts[1].has_value());

    // an effect call never reaches the instrument
    const auto instrument = s.keys().instrument;
    for (const json& slot : {json(-1), json(4), json(1.5), json("1")}) {
        CHECK(says(s.refused("plugin_load", on({{"plugin_id", "baccan.delay"}, {"slot_index", slot}})),
                   "slot_index must be"));
    }
    CHECK(s.keys().instrument == instrument);

    // a track holds one instrument: swapping it needs no flag, and is reported
    const json drums = load({{"track_id", s.track}, {"slot_role", "instrument"}, {"plugin_id", "baccan.drums"}});
    REQUIRE(instrument.has_value());
    CHECK(drums["replaced"]["plugin_id"] == instrument->plugin_id);
}

TEST_CASE("MCP plugin_load guards the Master's effects too", "[mcp][strict]") {
    Session s;
    const json insert{{"track_id", 0}, {"slot_role", "insert_fx"}, {"slot_index", 0}, {"plugin_id", "baccan.delay"}};
    const json first = s.call("plugin_load", insert)["structuredContent"];
    REQUIRE(first["ok"] == true);
    CHECK(first["instance_id"].get<std::uint32_t>() != 0U);
    CHECK(says(s.refused("plugin_load", insert), "slot 0 of the Master already holds baccan.delay"));
}

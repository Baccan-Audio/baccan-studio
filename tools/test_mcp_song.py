#!/usr/bin/env python3
"""A song from nothing, through MCP only: the acceptance test of "an assistant can do everything".

Drives a headless Baccan Studio the way a client would: tracks and every first-party plugin, sounds
loaded and edited, notes written and rewritten, a mix with sends, groups, a sidechain and automation,
then measured, exported, saved and reopened. It ends with the same kind of work done with the command
line alone. Sounds are generated here; nothing is played aloud and nothing outside a temporary folder
is written.

    python3 tools/test_mcp_song.py --binary build/release/baccan-studio
"""

from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import wave
from pathlib import Path
from typing import Any

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import baccan_ctl as ctl  # noqa: E402

PLUGINS = ["baccan.synth", "baccan.drums", "baccan.sampler", "baccan.player", "baccan.delay", "baccan.reverb",
           "baccan.chorus", "baccan.vocoder", "baccan.livetune", "baccan.eq3", "baccan.voice", "baccan.compressor", "baccan.limiter", "baccan.spectrum",
           "baccan.scope", "baccan.vectorscope", "baccan.meter"]
RATE = 48000


def write_wav(path: Path, seconds: float, hz: float, decay: float = 0.0, bursts: int = 1) -> str:
    """A tone (or `bursts` decaying hits of it) as 16-bit mono."""
    frames = int(seconds * RATE)
    span = max(1, frames // bursts)
    data = bytearray()
    for i in range(frames):
        t = (i % span) / RATE
        gain = 0.5 * math.exp(-decay * t) * min(1.0, t * 400.0)
        data += struct.pack("<h", int(32767 * gain * math.sin(2 * math.pi * hz * i / RATE)))
    with wave.open(str(path), "wb") as out:
        out.setnchannels(1)
        out.setsampwidth(2)
        out.setframerate(RATE)
        out.writeframes(bytes(data))
    return str(path)


class Studio:
    def __init__(self, client: "ctl.McpClient") -> None:
        self.client = client
        self.used: set[str] = set()

    def do(self, tool: str, **args: Any) -> dict[str, Any]:
        result, failed = ctl.invoke(self.client, tool, args)
        if failed:
            raise AssertionError(f"{tool} {json.dumps(args)} failed: {json.dumps(result)}")
        self.used.add(tool)
        return result

    def refused(self, tool: str, **args: Any) -> str:
        result, failed = ctl.invoke(self.client, tool, args)
        assert failed, f"{tool} {args} should have been refused: {result}"
        assert result.get("error"), f"{tool} {args} was refused without a reason: {result}"
        return str(result["error"])

    def read(self, uri: str) -> dict[str, Any]:
        return self.client.read_resource(uri)

    def parameters(self, instance: int) -> list[dict[str, Any]]:
        return self.read(f"baccan://plugins/{instance}/parameters")["parameters"]

    def track(self, track_id: int) -> dict[str, Any]:
        return self.read(f"baccan://tracks/{track_id}")


def compose(studio: Studio, folder: Path) -> Path:
    do = studio.do
    do("settings_set", path="sample_save_dir", value=str(folder / "samples"))
    # The interface theme, as in Settings > Interface (docs/UI_DESIGN.md).
    do("settings_set", path="theme", value="daylight")
    assert "does not take" in studio.refused("settings_set", path="theme", value="neon")
    do("settings_set", path="theme", value="graphite")
    do("project_new", discard_changes=True)
    do("project_set_title", title="Made over MCP")
    do("transport_set_state", bpm=100, metronome=False, playing=False)
    do("signature_set", beat=0, numerator=4, denominator=4)
    do("tempo_set_point", beat=16, bpm=104, ramp=False)

    tracks: dict[str, int] = {}
    for name, kind in [("Lead", "instrument"), ("Drums", "instrument"), ("Chops", "instrument"),
                       ("Keys", "instrument"), ("Take", "audio"), ("Room", "aux"), ("Echo", "aux")]:
        tracks[name] = do("track_create", name=name, kind=kind)["track_id"]

    # ---- instruments, one of each, and sounds of our own -------------------------------------
    instances: dict[str, int] = {}
    instances["baccan.synth"] = do("plugin_load", track_id=tracks["Lead"], slot_role="instrument",
                                   plugin_id="baccan.synth")["instance_id"]
    instances["baccan.drums"] = do("plugin_load", track_id=tracks["Drums"], slot_role="instrument",
                                   plugin_id="baccan.drums")["instance_id"]
    do("plugin_load", track_id=tracks["Chops"], slot_role="instrument", plugin_id="baccan.sampler")
    hits = write_wav(folder / "hits.wav", 2.0, 220.0, decay=14.0, bursts=4)
    do("sampler_load", track_id=tracks["Chops"], audio_path=hits)
    sampler = studio.track(tracks["Chops"])
    instances["baccan.sampler"] = next(p["instance_id"] for p in sampler["plugins"] if p["slot_index"] == -1)

    tone = write_wav(folder / "keys.wav", 1.5, 261.63, decay=2.0)
    (folder / "keys.sfz").write_text("<region> sample=keys.wav pitch_keycenter=60 lokey=36 hikey=96\n")
    do("plugin_load", track_id=tracks["Keys"], slot_role="instrument", plugin_id="baccan.player")
    do("player_load", path=str(folder / "keys.sfz"), track_id=tracks["Keys"], wait_ms=30000)
    keys = studio.track(tracks["Keys"])
    instances["baccan.player"] = next(p["instance_id"] for p in keys["plugins"] if p["slot_index"] == -1)
    assert studio.read("baccan://player/map")["players"][0]["zones"], "the player reports no zones"
    # The verified downloads are listed, never fetched here (no network in tests).
    downloads = do("player_sound_downloads")
    listed = {lib["id"]: lib for lib in downloads["libraries"]}
    assert "rubner-double-bass" in listed and listed["rubner-double-bass"]["licence"] == "CC0-1.0", downloads
    assert all(lib["state"] in ("available", "installed", "conflict") for lib in listed.values()), downloads
    assert do("player_sound_status")["state"] == "idle"
    assert "consent" in studio.refused("player_sound_install", library_id="rubner-double-bass")
    do("drums_set_pad_sample", track_id=tracks["Drums"], pad="Hand Clap", audio_path=hits, trim_silence=True)
    do("drums_update_pad", track_id=tracks["Drums"], pad="Hand Clap", normalize=True, author="This test", licence="CC0-1.0")

    # ---- the sampler: look at the wave, cut, slice, spread, edit the audio --------------------
    zones = studio.read("baccan://sampler/zones")["samplers"][0]["zones"]
    zone = zones[0].get("zone_id", zones[0].get("id"))
    wave_view = do("audio_waveform", track_id=tracks["Chops"], zone_id=zone, bins=64, zero_crossing_near=12000)
    do("sampler_set_zone", track_id=tracks["Chops"], zone_id=zone, start=0, end=wave_view["length_frames"],
       root_key=57)
    do("audio_clip_edit", track_id=tracks["Chops"], zone_id=zone, operation="normalize_peak", wait_ms=50)
    wait_edit(studio)
    do("sampler_slice", track_id=tracks["Chops"], method="equal", count=4, base_key=36)
    zones = studio.read("baccan://sampler/zones")["samplers"][0]["zones"]
    second = zones[1].get("zone_id", zones[1].get("id"))
    do("sampler_move_slice", track_id=tracks["Chops"], zone_id=second, frame=wave_view["zero_crossing"] * 2)
    do("sampler_spread_keys", track_id=tracks["Chops"])

    # ---- every effect and analyzer ------------------------------------------------------------
    def effect(track_id: int, plugin: str, slot: int) -> int:
        instances[plugin] = do("plugin_load", track_id=track_id, slot_role="insert_fx", slot_index=slot,
                               plugin_id=plugin, replace=True)["instance_id"]
        return instances[plugin]

    effect(tracks["Lead"], "baccan.eq3", 0)
    effect(tracks["Lead"], "baccan.chorus", 1)
    effect(tracks["Lead"], "baccan.compressor", 2)
    effect(tracks["Chops"], "baccan.voice", 0)
    effect(tracks["Chops"], "baccan.livetune", 1)
    effect(tracks["Drums"], "baccan.limiter", 0)
    effect(tracks["Room"], "baccan.reverb", 0)
    effect(tracks["Echo"], "baccan.delay", 0)
    for slot, analyzer in enumerate(["baccan.spectrum", "baccan.scope", "baccan.vectorscope", "baccan.meter"]):
        effect(0, analyzer, slot)
    do("plugin_set_sidechain", track_id=tracks["Lead"], slot_index=2, key_track_id=tracks["Drums"])
    effect(tracks["Lead"], "baccan.vocoder", 3)  # its synth plays the Lead's notes, the Chops speak
    do("plugin_set_sidechain", track_id=tracks["Lead"], slot_index=3, key_track_id=tracks["Chops"])

    catalog = {p["plugin_id"]: p for p in studio.read("baccan://plugins/catalog")["plugins"]}
    assert set(PLUGINS) <= set(instances), f"not loaded: {set(PLUGINS) - set(instances)}"
    for plugin, instance in instances.items():
        parameters = studio.parameters(instance)
        assert parameters, f"{plugin} shows no parameter"
        switch = next((p for p in parameters if len(p.get("choices", [])) > 1), None)
        if switch:  # chosen by the name it shows
            label = switch["choices"][-1]["label"]
            shown = do("plugin_set_param", instance_id=instance, param_id=switch["id"], value_text=label)
            assert shown["display"] == label, f"{plugin} {switch['name']}: {shown['display']} for {label}"
        knob = next((p for p in parameters if "choices" not in p), parameters[0])
        shown = do("plugin_set_param", instance_id=instance, param_name=knob["slug"], normalized_value=0.6)
        assert shown["display"], f"{plugin} gives no formatted value"
        do("plugin_set_params_batch", instance_id=instance, params={knob["slug"]: knob["default_normalized"]})
        if catalog[plugin]["preset_count"] > 1 and plugin != "baccan.sampler":
            do("plugin_load_preset", instance_id=instance, preset_index=1)

    # ---- notes: written, then rewritten ------------------------------------------------------
    clips: dict[str, int] = {}
    lines = {
        "Lead": [(69, 0, 1), (72, 1, 1), (76, 2, 1), (74, 3, 1)],
        "Drums": [(36, 0, 0.25), (38, 1, 0.25), (36, 2, 0.25), (39, 3, 0.25)],
        "Chops": [(36, 0, 0.5), (37, 1, 0.5), (38, 2, 0.5), (39, 3, 0.5)],
        "Keys": [(57, 0, 4), (60, 0, 4), (64, 0, 4)],
    }
    for name, notes in lines.items():
        clips[name] = do("clip_create_midi", track_id=tracks[name], start_beat=0, length_beats=4, name=name,
                         notes_array=[{"pitch": p, "start_beat": s, "length_beats": n} for p, s, n in notes])["clip_id"]
    lead = {"track_id": tracks["Lead"], "clip_id": clips["Lead"]}
    added = do("midi_add_notes", **lead, notes=[{"pitch": 81, "start_beat": 3.5, "length_beats": 0.5}])["note_ids"]
    do("midi_update_notes", **lead, note_ids=added, transpose=-12, velocity=70)
    do("midi_delete_notes", **lead, note_ids=added)
    do("midi_set_glide", **lead, note_ids=[studio.track(tracks["Lead"])["clips"][0]["notes"][1]["id"]
                                           if "id" in studio.track(tracks["Lead"])["clips"][0]["notes"][1]
                                           else studio.track(tracks["Lead"])["clips"][0]["notes"][1]["note_id"]],
       bend_start=-2)
    do("midi_quantize", **lead, grid_beats=0.25)
    do("midi_set_controller", **lead, kind="cc", number=1, points=[{"beat": 0, "value": 0}, {"beat": 4, "value": 1}])
    do("clip_set_length", **lead, length_beats=8)
    do("midi_add_notes", **lead, notes=[{"pitch": 71, "start_beat": 5, "length_beats": 2}])
    copy = do("clip_duplicate", clips=[{"track_id": tracks["Drums"], "clip_id": clips["Drums"]}])
    assert copy["ok"]
    do("clip_move", track_id=tracks["Keys"], clip_id=clips["Keys"], at_beat=4)
    do("clip_move", track_id=tracks["Keys"], clip_id=clips["Keys"], at_beat=0)
    right = do("clip_split", **lead, at_beat=4)["new_clip_id"]
    do("clip_merge", track_id=tracks["Lead"], clip_ids=[clips["Lead"], right])
    spare = do("clip_create_midi", track_id=tracks["Keys"], start_beat=32, length_beats=4,
               notes_array=[{"pitch": 60, "start_beat": 0, "length_beats": 1}])["clip_id"]
    do("clips_delete", clips=[{"track_id": tracks["Keys"], "clip_id": spare}])

    # ---- audio: a take, edited and tuned ------------------------------------------------------
    take = do("clip_create_audio", track_id=tracks["Take"], audio_path=tone, start_beat=4)["clip_id"]
    do("audio_clip_info", track_id=tracks["Take"], clip_id=take, wait_ms=50)
    do("audio_clip_edit", track_id=tracks["Take"], clip_id=take, operation="fade_in", start_seconds=0,
       end_seconds=0.2, wait_ms=50)
    wait_edit(studio)
    do("clip_set_audio_params", track_id=tracks["Take"], clip_id=take, gain_db=-6, fade_out_beats=0.5)
    do("tune_analyze", track_id=tracks["Take"], clip_id=take)
    for _ in range(600):
        if studio.read(f"baccan://tune/{tracks['Take']}/{take}")["analysis"]["state"] == "ready":
            break
        time.sleep(0.05)
    do("tune_correct", track_id=tracks["Take"], clip_id=take, amount=1.0, key="C", scale="major")
    sent = do("tune_send_to_vocoder", track_id=tracks["Take"], clip_id=take, mute_voice=False)["vocoder"]
    assert sent["created"] and sent["notes"] >= 1, sent

    # ---- the mix ------------------------------------------------------------------------------
    for name, gain, pan in [("Lead", -6, 0.2), ("Drums", -3, 0), ("Chops", -9, -0.3), ("Keys", -8, 0)]:
        do("mixer_set_strip", track_id=tracks[name], gain_db=gain, pan=pan)
    do("send_set_routing", source_track_id=tracks["Lead"], aux_track_id=tracks["Echo"], enabled=True, gain_db=-12)
    do("send_set_routing", source_track_id=tracks["Keys"], aux_track_id=tracks["Room"], enabled=True, gain_db=-9)
    group = do("track_group", track_ids=[tracks["Drums"], tracks["Chops"]], name="Beat")["group_track_id"]
    do("track_set_color", track_id=group, color_hex="#3FC1C9")
    do("track_rename", track_id=tracks["Take"], name="Vocal tone")
    do("automation_set_lane", track_id=tracks["Lead"], target="gain_db",
       points=[{"beat": 0, "value": 0.5}, {"beat": 8, "value": 0.85}])
    do("automation_set_lane", track_id=tracks["Lead"], target="device_param", slot_role="instrument",
       param_id=studio.parameters(instances["baccan.synth"])[0]["id"],
       points=[{"beat": 0, "value": 0.4}, {"beat": 8, "value": 0.6}])
    do("marker_add", beat=0, name="Start")

    # ---- scoring to picture (0.2) -------------------------------------------------------------
    assert "no video" in studio.refused("video_clear")
    assert "no video" in studio.refused("video_import_sound")
    assert "give path" in studio.refused("video_set", start_beat=4)
    assert "cannot play" in studio.refused("video_set", path=str(folder / "missing.mp4"))
    ffmpeg = shutil.which("ffmpeg")
    if ffmpeg:  # a two-second clip with picture and sound, made on the spot
        clip = folder / "picture.mp4"
        subprocess.run([ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc=size=320x240:rate=25:duration=2",
                        "-f", "lavfi", "-i", "sine=frequency=440:duration=2", "-c:v", "libx264", "-pix_fmt",
                        "yuv420p", "-c:a", "aac", "-shortest", str(clip)], check=True)
        do("video_set", path=str(clip), start_beat=4, offset_seconds=0.5)
        assert studio.read("baccan://project/summary")["video"]["start_beat"] == 4
        assert do("video_set", opacity=0.5)["changed"]
        sound = do("video_import_sound")
        assert sound["clip_id"] > 0
        do("command_undo")
        do("command_undo")
        do("video_clear")

    # ---- lyrics for the Teleprompter (0.2) ----------------------------------------------------
    assert "no lyrics" in studio.refused("lyrics_clear")
    assert "give text" in studio.refused("lyrics_set_text")
    assert do("lyrics_set_text", text="Prima riga\nSeconda riga\n\nTerza riga", start_beat=0, line_beats=2)["lines"] == 3
    lines = studio.read("baccan://project/summary")["lyrics"]
    assert [line["start_beat"] for line in lines] == [0, 2, 4]
    do("lyrics_line_update", line_id=lines[1]["line_id"], start_beat=2.5, length_beats=1.5)
    assert do("lyrics_set_text", text="Prima riga\nSeconda riga!\nTerza riga")["lines"] == 3
    assert studio.read("baccan://project/summary")["lyrics"][1]["start_beat"] == 2.5
    extra = do("lyrics_line_add", start_beat=6, text="Coda")["line_id"]
    do("lyrics_line_delete", line_id=extra)
    do("transport_set_loop", enabled=True, start_beat=0, end_beat=8)

    # ---- listen without speakers, then keep it ------------------------------------------------
    for name in ["Lead", "Drums", "Chops", "Keys", "Vocal tone"]:
        track_id = tracks["Take"] if name == "Vocal tone" else tracks[name]
        heard = do("audio_analyze", track_id=track_id, start_beat=0, end_beat=10)
        assert not heard["silent"], f"{name} is silent: {heard}"
    mix = do("audio_analyze", range="loop")
    assert not mix["silent"] and mix["spectrum"], f"the mix is silent: {mix}"
    exported = do("export_mix", path=str(folder / "song.wav"), format="wav24")
    assert not exported["silent"] and (folder / "song.wav").stat().st_size > 100_000
    (folder / "stems").mkdir()
    do("export_stems", directory=str(folder / "stems"), format="wav16")
    do("midi_export", path=str(folder / "song.mid"))
    do("track_freeze", track_id=tracks["Keys"])
    studio.refused("midi_delete_notes", track_id=tracks["Keys"], clip_id=clips["Keys"], all=True)
    do("track_unfreeze", track_id=tracks["Keys"])
    do("track_bounce", track_id=tracks["Keys"])
    # What runs in the background (docs/ACTIVITY.md): readable at any time, refusals with a reason.
    activity = studio.read("baccan://activity")
    assert isinstance(activity["jobs"], list) and activity["summary"], activity
    assert "no job has id" in studio.refused("activity_cancel", id=987654321)
    do("command_undo")
    do("command_redo")
    assert studio.read("baccan://history")["undo"]
    studio.refused("project_new")
    song = folder / "song.baccan"
    do("project_save", path=str(song))
    before = studio.read("baccan://project/summary")
    do("project_new")
    assert len(studio.read("baccan://project/summary")["tracks"]) < len(before["tracks"])
    do("project_open", path=str(song))
    after = studio.read("baccan://project/summary")
    assert [t["name"] for t in after["tracks"]] == [t["name"] for t in before["tracks"]]
    again = do("audio_analyze", range="loop")
    assert abs(again["rms_db"] - mix["rms_db"]) < 3.0, f"reopened mix differs: {again['rms_db']} vs {mix['rms_db']}"
    return song


def presets_and_instruments(studio: Studio, folder: Path) -> None:
    """The preset library and an instrument catalogue made by a definition of the person's own, with a
    first-party synth standing in for a third-party plugin (docs/INSTRUMENT_DEFINITIONS.md)."""
    do = studio.do
    library = folder / "home" / "Libraries" / "Strings Demo" / "Instruments" / "01 Ensembles"
    library.mkdir(parents=True)
    for name in ("Strings Demo - 01 Violins - Spiccato.inst", "Strings Demo - 02 Violins - Legato.inst"):
        (library / name).write_text("")
    definitions = folder / "data" / "baccan-studio" / "instrument-definitions"
    definitions.mkdir(parents=True)
    (definitions / "song-test.json").write_text(json.dumps({
        "format": "baccan-instrument-definition", "format_version": 1, "id": "song-test",
        "plugin": {"names": ["Baccan Multi-Wave Synth"]},
        "libraries": [{"kind": "folders", "paths": ["${HOME}/Libraries/*"]}],
        "files": [{"include": ["Instruments/**/*.inst"], "base": "Instruments",
                   "strip": ["^{library} - ", "^[0-9]+\\s+"],
                   "split": {"separator": " - ", "fields": ["instrument", "articulation"]},
                   "folders": {"strip": ["^[0-9]+\\s+"], "fields": ["category"]}}]}))
    found = do("instrument_catalog", query="violins spiccato", rescan=True)
    assert found["count"] == 1, found
    entry = found["entries"][0]
    assert entry["status"] == "needs_capture" and entry["articulation"] == "Spiccato", entry
    load = do("instrument_load", entry_id=entry["entry_id"])
    assert load["status"] == "needs_capture" and load["steps"], load
    captured = do("instrument_capture", entry_id=entry["entry_id"], track_id=load["track_id"],
                  info={"range_low": 55, "range_high": 103, "keyswitches": [{"note": 24, "name": "Spiccato"}]})
    assert do("instrument_catalog", query="violins spiccato")["entries"][0]["status"] == "ready"
    loaded = do("instrument_load", entry_id=entry["entry_id"])
    assert loaded["loaded"] and loaded["created_track"], loaded
    presets = do("preset_library", query="violins")
    assert presets["count"] == 1 and presets["presets"][0]["info"]["range_high"] == 103, presets
    do("preset_set_info", preset_id=captured["preset_id"], info={"description": "short strings"})
    do("preset_apply", preset_id=captured["preset_id"], track_id=load["track_id"])
    saved = do("plugin_save_preset", track_id=load["track_id"], slot_index=-1, name="Song keys",
               info={"category": "Keys", "tags": ["song"]})
    assert do("preset_library", tag="song")["count"] == 1
    do("preset_delete", preset_id=saved["preset_id"])
    studio.refused("preset_apply", preset_id=saved["preset_id"])
    assert studio.read("baccan://instruments/catalog")["by_status"]["ready"] == 1
    assert studio.read("baccan://presets/library")["total"] == 1


def write_layout(config: Path, name: str) -> None:
    """A saved layout as the application writes it (View > Layouts), in a settings folder."""
    folder = config / "layouts"
    folder.mkdir(parents=True, exist_ok=True)
    layout = {"format": "baccan-layout", "format_version": 1, "name": name, "saved_at": 1764670000,
              "window": {"width": 1920, "height": 1080}, "work_area": {"width": 1920, "height": 1050},
              "panels": {"mixer": {"visible": False}}, "imgui_ini": "[Docking][Data]\n"}
    (folder / "from-a-file.json").write_text(json.dumps(layout))
    (folder / "broken.json").write_text("{")


def help_search(studio: Studio) -> None:
    """Help > Search commands for an assistant: a command is found by what it does, with where it lives,
    its shortcut and the tool that does the same; a wrong category or limit is refused with the reason."""
    found = studio.do("help_search_commands", query="export mp3")
    assert found["commands"][0]["id"] == "file.export_audio", found
    assert found["commands"][0]["shortcut"] == "Ctrl+E" and found["commands"][0]["mcp_tool"] == "export_mix", found
    split = studio.do("help_search_commands", query="split", category="Timeline")
    assert all(c["category"] == "Timeline" for c in split["commands"]) and split["count"] >= 1, split
    everything = studio.do("help_search_commands")
    assert everything["count"] == everything["total_matches"] > 100, everything["count"]
    assert "Piano Roll" in studio.refused("help_search_commands", category="Nowhere")
    assert "1 to 200" in studio.refused("help_search_commands", query="save", limit=0)


def layouts(studio: Studio, config: Path) -> None:
    """Named layouts in a session without a window: listed, renamed and deleted; saving, loading and
    the reset need the window, and say so."""
    assert studio.do("layout_list")["count"] == 0
    write_layout(config, "From a file")
    listed = studio.do("layout_list")
    assert listed["count"] == 1 and listed["max"] == 50, listed
    assert listed["layouts"][0]["panels_hidden"] == ["mixer"], listed
    assert listed["unreadable"][0]["file"] == "broken.json", listed
    assert "window" in studio.refused("layout_save", name="Mixing")
    assert "window" in studio.refused("layout_load", name="From a file")
    assert "window" in studio.refused("layout_reset")
    assert "64" in studio.refused("layout_rename", name="From a file", new_name="x" * 65)
    renamed = studio.do("layout_rename", name="from a FILE", new_name="Mixing")
    assert renamed["file"] == "mixing.json", renamed
    assert "no layout named" in studio.refused("layout_delete", name="From a file")
    studio.do("layout_delete", name="mixing")
    assert studio.read("baccan://layouts")["count"] == 0
    window = studio.read("baccan://window")
    assert window["available"] is False and "headless" in window["reason"], window
    assert "baccan://window" in studio.refused("settings_set", path="window.width", value=800)


def wait_edit(studio: Studio) -> None:
    for _ in range(600):
        state = studio.do("audio_edit_status", wait_ms=50)
        if state["state"] != "running":
            assert state["state"] == "done", state
            return
    raise AssertionError("the audio edit did not finish")


def command_line(binary: str, folder: Path, song: Path) -> None:
    """The same sort of work with the command line alone: one session, from a file of steps."""
    steps = [
        {"tool": "project_open", "args": {"path": str(song)}},
        {"id": "t", "tool": "track_create", "args": {"name": "From the CLI", "kind": "instrument"}},
        {"id": "s", "tool": "plugin_load",
         "args": {"track_id": "$t.track_id", "slot_role": "instrument", "plugin_id": "baccan.synth"}},
        {"tool": "plugin_load_preset", "args": {"instance_id": "$s.instance_id", "preset_index": 2}},
        {"id": "c", "tool": "clip_create_midi",
         "args": {"track_id": "$t.track_id", "start_beat": 0, "length_beats": 4,
                  "notes_array": [{"pitch": 48, "start_beat": 0, "length_beats": 4}]}},
        {"id": "a", "tool": "audio_analyze", "args": {"track_id": "$t.track_id", "start_beat": 0, "end_beat": 4}},
        {"read": "baccan://tracks/${t.track_id}"},
        {"tool": "export_mix", "args": {"path": str(folder / "cli.wav")}},
        {"id": "r", "tool": "track_create", "args": {"name": "Bounce", "kind": "audio"}},
        {"id": "m", "tool": "clip_create_audio",
         "args": {"track_id": "$r.track_id", "audio_path": str(folder / "cli.wav"), "start_beat": 0}},
        {"tool": "plugin_load", "args": {"track_id": "$t.track_id", "slot_role": "insert_fx", "slot_index": 0,
                                         "plugin_id": "baccan.compressor"}},
        {"tool": "plugin_load", "args": {"track_id": "$t.track_id", "slot_role": "insert_fx", "slot_index": 1,
                                         "plugin_id": "baccan.limiter"}},
        {"tool": "project_save", "args": {"path": str(folder / "cli.baccan")}},
    ]
    script = folder / "steps.jsonl"
    script.write_text("".join(json.dumps(s) + "\n" for s in steps))
    cli = [sys.executable, str(Path(__file__).with_name("baccan_ctl.py")), "--binary", binary]
    done = subprocess.run(cli + ["batch", str(script)], capture_output=True, text=True, timeout=300, check=False)
    assert done.returncode == 0, done.stdout + done.stderr
    replies = [json.loads(line) for line in done.stdout.splitlines()]
    assert len(replies) == len(steps) and not replies[5]["result"]["silent"]
    assert (folder / "cli.wav").stat().st_size > 100_000
    # One-off commands, with the arguments typed.
    one = subprocess.run(cli + ["--project", str(folder / "cli.baccan"), "do", "track_rename", "--track-id",
                                str(replies[1]["result"]["track_id"]), "--name", "Renamed"],
                         capture_output=True, text=True, timeout=120, check=False)
    assert one.returncode == 0, one.stdout + one.stderr
    # The dedicated commands, with values as a person types them.
    track = str(replies[1]["result"]["track_id"])
    bounce, clip = str(replies[8]["result"]["track_id"]), str(replies[9]["result"]["clip_id"])

    def command(*words: str, fails: bool = False) -> None:
        run = subprocess.run(cli + ["--project", str(folder / "cli.baccan"), *words], capture_output=True,
                             text=True, timeout=120, check=False)
        assert "Traceback" not in run.stderr, run.stderr
        assert (run.returncode != 0) == fails, f"{words}: {run.returncode}\n{run.stdout}{run.stderr}"

    command("set-param", "--track", track, "cutoff", "1 kHz")
    command("set-param", "--track", track, "cutoff", "0.5")
    command("set-param", "--track", track, "cutoff", "-6 dB", fails=True)
    command("set-batch", "--track", track, "cutoff=800 Hz", "resonance=0.3")
    command("audio", "edit", bounce, clip, "gain", "--gain-db", "-1")
    command("audio", "info", bounce, clip)
    command("tune", "analyze", bounce, clip, "--wait")
    command("tune", "analyze", bounce, clip, "--sensitivity", "sensitive", "--wait")  # analyses, then applies
    command("tune", "analyze", bounce, clip, "--detection", "volume=3", fails=True)
    command("tune", "boundary", bounce, clip, "987654", "start", "--at", "0.5", fails=True)
    command("tune", "edit-unpitched", bounce, clip, "--at", "9999", "--move", "-0.01", fails=True)
    command("sampler", "add", str(folder / "cli.wav"))
    command("sampler", "add", str(folder / "cli.wav"), str(folder / "missing.wav"), fails=True)
    command("play-scope")
    command("play-scope", "clip", track, str(replies[4]["result"]["clip_id"]))
    command("play-scope", "clip", track, "987654321", fails=True)
    command("play-scope", "song")
    command("commands", "split", "clips")
    command("commands", "--category", "Nowhere", fails=True)
    command("readings", "--track", track, "--slot", "0")
    command("readings", "--track", track, "--slot", "0", "--reset")
    command("readings", "--track", track, "--slot", "3", fails=True)
    command("readings", "--track", track, "--slot", "1")
    command("readings", "--track", track, "--slot", "1", "--reset")
    command("set-param", "--track", track, "--slot", "1", "ceiling", "-2 dBTP")
    command("preset-step", "--track", track, "--slot", "1", "next")
    command("bypass", "--track", track, "--slot", "0", "on")
    command("bypass", "--track", track, "--slot", "-1", "on", fails=True)
    command("compare", "--track", track, "--slot", "0", "switch")
    command("compare", "--track", track, "--slot", "0", "status")
    command("randomize", "--track", track, "--amount", "0.3", "--seed", "9")
    command("randomize", "--track", track, "--amount", "7", fails=True)
    command("preset-step", "--track", track, "next")
    command("preset-step", "--track", track, "--slot", "0", "prev")
    command("favorite", "baccan.compressor", "Gentle Master Bus Glue")
    command("activity")
    command("activity", "--json")
    command("activity", "--cancel", "987654321", fails=True)
    command("presets", "list", "violins")
    command("presets", "apply", "nothing/there", fails=True)
    command("instrument", "list", "violins", "legato")
    command("instrument", "load", "nothing/there", fails=True)
    # Layouts from the command line: the files of a settings folder; saving needs the running app.
    layout_config = folder / "layout-config"
    write_layout(layout_config, "Tracking")
    on_folder = ("--config-dir", str(layout_config), "layout")
    command(*on_folder, "list")
    command(*on_folder, "rename", "tracking", "Recording")
    command(*on_folder, "rename", "nothing", "Other", fails=True)
    command(*on_folder, "save", "Mixing", fails=True)
    command(*on_folder, "load", "Recording", fails=True)
    command(*on_folder, "window")
    command(*on_folder, "delete", "Recording")
    command(*on_folder, "delete", "Recording", fails=True)
    assert not (layout_config / "layouts" / "recording.json").exists()
    # Without a running application and without --headless nothing is silently thrown away.
    lost = subprocess.run([sys.executable, cli[1], "--socket", str(folder / "none.sock"), "status"],
                          capture_output=True, text=True, timeout=60, check=False)
    assert lost.returncode != 0 and "not reachable" in lost.stderr


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--binary", required=True)
    parser.add_argument("--keep", help="Write the song and its files into this folder instead of a temporary one")
    args = parser.parse_args()
    binary = str(Path(args.binary).resolve())
    with tempfile.TemporaryDirectory(prefix="baccan-song-") as temp:
        folder = Path(args.keep).resolve() if args.keep else Path(temp)
        folder.mkdir(parents=True, exist_ok=True)
        # Nothing of the user's is read or written, and no sound reaches a device.
        # HOME too: the instrument catalogue looks for Wine prefixes and libraries there.
        os.environ.pop("BACCAN_DATA_DIR", None)
        os.environ.update(XDG_CONFIG_HOME=str(folder / "config"), XDG_CACHE_HOME=str(folder / "cache"),
                          XDG_DATA_HOME=str(folder / "data"), BACCAN_CACHE_DIR=str(folder / "bcache"),
                          HOME=str(folder / "home"),
                          PIPEWIRE_REMOTE="baccan-none", PULSE_SERVER="unix:/nonexistent", JACK_NO_START_SERVER="1")
        (folder / "home").mkdir(exist_ok=True)
        config = folder / "session-config"
        client = ctl.McpClient(None, binary, config_dir=str(config))
        studio = Studio(client)
        try:
            song = compose(studio, folder)
            presets_and_instruments(studio, folder)
            layouts(studio, config)
            help_search(studio)
            offered = set(ctl.list_tools(client))
        finally:
            client.close()
        command_line(binary, folder, song)
    print(f"MCP song suite PASSED: {len(PLUGINS)} plugins, {len(studio.used)} of {len(offered)} tools used.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

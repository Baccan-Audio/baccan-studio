#!/usr/bin/env python3
"""
baccan_ctl.py — Command-Line Interface for Baccan Studio & First-Party Plugins.

Communicates with a running Baccan Studio instance over its MCP Unix domain socket
($XDG_RUNTIME_DIR/baccan-studio/mcp.sock) or spawns a headless `--mcp-stdio` binary.

Examples:
  # List all first-party Baccan plugins, parameter schemas, and factory presets:
  python3 tools/baccan_ctl.py catalog
  python3 tools/baccan_ctl.py catalog --plugin baccan.synth

  # Inspect project summary and loaded plugin instances:
  python3 tools/baccan_ctl.py status

  # Inspect live parameters of plugin instance 1:
  python3 tools/baccan_ctl.py params 1

  # Set a parameter by name/slug or numeric ID:
  python3 tools/baccan_ctl.py set-param --track 1 unison_voices 1.0
  python3 tools/baccan_ctl.py set-param --track 1 "Cutoff" 0.78

  # Batch-update multiple synth or effect parameters in one atomic Undo step:
  python3 tools/baccan_ctl.py set-batch --track 1 unison_voices=1.0 unison_detune=0.65 cutoff=0.82

  # Load a factory preset by name or index on a plugin slot:
  python3 tools/baccan_ctl.py load-preset --track 1 "Wide SuperSaw Lead"
"""

from __future__ import annotations

import argparse
import json
import os
import socket
import subprocess
import sys
from pathlib import Path
from typing import Any


def default_socket_path() -> str:
    # Must match core::config_dir() / "mcp.sock" used by AppShell.
    xdg = os.environ.get("XDG_CONFIG_HOME")
    base = Path(xdg) if xdg else Path.home() / ".config"
    return str(base / "baccan-studio" / "mcp.sock")


class McpClient:
    def __init__(self, socket_path: str | None, binary_path: str | None) -> None:
        self._sock: socket.socket | None = None
        self._proc: subprocess.Popen[str] | None = None
        self._req_id = 0

        if socket_path and Path(socket_path).exists() and not binary_path:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.connect(socket_path)
            self._sock = s
            self._sock_file = s.makefile("r", encoding="utf-8")
        else:
            exe = binary_path or "./build/release/baccan-studio"
            if not Path(exe).exists() and Path("./build/debug/baccan-studio").exists():
                exe = "./build/debug/baccan-studio"
            self._proc = subprocess.Popen(
                [exe, "--mcp-stdio"],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )

        self.request("initialize", {"protocolVersion": "2024-11-05"})

    def request(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        self._req_id += 1
        payload: dict[str, Any] = {
            "jsonrpc": "2.0",
            "id": self._req_id,
            "method": method,
        }
        if params is not None:
            payload["params"] = params
        line = json.dumps(payload) + "\n"

        if self._sock is not None:
            self._sock.sendall(line.encode("utf-8"))
            resp_line = self._sock_file.readline()
        elif self._proc is not None and self._proc.stdin and self._proc.stdout:
            self._proc.stdin.write(line)
            self._proc.stdin.flush()
            resp_line = self._proc.stdout.readline()
        else:
            raise RuntimeError("No active MCP transport")

        if not resp_line:
            raise RuntimeError("Empty response from Baccan Studio MCP server")
        return json.loads(resp_line)

    def read_resource(self, uri: str) -> dict[str, Any]:
        resp = self.request("resources/read", {"uri": uri})
        if "error" in resp:
            raise RuntimeError(resp["error"].get("message", "MCP error"))
        text = resp["result"]["contents"][0]["text"]
        return json.loads(text)

    def call_tool(self, name: str, arguments: dict[str, Any]) -> dict[str, Any]:
        resp = self.request("tools/call", {"name": name, "arguments": arguments})
        if "error" in resp:
            raise RuntimeError(resp["error"].get("message", "MCP error"))
        return resp["result"]["structuredContent"]

    def close(self) -> None:
        if self._sock is not None:
            self._sock.close()
        if self._proc is not None:
            if self._proc.stdin:
                self._proc.stdin.close()
            self._proc.wait(timeout=3)


def main() -> int:
    parser = argparse.ArgumentParser(description="Baccan Studio & First-Party Plugin CLI Controller")
    parser.add_argument("--socket", default=default_socket_path(), help="Path to MCP Unix socket")
    parser.add_argument("--binary", default=None, help="Run against a headless baccan-studio binary")
    parser.add_argument("--json", action="store_true", help="Output raw JSON")

    sub = parser.add_subparsers(dest="cmd", required=True)

    p_cat = sub.add_parser("catalog", help="List first-party and scanned plugins with parameters and presets")
    p_cat.add_argument("--plugin", default=None, help="Filter by plugin_id (e.g. baccan.synth)")

    sub.add_parser("status", help="Show project summary, tracks, and loaded plugin instances")

    p_params = sub.add_parser("params", help="Inspect live parameters and presets of a plugin instance")
    p_params.add_argument("instance_id", type=int, help="Plugin instance_id")

    p_load = sub.add_parser("load-plugin", help="Load a plugin into a track instrument (-1) or FX slot (0..3)")
    p_load.add_argument("--track", type=int, required=True, help="Track ID")
    p_load.add_argument("--slot", type=int, default=-1, help="-1 for Instrument, 0..3 for FX insert")
    p_load.add_argument("plugin_id", help="Plugin ID (e.g. baccan.synth, baccan.reverb, baccan.chorus)")

    p_set = sub.add_parser("set-param", help="Set a plugin parameter by name/slug or numeric ID")
    p_set.add_argument("--instance", type=int, default=0, help="Target plugin instance_id")
    p_set.add_argument("--track", type=int, default=1, help="Target track_id (if --instance not set)")
    p_set.add_argument("--slot", type=int, default=-1, help="-1 for Instrument, 0..3 for FX insert")
    p_set.add_argument("param", help="Parameter ID, human name, or snake_case slug (e.g. unison_voices)")
    p_set.add_argument("value", type=float, help="Normalized parameter value in [0.0, 1.0]")

    p_batch = sub.add_parser("set-batch", help="Set multiple plugin parameters in a single atomic undo step")
    p_batch.add_argument("--instance", type=int, default=0, help="Target plugin instance_id")
    p_batch.add_argument("--track", type=int, default=1, help="Target track_id (if --instance not set)")
    p_batch.add_argument("--slot", type=int, default=-1, help="-1 for Instrument, 0..3 for FX insert")
    p_batch.add_argument("assignments", nargs="+", help="key=value pairs (e.g. unison_voices=1.0 cutoff=0.8)")

    p_preset = sub.add_parser("load-preset", help="Load a factory preset by name or index")
    p_preset.add_argument("--instance", type=int, default=0, help="Target plugin instance_id")
    p_preset.add_argument("--track", type=int, default=1, help="Target track_id (if --instance not set)")
    p_preset.add_argument("--slot", type=int, default=-1, help="-1 for Instrument, 0..3 for FX insert")
    p_preset.add_argument("preset", help="Preset name or 0-based index")

    p_set_auto = sub.add_parser(
        "set-automation",
        help="Create or replace a piecewise-linear automation lane on a track",
    )
    p_set_auto.add_argument("--track", type=int, required=True, help="Target track_id")
    p_set_auto.add_argument(
        "--target",
        required=True,
        choices=["gain_db", "pan", "device_param"],
        help="Automation target parameter kind",
    )
    p_set_auto.add_argument(
        "--slot",
        type=int,
        default=-1,
        help="-1 for Instrument, 0..3 for FX insert (used with device_param)",
    )
    p_set_auto.add_argument(
        "--param",
        default=None,
        help="Parameter ID, human name, or snake_case slug (used with device_param)",
    )
    p_set_auto.add_argument(
        "points",
        nargs="+",
        help="beat=value pairs in normalized [0.0, 1.0] (e.g. 0=0.2 4=0.9)",
    )

    p_clear_auto = sub.add_parser(
        "clear-automation", help="Remove an automation lane from a track"
    )
    p_clear_auto.add_argument("--track", type=int, required=True, help="Target track_id")
    p_clear_auto.add_argument("lane_id", type=int, help="Automation lane_id to remove")

    sub.add_parser(
        "analyze",
        help="Show per-track and Master LUFS, True Peak, and 3-band spectral levels",
    )

    p_a2m = sub.add_parser(
        "audio-to-midi",
        help="Transcribe a pitched audio clip into a MIDI clip on an Instrument track",
    )
    p_a2m.add_argument("--track", type=int, required=True, help="Source track_id")
    p_a2m.add_argument("--clip", type=int, default=None, help="Source audio clip_id")
    p_a2m.add_argument(
        "--target-track",
        type=int,
        default=None,
        help="Optional destination Instrument track_id",
    )

    p_stems = sub.add_parser(
        "separate-stems",
        help="Separate an audio clip into Bass, Mid, and High WAV stem tracks",
    )
    p_stems.add_argument("--track", type=int, required=True, help="Source track_id")
    p_stems.add_argument("--clip", type=int, default=None, help="Source audio clip_id")
    p_stems.add_argument("--output-dir", default=None, help="Directory for exported stem WAVs")

    p_automix = sub.add_parser(
        "auto-mix",
        help="Balance track faders and optional 3-band EQ toward a target LUFS",
    )
    p_automix.add_argument(
        "--target-lufs",
        type=float,
        default=-14.0,
        help="Target momentary loudness in LUFS (default: -14.0)",
    )
    p_automix.add_argument(
        "--no-eq",
        action="store_true",
        help="Disable automatic baccan.eq3 spectral shaping",
    )

    p_rec = sub.add_parser("record", help="Start / stop recording all armed Audio tracks")
    p_rec.add_argument("action", choices=["start", "stop"])
    p_rec.add_argument("--count-in", action="store_true", help="One bar of clicks first")
    p_rec.add_argument("--punch", action="store_true", help="Keep only the loop region")

    p_arm = sub.add_parser("arm", help="Arm / disarm an Audio track: arm TRACK on|off")
    p_arm.add_argument("track", type=int)
    p_arm.add_argument("state", choices=["on", "off"])

    p_input = sub.add_parser("input", help="Set an Audio track's input: input TRACK N [--mono]")
    p_input.add_argument("track", type=int)
    p_input.add_argument("first_input", type=int, help="1-based engine input (in_1..in_8)")
    p_input.add_argument("--mono", action="store_true")
    p_input.add_argument("--monitor", choices=["on", "off"], default=None)

    p_loop = sub.add_parser("loop", help="Show or set the loop region: loop [on|off] [START END]")
    p_loop.add_argument("state", nargs="?", choices=["on", "off"], help="Enable / disable looping")
    p_loop.add_argument("start", nargs="?", type=float, help="Loop start (beats)")
    p_loop.add_argument("end", nargs="?", type=float, help="Loop end (beats)")

    p_markers = sub.add_parser(
        "markers", help="List / add / rename / move / delete Timeline markers"
    )
    p_markers.add_argument("action", nargs="?", default="list",
                           choices=["list", "add", "rename", "move", "rm"])
    p_markers.add_argument("args", nargs="*",
                           help="add BEAT [NAME] | rename ID NAME | move ID BEAT | rm ID")

    p_clip = sub.add_parser(
        "clip", help="Edit clips: split | merge | merge-all | duplicate | paste | rename | trim | params"
    )
    p_clip.add_argument("action", choices=["split", "merge", "merge-all", "duplicate", "paste", "rename", "trim", "params"])
    p_clip.add_argument(
        "args", nargs="*",
        help="split TRACK CLIP BEAT | merge TRACK CLIP CLIP [CLIP ...] | merge-all TRACK | duplicate T:C [T:C ...] | paste BEAT T:C [T:C ...] | "
             "rename TRACK CLIP NAME | trim TRACK CLIP NEW_START | params TRACK CLIP",
    )
    p_clip.add_argument("--offset", type=float, default=0.0, help="duplicate: shift in beats")
    p_clip.add_argument("--target", type=int, default=0, help="paste: put every clip on this track")
    p_clip.add_argument("--gain", type=float, help="params: clip gain in dB (audio clips)")
    p_clip.add_argument("--fade-in", type=float, help="params: fade-in length in beats")
    p_clip.add_argument("--fade-out", type=float, help="params: fade-out length in beats")

    p_trackedit = sub.add_parser(
        "track", help="Edit tracks: move TRACK INDEX | duplicate TRACK | color TRACK #RRGGBB | "
                     "output TRACK GROUP|master | group TRACK... [--name NAME] | freeze TRACK | "
                     "unfreeze TRACK | bounce TRACK"
    )
    p_trackedit.add_argument("action", choices=["move", "duplicate", "color", "output", "group",
                                                "freeze", "unfreeze", "bounce"])
    p_trackedit.add_argument("args", nargs="+")
    p_trackedit.add_argument("--name", default="Group", help="group: name of the new Group track")

    p_stems_out = sub.add_parser(
        "export-stems",
        help="Write one file per track (+ master) into a folder (M24): export-stems [DIR] [--format wav24|flac|...]",
    )
    p_stems_out.add_argument("directory", nargs="?", default=None)
    p_stems_out.add_argument("--format", default="wav24")
    p_stems_out.add_argument("--no-master", action="store_true")

    p_cc = sub.add_parser(
        "controller",
        help="Draw a controller curve in a MIDI clip (M25): controller TRACK CLIP cc|bend [NUMBER] BEAT:VALUE ... "
             "(VALUE 0..1; no points removes the lane)",
    )
    p_cc.add_argument("track", type=int)
    p_cc.add_argument("clip", type=int)
    p_cc.add_argument("kind", choices=["cc", "bend"])
    p_cc.add_argument("rest", nargs="*", help="[NUMBER] then BEAT:VALUE pairs")

    p_ml = sub.add_parser(
        "midi-learn",
        help="MIDI learn (M25): midi-learn set TRACK gain_db|pan|send_gain|device_param CC [--channel N] "
             "[--slot N | --instrument] [--param ID|NAME] [--send N] | start ... | remove [ID] | list | inject CC VALUE [--channel N]",
    )
    p_ml.add_argument("action", choices=["set", "start", "remove", "list", "inject", "cancel"])
    p_ml.add_argument("args", nargs="*")
    p_ml.add_argument("--channel", type=int, default=None)
    p_ml.add_argument("--slot", type=int, default=0)
    p_ml.add_argument("--instrument", action="store_true")
    p_ml.add_argument("--param", default=None)
    p_ml.add_argument("--send", type=int, default=0)

    p_ar = sub.add_parser("record-automation", help="Automation recording mode (M25): record-automation off|write|touch")
    p_ar.add_argument("mode", choices=["off", "write", "touch"])

    p_mi = sub.add_parser("midi-import", help="Import a Standard MIDI File (M25): midi-import FILE [--keep-tempo]")
    p_mi.add_argument("path")
    p_mi.add_argument("--keep-tempo", action="store_true", help="do not replace the tempo map with the file's")
    p_me = sub.add_parser("midi-export", help="Write the project's MIDI clips to a Standard MIDI File")
    p_me.add_argument("path")

    p_tempo = sub.add_parser(
        "tempo",
        help="Tempo map (M25): tempo set BEAT BPM [--ramp] | tempo delete BEAT | tempo move FROM TO | "
             "tempo signature BEAT NUM/DEN | tempo unsignature BEAT",
    )
    p_tempo.add_argument("action", choices=["set", "delete", "move", "signature", "unsignature"])
    p_tempo.add_argument("args", nargs="+")
    p_tempo.add_argument("--ramp", action="store_true", help="set: move linearly to the next point")

    p_sc = sub.add_parser(
        "sidechain",
        help="Key an FX insert from a Source track (M24): sidechain TRACK SLOT KEY_TRACK|off  (TRACK 0 = Master)",
    )
    p_sc.add_argument("track", type=int, help="track holding the insert (0 = Master)")
    p_sc.add_argument("slot", type=int, help="FX insert 0..3")
    p_sc.add_argument("key", help="track id of the key signal, or 'off'")

    p_preset = sub.add_parser(
        "preset", help="User presets (M22): list TRACK | save TRACK NAME | load TRACK NAME | delete TRACK NAME"
    )
    p_preset.add_argument("action", choices=["list", "save", "load", "delete"])
    p_preset.add_argument("track", type=int)
    p_preset.add_argument("name", nargs="*", help="Preset name (save / load / delete)")
    p_preset.add_argument("--slot", type=int, default=-1, help="-1 = instrument (default), 0..3 = FX insert")

    p_quant = sub.add_parser("quantize", help="Quantize MIDI notes: quantize TRACK CLIP GRID_BEATS")
    p_quant.add_argument("track", type=int)
    p_quant.add_argument("clip", type=int)
    p_quant.add_argument("grid", type=float, help="Grid in beats (0.25 = 1/16 note)")
    p_quant.add_argument("--strength", type=float, default=1.0, help="0..1 (default 1)")
    p_quant.add_argument("--notes", help="Comma-separated note ids (default: all notes)")

    p_glide = sub.add_parser(
        "glide",
        help="Glide notes: glide TRACK CLIP NOTE_IDS [--start ST] [--end ST] (semitones; 0 0 = flat)",
    )
    p_glide.add_argument("track", type=int)
    p_glide.add_argument("clip", type=int)
    p_glide.add_argument("notes", help="Comma-separated note ids")
    p_glide.add_argument("--start", type=float, help="Pitch offset at the note start (semitones)")
    p_glide.add_argument("--end", type=float, help="Pitch offset at the note end (semitones)")

    p_settings = sub.add_parser(
        "settings",
        help="Show or change application settings (audio, midi, plugins, mcp, UI, library)",
    )
    p_settings.add_argument("action", nargs="?", choices=["get", "set"], default="get")
    p_settings.add_argument("path", nargs="?", help="Dotted key, e.g. audio.requested_buffer_size")
    p_settings.add_argument("value", nargs="?", help="New value (JSON: 256, true, \"text\", [..])")

    p_flp = sub.add_parser(
        "import-flp",
        help="Import an FL Studio project (.flp) replacing the current project (undoable)",
    )
    p_flp.add_argument("path", help="Path to the .flp file")
    p_flp.add_argument(
        "--samples",
        action="append",
        default=[],
        help="Extra folder searched for samples (repeatable)",
    )

    sub.add_parser("undo", help="Undo the last CommandBus action")
    sub.add_parser("redo", help="Redo the last undone CommandBus action")

    args = parser.parse_args()
    client = McpClient(args.socket, args.binary)
    try:
        if args.cmd == "catalog":
            cat = client.read_resource("baccan://plugins/catalog")
            plugins = cat.get("plugins", [])
            if args.plugin:
                plugins = [p for p in plugins if p["plugin_id"] == args.plugin]
            if args.json:
                print(json.dumps(plugins, indent=2))
                return 0
            for p in plugins:
                kind = "Instrument" if p["is_instrument"] else "Audio Effect"
                print(f"=== {p['name']} ({p['plugin_id']}) [{kind}] ===")
                presets = [pr["name"] for pr in p.get("presets", [])]
                if presets:
                    print(f"  Presets ({len(presets)}): {', '.join(presets)}")
                print(f"  Parameters ({p['parameter_count']}):")
                for prm in p.get("parameters", []):
                    print(
                        f"    [{prm['id']:2d}] {prm['slug']:<16} ({prm['group']}) "
                        f"default={prm['default_normalized']:.2f} ({prm['default_display']})"
                    )
                print()
            return 0

        if args.cmd == "status":
            summary = client.read_resource("baccan://project/summary")
            if args.json:
                print(json.dumps(summary, indent=2))
                return 0
            print(f"Project: {summary['title']} | {summary['bpm']} BPM | Playing: {summary['playing']}")
            for t in summary.get("tracks", []):
                print(
                    f"  Track {t['track_id']}: {t['name']} [{t['kind']}] "
                    f"inst={t['instrument_id']} (instance_id={t['instrument_instance_id']})"
                )
            return 0

        if args.cmd == "params":
            data = client.read_resource(f"baccan://plugins/{args.instance_id}/parameters")
            if args.json:
                print(json.dumps(data, indent=2))
                return 0
            print(f"=== {data['name']} ({data['plugin_id']}) [instance_id={data['instance_id']}] ===")
            for prm in data.get("parameters", []):
                print(
                    f"  [{prm['id']:2d}] {prm['slug']:<16} ({prm['group']}) = "
                    f"{prm['normalized_value']:.3f}  ->  {prm['display']}"
                )
            return 0

        if args.cmd == "load-plugin":
            role = "instrument" if args.slot == -1 else "insert_fx"
            res = client.call_tool(
                "plugin_load",
                {
                    "track_id": args.track,
                    "slot_role": role,
                    "slot_index": max(0, args.slot),
                    "plugin_id": args.plugin_id,
                },
            )
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1

        if args.cmd == "set-param":
            call_args: dict[str, Any] = {"normalized_value": args.value}
            if args.instance > 0:
                call_args["instance_id"] = args.instance
            else:
                call_args["track_id"] = args.track
                call_args["slot_index"] = args.slot
            if args.param.isdigit():
                call_args["param_id"] = int(args.param)
            else:
                call_args["param_name"] = args.param
            res = client.call_tool("plugin_set_param", call_args)
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1

        if args.cmd == "set-batch":
            params_map: dict[str, float] = {}
            for item in args.assignments:
                if "=" not in item:
                    raise ValueError(f"Expected key=value assignment, got: {item}")
                k, v = item.split("=", 1)
                params_map[k] = float(v)
            call_args = {"params": params_map}
            if args.instance > 0:
                call_args["instance_id"] = args.instance
            else:
                call_args["track_id"] = args.track
                call_args["slot_index"] = args.slot
            res = client.call_tool("plugin_set_params_batch", call_args)
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1

        if args.cmd == "load-preset":
            call_args = {}
            if args.instance > 0:
                call_args["instance_id"] = args.instance
            else:
                call_args["track_id"] = args.track
                call_args["slot_index"] = args.slot
            if args.preset.isdigit():
                call_args["preset_index"] = int(args.preset)
            else:
                call_args["preset_name"] = args.preset
            res = client.call_tool("plugin_load_preset", call_args)
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1

        if args.cmd == "set-automation":
            points: list[dict[str, float]] = []
            for item in args.points:
                if "=" not in item:
                    raise ValueError(f"Expected beat=value pair, got: {item}")
                beat_str, val_str = item.split("=", 1)
                points.append({"beat": float(beat_str), "value": float(val_str)})
            call_args = {
                "track_id": args.track,
                "target": args.target,
                "points": points,
            }
            if args.target == "device_param":
                call_args["slot_role"] = "instrument" if args.slot < 0 else "insert_fx"
                call_args["slot_index"] = args.slot
                if args.param is not None:
                    if args.param.isdigit():
                        call_args["param_id"] = int(args.param)
                    else:
                        call_args["param_name"] = args.param
            res = client.call_tool("automation_set_lane", call_args)
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1

        if args.cmd == "clear-automation":
            res = client.call_tool(
                "automation_clear_lane",
                {"track_id": args.track, "lane_id": args.lane_id},
            )
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1

        if args.cmd == "analyze":
            data = client.read_resource("baccan://mixer/analysis")
            if args.json:
                print(json.dumps(data, indent=2))
                return 0
            entries = list(data.get("tracks", []))
            if "master" in data and data["master"] is not None:
                entries.append(data["master"])
            print(
                f"{'ID':>4}  {'Name':<20}  {'Kind':<10}  {'Gain(dB)':>8}  "
                f"{'LUFS':>7}  {'TruePk':>7}  {'Low':>7}  {'Mid':>7}  {'High':>7}"
            )
            print("-" * 92)
            for row in entries:
                print(
                    f"{row.get('track_id', 0):>4}  "
                    f"{str(row.get('name', ''))[:20]:<20}  "
                    f"{str(row.get('kind', '')):<10}  "
                    f"{row.get('gain_db', 0.0):>8.2f}  "
                    f"{row.get('lufs_momentary', -70.0):>7.2f}  "
                    f"{row.get('true_peak_db', -70.0):>7.2f}  "
                    f"{row.get('band_low_db', -70.0):>7.2f}  "
                    f"{row.get('band_mid_db', -70.0):>7.2f}  "
                    f"{row.get('band_high_db', -70.0):>7.2f}"
                )
            return 0

        if args.cmd == "audio-to-midi":
            call_args = {"track_id": args.track}
            if args.clip is not None:
                call_args["clip_id"] = args.clip
            if args.target_track is not None:
                call_args["target_track_id"] = args.target_track
            res = client.call_tool("ai_audio_to_midi", call_args)
            if args.json:
                print(json.dumps(res, indent=2))
                return 0 if res.get("ok") else 1
            if not res.get("ok"):
                print(f"Error: {res.get('error', 'ai_audio_to_midi failed')}", file=sys.stderr)
                return 1
            print(
                f"Created MIDI clip {res.get('clip_id')} on track {res.get('target_track_id')} "
                f"({res.get('note_count', 0)} notes)"
            )
            return 0

        if args.cmd == "separate-stems":
            call_args = {"track_id": args.track}
            if args.clip is not None:
                call_args["clip_id"] = args.clip
            if args.output_dir is not None:
                call_args["output_dir"] = args.output_dir
            res = client.call_tool("ai_separate_stems", call_args)
            if args.json:
                print(json.dumps(res, indent=2))
                return 0 if res.get("ok") else 1
            if not res.get("ok"):
                print(f"Error: {res.get('error', 'ai_separate_stems failed')}", file=sys.stderr)
                return 1
            print(f"Separated stems for source track {res.get('source_track_id')}:")
            for stem in res.get("stems", []):
                print(
                    f"  {stem.get('stem', ''):<6} track_id={stem.get('track_id')} "
                    f"clip_id={stem.get('clip_id')} wav={stem.get('wav_path')}"
                )
            return 0

        if args.cmd == "auto-mix":
            res = client.call_tool(
                "ai_auto_mix",
                {
                    "target_lufs": args.target_lufs,
                    "apply_eq": not args.no_eq,
                },
            )
            if args.json:
                print(json.dumps(res, indent=2))
                return 0 if res.get("ok") else 1
            if not res.get("ok"):
                print(f"Error: {res.get('error', 'ai_auto_mix failed')}", file=sys.stderr)
                return 1
            print(
                f"Auto-Mix target {res.get('target_lufs', args.target_lufs):.1f} LUFS: "
                f"{res.get('adjusted_tracks', 0)} track(s) adjusted"
            )
            for adj in res.get("adjustments", []):
                old_db = adj.get("old_gain_db", 0.0)
                new_db = adj.get("new_gain_db", 0.0)
                delta = new_db - old_db
                eq_str = " [EQ applied]" if adj.get("eq_applied") else ""
                print(
                    f"  Track {adj.get('track_id')} ({adj.get('name', '')}): "
                    f"LUFS={adj.get('measured_lufs', -70.0):.2f} | "
                    f"gain {old_db:+.2f} dB -> {new_db:+.2f} dB ({delta:+.2f} dB){eq_str}"
                )
            return 0

        if args.cmd == "record":
            payload = {"action": args.action}
            if args.action == "start":
                payload.update({"count_in": args.count_in, "punch": args.punch})
            res = client.call_tool("transport_record", payload)
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "arm":
            res = client.call_tool("track_arm", {"track_id": args.track, "armed": args.state == "on"})
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "input":
            payload = {"track_id": args.track, "first_input": args.first_input,
                       "stereo": not args.mono}
            if args.monitor is not None:
                payload["monitor"] = args.monitor == "on"
            res = client.call_tool("track_set_input", payload)
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "loop":
            if args.state is None and args.start is None:
                summ = client.read_resource("baccan://project/summary")
                state = "on" if summ.get("loop_enabled") else "off"
                print(f"Loop {state}: {summ.get('loop_start_beats', 0):g} - "
                      f"{summ.get('loop_end_beats', 0):g} beats")
                return 0
            payload: dict[str, Any] = {}
            if args.state is not None:
                payload["enabled"] = args.state == "on"
            if args.start is not None:
                payload["start_beat"] = args.start
            if args.end is not None:
                payload["end_beat"] = args.end
            res = client.call_tool("transport_set_loop", payload)
            print(f"Loop {'on' if res.get('enabled') else 'off'}: "
                  f"{res.get('start_beat', 0):g} - {res.get('end_beat', 0):g} beats")
            return 0 if res.get("ok") else 1

        if args.cmd == "markers":
            a = args.args
            if args.action == "list":
                for m in client.read_resource("baccan://project/summary").get("markers", []):
                    print(f"  #{m['marker_id']:<4} beat {m['beat']:>8g}  {m['name']}")
                return 0
            if args.action == "add" and len(a) >= 1:
                res = client.call_tool("marker_add", {"beat": float(a[0]),
                                                      "name": " ".join(a[1:])})
            elif args.action == "rename" and len(a) >= 2:
                res = client.call_tool("marker_update", {"marker_id": int(a[0]),
                                                         "name": " ".join(a[1:])})
            elif args.action == "move" and len(a) == 2:
                res = client.call_tool("marker_update", {"marker_id": int(a[0]),
                                                         "beat": float(a[1])})
            elif args.action == "rm" and len(a) == 1:
                res = client.call_tool("marker_delete", {"marker_id": int(a[0])})
            else:
                print("Usage: markers add BEAT [NAME] | rename ID NAME | move ID BEAT | rm ID",
                      file=sys.stderr)
                return 2
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "clip":
            a = args.args
            ref = lambda s: {"track_id": int(s.split(":")[0]), "clip_id": int(s.split(":")[1])}
            try:
                if args.action == "split" and len(a) == 3:
                    res = client.call_tool("clip_split", {"track_id": int(a[0]), "clip_id": int(a[1]),
                                                          "at_beat": float(a[2])})
                elif args.action == "merge" and len(a) >= 3:
                    res = client.call_tool("clip_merge", {"track_id": int(a[0]),
                                                          "clip_ids": [int(x) for x in a[1:]]})
                elif args.action == "merge-all" and len(a) == 1:
                    res = client.call_tool("track_merge_clips", {"track_id": int(a[0])})
                elif args.action == "duplicate" and a:
                    res = client.call_tool("clip_duplicate", {"clips": [ref(x) for x in a],
                                                              "offset_beats": args.offset})
                elif args.action == "paste" and len(a) >= 2:
                    res = client.call_tool("clip_paste", {"at_beat": float(a[0]),
                                                          "clips": [ref(x) for x in a[1:]],
                                                          "target_track_id": args.target})
                elif args.action == "rename" and len(a) >= 3:
                    res = client.call_tool("clip_rename", {"track_id": int(a[0]), "clip_id": int(a[1]),
                                                           "name": " ".join(a[2:])})
                elif args.action == "trim" and len(a) == 3:
                    res = client.call_tool("clip_trim_start", {"track_id": int(a[0]),
                                                               "clip_id": int(a[1]),
                                                               "new_start_beat": float(a[2])})
                elif args.action == "params" and len(a) == 2:
                    payload = {"track_id": int(a[0]), "clip_id": int(a[1])}
                    if args.gain is not None:
                        payload["gain_db"] = args.gain
                    if args.fade_in is not None:
                        payload["fade_in_beats"] = args.fade_in
                    if args.fade_out is not None:
                        payload["fade_out_beats"] = args.fade_out
                    res = client.call_tool("clip_set_audio_params", payload)
                else:
                    raise ValueError("bad arguments")
            except (ValueError, IndexError):
                print("Usage: clip split TRACK CLIP BEAT | merge TRACK CLIP CLIP ... | merge-all TRACK | duplicate T:C ... | paste BEAT T:C ... | "
                      "rename TRACK CLIP NAME | trim TRACK CLIP NEW_START | params TRACK CLIP "
                      "[--gain DB] [--fade-in B] [--fade-out B]", file=sys.stderr)
                return 2
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "track":
            a = args.args
            try:
                if args.action == "move" and len(a) == 2:
                    res = client.call_tool("track_move", {"track_id": int(a[0]), "to_index": int(a[1])})
                elif args.action == "duplicate" and len(a) == 1:
                    res = client.call_tool("track_duplicate", {"track_id": int(a[0])})
                elif args.action == "color" and len(a) == 2:
                    hex_ = a[1].lstrip("#")
                    rgba = int(hex_ + ("FF" if len(hex_) == 6 else ""), 16)
                    res = client.call_tool("track_set_color", {"track_id": int(a[0]), "color_rgba": rgba})
                elif args.action == "output" and len(a) == 2:
                    target = 0 if a[1].lower() in ("master", "0") else int(a[1])
                    res = client.call_tool("track_set_output", {"track_id": int(a[0]),
                                                                "output_track_id": target})
                elif args.action in ("freeze", "unfreeze", "bounce") and len(a) == 1:
                    res = client.call_tool("track_" + args.action, {"track_id": int(a[0])})
                elif args.action == "group" and len(a) >= 1:
                    res = client.call_tool("track_group", {"track_ids": [int(x) for x in a],
                                                           "name": args.name})
                else:
                    raise ValueError("bad arguments")
            except (ValueError, IndexError):
                print("Usage: track move TRACK INDEX | duplicate TRACK | color TRACK #RRGGBB | "
                      "output TRACK GROUP|master | group TRACK... [--name NAME] | "
                      "freeze TRACK | unfreeze TRACK | bounce TRACK",
                      file=sys.stderr)
                return 2
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "export-stems":
            payload = {"format": args.format, "include_master": not args.no_master}
            if args.directory:
                payload["directory"] = os.path.abspath(args.directory)
            res = client.call_tool("export_stems", payload)
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "midi-learn":
            a = args.args
            if args.action == "list":
                print(json.dumps(client.read_resource("baccan://midi/mappings"), indent=2))
                return 0
            if args.action == "cancel":
                res = client.call_tool("midi_learn_cancel", {})
            elif args.action == "remove":
                res = client.call_tool("midi_learn_remove", {"mapping_id": int(a[0])} if a else {})
            elif args.action == "inject" and len(a) >= 2:
                res = client.call_tool("midi_inject_cc", {"cc": int(a[0]), "value": int(a[1]),
                                                          "channel": args.channel or 0})
            elif args.action in ("set", "start") and len(a) >= (3 if args.action == "set" else 2):
                payload = {"track_id": int(a[0]), "target": a[1]}
                if args.action == "set":
                    payload["cc"] = int(a[2])
                    if args.channel is not None:
                        payload["channel"] = args.channel
                if a[1] == "device_param":
                    if args.instrument:
                        payload["slot_role"] = "instrument"
                    else:
                        payload["slot_index"] = args.slot
                    if args.param is not None:
                        key = "param_id" if args.param.isdigit() else "param_name"
                        payload[key] = int(args.param) if args.param.isdigit() else args.param
                if a[1] == "send_gain":
                    payload["send_index"] = args.send
                res = client.call_tool("midi_learn_set" if args.action == "set" else "midi_learn_start", payload)
            else:
                print("Usage: midi-learn set TRACK TARGET CC | start TRACK TARGET | remove [ID] | list | inject CC VALUE | cancel",
                      file=sys.stderr)
                return 2
            print(json.dumps(res))
            return 0 if res.get("ok") else 1
        if args.cmd == "controller":
            rest = list(args.rest)
            number = 1
            if args.kind == "cc" and rest and ":" not in rest[0]:
                number = int(rest.pop(0))
            pts = []
            for item in rest:
                beat, value = item.split(":")
                pts.append({"beat": float(beat), "value": float(value)})
            res = client.call_tool("midi_set_controller", {"track_id": args.track, "clip_id": args.clip,
                                                           "kind": "pitch_bend" if args.kind == "bend" else "cc",
                                                           "number": number, "points": pts})
            print(json.dumps(res))
            return 0 if res.get("ok") else 1
        if args.cmd == "record-automation":
            res = client.call_tool("automation_record_mode", {"mode": args.mode})
            print(json.dumps(res))
            return 0 if res.get("ok") else 1
        if args.cmd == "midi-import":
            res = client.call_tool("midi_import", {"path": os.path.abspath(args.path), "replace_tempo": not args.keep_tempo})
            print(json.dumps(res))
            return 0 if res.get("ok") else 1
        if args.cmd == "midi-export":
            res = client.call_tool("midi_export", {"path": os.path.abspath(args.path)})
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "tempo":
            a = args.args
            try:
                if args.action == "set" and len(a) == 2:
                    res = client.call_tool("tempo_set_point", {"beat": float(a[0]), "bpm": float(a[1]), "ramp": args.ramp})
                elif args.action == "delete" and len(a) == 1:
                    res = client.call_tool("tempo_delete_point", {"beat": float(a[0])})
                elif args.action == "move" and len(a) == 2:
                    res = client.call_tool("tempo_move_point", {"from_beat": float(a[0]), "to_beat": float(a[1])})
                elif args.action == "signature" and len(a) == 2:
                    num, den = a[1].split("/")
                    res = client.call_tool("signature_set", {"beat": float(a[0]), "numerator": int(num), "denominator": int(den)})
                elif args.action == "unsignature" and len(a) == 1:
                    res = client.call_tool("signature_delete", {"beat": float(a[0])})
                else:
                    raise ValueError("bad arguments")
            except (ValueError, IndexError):
                print("Usage: tempo set BEAT BPM [--ramp] | delete BEAT | move FROM TO | signature BEAT NUM/DEN | unsignature BEAT",
                      file=sys.stderr)
                return 2
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "sidechain":
            key = 0 if args.key.lower() in ("off", "none", "0") else int(args.key)
            res = client.call_tool("plugin_set_sidechain", {"track_id": args.track,
                                                            "slot_index": args.slot,
                                                            "key_track_id": key})
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "preset":
            name = " ".join(args.name)
            base = {"track_id": args.track, "slot_index": args.slot}
            if args.action == "list":
                res = client.call_tool("plugin_list_presets", base)
                if res.get("ok"):
                    print(f"Plugin {res['plugin_id']}")
                    for f in res.get("factory", []):
                        print(f"  factory  #{f['index']:<3} {f['name']}")
                    for u in res.get("user", []):
                        print(f"  user           {u['name']}")
                    return 0
            elif not name:
                print("Usage: preset save|load|delete TRACK NAME [--slot N]", file=sys.stderr)
                return 2
            elif args.action == "save":
                res = client.call_tool("plugin_save_preset", {**base, "name": name})
            elif args.action == "load":
                res = client.call_tool("plugin_load_preset", {**base, "preset_name": name})
            else:
                res = client.call_tool("plugin_delete_preset", {**base, "name": name})
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "quantize":
            payload = {"track_id": args.track, "clip_id": args.clip, "grid_beats": args.grid,
                       "strength": args.strength}
            if args.notes:
                payload["note_ids"] = [int(x) for x in args.notes.split(",") if x]
            res = client.call_tool("midi_quantize", payload)
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "glide":
            payload = {"track_id": args.track, "clip_id": args.clip,
                       "note_ids": [int(x) for x in args.notes.split(",") if x]}
            if args.start is not None:
                payload["bend_start"] = args.start
            if args.end is not None:
                payload["bend_end"] = args.end
            res = client.call_tool("midi_set_glide", payload)
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "settings":
            if args.action == "set":
                if not args.path or args.value is None:
                    print("Usage: settings set <path> <value>", file=sys.stderr)
                    return 2
                try:
                    value = json.loads(args.value)
                except json.JSONDecodeError:
                    value = args.value
                res = client.call_tool("settings_set", {"path": args.path, "value": value})
                if not res.get("ok"):
                    print(f"Error: {res.get('error', 'settings_set failed')}", file=sys.stderr)
                    return 1
                data = res.get("settings", {})
            else:
                data = client.read_resource("baccan://settings")
            if args.path:
                for key in args.path.split("."):
                    if not isinstance(data, dict) or key not in data:
                        print(f"Unknown setting: {args.path}", file=sys.stderr)
                        return 1
                    data = data[key]
            data_out = dict(data) if isinstance(data, dict) else data
            if isinstance(data_out, dict):
                data_out.pop("panels", None)  # window layout noise
            print(json.dumps(data_out, indent=2))
            return 0

        if args.cmd == "import-flp":
            res = client.call_tool(
                "project_import_flp",
                {
                    "path": os.path.abspath(args.path),
                    "sample_dirs": [os.path.abspath(d) for d in args.samples],
                },
            )
            if args.json:
                print(json.dumps(res, indent=2))
                return 0 if res.get("ok") else 1
            if not res.get("ok"):
                print(f"Error: {res.get('error', 'project_import_flp failed')}", file=sys.stderr)
                return 1
            print(res.get("report", ""))
            return 0

        if args.cmd == "undo":
            res = client.call_tool("command_undo", {})
            print(json.dumps(res, indent=2))
            return 0

        if args.cmd == "redo":
            res = client.call_tool("command_redo", {})
            print(json.dumps(res, indent=2))
            return 0

    finally:
        client.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())

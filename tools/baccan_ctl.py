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

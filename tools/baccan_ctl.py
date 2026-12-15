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

  # Show the editor of an analyzer on FX insert 0 of track 1, and reset a Baccan Meter:
  python3 tools/baccan_ctl.py open-editor --track 1 --slot 0
  python3 tools/baccan_ctl.py set-param --track 1 --slot 0 reset 1
  # What a Bus Compressor on FX insert 1 of track 2 is doing (gain reduction, loudness):
  python3 tools/baccan_ctl.py readings --track 2 --slot 1
  # The editor frame: bypass an effect, compare A/B, randomise, step presets, star one:
  python3 tools/baccan_ctl.py bypass --track 2 --slot 1 on
  python3 tools/baccan_ctl.py compare --track 2 --slot 1 switch
  python3 tools/baccan_ctl.py randomize --track 1 --amount 0.2 --seed 7
  python3 tools/baccan_ctl.py preset-step --track 1 next
  python3 tools/baccan_ctl.py favorite baccan.compressor "Gentle Master Bus Glue"

  # Audio Editor: measure audio clip 1 on track 3, then normalize its first two seconds:
  python3 tools/baccan_ctl.py audio info 3 1
  python3 tools/baccan_ctl.py audio edit 3 1 normalize_loudness --start-s 0 --end-s 2 --lufs -16
  # Make the 120 BPM audio clip 1 of track 3 follow the project tempo (one undo step):
  python3 tools/baccan_ctl.py clip tempo 3:1 --follow --source-bpm 120

  # Baccan Tune: harmony tracks from audio clip 1 on track 3, waiting until they are rendered:
  python3 tools/baccan_ctl.py tune analyze 3 1 --wait
  python3 tools/baccan_ctl.py tune analyze 3 1 --sensitivity sensitive --wait
  python3 tools/baccan_ctl.py tune unpitched 3 1
  python3 tools/baccan_ctl.py tune edit-unpitched 3 1 --at 12.40 --move -0.03
  python3 tools/baccan_ctl.py tune harmony 3 1 --preset third_and_fifth --wait
  # Baccan Tune: the corrected notes of that clip sung by a Baccan Vocoder with the same voice:
  python3 tools/baccan_ctl.py tune vocoder 3 1
"""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any


def default_socket_path() -> str:
    # Must match core::config_dir() / "mcp.sock" used by AppShell.
    xdg = os.environ.get("XDG_CONFIG_HOME")
    base = Path(xdg) if xdg else Path.home() / ".config"
    return str(base / "baccan-studio" / "mcp.sock")


def headless_binary(binary_path: str | None) -> str:
    """The `baccan-studio` a headless session runs: --binary, then $BACCAN_BINARY, then this checkout's
    build/release and build/debug, then one installed on PATH (a server without a build tree)."""
    if binary_path:
        return binary_path
    if os.environ.get("BACCAN_BINARY"):
        return os.environ["BACCAN_BINARY"]
    build = Path(__file__).resolve().parent.parent / "build"  # next to this script, never the current folder
    for candidate in (build / "release" / "baccan-studio", build / "debug" / "baccan-studio"):
        if candidate.exists():
            return str(candidate)
    return shutil.which("baccan-studio") or str(build / "release" / "baccan-studio")


def _die_with_parent() -> None:
    """In the child, before exec: the kernel kills the headless application when this script ends, even
    when it is killed itself (a test timeout), so no `--mcp-stdio` process is left behind."""
    try:
        ctypes.CDLL(None, use_errno=True).prctl(1, signal.SIGKILL)  # PR_SET_PDEATHSIG
    except (OSError, AttributeError):
        pass


class McpClient:
    """A session with a running application (its Unix socket), or, only when asked for, with a headless
    one started for this command: that one works on its own throw-away project and configuration."""

    def __init__(self, socket_path: str | None, binary_path: str | None, headless: bool = False,
                 project: str | None = None, config_dir: str | None = None, log: str | None = None) -> None:
        self._sock: socket.socket | None = None
        self._proc: subprocess.Popen[str] | None = None
        self._temp: tempfile.TemporaryDirectory[str] | None = None
        self._log: Any = None
        self._req_id = 0

        headless = headless or binary_path is not None
        if not headless:
            if project or config_dir:
                raise RuntimeError("--project and --config-dir belong to --headless (the running app has its own)")
            try:
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.connect(socket_path or "")
            except OSError as e:
                raise RuntimeError(
                    f"Baccan Studio is not reachable at {socket_path} ({e.strerror or e}). Start the application, "
                    "give --socket, or pass --headless to work in a separate session whose project is lost "
                    "unless a command saves it.") from e
            self._sock = s
            self._sock_file = s.makefile("r", encoding="utf-8")
        else:
            exe = headless_binary(binary_path)
            if not Path(exe).exists():
                raise RuntimeError(f"no baccan-studio at {exe}: build it, or give --binary or $BACCAN_BINARY")
            if not config_dir:
                self._temp = tempfile.TemporaryDirectory(prefix="baccan-ctl-")
                config_dir = self._temp.name
            command = [exe, "--mcp-stdio", f"--config-dir={config_dir}"]
            if project:
                command.append(f"--project={os.path.abspath(os.path.expanduser(project))}")
            if log:  # what the application says on stderr, for a session that fails on another machine
                self._log = open(os.path.expanduser(log), "a", encoding="utf-8")  # noqa: SIM115
            self._proc = subprocess.Popen(
                command,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=self._log or subprocess.DEVNULL,  # never a pipe: a full one would stall a long session
                text=True,
                preexec_fn=_die_with_parent if sys.platform.startswith("linux") else None,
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
            if self._proc is not None and self._proc.poll() is not None:
                raise RuntimeError(f"the headless baccan-studio ended (exit status {self._proc.returncode}); "
                                   "--log FILE keeps what it said")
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
            try:
                self._proc.wait(timeout=60)
            except subprocess.TimeoutExpired:
                self._proc.kill()
                self._proc.wait()
        if self._log is not None:
            self._log.close()
        if self._temp is not None:
            self._temp.cleanup()


def slot_instance(client: "McpClient", track: int, slot: int) -> int:
    """The instance_id of the plugin in a slot (-1 instrument, 0..3 inserts) of a track, 0 when empty."""
    info = client.read_resource(f"baccan://tracks/{track}")
    for plugin in info.get("plugins", []):
        if plugin.get("slot_index") == slot:
            return int(plugin.get("instance_id", 0))
    return 0


def run_harmony(client: "McpClient", args: argparse.Namespace) -> int:
    query = []
    if args.tracks:
        query.append("tracks=" + ",".join(str(i) for i in args.tracks))
    if args.clips:
        query.append("clips=" + ",".join(str(i) for i in args.clips))
    data = client.read_resource("baccan://analysis/harmony" + ("?" + "&".join(query) if query else ""))
    if args.json:
        print(json.dumps(data, indent=2))
        return 0
    if data.get("key"):
        alt = data.get("alternative_key")
        extra = f", also possible: {alt}" if alt else ""
        if data.get("relative_ambiguity"):
            extra += " (relative key, same notes)"
        print(f"Key        {data['key']}  confidence {data['key_confidence']:.2f}{extra}")
    else:
        print("Key        unknown")
    for section in data.get("key_sections", []):
        print(f"           bars {section['first_bar']}-{section['first_bar'] + section['bars'] - 1}: {section['key']}")
    if data.get("progression"):
        print(f"Chords     {data['progression']}")
    if data.get("roman_progression"):
        print(f"Degrees    {data['roman_progression']}")
    if data.get("instruments"):
        print(f"Analysed   {', '.join(data['instruments'])}")
    for warning in data.get("warnings", []):
        print(f"Warning    {warning}")
    return 0


# ---- Audio Editor ----------------------------------------------------------------------------

AUDIO_OPERATIONS = [
    "trim", "split", "to_new_clip", "copy", "cut", "delete", "paste", "silence", "fade_in", "fade_out", "gain",
    "normalize_peak", "normalize_loudness", "remove_dc", "reverse", "mono", "bake_pitch", "save_sample",
]


def add_audio_parser(sub: Any) -> None:
    p_audio = sub.add_parser("audio", help="Audio Editor: measure and edit the audio of a clip")
    audio_sub = p_audio.add_subparsers(dest="audio_cmd", required=True)

    def command(name: str, help_text: str) -> argparse.ArgumentParser:
        p = audio_sub.add_parser(name, help=help_text)
        p.add_argument("track_id", type=int)
        p.add_argument("clip_id", type=int)
        p.add_argument("--zone", action="store_true",
                       help="CLIP_ID is a Baccan Sampler zone of that track: edit its sample")
        return p

    def selection(p: argparse.ArgumentParser) -> None:
        p.add_argument("--start", type=int, help="First sample, from the first one the clip plays")
        p.add_argument("--end", type=int, help="Sample after the last one (omit with --start: a cursor)")
        p.add_argument("--start-s", type=float, help="The same in seconds")
        p.add_argument("--end-s", type=float)

    audio_sub.add_parser("list", help="The audio clips of the project with their track and clip numbers")
    p = command("info", "Length, channels, peak, RMS and loudness (selection or whole clip)")
    selection(p)
    p.add_argument("--timeout", type=float, default=600.0)
    p.add_argument("--json", action="store_true")
    p = command("edit", "Edit the clip (one undo step, no file is overwritten); waits until done")
    p.add_argument("operation", choices=AUDIO_OPERATIONS)
    selection(p)
    p.add_argument("--at-beat", type=float, help="Cursor as a timeline beat (split, paste)")
    p.add_argument("--gain-db", type=float, help="gain")
    p.add_argument("--peak-db", type=float, help="normalize_peak (default -1)")
    p.add_argument("--lufs", type=float, help="normalize_loudness (default -14)")
    p.add_argument("--ceiling-db", type=float, help="normalize_loudness: true peak limit (default -1)")
    p.add_argument("--no-limit", action="store_true", help="normalize_loudness: ignore the peaks")
    p.add_argument("--channel", choices=["mix", "left", "right"], help="mono (default mix)")
    p.add_argument("--timeout", type=float, default=600.0)
    p.add_argument("--json", action="store_true")
    p = command("open", "Show the Audio Editor on this clip (running app)")
    selection(p)
    p.add_argument("--zoom", action="store_true", help="Zoom to the selection")
    audio_sub.add_parser("status", help="The latest edit")


def _audio_selection(args: argparse.Namespace) -> dict[str, Any]:
    target = "zone_id" if args.zone else "clip_id"
    call: dict[str, Any] = {"track_id": args.track_id, target: args.clip_id}
    for key, value in (("start", args.start), ("end", args.end), ("start_seconds", args.start_s),
                       ("end_seconds", args.end_s)):
        if value is not None:
            call[key] = value
    return call


def _audio_refused(res: dict[str, Any]) -> int:
    err = res.get("error", {})
    if isinstance(err, dict):
        print(f"Refused ({err.get('code')}): {err.get('message')}", file=sys.stderr)
    else:
        print(f"Failed: {err}", file=sys.stderr)
    return 1


def _print_audio_info(data: dict[str, Any]) -> None:
    print(f"{data['clip_name']}: {data['length_frames']} samples ({data['length_seconds']:.3f} s), "
          f"{data['sample_rate']} Hz, {data.get('channels', '?')}, speed x{data['speed']:g}, "
          f"clip gain {data['clip_gain_db']:+.1f} dB")
    notes = []
    if data.get("frozen"):
        notes.append("frozen track (read only)")
    if data.get("follow_tempo"):
        notes.append(f"follows the tempo (source {data['source_bpm']:g} BPM)")
    if data.get("pitch_edits"):
        notes.append("has pitch edits")
    if data.get("other_clips_using_file"):
        notes.append(f"file shared with {data['other_clips_using_file']} other clip(s)")
    if notes:
        print(", ".join(notes))
    m = data.get("measurements", {})
    if m.get("state") == "ready":
        loud = m.get("loudness_lufs")
        loud_text = "-" if loud is None else f"{loud:.1f}"
        sel = m.get("selection")
        where = f"samples {sel['start']}-{sel['end']}" if sel else "whole clip"
        print(f"{where}: peak {m['peak_dbfs']:.2f} dBFS, true peak "
              f"{m['true_peak_dbtp']:.2f} dBTP, RMS {m['rms_db']:.2f} dB, loudness {loud_text} LUFS, "
              f"DC {100.0 * m['dc_offset']:.2f}%")
    else:
        print(f"audio: {data.get('audio')} {data.get('audio_error', '')}".rstrip())


def run_audio(client: "McpClient", args: argparse.Namespace) -> int:
    import time

    if args.audio_cmd == "list":
        found = 0
        for t in client.read_resource("baccan://project/summary").get("tracks", []):
            detail = client.read_resource(f"baccan://tracks/{t['track_id']}")
            for clip in detail.get("clips", []):
                if clip.get("kind") == "audio":
                    found += 1
                    print(f"track {t['track_id']} clip {clip['clip_id']}: {t['name']} / {clip['name']}  "
                          f"beat {clip['start_beat']:g}, {clip['length_beats']:g} beats")
        if not found:
            print("No audio clips in this project.")
        return 0
    if args.audio_cmd == "status":
        res = client.call_tool("audio_edit_status", {})
        print(json.dumps(res, indent=2))
        return 0 if res.get("ok") else 1
    call = _audio_selection(args)
    if args.audio_cmd == "open":
        if args.zoom:
            call["zoom_to_selection"] = True
        res = client.call_tool("audio_editor_open", call)
        if not res.get("ok"):
            return _audio_refused(res)
        print("Audio Editor opened")
        return 0
    deadline = time.time() + args.timeout
    if args.audio_cmd == "info":
        while True:
            res = client.call_tool("audio_clip_info", call)
            if not res.get("ok"):
                return _audio_refused(res)
            waiting = res.get("audio") == "loading" or res.get("measurements", {}).get("state") == "measuring"
            if not waiting or time.time() > deadline:
                break
            time.sleep(0.25)
        if args.json:
            print(json.dumps(res, indent=2))
        else:
            _print_audio_info(res)
        return 1 if waiting or res.get("audio") == "unavailable" else 0
    call["operation"] = args.operation
    for key, value in (("at_beat", args.at_beat), ("gain_db", args.gain_db), ("peak_db", args.peak_db),
                       ("lufs", args.lufs), ("ceiling_db", args.ceiling_db), ("channel", args.channel)):
        if value is not None:
            call[key] = value
    if args.no_limit:
        call["ceiling_db"] = None
    res = client.call_tool("audio_clip_edit", call)
    job = res.get("job")
    pause = 0.02
    while res.get("state") == "running":
        if time.time() > deadline:
            raise RuntimeError("timed out waiting for the edit")
        time.sleep(pause)  # here, never inside the app: its requests run on the UI thread
        pause = min(0.25, pause * 1.5)
        res = client.call_tool("audio_edit_status", {})
        if res.get("job") != job:
            raise RuntimeError("another edit was started meanwhile: check 'audio status' and the undo history")
    if "state" not in res:
        return _audio_refused(res)
    if args.json:
        print(json.dumps(res, indent=2))
    elif res.get("ok"):
        sel = res.get("selection")  # absent after an edit of the whole clip
        print(f"{res['operation']}: {res.get('message', 'done')}")
        what = f"zone {res['zone_id']}" if "zone_id" in res else f"clip {res['clip_id']}"
        where = f", selection {sel['start']}-{sel['end']}" if sel else ""
        print(f"track {res['track_id']} {what}{where}")
        if res.get("file"):
            print(res["file"])
    else:
        return _audio_refused(res)
    return 0 if res.get("ok") else 1


# ---- Baccan Tune (pitch editor) --------------------------------------------------------------


def add_tune_parser(sub: Any) -> None:
    p_tune = sub.add_parser("tune", help="Baccan Tune: analyse and edit the pitch of an audio clip")
    tune_sub = p_tune.add_subparsers(dest="tune_cmd", required=True)

    def command(name: str, help_text: str) -> argparse.ArgumentParser:
        p = tune_sub.add_parser(name, help=help_text)
        p.add_argument("track_id", type=int)
        p.add_argument("clip_id", type=int)
        return p

    p = command("analyze", "Start the background analysis of a clip")
    p.add_argument("--wait", action="store_true", help="Wait until it finishes")
    p.add_argument("--force", action="store_true", help="Analyse again even if cached")
    p.add_argument("--timeout", type=float, default=600.0)
    p.add_argument("--sensitivity", choices=["strict", "normal", "sensitive"],
                   help="Note detection preset (normal = the default); applied once the analysis is ready")
    p.add_argument("--detection", action="append", metavar="KEY=VALUE",
                   help="Advanced detection setting: min_note_seconds, unvoiced_bias, min_level_db, split_cents, "
                        "merge_cents, edge_extend_seconds, edge_level_db (repeat for more)")
    p.add_argument("--discard-lost", action="store_true",
                   help="Apply new detection settings even if some edited notes have no match (undoable)")
    p = command("notes", "List the clip's notes")
    p.add_argument("--all", action="store_true", help="Also notes outside the part the clip plays")
    p = command("set", "Edit notes (one undo step)")
    p.add_argument("note_ids", type=int, nargs="+")
    p.add_argument("--pitch", help="Target pitch as heard: A4, C#3 -20 or a MIDI number")
    p.add_argument("--offset", type=float, help="Shift from the detected pitch, cents")
    p.add_argument("--transpose", type=float, help="Move by semitones")
    p.add_argument("--steps", type=int, help="Move by scale steps")
    p.add_argument("--correction", type=float, help="0..1 pull towards the scale")
    p.add_argument("--drift", type=float, help="0..2 pitch drift (1 = original)")
    p.add_argument("--vibrato", type=float, help="0..2 vibrato (1 = original)")
    p.add_argument("--formant", type=float, help="Formant shift, cents")
    p.add_argument("--gain", type=float, help="Note level, dB")
    p.add_argument("--start", type=float, help="Note start, source seconds (one note)")
    p.add_argument("--end", type=float, help="Note end, source seconds (one note)")
    p.add_argument("--move", type=float, help="Move in time, seconds")
    p.add_argument("--reset", action="store_true", help="Restore the notes first")
    p.add_argument("--hard", action=argparse.BooleanOptionalAction, default=None,
                   help="Robotic: hold the pitch exactly on the note, jumping between notes")
    p = command("split", "Split a note")
    p.add_argument("note_id", type=int)
    where = p.add_mutually_exclusive_group(required=True)
    where.add_argument("--at", type=float, help="Source seconds")
    where.add_argument("--beat", type=float, help="Timeline beat")
    p = command("add-note", "Add a note (or an unpitched block where there is no reliable pitch) over a time span")
    span = p.add_mutually_exclusive_group(required=True)
    span.add_argument("--span", type=float, nargs=2, metavar=("START", "END"), help="Source seconds")
    span.add_argument("--beats", type=float, nargs=2, metavar=("START", "END"), help="Timeline beats")
    p.add_argument("--pitch", help="Pitch as heard: A4, C#3 or a MIDI number (default: the detected pitch)")
    p = command("boundary", "Move a note's start or end without moving audio (the note takes or gives audio)")
    p.add_argument("note_id", type=int)
    p.add_argument("edge", choices=["start", "end"])
    where = p.add_mutually_exclusive_group(required=True)
    where.add_argument("--at", type=float, help="Source seconds")
    where.add_argument("--beat", type=float, help="Timeline beat")
    p = command("unpitched", "List audible audio that has no note (unpitched blocks)")
    p.add_argument("--all", action="store_true", help="Also blocks outside the part the clip plays")
    p = command("edit-unpitched", "Move, split, change the level of or convert an unpitched block (one undo step)")
    which = p.add_mutually_exclusive_group(required=True)
    which.add_argument("--block", type=int, help="Stored block id")
    which.add_argument("--at", type=float, help="A time inside the block, source seconds")
    p.add_argument("--move", type=float, help="Move in time, seconds")
    p.add_argument("--gain", type=float, help="Level, dB")
    p.add_argument("--split-at", type=float, help="Split at this source time")
    p.add_argument("--convert", action="store_true", help="Turn it into a note")
    p.add_argument("--pitch", help="With --convert: pitch as heard (default: the detected pitch)")
    p = command("merge", "Merge neighbouring notes")
    p.add_argument("note_ids", type=int, nargs="+")
    p = command("correct", "Correct pitch (all notes unless --notes)")
    p.add_argument("--notes", type=int, nargs="+")
    p.add_argument("--amount", type=float, help="0..1")
    p.add_argument("--drift", type=float, help="0..1 of the drift to remove")
    p.add_argument("--key", help="C, F#, Bb ...")
    p.add_argument("--scale", help="chromatic, major, natural_minor, dorian, blues ...")
    p.add_argument("--style", choices=["as_sung", "gentle", "tight", "robot", "monotone", "deeper", "brighter"],
                   help="Ready-made sound (instead of --amount / --drift)")
    p = command("reset", "Restore notes (no ids: remove every pitch edit of the clip)")
    p.add_argument("note_ids", type=int, nargs="*")
    command("cancel", "Cancel a running analysis")
    p = command("wait", "Wait until playback has the current edit (the render is finished)")
    p.add_argument("--timeout", type=float, default=600.0)
    p = command("open", "Show the pitch editor on this clip (running app)")
    p.add_argument("note_ids", type=int, nargs="*", help="Notes to select")
    command("harmony-suggest", "Key, chords and voice presets for harmony voices")
    p = command("harmony", "Create harmony tracks from the clip (one undo step)")
    what = p.add_mutually_exclusive_group(required=True)
    what.add_argument("--preset", help="third_above, third_below, third_and_fifth, wide, choir, octaves, doubles")
    what.add_argument("--voice", action="append", metavar="INTERVAL[:DB[:PAN[:FORMANT]]]",
                      help="third_up, fifth_down, octave_up, unison, +4st ...; level relative to the source fader, "
                           "pan -1..1, formant in cents (repeat for more voices; write --voice=-4st for a "
                           "negative semitone interval)")
    p.add_argument("--key", help="C, F#, Bb ... (default: the suggested key)")
    p.add_argument("--scale", help="major, natural_minor, harmonic_minor, dorian ...")
    p.add_argument("--no-chords", action="store_true", help="Do not fit the voices to the project's chords")
    p.add_argument("--timing-ms", type=float, help="Random timing per note, at most (default 12)")
    p.add_argument("--pitch-cents", type=float, help="Random detune per note, at most (default 8)")
    p.add_argument("--seed", type=int, help="Seed of the random variation (default 1)")
    p.add_argument("--group", action="store_true", help="Route the voices into a new group track")
    p.add_argument("--wait", action="store_true", help="Wait until every voice is rendered")
    p.add_argument("--timeout", type=float, default=600.0)
    p = command("vocoder", "Send the corrected notes to a Baccan Vocoder keyed from this voice (one undo step)")
    p.add_argument("--octave", type=int, choices=[-2, -1, 0, 1, 2], help="Move the notes by octaves")
    p.add_argument("--keep-voice", action="store_true", help="Do not mute the voice track")


def _render_text(render: dict[str, Any]) -> str:
    state = render.get("state", "not_edited")
    if state in ("analysing", "rendering"):
        return f"{state} {100.0 * render.get('progress', 0.0):.0f}%"
    if state == "failed":
        return f"render failed ({render.get('error', '')})"
    return {"ready": "rendered", "not_edited": "original audio"}.get(state, state)


def _print_tune_notes(data: dict[str, Any]) -> None:
    analysis = data.get("analysis", {})
    scale = data.get("scale", {})
    edited = "edited" if data.get("edited") else "no edits"
    print(f"{data.get('clip_name', '')}: analysis {analysis.get('state')}, {edited}, "
          f"playback {_render_text(data.get('render', {}))}, "
          f"scale {scale.get('key', 'C')} {scale.get('type', 'chromatic')}")
    if data.get("notes"):
        print("  id  pitch       offset  corr  drift  vib   start s    end s")
    for n in data.get("notes", []):
        mark = "*" if n["edited"] else " "
        print(f"{mark}{n['id']:>3}  {n['name']:<10} {n['offset_cents']:>7.0f}  {n['correction']:4.2f}  "
              f"{n['drift']:4.2f}  {n['vibrato']:4.2f}  {n['start_s']:8.3f} {n['end_s']:8.3f}")
    if data.get("hint"):
        print(data["hint"])


def _print_unpitched(data: dict[str, Any]) -> None:
    blocks = data.get("unpitched", [])
    if not blocks:
        print("No unpitched blocks.")
    else:
        print("  id  start s    end s   gain dB")
    for b in blocks:
        ident = str(b["block_id"]) if b.get("stored") else "-"
        print(f"{ident:>4}  {b['start_s']:8.3f} {b['end_s']:8.3f}  {b['gain_db']:+6.1f}")
    if data.get("hint"):
        print(data["hint"])


def _detection_settings(specs: list[str]) -> dict[str, float]:
    out: dict[str, float] = {}
    for spec in specs:
        key, sep, text = spec.partition("=")
        if not sep:
            raise RuntimeError(f"--detection {spec}: expected KEY=VALUE")
        try:
            out[key.strip()] = float(text)
        except ValueError as exc:
            raise RuntimeError(f"--detection {spec}: {text!r} is not a number") from exc
    return out


def run_tune_detection(client: "McpClient", args: argparse.Namespace) -> int:
    """tune analyze with --sensitivity / --detection: analyses in the background, then applies (second call)."""
    import time

    call: dict[str, Any] = {"track_id": args.track_id, "clip_id": args.clip_id, "force": args.force}
    if args.sensitivity:
        call["sensitivity"] = args.sensitivity
    if args.detection:
        call["detection"] = _detection_settings(args.detection)
    if args.discard_lost:
        call["discard_lost"] = True
    deadline = time.time() + args.timeout
    while True:
        res = client.call_tool("tune_analyze", call)
        if not res.get("ok"):
            if res.get("error", {}).get("code") == "edits_lost":
                print(f"Edited notes that would be lost: {res.get('lost_note_ids')}", file=sys.stderr)
            return _refused(res)
        call["force"] = False
        if res.get("applied", True) or not args.wait:
            break
        if time.time() > deadline:
            raise RuntimeError("timed out waiting for the analysis")
        if not args.json:
            a = res.get("analysis", {})
            print(f"{a.get('state')} {100.0 * a.get('progress', 0.0):5.1f}%", flush=True)
        time.sleep(0.25)
    if args.json:
        print(json.dumps(res, indent=2))
    elif res.get("applied"):
        print(f"Applied: {res.get('note_count')} note(s) (was {res.get('notes_before')}), "
              f"{res.get('kept', 0)} edited note(s) kept"
              + (f", lost {res['lost_note_ids']}" if res.get("lost_note_ids") else ""))
    elif "applied" in res:
        print("Analysing with these settings in the background; run the same command again (or add --wait) "
              "to apply them.")
    else:
        print("These are already the clip's detection settings.")
    return 0


def _harmony_voice(spec: str) -> dict[str, Any]:
    parts = spec.split(":")
    if len(parts) > 4:
        raise RuntimeError(f"--voice {spec}: expected INTERVAL[:DB[:PAN[:FORMANT]]]")
    voice: dict[str, Any] = {"interval": parts[0]}
    for key, text in zip(("gain_db", "pan", "formant_cents"), parts[1:]):
        if text:
            try:
                voice[key] = float(text)
            except ValueError as exc:
                raise RuntimeError(f"--voice {spec}: {text!r} is not a number") from exc
    return voice


def _refused(res: dict[str, Any]) -> int:
    err = res.get("error", {})
    print(f"Refused ({err.get('code')}): {err.get('message')}", file=sys.stderr)
    if err.get("hint"):
        print(f"Hint: {err['hint']}", file=sys.stderr)
    return 1


def _wait_for_voices(client: "McpClient", voices: list[dict[str, Any]], timeout: float, quiet: bool) -> int:
    """Waits until every voice clip plays its harmony (they are rendered one after the other)."""
    import time

    deadline = time.time() + timeout
    last = ""
    while True:
        renders = []
        for v in voices:
            res = client.call_tool("tune_get_notes", {"track_id": v["track_id"], "clip_id": v["clip_id"]})
            if not res.get("ok"):
                return _refused(res)
            renders.append(res.get("render", {}))
        failed = [r for r in renders if r.get("state") == "failed"]
        done = sum(1 for r in renders if r.get("up_to_date"))
        if failed:
            print(_render_text(failed[0]), file=sys.stderr)
            return 1
        overall = sum(1.0 if r.get("up_to_date") else
                      (r.get("progress", 0.0) if r.get("state") == "rendering" else 0.0) for r in renders)
        line = f"harmony voices: {done} of {len(voices)} rendered ({100.0 * overall / len(voices):.0f}%)"
        if not quiet and line != last:
            print(line, flush=True)
            last = line
        if done == len(voices):
            return 0
        if time.time() > deadline:
            raise RuntimeError("timed out waiting for the harmony voices")
        time.sleep(0.25)


def _print_harmony_suggestion(data: dict[str, Any]) -> None:
    if data.get("keys"):
        for i, k in enumerate(data["keys"]):
            mark = "*" if i == 0 else " "
            print(f"{mark} {k['key']} {k['scale']}  ({k['source']}, {100.0 * k['confidence']:.0f}%)")
    else:
        print("No key can be suggested: give --key and --scale.")
    print(f"chords: {data.get('progression') or 'none'}")
    print("presets: " + ", ".join(p["preset"] for p in data.get("presets", [])))
    for w in data.get("warnings", []):
        print(f"note: {w}")
    if data.get("hint"):
        print(data["hint"])


def _print_harmony(data: dict[str, Any]) -> None:
    key = data.get("key")
    where = f" in {key['key']} {key['scale']} ({key['source']})" if key else ""
    print(f"Created {len(data['voices'])} harmony track(s){where}, "
          f"{data.get('chords_followed', 0)} chord(s) followed")
    if data.get("group_track_id"):
        print(f"group track {data['group_track_id']}")
    for v in data["voices"]:
        print(f"  track {v['track_id']} clip {v['clip_id']}: {v['track_name']}  {v['gain_db']:+.0f} dB, "
              f"pan {v['pan']:+.2f}, {v.get('notes_fitted_to_chords', 0)} note(s) fitted to chords, "
              f"{_render_text(v.get('render', {}))}")


def run_tune_harmony(client: "McpClient", args: argparse.Namespace) -> int:
    call: dict[str, Any] = {"track_id": args.track_id, "clip_id": args.clip_id}
    if args.tune_cmd == "harmony-suggest":
        res = client.call_tool("tune_suggest_harmony", call)
        if not res.get("ok"):
            return _refused(res)
        if args.json:
            print(json.dumps(res, indent=2))
        else:
            _print_harmony_suggestion(res)
        return 0
    if args.preset:
        call["preset"] = args.preset
    else:
        call["voices"] = [_harmony_voice(spec) for spec in args.voice]
    for attr, key in (("key", "key"), ("scale", "scale"), ("timing_ms", "timing_ms"),
                      ("pitch_cents", "pitch_cents"), ("seed", "seed")):
        value = getattr(args, attr)
        if value is not None:
            call[key] = value
    if args.no_chords:
        call["follow_chords"] = False
    if args.group:
        call["group"] = True
    res = client.call_tool("tune_create_harmony", call)
    if not res.get("ok"):
        return _refused(res)
    if args.json:
        print(json.dumps(res, indent=2))
    else:
        _print_harmony(res)
    if args.wait:
        return _wait_for_voices(client, res["voices"], args.timeout, args.json)
    return 0


def run_tune_vocoder(client: "McpClient", args: argparse.Namespace) -> int:
    call: dict[str, Any] = {"track_id": args.track_id, "clip_id": args.clip_id, "mute_voice": not args.keep_voice}
    if args.octave is not None:
        call["octave"] = args.octave
    res = client.call_tool("tune_send_to_vocoder", call)
    if not res.get("ok"):
        return _refused(res)
    if args.json:
        print(json.dumps(res, indent=2))
    else:
        v = res["vocoder"]
        what = "Created" if v["created"] else "Updated"
        print(f"{what} vocoder track {v['track_id']} \"{v['track_name']}\": {v['notes']} note(s) in clip "
              f"{v['clip_id']}, Baccan Vocoder instance {v['instance_id']}"
              f"{', voice muted' if v['voice_muted'] else ''}")
    return 0


def run_tune(client: "McpClient", args: argparse.Namespace) -> int:
    import time

    if args.tune_cmd.startswith("harmony"):
        return run_tune_harmony(client, args)
    if args.tune_cmd == "vocoder":
        return run_tune_vocoder(client, args)
    if args.tune_cmd == "analyze" and (args.sensitivity or args.detection):
        return run_tune_detection(client, args)

    cmd = args.tune_cmd
    call: dict[str, Any] = {"track_id": args.track_id, "clip_id": args.clip_id}
    optional: dict[str, str] = {}
    if cmd == "analyze":
        name = "tune_analyze"
        call["force"] = args.force
    elif cmd == "notes":
        name = "tune_get_notes"
        call["all"] = args.all
    elif cmd == "set":
        name = "tune_set_note"
        call["note_ids"] = args.note_ids
        optional = {"pitch": "pitch", "offset": "offset_cents", "transpose": "transpose_semitones",
                    "steps": "scale_steps", "correction": "correction", "drift": "drift", "vibrato": "vibrato",
                    "formant": "formant_cents", "gain": "gain_db", "start": "start_s", "end": "end_s",
                    "move": "move_s", "hard": "hard"}
        if args.reset:
            call["reset"] = True
    elif cmd == "split":
        name = "tune_split_note"
        call["note_id"] = args.note_id
        optional = {"at": "at_s", "beat": "at_beat"}
    elif cmd == "add-note":
        name = "tune_add_note"
        if args.span:
            call["start_s"], call["end_s"] = args.span
        else:
            call["start_beat"], call["end_beat"] = args.beats
        optional = {"pitch": "pitch"}
    elif cmd == "boundary":
        name = "tune_set_boundary"
        call["note_id"] = args.note_id
        call["edge"] = args.edge
        optional = {"at": "at_s", "beat": "at_beat"}
    elif cmd == "unpitched":
        name = "tune_unpitched"
        call["all"] = args.all
    elif cmd == "edit-unpitched":
        name = "tune_edit_unpitched"
        optional = {"block": "block_id", "at": "at_s", "move": "move_s", "gain": "gain_db",
                    "split_at": "split_at_s", "pitch": "pitch"}
        if args.convert:
            call["convert"] = True
    elif cmd == "merge":
        name = "tune_merge_notes"
        call["note_ids"] = args.note_ids
    elif cmd == "correct":
        name = "tune_correct"
        optional = {"notes": "note_ids", "amount": "amount", "drift": "drift", "key": "key", "scale": "scale",
                    "style": "style"}
    elif cmd == "reset":
        name = "tune_reset"
        if args.note_ids:
            call["note_ids"] = args.note_ids
    elif cmd == "wait":
        name = "tune_get_notes"
    else:
        name = "tune_cancel" if cmd == "cancel" else "tune_open_editor"
        if cmd == "open" and args.note_ids:
            call["note_ids"] = args.note_ids
    for attr, key in optional.items():
        value = getattr(args, attr)
        if value is not None:
            call[key] = value

    res = client.call_tool(name, call)
    if not res.get("ok"):
        err = res.get("error", {})
        print(f"Refused ({err.get('code')}): {err.get('message')}", file=sys.stderr)
        if err.get("hint"):
            print(f"Hint: {err['hint']}", file=sys.stderr)
        return 1
    if cmd == "analyze" and args.wait:
        uri = f"baccan://tune/{args.track_id}/{args.clip_id}"
        deadline = time.time() + args.timeout
        while True:
            res = client.read_resource(uri)
            state = res["analysis"]["state"]
            if state not in ("queued", "running"):
                break
            if time.time() > deadline:
                raise RuntimeError("timed out waiting for the analysis")
            if not args.json:
                print(f"{state} {100.0 * res['analysis'].get('progress', 0.0):5.1f}%", flush=True)
            time.sleep(0.25)
        if state != "ready":
            print(f"analysis {state}", file=sys.stderr)
            return 1
    if cmd == "wait":
        deadline = time.time() + args.timeout
        while not res.get("render", {}).get("up_to_date", True):
            if res["render"].get("state") == "failed":
                print(_render_text(res["render"]), file=sys.stderr)
                return 1
            if time.time() > deadline:
                raise RuntimeError("timed out waiting for the render")
            if not args.json:
                print(_render_text(res["render"]), flush=True)
            time.sleep(0.25)
            res = client.call_tool(name, call)
        if args.json:
            print(json.dumps(res["render"], indent=2))
        else:
            print(f"playback: {_render_text(res.get('render', {}))}")
        return 0
    if args.json:
        print(json.dumps(res, indent=2))
    elif "notes" in res:
        _print_tune_notes(res)
        if res.get("message"):
            print(res["message"])
    elif "unpitched" in res:
        _print_unpitched(res)
    else:
        print(json.dumps(res, indent=2))
    return 0


# ---- Baccan Sampler (docs/SAMPLER.md) ------------------------------------------------------------

_SAMPLER_NUMBERS = ("tune_cents", "gain_db", "pan", "crossfade_ms", "start_seconds", "end_seconds",
                    "loop_start_seconds", "loop_end_seconds")
_SAMPLER_WHOLE = ("velocity_low", "velocity_high", "start", "end", "loop_start", "loop_end", "choke_group",
                  "rr_group")
_SAMPLER_NOTES = ("key_low", "key_high", "root_key")
_SAMPLER_FLAGS = ("key_track", "one_shot", "reverse")
_SAMPLER_CREDIT = ("author", "source", "licence")


def add_sampler_parser(sub: Any) -> None:
    p = sub.add_parser("sampler", help="Baccan Sampler: zones, loading, slicing, recording and resampling")
    p.add_argument("--json", action="store_true", help="Print the raw reply")
    s = p.add_subparsers(dest="sampler_cmd", required=True)
    s.add_parser("zones", help="List every sampler's zones")

    def new_track(q: Any) -> None:
        q.add_argument("--track", type=int, default=0, help="Sampler track (default: a new one)")

    q = s.add_parser("load", help="Classic mode: one file across the keyboard")
    q.add_argument("file")
    new_track(q)
    q.add_argument("--trim", action="store_true", help="Start and end around the sound")
    q.add_argument("--no-root", action="store_true", help="Do not detect the root key")
    for key in _SAMPLER_CREDIT:
        q.add_argument("--" + key, default=None, help="Credit: " + key)
    q = s.add_parser("add", help="Multisample: one zone per file, key ranges between the roots")
    q.add_argument("files", nargs="+")
    new_track(q)
    q.add_argument("--no-spread", action="store_true", help="Each zone on its root key only")
    q = s.add_parser("set-zone", help="Change a zone (--zone) or add one (--file)")
    q.add_argument("track", type=int)
    q.add_argument("--zone", type=int, default=None)
    q.add_argument("--file", default=None, help="Audio file of the zone")
    q.add_argument("--name", default=None)
    for key in _SAMPLER_CREDIT:
        q.add_argument("--" + key, default=None, help="Credit: " + key)
    q.add_argument("--credit-all", action="store_true", help="Credit every zone that plays the file")
    for key in _SAMPLER_NOTES:
        q.add_argument("--" + key.replace("_", "-"), default=None, help="Note 0-127 or name (C4)")
    for key in _SAMPLER_WHOLE:
        q.add_argument("--" + key.replace("_", "-"), type=int, default=None)
    for key in _SAMPLER_NUMBERS:
        q.add_argument("--" + key.replace("_", "-"), type=float, default=None)
    for key in _SAMPLER_FLAGS:
        q.add_argument("--" + key.replace("_", "-"), action=argparse.BooleanOptionalAction, default=None)
    q.add_argument("--loop", choices=["off", "forward", "until_release"], default=None)
    q.add_argument("--trim", action="store_true", help="Start and end around the sound")
    q.add_argument("--detect-root", action=argparse.BooleanOptionalAction, default=None)
    q = s.add_parser("clear-zone", help="Remove a zone, or all of them: clear-zone TRACK ZONE|all")
    q.add_argument("track", type=int)
    q.add_argument("zone", help="Zone id or 'all'")
    q = s.add_parser("slice", help="Slice mode: cut a sample onto consecutive keys")
    q.add_argument("track", type=int)
    q.add_argument("--zone", type=int, default=None)
    q.add_argument("--method", choices=["transients", "beats", "equal"], default="transients")
    q.add_argument("--sensitivity", type=float, default=None, help="transients: 0..1")
    q.add_argument("--bpm", type=float, default=None, help="beats: tempo of the audio")
    q.add_argument("--beats-per-slice", type=float, default=None)
    q.add_argument("--count", type=int, default=None, help="equal: number of slices")
    q.add_argument("--base-key", default=None, help="Key of the first slice (default 36)")
    q.add_argument("--gated", action="store_true", help="Slices stop when the note ends")
    q.add_argument("--overlap", action="store_true", help="Slices do not cut each other")
    q.add_argument("--midi", action="store_true", help="Write the MIDI clip that plays the slices")
    q.add_argument("--at", type=float, default=None, help="Beat of that clip")
    q.add_argument("--source-bpm", type=float, default=None, help="Tempo of the audio for that clip")
    s.add_parser("credits", help="Who made the sounds of every sampler and drum machine")
    q = s.add_parser("open", help="Show the sampler window (running app): open TRACK [VIEW]")
    q.add_argument("track", type=int)
    q.add_argument("view", nargs="?", default="",
                   help="classic|slice|zones|sample|envelopes|filter|modulation|effects|about")
    q = s.add_parser("send-clip", help="Send to Sampler: send-clip TRACK CLIP")
    q.add_argument("track", type=int)
    q.add_argument("clip", type=int)
    q.add_argument("--to", type=int, default=0, help="Sampler track (default: a new one)")
    q.add_argument("--trim", action="store_true")
    q = s.add_parser("record", help="Record on the fly: record start|stop|status|cancel")
    q.add_argument("action", choices=["start", "stop", "status", "cancel"])
    q.add_argument("--source", choices=["input", "master"], default="input")
    q.add_argument("--input", type=int, default=1, help="1-based engine input (in_1..in_8)")
    q.add_argument("--stereo", action="store_true")
    new_track(q)
    q.add_argument("--no-trim", action="store_true", help="stop: keep the silence around the take")
    q.add_argument("--no-root", action="store_true", help="stop: do not detect the root key")
    q = s.add_parser("resample", help="Render a track or the Master into a sampler")
    q.add_argument("--source", type=int, default=0, help="Source track (default: the Master)")
    q.add_argument("--from", dest="start", type=float, default=None, help="Beat (default: loop start)")
    q.add_argument("--to-beat", dest="end", type=float, default=None, help="Beat (default: loop end)")
    new_track(q)


def add_player_parser(sub: Any) -> None:
    p = sub.add_parser("player", help="Baciccia, the preset player: sound packs and SFZ instruments, credits")
    p.add_argument("--json", action="store_true", help="Print the raw reply")
    s = p.add_subparsers(dest="player_cmd", required=True)
    q = s.add_parser("list", help="Instruments of the sound folders: list [WORDS]")
    q.add_argument("query", nargs="?", default="")
    q.add_argument("--folder", default=None, help="Look in this folder instead")
    q.add_argument("--category", default=None, help="Only this category, e.g. Piano")
    q.add_argument("--limit", type=int, default=200)
    q = s.add_parser("load", help="Load an instrument: load FILE.sfz | PACK_FOLDER ID | --name NAME")
    q.add_argument("path", nargs="?", default=None)
    q.add_argument("instrument", nargs="?", default=None, help="Instrument id (packs)")
    q.add_argument("--name", default=None, help="Instrument name from 'player list'")
    q.add_argument("--folder", default=None, help="Where --name is looked for")
    q.add_argument("--track", type=int, default=0, help="Player track (default: a new one)")
    s.add_parser("status", help="State of the latest load")
    q = s.add_parser("preset", help="An instrument's own preset: preset TRACK NAME")
    q.add_argument("track", type=int)
    q.add_argument("name")
    s.add_parser("credits", help="Who made the loaded sounds, under which licence, and what they ask")
    q = s.add_parser("open", help="Show the Baciccia window (running app): open TRACK [sound|map|about|downloads|CATEGORY]")
    q.add_argument("track", type=int)
    q.add_argument("view", nargs="?", default="", help="sound, map, about, downloads, or a category such as Piano")
    s.add_parser("downloads", help="Verified sound libraries the app can download (nothing is downloaded)")
    q = s.add_parser("install", help="Download and install one: install ID --yes [--archive ZIP]")
    q.add_argument("library", help="Library id from 'player downloads'")
    q.add_argument("--yes", action="store_true", help="Agree to the download, its size and its licence")
    q.add_argument("--archive", default=None, help="A local ZIP of the same library instead of downloading it")
    q.add_argument("--no-wait", action="store_true", help="Return at once instead of following the install")
    s.add_parser("install-status", help="The sound library install that runs or ended last")
    s.add_parser("install-cancel", help="Stop the sound library install that runs")


def run_player(client: "McpClient", args: Any) -> int:
    """The application may run in another directory: file paths are sent absolute."""
    def path(p: str) -> str:
        return os.path.abspath(os.path.expanduser(p))

    cmd = args.player_cmd
    if cmd == "credits":
        data = client.read_resource("baccan://player/credits")
        if args.json:
            print(json.dumps(data, indent=2))
            return 0
        if not data.get("players"):
            print("No preset player in the project.")
        for p in data.get("players", []):
            sound = p.get("sound")
            if not sound:
                print(f"Track {p['track_id']}: {p['track_name']} - no sound loaded")
                continue
            print(f"Track {p['track_id']}: {sound['name']} ({sound['pack_name'] or sound['format']})")
            print(f"  by {', '.join(sound['authors']) or 'author not stated'} | "
                  f"{sound['licence'] or 'licence not stated'}")
            print(f"  source: {sound['source'] or 'not stated'}"
                  f"{' (version ' + sound['source_version'] + ')' if sound['source_version'] else ''}")
            for request in sound["requests"]:
                print(f"  the authors ask: {request}")
            counts: dict[tuple[str, str, str], int] = {}
            for s in p["samples"]:
                key = (s["author"], s["source"], s["licence"])
                counts[key] = counts.get(key, 0) + 1
            for (author, source, licence), count in sorted(counts.items()):
                print(f"  {count} sample(s): {author or 'author not stated'} | {source or 'source not stated'}"
                      f" | {licence or 'licence not stated'}")
        return 0

    if cmd == "list":
        payload: dict[str, Any] = {"query": args.query or None, "limit": args.limit}
        if args.folder:
            payload["folder"] = path(args.folder)
        if args.category:
            payload["category"] = args.category
        res = client.call_tool("player_library", payload)
        if args.json or not res.get("ok"):
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1
        for item in res["items"]:
            where = " / ".join(x for x in (item["library"], item["category"]) if x)
            ident = f" {item['instrument_id']}" if item["instrument_id"] else ""
            print(f"{item['name']}  [{where}]\n    {item['path']}{ident}")
        print(f"{res['count']} instrument(s)")
        if res["categories"] and not args.category:
            print("Categories: " + ", ".join(f"{c['name']} {c['count']}" for c in res["categories"]))
        if res["hidden"]:
            print(f"{res['hidden']} broken or redundant program(s) left out by the sound catalogue")
        for refused in res["refused"]:
            print(f"Refused: {refused['path']}: {refused['reason']}")
        return 0

    if cmd == "downloads":
        res = client.call_tool("player_sound_downloads", {})
        if args.json or not res.get("ok"):
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1
        for lib in res["libraries"]:
            print(f"{lib['id']}: {lib['name']} — {', '.join(lib['authors'])} — {lib['licence']} — "
                  f"{lib['download_bytes'] / 1e6:.0f} MB download — {lib['state']}")
        print(f"Installed in {res['packs_folder']}")
        return 0

    if cmd == "install":
        payload = {"library_id": args.library, "consent": bool(args.yes)}
        if args.archive:
            payload["archive"] = path(args.archive)
        res = client.call_tool("player_sound_install", payload)
        while not args.no_wait and res.get("ok") and res.get("state") == "running":
            time.sleep(0.5)
            res = client.call_tool("player_sound_status", {})
            if not args.json and res.get("state") == "running" and res.get("phase") == "download":
                print(f"\r{res['bytes'] / 1e6:.0f} of {res['total_bytes'] / 1e6:.0f} MB", end="", file=sys.stderr)
        if not args.no_wait:
            print(file=sys.stderr)
        print(json.dumps(res, indent=2 if args.json else None))
        return 0 if res.get("ok") and res.get("state") in ("done", "running") else 1
    if cmd == "install-status":
        res = client.call_tool("player_sound_status", {})
        print(json.dumps(res, indent=2 if args.json else None))
        return 0 if res.get("ok") else 1
    if cmd == "install-cancel":
        res = client.call_tool("player_sound_cancel", {})
        print(json.dumps(res, indent=2 if args.json else None))
        return 0 if res.get("ok") else 1

    if cmd == "load":
        payload = {"track_id": args.track, "wait_ms": 1000}
        if args.path:
            payload["path"] = path(args.path)
        if args.instrument:
            payload["instrument_id"] = args.instrument
        if args.name:
            payload["name"] = args.name
        if args.folder:
            payload["folder"] = path(args.folder)
        res = client.call_tool("player_load", payload)
        while res.get("state") == "loading":
            time.sleep(0.2)
            res = client.call_tool("player_status", {})
    elif cmd == "status":
        res = client.call_tool("player_status", {})
    elif cmd == "preset":
        res = client.call_tool("player_load_preset", {"track_id": args.track, "name": args.name})
    else:
        res = client.call_tool("player_open_editor", {"track_id": args.track, "view": args.view or None})
    print(json.dumps(res, indent=2 if args.json else None))
    return 0 if res.get("ok") else 1


def add_preset_info_arguments(q: Any) -> None:
    """What a preset says about itself (`info`): each flag one field."""
    q.add_argument("--description", default=None)
    q.add_argument("--category", default=None)
    q.add_argument("--tags", default=None, help="Comma-separated words")
    q.add_argument("--instrument", default=None)
    q.add_argument("--articulation", default=None)
    q.add_argument("--family", default=None)
    q.add_argument("--library", default=None)
    q.add_argument("--range", default=None, metavar="LOW-HIGH", help="Playable MIDI notes, e.g. 55-103")
    q.add_argument("--keyswitch", action="append", default=[], metavar="NOTE=NAME",
                   help="A key that switches articulation (repeatable), e.g. 24=Legato")
    q.add_argument("--cc", action="append", default=[], metavar="CC=NAME",
                   help="A controller the sound follows (repeatable), e.g. 1=Dynamics")
    q.add_argument("--info-json", default=None, help="The info object as JSON (other flags are added to it)")


def preset_info(args: Any) -> dict[str, Any] | None:
    info: dict[str, Any] = json.loads(args.info_json) if args.info_json else {}
    for key in ("description", "category", "instrument", "articulation", "family", "library"):
        if getattr(args, key) is not None:
            info[key] = getattr(args, key)
    if args.tags is not None:
        info["tags"] = [t.strip() for t in args.tags.split(",") if t.strip()]
    if args.range:
        low, _, high = args.range.partition("-")
        info["range_low"], info["range_high"] = int(low), int(high)
    if args.keyswitch:
        info["keyswitches"] = [{"note": int(n), "name": name} for n, _, name in (k.partition("=") for k in args.keyswitch)]
    if args.cc:
        info["controllers"] = [{"cc": int(n), "name": name} for n, _, name in (c.partition("=") for c in args.cc)]
    return info or None


def add_preset_parser(sub: Any) -> None:
    p = sub.add_parser("presets", help="Preset library: saved presets of every plugin, put one on a track")
    p.add_argument("--json", action="store_true", help="Print the raw reply")
    s = p.add_subparsers(dest="presets_cmd", required=True)
    q = s.add_parser("list", help="Saved presets of every plugin: list [WORDS]")
    q.add_argument("query", nargs="?", default="")
    q.add_argument("--plugin", default=None, help="Only this plugin id")
    q.add_argument("--category", default=None)
    q.add_argument("--tag", default=None)
    q.add_argument("--library", default=None)
    q.add_argument("--available", action="store_true", help="Only presets usable here")
    q.add_argument("--limit", type=int, default=200)
    q = s.add_parser("apply", help="Put a preset on a track in one step: apply PRESET_ID [--track T]")
    q.add_argument("preset_id")
    q.add_argument("--track", type=int, default=None, help="Target track (default: a new instrument track)")
    q.add_argument("--slot", type=int, default=None, help="-1 instrument, 0..3 insert")
    q.add_argument("--replace", action="store_true", help="Swap another plugin out of that insert slot")
    q.add_argument("--track-name", default=None)
    q = s.add_parser("save", help="Save a slot's sound as a preset: save NAME --track T [--slot S] [info flags]")
    q.add_argument("name")
    q.add_argument("--track", type=int, required=True)
    q.add_argument("--slot", type=int, default=-1, help="-1 instrument (default), 0..3 insert")
    add_preset_info_arguments(q)
    q = s.add_parser("info", help="Change what a preset says about itself: info PRESET_ID [flags]")
    q.add_argument("preset_id")
    q.add_argument("--replace-all", action="store_true", help="Drop the fields not given")
    add_preset_info_arguments(q)
    q = s.add_parser("delete", help="Delete a saved preset: delete PRESET_ID")
    q.add_argument("preset_id")


def run_preset(client: "McpClient", args: Any) -> int:
    cmd = args.presets_cmd
    if cmd == "list":
        payload: dict[str, Any] = {"limit": args.limit, "available_only": args.available}
        for key, value in (("query", args.query), ("plugin_id", args.plugin), ("category", args.category),
                           ("tag", args.tag), ("library", args.library)):
            if value:
                payload[key] = value
        res = client.call_tool("preset_library", payload)
        if args.json or not res.get("ok"):
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1
        for item in res["presets"]:
            info = item.get("info", {})
            what = " / ".join(x for x in (info.get("library"), info.get("instrument"), info.get("articulation"),
                                          info.get("category")) if x)
            flag = "" if item["available"] else f"  UNAVAILABLE: {item.get('reason')}"
            print(f"{item['name']}  [{item['plugin_name']}]{'  ' + what if what else ''}{flag}\n    {item['preset_id']}")
        print(f"{res['count']} preset(s) of {res['total']}")
        for bad in res["unreadable"]:
            print(f"Unreadable: {bad['path']}: {bad['reason']}")
        return 0
    if cmd == "apply":
        payload = {"preset_id": args.preset_id, "replace": args.replace}
        for key, value in (("track_id", args.track), ("slot_index", args.slot), ("track_name", args.track_name)):
            if value is not None:
                payload[key] = value
        res = client.call_tool("preset_apply", payload)
    elif cmd == "save":
        payload = {"track_id": args.track, "slot_index": args.slot, "name": args.name}
        if (info := preset_info(args)) is not None:
            payload["info"] = info
        res = client.call_tool("plugin_save_preset", payload)
    elif cmd == "info":
        res = client.call_tool("preset_set_info", {"preset_id": args.preset_id, "info": preset_info(args) or {},
                                                   "merge": not args.replace_all})
    else:
        res = client.call_tool("preset_delete", {"preset_id": args.preset_id})
    print(json.dumps(res, indent=2 if args.json else None))
    return 0 if res.get("ok") else 1


def add_layout_parser(sub: Any) -> None:
    p = sub.add_parser("layout", help="Named layouts of the panels (View > Layouts) and the main window")
    p.add_argument("--json", action="store_true", help="Print the raw reply")
    s = p.add_subparsers(dest="layout_cmd", required=True)
    s.add_parser("list", help="Saved layouts, and files that could not be read")
    q = s.add_parser("save", help="Save the current arrangement: save NAME [--replace] (running app)")
    q.add_argument("name")
    q.add_argument("--replace", action="store_true", help="Overwrite a layout of that name")
    q = s.add_parser("load", help="Arrange the panels as a saved layout: load NAME (running app)")
    q.add_argument("name")
    q = s.add_parser("rename", help="Rename a saved layout: rename NAME NEW_NAME")
    q.add_argument("name")
    q.add_argument("new_name")
    q = s.add_parser("delete", help="Delete a saved layout: delete NAME (cannot be undone)")
    q.add_argument("name")
    s.add_parser("reset", help="The default layout for the window's size (running app)")
    s.add_parser("window", help="The main window's size and state, and what is kept for the next start")


def run_layout(client: "McpClient", args: Any) -> int:
    cmd = args.layout_cmd
    if cmd == "window":
        data = client.read_resource("baccan://window")
        if args.json:
            print(json.dumps(data, indent=2))
            return 0
        if data.get("available"):
            state = "full screen" if data.get("fullscreen") else "maximised" if data.get("maximized") else "normal"
            where = f" at {data['x']},{data['y']}" if "x" in data else ""
            print(f"Window: {data['width']} x {data['height']}{where}, {state} ({data.get('video_driver', '')})")
        else:
            print(f"No window: {data.get('reason', 'not available')}")
        saved = data.get("saved", {})
        if saved.get("width"):
            print(f"Kept for the next start: {saved['width']} x {saved['height']}"
                  f"{', maximised' if saved.get('maximized') else ''}{', full screen' if saved.get('fullscreen') else ''}")
        else:
            print("Nothing kept yet: the next start uses the default size")
        return 0
    if cmd == "list":
        res = client.call_tool("layout_list", {})
        if args.json or not res.get("ok"):
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1
        for item in res["layouts"]:
            mark = "*" if item["name"] == res.get("current") else " "
            size = f"  ({item['window_width']} x {item['window_height']})" if item.get("window_width") else ""
            print(f"{mark} {item['name']}{size}")
        print(f"{res['count']} of at most {res['max']} layouts")
        for bad in res["unreadable"]:
            print(f"Unreadable: {bad['reason']}")
        return 0
    if cmd == "save":
        res = client.call_tool("layout_save", {"name": args.name, "replace": args.replace})
    elif cmd == "load":
        res = client.call_tool("layout_load", {"name": args.name})
    elif cmd == "rename":
        res = client.call_tool("layout_rename", {"name": args.name, "new_name": args.new_name})
    elif cmd == "delete":
        res = client.call_tool("layout_delete", {"name": args.name})
    else:
        res = client.call_tool("layout_reset", {})
    if args.json or not res.get("ok"):
        print(json.dumps(res, indent=2 if args.json else None))
    elif cmd == "delete":
        print(f"Deleted {res['deleted']}")
    elif cmd == "reset":
        print("The default layout applies on the next frame")
    else:
        print(f"{cmd.capitalize()}: {res['name']} ({res['file']})")
    return 0 if res.get("ok") else 1


def add_commands_parser(sub: Any) -> None:
    p = sub.add_parser("commands", help="Find a command of the application: where it is, its shortcut, the tool "
                                        "that does the same (Help > Search commands)")
    p.add_argument("query", nargs="*", help="Words to look for (none: every command)")
    p.add_argument("--category", help="Only this category (File, Timeline, Piano Roll...)")
    p.add_argument("--limit", type=int, help="Most results (1-200)")
    p.add_argument("--json", action="store_true", help="Print the reply as JSON")


def run_commands(client: "McpClient", args: Any) -> int:
    request: dict[str, Any] = {"query": " ".join(args.query)}
    if args.category:
        request["category"] = args.category
    if args.limit is not None:
        request["limit"] = args.limit
    res = client.call_tool("help_search_commands", request)
    if args.json or "error" in res:
        print(json.dumps(res, indent=2))
        return 1 if "error" in res else 0
    for c in res["commands"]:
        keys = f"  [{c['shortcut']}]" if c.get("shortcut") else ""
        print(f"{c['title']}{keys}")
        print(f"    where: {c['where']}")
        print(f"    {c['description']}")
        if c.get("mcp_tool"):
            print(f"    tool: {c['mcp_tool']}")
    if not res["commands"]:
        print(res.get("hint", "Nothing matches"))
    elif res["total_matches"] > res["count"]:
        print(f"... {res['total_matches'] - res['count']} more (--limit)")
    return 0


def add_instrument_parser(sub: Any) -> None:
    p = sub.add_parser("instrument", help="Installed instruments of third-party plugins (instrument definitions)")
    p.add_argument("--json", action="store_true", help="Print the raw reply")
    s = p.add_subparsers(dest="instrument_cmd", required=True)
    q = s.add_parser("list", help="Catalogue entries: list [WORDS], e.g. list violins nucleus")
    q.add_argument("query", nargs="*", default=[])
    q.add_argument("--library", default=None)
    q.add_argument("--kind", default=None, help="instrument, snapshot, ...")
    q.add_argument("--status", default=None, choices=["ready", "needs_capture", "unavailable"])
    q.add_argument("--rescan", action="store_true", help="Read the definitions and the libraries again")
    q.add_argument("--limit", type=int, default=100)
    q = s.add_parser("load", help="Put an instrument on a track: load ENTRY_ID [--track T]")
    q.add_argument("entry_id")
    q.add_argument("--track", type=int, default=None, help="An instrument track (default: a new one)")
    q.add_argument("--no-editor", action="store_true", help="Do not open the plugin's window")
    q = s.add_parser("capture", help="Save what the plugin holds as the entry's preset: capture ENTRY_ID --track T")
    q.add_argument("entry_id")
    q.add_argument("--track", type=int, required=True)
    q.add_argument("--name", default=None)
    q.add_argument("--force", action="store_true", help="Capture even if nothing seems loaded")
    s.add_parser("definitions", help="Definitions in use, their libraries and errors")


def run_instrument(client: "McpClient", args: Any) -> int:
    cmd = args.instrument_cmd
    if cmd == "definitions":
        print(json.dumps(client.read_resource("baccan://instruments/catalog"), indent=2))
        return 0
    if cmd == "list":
        payload: dict[str, Any] = {"limit": args.limit, "rescan": args.rescan}
        for key, value in (("query", " ".join(args.query)), ("library", args.library), ("kind", args.kind),
                           ("status", args.status)):
            if value:
                payload[key] = value
        res = client.call_tool("instrument_catalog", payload)
        if args.json or not res.get("ok"):
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1
        for e in res["entries"]:
            what = " / ".join(e[k] for k in ("instrument", "articulation", "family", "category") if e.get(k))
            why = f"  ({e['reason']})" if e.get("reason") else ""
            print(f"{e['name']}  [{e['library']}, {e['kind']}]  {e['status']}{why}\n    {what}\n    {e['entry_id']}")
        print(f"{res['count']} of {res['total']} entries; " +
              ", ".join(f"{k}: {v}" for k, v in res["by_status"].items()))
        if res.get("note"):
            print(res["note"])
        for bad in res["definition_errors"]:
            print(f"Definition not used: {bad['file']}: {bad['error']}")
        return 0
    if cmd == "load":
        payload = {"entry_id": args.entry_id, "open_editor": not args.no_editor}
        if args.track is not None:
            payload["track_id"] = args.track
        res = client.call_tool("instrument_load", payload)
        if not args.json and res.get("ok") and res.get("status") == "needs_capture":
            print(f"{res['plugin_name']} is on track {res['track_id']} (window: {res['editor']}).")
            for i, step in enumerate(res["steps"], 1):
                print(f"  {i}. {step}")
            print(f"Then: baccan_ctl.py instrument capture '{res['entry_id']}' --track {res['track_id']}")
            return 0
    else:
        payload = {"entry_id": args.entry_id, "track_id": args.track, "force": args.force}
        if args.name:
            payload["name"] = args.name
        res = client.call_tool("instrument_capture", payload)
    print(json.dumps(res, indent=2 if args.json else None))
    return 0 if res.get("ok") else 1


def parameter_value(text: str, as_text: bool) -> tuple[str, Any]:
    """The argument that carries a typed parameter value: a number is normalized, the rest is read as shown."""
    if not as_text:
        try:
            return "normalized_value", float(text)
        except ValueError:
            pass
    return "value_text", text


def run_sampler(client: "McpClient", args: Any) -> int:
    """The application may run in another directory: file paths are sent absolute."""
    def path(p: str) -> str:
        return os.path.abspath(os.path.expanduser(p))

    def note(value: str) -> Any:
        return int(value) if value.isdigit() else value

    def given(**values: Any) -> dict[str, Any]:
        return {k: v for k, v in values.items() if v is not None}

    cmd = args.sampler_cmd
    if cmd == "zones":
        data = client.read_resource("baccan://sampler/zones")
        if args.json:
            print(json.dumps(data, indent=2))
            return 0
        if not data.get("samplers"):
            print("No sampler in the project.")
        for sampler in data.get("samplers", []):
            print(f"Track {sampler['track_id']}: {sampler['track_name']} "
                  f"[instance_id={sampler['instance_id']}, {sampler['layout']}]")
            for z in sampler["zones"]:
                length = ("MISSING" if z["missing"] else
                          f"{(z['end'] - z['start']) / z['sample_rate']:.2f} s of {z['duration_s']:.2f} s")
                flags = [f for f, on in (("one-shot", z["one_shot"]), ("reverse", z["reverse"]),
                                         ("loop " + z["loop"], z["loop"] != "off"),
                                         (f"choke {z['choke_group']}", z["choke_group"] != 0),
                                         (f"rr {z['rr_group']}", z["rr_group"] != 0)) if on]
                print(f"  {z['zone_id']:3d}  keys {z['key_low']:3d}-{z['key_high']:<3d} root {z['root_note']:<4}"
                      f" vel {z['velocity_low']:3d}-{z['velocity_high']:<3d} [{z['start']}, {z['end']})"
                      f"  {z['name']} ({length}) {', '.join(flags)}")
        return 0

    if cmd == "credits":
        found = client.read_resource("baccan://sampler/zones").get("samplers", [])
        lines = [(s["track_name"], c) for s in found for c in s.get("credits", [])]
        for machine in client.read_resource("baccan://drums/pads").get("drum_machines", []):
            for pad in machine["pads"]:
                credit = (pad.get("sample") or {}).get("credit", {})
                if any(credit.values()):
                    lines.append((machine["track_name"], credit))
        if args.json:
            print(json.dumps([{"track": t, **c} for t, c in lines], indent=2))
            return 0
        if not lines:
            print("No credits recorded.")
        for track, c in lines:
            print(f"{track}: {c['author'] or 'unknown author'} | {c['licence'] or 'no licence recorded'}"
                  f" | {c['source'] or 'no source recorded'}")
        return 0

    if cmd == "load":
        payload = {"audio_path": path(args.file), "track_id": args.track, "auto_trim": args.trim,
                   "detect_root": not args.no_root}
        payload.update(given(**{k: getattr(args, k) for k in _SAMPLER_CREDIT}))
        res = client.call_tool("sampler_load", payload)
    elif cmd == "open":
        res = client.call_tool("sampler_open_editor", {"track_id": args.track, "view": args.view or None})
    elif cmd == "add":
        res = client.call_tool("sampler_add_samples", {"audio_paths": [path(f) for f in args.files],
                                                       "track_id": args.track, "spread": not args.no_spread})
    elif cmd == "set-zone":
        payload: dict[str, Any] = {"track_id": args.track}
        payload.update(given(zone_id=args.zone, name=args.name, loop=args.loop, detect_root=args.detect_root,
                             audio_path=path(args.file) if args.file else None))
        for key in _SAMPLER_NOTES:
            if getattr(args, key) is not None:
                payload[key] = note(getattr(args, key))
        payload.update(given(**{k: getattr(args, k) for k in _SAMPLER_WHOLE + _SAMPLER_NUMBERS + _SAMPLER_FLAGS}))
        if args.trim:
            payload["auto_trim"] = True
        payload.update(given(**{k: getattr(args, k) for k in _SAMPLER_CREDIT}))
        if args.credit_all:
            payload["credit_all_zones_of_file"] = True
        res = client.call_tool("sampler_set_zone", payload)
    elif cmd == "clear-zone":
        which = {"all": True} if args.zone == "all" else {"zone_id": int(args.zone)}
        res = client.call_tool("sampler_clear_zone", {"track_id": args.track, **which})
    elif cmd == "slice":
        payload = {"track_id": args.track, "method": args.method, "one_shot": not args.gated,
                   "cut_self": not args.overlap, "write_midi": args.midi}
        payload.update(given(zone_id=args.zone, sensitivity=args.sensitivity, bpm=args.bpm,
                             beats_per_slice=args.beats_per_slice, count=args.count,
                             base_key=note(args.base_key) if args.base_key else None, at_beat=args.at,
                             source_bpm=args.source_bpm))
        res = client.call_tool("sampler_slice", payload)
    elif cmd == "send-clip":
        res = client.call_tool("sampler_send_clip", {"track_id": args.track, "clip_id": args.clip,
                                                     "target_track_id": args.to, "auto_trim": args.trim})
    elif cmd == "record":
        payload = {"action": args.action}
        if args.action == "start":
            payload.update({"source": args.source, "input": args.input - 1, "stereo": args.stereo})
        elif args.action == "stop":
            payload.update({"track_id": args.track, "auto_trim": not args.no_trim,
                            "detect_root": not args.no_root})
        res = client.call_tool("sampler_record", payload)
    else:
        payload = {"source_track_id": args.source, "target_track_id": args.track}
        payload.update(given(start_beat=args.start, end_beat=args.end))
        res = client.call_tool("sampler_resample", payload)

    if args.json:
        print(json.dumps(res, indent=2))
        return 0 if res.get("ok") and not res.get("unread_files") else 1
    if not res.get("ok"):
        print(f"Refused: {res.get('error')}", file=sys.stderr)
        return 1
    if res.get("message"):
        print(f"Track {res.get('track_id')}: {res['message']}")
    elif "recording" in res:
        state = f"recording {res['source']} {res['seconds']:.1f} s, peak {res['peak']:.3f}" \
            if res["recording"] else "not recording"
        print(state)
    else:
        print("ok" + (f" (zone {res['zone_id']})" if "zone_id" in res else ""))
    return 1 if res.get("unread_files") else 0  # some of the files were not loaded


# ---- Every tool and resource, from their own descriptions --------------------------------------


def list_tools(client: "McpClient") -> dict[str, dict[str, Any]]:
    return {t["name"]: t for t in client.request("tools/list")["result"]["tools"]}


def invoke(client: "McpClient", name: str, arguments: dict[str, Any]) -> tuple[dict[str, Any], bool]:
    """The reply of a tool and whether it failed."""
    resp = client.request("tools/call", {"name": name, "arguments": arguments})
    if "error" in resp:
        return {"ok": False, "error": resp["error"].get("message", "MCP error")}, True
    result = resp["result"]
    content = result.get("structuredContent", {})
    return content, bool(result.get("isError")) or content.get("ok") is False


def tool_arguments(tool: dict[str, Any], words: list[str]) -> dict[str, Any]:
    """`--name value` pairs (or `--name=value`) typed by the tool's schema; JSON for lists and objects."""
    schema = tool.get("inputSchema", {})
    properties = schema.get("properties") or {}
    out: dict[str, Any] = {}
    i = 0
    while i < len(words):
        word = words[i]
        if not word.startswith("--"):
            raise RuntimeError(f"expected --argument, got {word!r}")
        key, equals, text = word[2:].partition("=")
        key = key.replace("-", "_")
        if key not in properties:
            valid = ", ".join(sorted(properties)) or "none"
            raise RuntimeError(f"{tool['name']} has no argument {key!r}; arguments: {valid}")
        i += 1
        if not equals:
            if i < len(words) and not words[i].startswith("--"):
                text = words[i]
                i += 1
            elif properties[key].get("type") == "boolean":
                text = "true"
            else:
                raise RuntimeError(f"--{key} needs a value")
        kind = properties[key].get("type")
        if kind == "string":
            out[key] = text
            continue
        try:
            out[key] = json.loads(text)
        except json.JSONDecodeError:
            if kind in ("integer", "number", "boolean", "array", "object"):
                raise RuntimeError(f"--{key} takes a JSON {kind}, got {text!r}") from None
            out[key] = text
    return out


def run_tools(client: "McpClient", args: Any) -> int:
    tools = list_tools(client)
    if args.name and args.name in tools:
        print(json.dumps(tools[args.name], indent=2))
        return 0
    needle = (args.name or "").lower()
    found = [t for n, t in sorted(tools.items()) if needle in n.lower()]
    if args.json:
        print(json.dumps(found, indent=2))
    else:
        for t in found:
            required = t.get("inputSchema", {}).get("required", [])
            print(f"{t['name']}({', '.join(required)})")
            print(f"    {t.get('description', '')}")
    return 0 if found else 1


def run_resources(client: "McpClient") -> int:
    for r in client.request("resources/list")["result"]["resources"]:
        print(f"{r['uri']}\n    {r.get('name', '')}")
    templates = client.request("resources/templates/list")
    for r in templates.get("result", {}).get("resourceTemplates", []):
        print(f"{r['uriTemplate']}\n    {r.get('name', '')}")
    return 0


def substitute(value: Any, saved: dict[str, Any]) -> Any:
    """`"$step.field"` becomes that value of an earlier step; `${step.field}` is replaced in a string."""
    if isinstance(value, dict):
        return {k: substitute(v, saved) for k, v in value.items()}
    if isinstance(value, list):
        return [substitute(v, saved) for v in value]
    if not isinstance(value, str):
        return value

    def lookup(path: str) -> Any:
        node: Any = saved
        for part in path.split("."):
            try:
                node = node[int(part)] if isinstance(node, list) else node[part]
            except (KeyError, IndexError, ValueError, TypeError):
                raise RuntimeError(f"${path}: no earlier step gave that value") from None
        return node

    whole = re.fullmatch(r"\$([A-Za-z_][\w-]*(?:\.[\w-]+)*)", value)
    if whole:
        return lookup(whole.group(1))
    return re.sub(r"\$\{([^}]+)\}", lambda m: str(lookup(m.group(1))), value)


def run_batch(client: "McpClient", args: Any) -> int:
    """One JSON object per line: {"tool": NAME, "args": {...}} or {"read": URI}, with an optional
    "id" under which later lines use the reply ($id.field)."""
    stream = sys.stdin if args.file == "-" else open(args.file, encoding="utf-8")  # noqa: SIM115
    saved: dict[str, Any] = {}
    failed = 0
    with stream:
        for number, line in enumerate(stream, 1):
            if not line.strip() or line.lstrip().startswith(("#", "//")):
                continue
            try:
                step = json.loads(line)
                if "read" in step:
                    result, bad = client.read_resource(substitute(step["read"], saved)), False
                else:
                    result, bad = invoke(client, step["tool"], substitute(step.get("args", {}), saved))
            except (RuntimeError, KeyError, json.JSONDecodeError) as e:
                result, bad = {"ok": False, "error": str(e)}, True
                step = {}
            if "id" in step:
                saved[step["id"]] = result
            print(json.dumps({"line": number, **({"id": step["id"]} if "id" in step else {}), "ok": not bad,
                              "result": result}))
            if bad:
                failed += 1
                if not args.keep_going:
                    break
    return 1 if failed else 0


def add_generic_parsers(sub: Any) -> None:
    p = sub.add_parser("tools", help="Every MCP tool: tools [WORD]; tools NAME shows its schema")
    p.add_argument("name", nargs="?", default="")
    p.add_argument("--json", action="store_true", default=argparse.SUPPRESS, help="Print the raw list")
    p = sub.add_parser("do", help="Any tool with --argument value pairs: do track_create --name Bass --kind instrument")
    p.add_argument("name")
    p.add_argument("words", nargs=argparse.REMAINDER, metavar="--ARG VALUE")
    p = sub.add_parser("call", help="Any tool with its arguments as one JSON object")
    p.add_argument("name")
    p.add_argument("arguments", nargs="?", default="{}", help="JSON object, or - to read it from stdin")
    sub.add_parser("resources", help="Every MCP resource and resource template")
    p = sub.add_parser("read", help="Read a resource: read baccan://project/summary")
    p.add_argument("uri")
    p = sub.add_parser("batch", help="Many calls in one session, from a file of JSON lines (- for stdin)")
    p.add_argument("file")
    p.add_argument("--keep-going", action="store_true", help="Run the remaining lines after a failure")
    p = sub.add_parser("activity", help="What the application is doing in the background (baccan://activity)")
    p.add_argument("--json", action="store_true", default=argparse.SUPPRESS, help="Print the resource as it is")
    p.add_argument("--watch", type=float, default=0.0, metavar="SECONDS",
                   help="Print it again every second until nothing runs (at most SECONDS)")
    p.add_argument("--cancel", type=int, default=None, metavar="ID", help="Ask a running job to stop")


def _print_activity(data: dict[str, Any]) -> None:
    print(("Busy: " if data.get("busy") else "Idle") + (data["summary"] if data.get("busy") else ""))
    for job in data.get("jobs", []):
        text = job["label"] + (f": {job['detail']}" if job.get("detail") else "")
        if job["state"] == "running":
            progress = "" if job.get("progress") is None else f" {round(job['progress'] * 100)}%"
            extra = " - the window waits for it" if job.get("on_ui_thread") else ""
            extra += " - cancelling" if job.get("cancel_requested") else (" - can be cancelled" if job.get("cancellable") else "")
            print(f"  #{job['id']} {text}  [running{progress}, {job['elapsed_s']:.1f} s{extra}]")
        else:
            outcome = f": {job['message']}" if job.get("message") else ""
            print(f"  #{job['id']} {text}  [{job['state']}{outcome}, took {job['elapsed_s']:.1f} s, "
                  f"{job.get('finished_ago_s', 0):.1f} s ago]")
    slow = data.get("slow_frames", [])
    if slow:
        print("Slow UI frames (latest last):")
        for frame in slow[-5:]:
            print(f"  {frame['total_ms']:.0f} ms, {frame['ago_s']:.0f} s ago: {frame['parts']}")


def run_activity(client: "McpClient", args: Any) -> int:
    if args.cancel is not None:
        result, bad = invoke(client, "activity_cancel", {"id": args.cancel})
        print(result.get("error") if bad else f"Asked job #{args.cancel} to stop")
        return 1 if bad else 0
    deadline = time.monotonic() + max(0.0, args.watch)
    while True:
        data = client.read_resource("baccan://activity")
        if getattr(args, "json", False):
            print(json.dumps(data, indent=2))
        else:
            _print_activity(data)
        if not data.get("busy") or time.monotonic() >= deadline:
            return 0
        time.sleep(1.0)
        print()


def run_generic(client: "McpClient", args: Any) -> int | None:
    if args.cmd == "activity":
        return run_activity(client, args)
    if args.cmd == "tools":
        return run_tools(client, args)
    if args.cmd in ("do", "call"):
        if args.cmd == "do":
            tools = list_tools(client)
            if args.name not in tools:
                raise RuntimeError(f"no tool named {args.name!r} (see: tools)")
            arguments = tool_arguments(tools[args.name], args.words)
        else:
            text = sys.stdin.read() if args.arguments == "-" else args.arguments
            try:
                arguments = json.loads(text)
            except json.JSONDecodeError as e:
                raise RuntimeError(f"the arguments are not JSON: {e}") from None
        result, bad = invoke(client, args.name, arguments)
        print(json.dumps(result, indent=2))
        return 1 if bad else 0
    if args.cmd == "resources":
        return run_resources(client)
    if args.cmd == "read":
        print(json.dumps(client.read_resource(args.uri), indent=2))
        return 0
    if args.cmd == "batch":
        return run_batch(client, args)
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="Baccan Studio & First-Party Plugin CLI Controller")
    parser.add_argument("--socket", default=default_socket_path(), help="Path to MCP Unix socket")
    parser.add_argument("--binary", default=None, help="Run against a headless baccan-studio binary (implies --headless)")
    parser.add_argument("--headless", action="store_true",
                        help="Work in a separate headless session instead of the running application")
    parser.add_argument("--project", default=None, help="Project the headless session opens")
    parser.add_argument("--config-dir", default=None, help="Settings folder of the headless session (default: temporary)")
    parser.add_argument("--log", default=None, help="Append the headless session's stderr to this file")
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
    p_load.add_argument("--replace", action="store_true", help="Swap the effect already in --slot (else refused)")
    p_load.add_argument("plugin_id", help="Plugin ID (e.g. baccan.synth, baccan.reverb, baccan.chorus)")

    p_set = sub.add_parser("set-param", help="Set a plugin parameter by name/slug or numeric ID")
    p_set.add_argument("--instance", type=int, default=0, help="Target plugin instance_id")
    p_set.add_argument("--track", type=int, default=1, help="Target track_id (if --instance not set)")
    p_set.add_argument("--slot", type=int, default=-1, help="-1 for Instrument, 0..3 for FX insert")
    p_set.add_argument("param", help="Parameter ID, human name, or snake_case slug (e.g. unison_voices)")
    p_set.add_argument("value", help="Normalized value in [0.0, 1.0], or the value as the parameter shows it "
                                     "(\"1.2 kHz\", \"-6 dB\", \"Low Pass 24\")")
    p_set.add_argument("--text", action="store_true",
                       help="Read the value as the parameter shows it even if it is a bare number")

    p_batch = sub.add_parser("set-batch", help="Set multiple plugin parameters in a single atomic undo step")
    p_batch.add_argument("--instance", type=int, default=0, help="Target plugin instance_id")
    p_batch.add_argument("--track", type=int, default=1, help="Target track_id (if --instance not set)")
    p_batch.add_argument("--slot", type=int, default=-1, help="-1 for Instrument, 0..3 for FX insert")
    p_batch.add_argument("assignments", nargs="+",
                         help="key=value pairs; a number is normalized 0..1, anything else is the value as the "
                              "parameter shows it (e.g. unison_voices=1.0 \"cutoff=1.2 kHz\")")

    p_preset = sub.add_parser("load-preset", help="Load a factory preset by name or index")
    p_preset.add_argument("--instance", type=int, default=0, help="Target plugin instance_id")
    p_preset.add_argument("--track", type=int, default=1, help="Target track_id (if --instance not set)")
    p_preset.add_argument("--slot", type=int, default=-1, help="-1 for Instrument, 0..3 for FX insert")
    p_preset.add_argument("preset", help="Preset name or 0-based index")

    p_editor = sub.add_parser(
        "open-editor",
        help="Show or hide a first-party effect's editor window in the running application",
    )
    p_editor.add_argument("--instance", type=int, default=0, help="Target plugin instance_id")
    p_editor.add_argument("--track", type=int, default=1, help="Target track_id (if --instance not set)")
    p_editor.add_argument("--slot", type=int, default=0, help="FX insert 0..3")
    p_editor.add_argument("--close", action="store_true", help="Hide the editor instead")

    p_read = sub.add_parser(
        "readings",
        help="Live readings of a Baccan Meter, Bus Compressor or Limiter (levels, gain reduction, loudness)",
    )
    p_read.add_argument("--instance", type=int, default=0, help="Target plugin instance_id")
    p_read.add_argument("--track", type=int, default=1, help="Target track_id (if --instance not set)")
    p_read.add_argument("--slot", type=int, default=0, help="FX insert 0..3")
    p_read.add_argument("--reset", action="store_true", help="Compressor and Limiter: clear the maxima after reading")

    def slot_target(parser: argparse.ArgumentParser, default_slot: int = 0) -> None:
        parser.add_argument("--instance", type=int, default=0, help="Target plugin instance_id")
        parser.add_argument("--track", type=int, default=1, help="Target track_id (if --instance not set)")
        parser.add_argument("--slot", type=int, default=default_slot, help="-1 for Instrument, 0..3 for FX insert")

    p_bypass = sub.add_parser("bypass", help="Bypass an effect insert or turn it back on: bypass on|off (one undo step)")
    slot_target(p_bypass)
    p_bypass.add_argument("state", choices=["on", "off"], help="on: bypass the effect; off: turn it back on")

    p_compare = sub.add_parser("compare", help="A/B compare of a plugin's settings: compare switch|copy|status")
    slot_target(p_compare, -1)
    p_compare.add_argument("action", choices=["switch", "copy", "status"])

    p_rand = sub.add_parser("randomize", help="Move every parameter of a plugin a random amount (one undo step)")
    slot_target(p_rand, -1)
    p_rand.add_argument("--amount", type=float, default=None, help="0.05..1 of each range (default: the setting)")
    p_rand.add_argument("--seed", type=int, default=None, help="Repeatable randomness")

    p_step = sub.add_parser("preset-step", help="Load the next or previous preset of a plugin: preset-step next|prev")
    slot_target(p_step, -1)
    p_step.add_argument("direction", choices=["next", "prev"])

    p_fav = sub.add_parser("favorite", help="Star a preset (listed first in the editor): favorite PLUGIN_ID PRESET [--off]")
    p_fav.add_argument("plugin_id", help="e.g. baccan.compressor")
    p_fav.add_argument("preset", help="The preset's name")
    p_fav.add_argument("--off", action="store_true", help="Remove the star instead")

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
        help="Split an audio clip into 3 frequency bands (method band_split; not real stem separation)",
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

    p_scope = sub.add_parser(
        "play-scope", help="Play the whole song or one MIDI clip alone: play-scope [song | clip TRACK CLIP]")
    p_scope.add_argument("scope", nargs="?", choices=["song", "clip"], help="Omit to show it")
    p_scope.add_argument("track", nargs="?", type=int, help="clip: the track id")
    p_scope.add_argument("clip", nargs="?", type=int, help="clip: the clip id")

    p_markers = sub.add_parser(
        "markers", help="List / add / rename / move / delete Timeline markers"
    )
    p_markers.add_argument("action", nargs="?", default="list",
                           choices=["list", "add", "rename", "move", "rm"])
    p_markers.add_argument("args", nargs="*",
                           help="add BEAT [NAME] | rename ID NAME | move ID BEAT | rm ID")

    p_video = sub.add_parser(
        "video", help="The project's video for scoring to picture: show | set | clear | import-sound")
    p_video.add_argument("action", nargs="?", default="show",
                         choices=["show", "set", "clear", "import-sound"])
    p_video.add_argument("--path", help="set: the video file (MP4/H.264, MOV, MKV, WebM)")
    p_video.add_argument("--start-beat", type=float, help="set: Timeline beat where the video starts")
    p_video.add_argument("--offset", type=float, help="set: seconds into the file where playback starts")
    p_video.add_argument("--opacity", type=float, help="set: 0..1")

    p_lyrics = sub.add_parser(
        "lyrics", help="The song's lyrics for the Teleprompter: show | set | add | move | length | text | rm | clear")
    p_lyrics.add_argument("action", nargs="?", default="show",
                          choices=["show", "set", "add", "move", "length", "text", "rm", "clear"])
    p_lyrics.add_argument("args", nargs="*",
                          help="add BEAT TEXT | move ID BEAT | length ID BEATS | text ID TEXT | rm ID")
    p_lyrics.add_argument("--file", help="set: read the text from this file ('-' = standard input)")
    p_lyrics.add_argument("--text", help="set: the text itself (one line per line)")
    p_lyrics.add_argument("--start-beat", type=float, help="set: where the first line goes (song without lyrics)")
    p_lyrics.add_argument("--line-beats", type=float, help="set/add: length of a new line in beats (default 4)")

    p_clip = sub.add_parser(
        "clip",
        help="Edit clips: split | merge | merge-all | duplicate | paste | rename | trim | params | "
             "save-sample TRACK CLIP [NAME] | tempo T:C ... (follow the project tempo) | mute T:C ... | unmute T:C ..."
    )
    p_clip.add_argument("action", choices=["split", "merge", "merge-all", "duplicate", "paste", "rename", "trim", "params", "save-sample", "tempo", "mute", "unmute"])
    p_clip.add_argument(
        "args", nargs="*",
        help="split TRACK CLIP BEAT | merge TRACK CLIP CLIP [CLIP ...] | merge-all TRACK | duplicate T:C [T:C ...] | paste BEAT T:C [T:C ...] | "
             "rename TRACK CLIP NAME | trim TRACK CLIP NEW_START | params TRACK CLIP | tempo T:C [T:C ...]",
    )
    p_clip.add_argument("--follow", action=argparse.BooleanOptionalAction, default=None,
                        help="tempo: follow the project tempo (--no-follow: the file's own speed)")
    p_clip.add_argument("--keep-pitch", action=argparse.BooleanOptionalAction, default=None,
                        help="tempo: time-stretch (--no-keep-pitch: the pitch follows the speed)")
    p_clip.add_argument("--source-bpm", type=float, help="tempo: the tempo the audio was made at")
    p_clip.add_argument("--offset", type=float, default=0.0, help="duplicate: shift in beats")
    p_clip.add_argument("--target", type=int, default=0, help="paste: put every clip on this track")
    p_clip.add_argument("--gain", type=float, help="params: clip gain in dB (audio clips)")
    p_clip.add_argument("--fade-in", type=float, help="params: fade-in length in beats")
    p_clip.add_argument("--fade-out", type=float, help="params: fade-out length in beats")

    p_trackedit = sub.add_parser(
        "track", help="Edit tracks: move TRACK INDEX | duplicate TRACK | color TRACK #RRGGBB | "
                     "output TRACK GROUP|master | group TRACK... [--name NAME] | freeze TRACK | "
                     "unfreeze TRACK | bounce TRACK [--clips ID,ID] (render in place)"
    )
    p_trackedit.add_argument("action", choices=["move", "duplicate", "color", "output", "group",
                                                "freeze", "unfreeze", "bounce"])
    p_trackedit.add_argument("args", nargs="+")
    p_trackedit.add_argument("--name", default="Group", help="group: name of the new Group track")
    p_trackedit.add_argument("--clips", help="bounce: render only these clips of the track (ids, comma separated)")

    p_stems_out = sub.add_parser(
        "export-stems",
        help="Write one file per track (+ master) into a folder (M24): export-stems [DIR] [--format wav24|flac|...]",
    )
    p_stems_out.add_argument("directory", nargs="?", default=None)
    p_stems_out.add_argument("--format", default="wav24")
    p_stems_out.add_argument("--no-master", action="store_true")

    p_cc = sub.add_parser(
        "controller",
        help="Draw a controller curve in a MIDI clip (M25): controller TRACK CLIP cc|bend|pressure [NUMBER] BEAT:VALUE ... "
             "(VALUE 0..1; no points removes the lane)",
    )
    p_cc.add_argument("track", type=int)
    p_cc.add_argument("clip", type=int)
    p_cc.add_argument("kind", choices=["cc", "bend", "pressure"])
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

    p_save = sub.add_parser(
        "save", help="Save the project: save (current file) | save PATH (Save As; .baccan is appended)"
    )
    p_save.add_argument("path", nargs="?", help="Target file (relative to the current directory)")
    p_title = sub.add_parser("title", help="Set the project title (undoable): title \"My Song\"")
    p_title.add_argument("title")

    p_harmony = sub.add_parser("harmony", help="Show the key and chords of the project's MIDI")
    p_harmony.add_argument("--tracks", type=int, nargs="+", default=[], metavar="ID", help="Track ids")
    p_harmony.add_argument("--clips", type=int, nargs="+", default=[], metavar="ID", help="Clip ids")

    add_tune_parser(sub)
    add_audio_parser(sub)
    p_drums = sub.add_parser(
        "drums",
        help="Drum machine pad samples: drums pads | set-pad TRACK PAD FILE | clear-pad TRACK PAD",
    )
    drums_sub = p_drums.add_subparsers(dest="drums_cmd", required=True)
    p_drums_pads = drums_sub.add_parser("pads", help="List every drum machine's pads and samples")
    p_drums_pads.add_argument("--json", action="store_true")
    p_drums_set = drums_sub.add_parser("set-pad", help="Load an audio file into a pad (one undo step)")
    p_drums_set.add_argument("track", type=int)
    p_drums_set.add_argument("pad", help="Pad index 0-15, MIDI note 36-51 or name (kick, closed_hat)")
    p_drums_set.add_argument("file", help="Audio file")
    p_drums_set.add_argument("--trim", action="store_true", help="Trim leading and trailing silence")
    p_drums_set.add_argument("--normalize", action="store_true", help="Normalize the peak to -1 dBFS")
    p_drums_set.add_argument("--remove-dc", action="store_true", help="Remove the DC offset")
    p_drums_set.add_argument("--fade", action="store_true", help="Short fade-in and fade-out")
    p_drums_clear = drums_sub.add_parser("clear-pad", help="Remove a pad's sample (synth voice again)")
    p_drums_clear.add_argument("track", type=int)
    p_drums_clear.add_argument("pad", help="Pad index 0-15, MIDI note 36-51 or name")

    add_sampler_parser(sub)
    add_player_parser(sub)
    add_preset_parser(sub)
    add_layout_parser(sub)
    add_commands_parser(sub)
    add_instrument_parser(sub)

    sub.add_parser("undo", help="Undo the last CommandBus action")
    sub.add_parser("redo", help="Redo the last undone CommandBus action")

    add_generic_parsers(sub)

    args = parser.parse_args()
    try:
        client = McpClient(args.socket, args.binary, args.headless, args.project, args.config_dir, args.log)
    except (RuntimeError, OSError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    try:
        handled = run_generic(client, args)
        if handled is not None:
            return handled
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
                    "replace": args.replace,
                },
            )
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1

        if args.cmd == "set-param":
            key, value = parameter_value(args.value, args.text)
            call_args: dict[str, Any] = {key: value}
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
            params_map: dict[str, Any] = {}
            for item in args.assignments:
                if "=" not in item:
                    raise ValueError(f"Expected key=value assignment, got: {item}")
                k, v = item.split("=", 1)
                params_map[k] = parameter_value(v, False)[1]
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

        if args.cmd == "open-editor":
            call_args = {"open": not args.close}
            if args.instance > 0:
                call_args["instance_id"] = args.instance
            else:
                call_args["track_id"] = args.track
                call_args["slot_index"] = args.slot
            res = client.call_tool("plugin_open_editor", call_args)
            print(json.dumps(res, indent=2))
            return 0 if res.get("ok") else 1

        if args.cmd in ("bypass", "compare", "randomize", "preset-step"):
            call_args: dict[str, Any] = {}
            if args.instance > 0:
                call_args["instance_id"] = args.instance
            else:
                call_args["track_id"] = args.track
                call_args["slot_index"] = args.slot
            if args.cmd == "bypass":
                call_args["bypassed"] = args.state == "on"
                res = client.call_tool("plugin_set_bypass", call_args)
            elif args.cmd == "compare":
                call_args["action"] = args.action
                res = client.call_tool("plugin_compare", call_args)
            elif args.cmd == "randomize":
                if args.amount is not None:
                    call_args["amount"] = args.amount
                if args.seed is not None:
                    call_args["seed"] = args.seed
                res = client.call_tool("plugin_randomize", call_args)
            else:
                call_args["step"] = 1 if args.direction == "next" else -1
                res = client.call_tool("plugin_load_preset", call_args)
            print(json.dumps(res, indent=2))
            if not res.get("ok"):
                print(f"Error: {res.get('error', 'refused')}", file=sys.stderr)
            return 0 if res.get("ok") else 1

        if args.cmd == "favorite":
            current = client.read_resource("baccan://settings").get("favorite_presets", [])
            key = f"{args.plugin_id}/{args.preset}"
            wanted = [f for f in current if f != key] if args.off else (current if key in current else current + [key])
            res = client.call_tool("settings_set", {"path": "favorite_presets", "value": wanted})
            if not res.get("ok"):
                print(f"Error: {res.get('error', 'settings_set failed')}", file=sys.stderr)
                return 1
            print(json.dumps({"favorite_presets": wanted}, indent=2))
            return 0

        if args.cmd == "readings":
            instance = args.instance or slot_instance(client, args.track, args.slot)
            if instance <= 0:
                print(f"No plugin on track {args.track} slot {args.slot}", file=sys.stderr)
                return 1
            call_args = {"instance_id": instance}
            if args.reset:
                call_args["reset"] = True
            res = client.call_tool("analyzer_read", call_args)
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

        if args.cmd == "play-scope":
            if args.scope is None:
                shown = client.read_resource("baccan://project/summary").get("play_scope", {})
                res = {"ok": True, "play_scope": shown}
            else:
                scope_args: dict[str, Any] = {"scope": args.scope}
                if args.track is not None:
                    scope_args["track_id"] = args.track
                if args.clip is not None:
                    scope_args["clip_id"] = args.clip
                res = client.call_tool("transport_set_play_scope", scope_args)
            if not res.get("ok"):
                print(res.get("error", "refused"), file=sys.stderr)
                return 1
            shown = res.get("play_scope", {})
            if shown.get("scope") == "clip":
                print(f"Playing clip {shown['clip_id']} of track {shown['track_id']} alone: "
                      f"{shown['start_beat']:g} - {shown['end_beat']:g} beats")
            else:
                print("Playing the whole song")
            return 0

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

        if args.cmd == "video":
            if args.action == "show":
                video = client.read_resource("baccan://project/summary").get("video")
                print(json.dumps(video, indent=2) if video else "No video")
                return 0
            if args.action == "set":
                payload = {}
                if args.path is not None:
                    payload["path"] = os.path.abspath(args.path)
                if args.start_beat is not None:
                    payload["start_beat"] = args.start_beat
                if args.offset is not None:
                    payload["offset_seconds"] = args.offset
                if args.opacity is not None:
                    payload["opacity"] = args.opacity
                res = client.call_tool("video_set", payload)
            elif args.action == "clear":
                res = client.call_tool("video_clear", {})
            else:
                res = client.call_tool("video_import_sound", {})
            print(json.dumps(res))
            return 0 if res.get("ok") else 1

        if args.cmd == "lyrics":
            a = args.args
            if args.action == "show":
                lines = client.read_resource("baccan://project/summary").get("lyrics") or []
                if not lines:
                    print("No lyrics")
                for line in lines:
                    print(f"{line['line_id']:>4}  beat {line['start_beat']:>8.2f}  +{line['length_beats']:<6.2f} "
                          f"{line['text']}")
                return 0
            if args.action == "set":
                if args.file is not None:
                    text = sys.stdin.read() if args.file == "-" else Path(args.file).read_text(encoding="utf-8")
                elif args.text is not None:
                    text = args.text
                else:
                    print("lyrics set needs --file or --text", file=sys.stderr)
                    return 2
                payload = {"text": text}
                if args.start_beat is not None:
                    payload["start_beat"] = args.start_beat
                if args.line_beats is not None:
                    payload["line_beats"] = args.line_beats
                res = client.call_tool("lyrics_set_text", payload)
            elif args.action == "clear":
                res = client.call_tool("lyrics_clear", {})
            elif args.action == "add" and len(a) >= 2:
                payload = {"start_beat": float(a[0]), "text": " ".join(a[1:])}
                if args.line_beats is not None:
                    payload["length_beats"] = args.line_beats
                res = client.call_tool("lyrics_line_add", payload)
            elif args.action == "rm" and len(a) == 1:
                res = client.call_tool("lyrics_line_delete", {"line_id": int(a[0])})
            elif args.action in ("move", "length", "text") and len(a) >= 2:
                key = {"move": "start_beat", "length": "length_beats", "text": "text"}[args.action]
                value = " ".join(a[1:]) if key == "text" else float(a[1])
                res = client.call_tool("lyrics_line_update", {"line_id": int(a[0]), key: value})
            else:
                print("usage: lyrics add BEAT TEXT | move ID BEAT | length ID BEATS | text ID TEXT | rm ID",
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
                elif args.action == "save-sample" and len(a) >= 2:
                    payload = {"track_id": int(a[0]), "clip_id": int(a[1])}
                    if len(a) > 2:
                        payload["name"] = " ".join(a[2:])
                    res = client.call_tool("clip_save_sample", payload)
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
                elif args.action in ("mute", "unmute") and a:
                    res = client.call_tool("clip_set_muted", {"clips": [ref(x) for x in a],
                                                              "muted": args.action == "mute"})
                elif args.action == "tempo" and a:
                    payload = {"clips": [ref(x) for x in a]}
                    for key, value in (("follow_tempo", args.follow), ("preserve_pitch", args.keep_pitch),
                                       ("source_bpm", args.source_bpm)):
                        if value is not None:
                            payload[key] = value
                    res = client.call_tool("clip_set_tempo", payload)
                else:
                    raise ValueError("bad arguments")
            except (ValueError, IndexError):
                print("Usage: clip split TRACK CLIP BEAT | merge TRACK CLIP CLIP ... | merge-all TRACK | duplicate T:C ... | paste BEAT T:C ... | "
                      "rename TRACK CLIP NAME | trim TRACK CLIP NEW_START | params TRACK CLIP "
                      "[--gain DB] [--fade-in B] [--fade-out B] | tempo T:C ... [--follow|--no-follow] "
                      "[--keep-pitch|--no-keep-pitch] [--source-bpm BPM]", file=sys.stderr)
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
                    payload = {"track_id": int(a[0])}
                    if args.action == "bounce" and args.clips:
                        payload["clip_ids"] = [int(x) for x in args.clips.split(",")]
                    res = client.call_tool("track_" + args.action, payload)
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
                                                           "kind": {"bend": "pitch_bend", "pressure": "channel_pressure"}.get(args.kind, "cc"),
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

        if args.cmd == "sampler":
            return run_sampler(client, args)

        if args.cmd == "presets":
            return run_preset(client, args)

        if args.cmd == "layout":
            return run_layout(client, args)

        if args.cmd == "commands":
            return run_commands(client, args)

        if args.cmd == "instrument":
            return run_instrument(client, args)

        if args.cmd == "player":
            return run_player(client, args)

        if args.cmd == "drums":
            if args.drums_cmd == "pads":
                data = client.read_resource("baccan://drums/pads")
                if args.json:
                    print(json.dumps(data, indent=2))
                    return 0
                if not data.get("drum_machines"):
                    print("No drum machine in the project.")
                for machine in data.get("drum_machines", []):
                    print(f"Track {machine['track_id']}: {machine['track_name']} "
                          f"[instance_id={machine['instance_id']}]")
                    for pad in machine["pads"]:
                        sample = pad.get("sample")
                        if sample is None:
                            what = "synth voice"
                        elif sample["missing"]:
                            what = f"MISSING {sample['audio_path']}"
                        else:
                            what = f"{sample['file_name']} ({sample['duration_s']:.2f} s)"
                        print(f"  {pad['pad']:2d}  note {pad['midi_note']}  {pad['name']:<15} {what}")
                return 0
            payload = {"track_id": args.track,
                       "pad": int(args.pad) if args.pad.isdigit() else args.pad}
            if args.drums_cmd == "set-pad":
                # The application may run in another directory: send an absolute path.
                payload["audio_path"] = os.path.abspath(os.path.expanduser(args.file))
                payload.update({"trim_silence": args.trim, "normalize": args.normalize,
                                "remove_dc": args.remove_dc, "fade": args.fade})
                res = client.call_tool("drums_set_pad_sample", payload)
            else:
                res = client.call_tool("drums_clear_pad_sample", payload)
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

        if args.cmd == "save":
            payload = {"path": str(Path(args.path).resolve())} if args.path else {}
            res = client.call_tool("project_save", payload)
            print(json.dumps(res, indent=2))
            return 0

        if args.cmd == "title":
            res = client.call_tool("project_set_title", {"title": args.title})
            print(json.dumps(res, indent=2))
            return 0

        if args.cmd == "harmony":
            return run_harmony(client, args)

        if args.cmd == "tune":
            return run_tune(client, args)

        if args.cmd == "audio":
            return run_audio(client, args)

        if args.cmd == "undo":
            res = client.call_tool("command_undo", {})
            print(json.dumps(res, indent=2))
            return 0

        if args.cmd == "redo":
            res = client.call_tool("command_redo", {})
            print(json.dumps(res, indent=2))
            return 0

    except RuntimeError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    finally:
        client.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())

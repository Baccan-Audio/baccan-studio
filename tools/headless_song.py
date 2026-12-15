#!/usr/bin/env python3
"""A short song made, saved and rendered with no window and no sound card (docs/HEADLESS.md).

Starts `baccan-studio --mcp-stdio` (through tools/baccan_ctl.py), builds four bars of drums, bass and a
lead with the built-in Baccan Drums and Baccan Synth, saves the project and renders the mix offline:

    python3 tools/headless_song.py --out /tmp/song               # build/release/baccan-studio
    python3 tools/headless_song.py --out /tmp/song --binary /usr/bin/baccan-studio

Writes OUT/headless-song.baccan, OUT/headless-song.wav and the application's stderr in
OUT/baccan-studio.log, and prints one JSON summary line. Exits non-zero
when a step is refused or the render is silent. It is also the `headless_song` ctest.
"""

from __future__ import annotations

import argparse
import json
import sys
import tempfile
import wave
from pathlib import Path
from typing import Any

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import baccan_ctl as ctl  # noqa: E402

BPM = 120
BARS = 4
KICK, SNARE, CLOSED_HAT = 36, 38, 42  # General MIDI drum keys, as Baccan Drums maps them


def drum_notes() -> list[dict[str, Any]]:
    notes: list[dict[str, Any]] = []
    for bar in range(BARS):
        b = bar * 4.0
        notes += [{"pitch": KICK, "start_beat": b + s, "length_beats": 0.25, "velocity": 110} for s in (0, 1.5, 2)]
        notes += [{"pitch": SNARE, "start_beat": b + s, "length_beats": 0.25, "velocity": 100} for s in (1, 3)]
        notes += [{"pitch": CLOSED_HAT, "start_beat": b + i * 0.5, "length_beats": 0.25, "velocity": 70}
                  for i in range(8)]
    return notes


def bass_notes() -> list[dict[str, Any]]:
    roots = [45, 41, 36, 43]  # A2 F2 C2 G2: Am F C G
    return [{"pitch": root, "start_beat": bar * 4.0 + s, "length_beats": 0.45, "velocity": 100}
            for bar, root in enumerate(roots) for s in (0, 0.5, 1.5, 2, 2.5, 3.5)]


def lead_notes() -> list[dict[str, Any]]:
    melody = [(69, 0, 1), (72, 1, 1), (76, 2, 2), (77, 4, 1.5), (76, 5.5, 0.5), (72, 6, 2),
              (72, 8, 1), (74, 9, 1), (76, 10, 2), (74, 12, 1), (71, 13, 1), (67, 14, 2)]
    return [{"pitch": p, "start_beat": s, "length_beats": n, "velocity": 90} for p, s, n in melody]


class Session:
    def __init__(self, client: ctl.McpClient) -> None:
        self.client = client

    def do(self, tool: str, **args: Any) -> dict[str, Any]:
        result, failed = ctl.invoke(self.client, tool, args)
        if failed:
            raise RuntimeError(f"{tool} {json.dumps(args)} was refused: {json.dumps(result)}")
        return result


def make_song(s: Session, out: Path) -> dict[str, Any]:
    s.do("project_new", discard_changes=True)
    s.do("project_set_title", title="Headless Song")
    s.do("transport_set_state", bpm=BPM, metronome=False, playing=False)

    tracks = {name: s.do("track_create", name=name, kind="instrument")["track_id"]
              for name in ("Drums", "Bass", "Lead")}
    s.do("plugin_load", track_id=tracks["Drums"], slot_role="instrument", plugin_id="baccan.drums")
    for name in ("Bass", "Lead"):
        s.do("plugin_load", track_id=tracks[name], slot_role="instrument", plugin_id="baccan.synth")
    s.do("plugin_load", track_id=tracks["Lead"], slot_role="insert_fx", slot_index=0, plugin_id="baccan.delay")

    length = BARS * 4.0
    for name, notes in (("Drums", drum_notes()), ("Bass", bass_notes()), ("Lead", lead_notes())):
        s.do("clip_create_midi", track_id=tracks[name], start_beat=0, length_beats=length, name=name,
             notes_array=notes)
    s.do("mixer_set_strip", track_id=tracks["Drums"], gain_db=-3.0, pan=0.0)
    s.do("mixer_set_strip", track_id=tracks["Bass"], gain_db=-6.0, pan=0.0)
    s.do("mixer_set_strip", track_id=tracks["Lead"], gain_db=-9.0, pan=0.2)

    project = out / "headless-song.baccan"
    wav = out / "headless-song.wav"
    s.do("project_save", path=str(project))
    analysis = s.do("audio_analyze", start_beat=0, end_beat=length)
    s.do("export_mix", path=str(wav), format="wav16", sample_rate=44100, tail_beats=2)
    return {"project": str(project), "wav": str(wav), "tracks": tracks, "analysis": analysis}


def check_wav(path: Path) -> dict[str, Any]:
    with wave.open(str(path), "rb") as w:
        frames = w.readframes(w.getnframes())
        info = {"channels": w.getnchannels(), "sample_rate": w.getframerate(),
                "seconds": round(w.getnframes() / w.getframerate(), 3)}
    samples = memoryview(frames).cast("h")
    info["peak"] = round(max((abs(x) for x in samples), default=0) / 32768.0, 4)
    return info


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--out", default=None, help="Folder for the project and the WAV (default: a temporary one)")
    parser.add_argument("--binary", default=None, help="baccan-studio to run (default: build/release, then debug)")
    args = parser.parse_args()

    temp = None if args.out else tempfile.TemporaryDirectory(prefix="baccan-headless-")
    out = Path(args.out or temp.name).resolve()  # type: ignore[union-attr]
    out.mkdir(parents=True, exist_ok=True)
    client = ctl.McpClient(None, args.binary, headless=True, config_dir=str(out / "config"),
                           log=str(out / "baccan-studio.log"))
    try:
        summary = make_song(Session(client), out)
    except RuntimeError as e:
        print(json.dumps({"ok": False, "error": str(e)}))
        return 1
    finally:
        client.close()
    summary["file"] = check_wav(Path(summary["wav"]))
    silent = bool(summary["analysis"].get("silent")) or summary["file"]["peak"] < 0.01
    print(json.dumps({"ok": not silent, **summary}))
    if temp is not None:
        temp.cleanup()
    return 1 if silent else 0


if __name__ == "__main__":
    sys.exit(main())

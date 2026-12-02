#!/usr/bin/env python3
"""Build a large stress project from the Scrapyard Orbit demo JSON.

48 instrument tracks (8 copies of the 6 demo tracks, 4x longer: 128 bars) + 8 audio tracks
with the First Playable demo WAV, all sends/automation kept. Written as text JSON .baccan.
"""
import copy, json, sys

src, wav, out = sys.argv[1], sys.argv[2], sys.argv[3]
d = json.load(open(src))
base_tracks = d["tracks"]
aux_ids = [a["id"] for a in d["aux_tracks"]]
next_id = {"track": 1000, "inst": 1000, "clip": 1, "note": 1, "lane": 1, "point": 1}

def take(k):
    next_id[k] += 1
    return next_id[k]

REPEAT_LEN = 128.0  # beats of the original song
COPIES, TIMES = 8, 4
tracks = []
for c in range(COPIES):
    for t in base_tracks:
        nt = copy.deepcopy(t)
        nt["id"] = take("track")
        nt["name"] = f"{t['name']} {c + 1}"
        if "instrument" in nt:
            nt["instrument"]["instance_id"] = take("inst")
        for ins in nt.get("inserts", []):
            ins["instance_id"] = take("inst")
        for ins in nt.get("inserts", []):
            ins.pop("sidechain", None)
        if nt.get("instrument"):
            nt["instrument"].pop("sidechain", None)
        clips = []
        for rep in range(TIMES):
            for cl in t.get("clips", []):
                ncl = copy.deepcopy(cl)
                ncl["id"] = take("clip")
                ncl["start_beat"] = cl["start_beat"] + rep * REPEAT_LEN
                for n in ncl.get("notes", []):
                    n["id"] = take("note")
                clips.append(ncl)
        nt["clips"] = clips
        for lane in nt.get("automation_lanes", []):
            lane["id"] = take("lane")
            pts = []
            for rep in range(TIMES):
                for p in lane["points"]:
                    q = dict(p)
                    q["id"] = take("point")
                    q["beat"] = p["beat"] + rep * REPEAT_LEN
                    pts.append(q)
            lane["points"] = pts
        tracks.append(nt)

for a in range(8):
    tid = take("track")
    clips = []
    for k in range(16):
        clips.append({"id": take("clip"), "type": "audio", "name": f"Loop {k + 1}",
                      "start_beat": k * 32.0, "length_beats": 28.0, "audio_path": wav})
    tracks.append({"id": tid, "kind": "audio", "name": f"Audio {a + 1}", "color": "#60C080",
                   "strip": {"gain_db": -6.0, "pan": 0.0, "mute": False, "solo": False},
                   "inserts": [], "sends": [], "clips": clips})

d["tracks"] = tracks
d["title"] = "UI study stress project"
d["transport"]["loop"] = {"enabled": True, "start_beat": 0.0, "end_beat": REPEAT_LEN * TIMES}
json.dump(d, open(out, "w"))
notes = sum(len(c.get("notes", [])) for t in tracks for c in t.get("clips", []))
clips = sum(len(t.get("clips", [])) for t in tracks)
print(f"tracks={len(tracks)} aux={len(d['aux_tracks'])} clips={clips} notes={notes}")

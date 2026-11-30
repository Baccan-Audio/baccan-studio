#!/usr/bin/env python3
"""Generate the "Scrapyard Orbit" demo project (.baccan) using only built-in devices.

An original sci-fi big-beat / breakbeat piece (132 BPM, D Dorian, 32 bars, loops cleanly):

    bars  1-4   Intro      pad + arp (filter opening), hats and shaker, snare roll into bar 5
    bars  5-12  Groove     full breakbeat, funky acid bass, brass stabs
    bars 13-20  Theme      the lead enters
    bars 21-24  Breakdown  no kick / snare, held bass, sparse lead, tom fill + snare roll
    bars 25-32  Drop       everything, lead doubled an octave up, back to the intro on loop

Devices: baccan.drums, baccan.synth (bass, stabs, lead, arp, pad), baccan.reverb and
baccan.delay on Aux tracks, baccan.compressor (sidechain-keyed pad ducking and master glue),
baccan.eq3 on the master.

Usage:
    python3 tools/demo_songs/scrapyard_orbit.py            # build it in the running app via MCP
    python3 tools/demo_songs/scrapyard_orbit.py --save assets/demo/scrapyard_orbit.baccan
    python3 tools/demo_songs/scrapyard_orbit.py --json F   # or write a .baccan file directly

The MCP route replaces the tracks of the project open in Baccan Studio (every step is an
undoable CommandBus command); save the result from the app.
"""

from __future__ import annotations

import json
import math
import sys
from pathlib import Path

BPM = 132.0
BARS = 32
BEATS_PER_BAR = 4
STEP = 0.25  # one sixteenth note in beats

# Section starts (in bars, 0-based) and lengths.
INTRO, GROOVE, THEME, BREAK, DROP = 0, 4, 12, 20, 24

# ---------------------------------------------------------------------------------------------
# Id allocation (mirrors ProjectModel's next_*_id counters)
# ---------------------------------------------------------------------------------------------


class Ids:
    def __init__(self) -> None:
        self.track = 1
        self.instance = 1
        self.clip = 1
        self.note = 1
        self.lane = 1
        self.point = 1

    def take(self, name: str) -> int:
        value = getattr(self, name)
        setattr(self, name, value + 1)
        return value


IDS = Ids()


def device(plugin_id: str, params: dict[int, float], sidechain: int = 0) -> dict:
    dev = {
        "instance_id": IDS.take("instance"),
        "plugin_id": plugin_id,
        "params": [{"id": k, "value": round(float(v), 4)} for k, v in sorted(params.items())],
    }
    if sidechain:
        dev["sidechain"] = sidechain
    return dev


def strip(gain_db: float, pan: float = 0.0) -> dict:
    return {"gain_db": gain_db, "pan": pan, "mute": False, "solo": False}


def clip(name: str, start_bar: int, bars: int, notes: list[tuple]) -> dict:
    """notes: (start_beat relative to the clip, pitch, length_beats, velocity[, bend_start, bend_end])"""
    out_notes = []
    for n in sorted(notes, key=lambda n: (n[0], n[1])):
        start, pitch, length, vel = n[0], n[1], n[2], n[3]
        nj = {
            "id": IDS.take("note"),
            "pitch": int(pitch),
            "velocity": int(max(1, min(127, vel))),
            "start_beat": round(start, 6),
            "length_beats": round(length, 6),
        }
        if len(n) > 4:
            nj["bend_start"], nj["bend_end"] = float(n[4]), float(n[5])
        out_notes.append(nj)
    return {
        "id": IDS.take("clip"),
        "type": "midi",
        "name": name,
        "start_beat": float(start_bar * BEATS_PER_BAR),
        "length_beats": float(bars * BEATS_PER_BAR),
        "notes": out_notes,
    }


def lane(target: str, slot_index: int, param_id: int, points: list[tuple[float, float]]) -> dict:
    return {
        "id": IDS.take("lane"),
        "target": target,
        "slot_index": slot_index,
        "param_id": param_id,
        "enabled": True,
        "expanded": False,
        "points": [{"id": IDS.take("point"), "beat": b, "value": v} for b, v in points],
    }


def beat(bar: int, step: int = 0) -> float:
    return bar * BEATS_PER_BAR + step * STEP


# ---------------------------------------------------------------------------------------------
# Harmony: Dm9 | Bbmaj7 | C6 | A7sus4 -> A7, one chord per bar, repeating every 4 bars
# ---------------------------------------------------------------------------------------------

BASS_ROOTS = [38, 34, 36, 33]  # D2, Bb1, C2, A1
CHORD_QUALITY = ["min", "maj", "maj", "dom"]
STAB_VOICINGS = [
    [53, 57, 60, 64],  # Dm9 without root: F3 A3 C4 E4
    [58, 62, 65, 69],  # Bbmaj7: Bb3 D4 F4 A4
    [55, 60, 64, 69],  # C6: G3 C4 E4 A4
    [55, 57, 62, 64],  # A7sus4: G3 A3 D4 E4 (resolves to C#4 mid-bar)
]
A7_RESOLVED = [55, 57, 61, 64]
PAD_VOICINGS = [
    [50, 57, 60, 64, 65],  # D3 A3 C4 E4 F4
    [46, 53, 57, 62],      # Bb2 F3 A3 D4
    [48, 55, 64, 67],      # C3 G3 E4 G4
    [45, 52, 55, 61],      # A2 E3 G3 C#4
]
ARP_TONES = [
    [62, 65, 69, 72, 76],  # D4 F4 A4 C5 E5
    [58, 62, 65, 69, 74],  # Bb3 D4 F4 A4 D5
    [60, 64, 67, 69, 72],  # C4 E4 G4 A4 C5
    [57, 61, 64, 67, 69],  # A3 C#4 E4 G4 A4
]


def chord_index(bar: int) -> int:
    return bar % 4


# ---------------------------------------------------------------------------------------------
# Drums (baccan.drums pad map, NOT General MIDI)
# ---------------------------------------------------------------------------------------------

KICK, RIM, SNARE, CLAP, ESNARE = 36, 37, 38, 39, 40
LOW_TOM, CL_HAT, MID_TOM, PED_HAT, HI_TOM = 41, 42, 43, 44, 45
OPEN_HAT, CRASH, RIDE, COWBELL, CONGA, SHAKER = 46, 47, 48, 49, 50, 51

HAT_ACCENTS = [96, 52, 74, 56, 92, 50, 70, 58, 94, 52, 76, 56, 90, 50, 72, 62]


def hats_16ths(bar_in_clip: int, open_on_14: bool) -> list[tuple]:
    notes = []
    for s in range(16):
        if open_on_14 and s == 14:
            notes.append((beat(bar_in_clip, s), OPEN_HAT, 0.5, 78))
            continue
        if open_on_14 and s == 15:
            continue  # let the open hat ring into the next downbeat (closed hat chokes it)
        notes.append((beat(bar_in_clip, s), CL_HAT, 0.2, HAT_ACCENTS[s]))
    return notes


def breakbeat_bar(bar_in_clip: int, variation: int, clap: bool) -> list[tuple]:
    """One bar of syncopated breakbeat. variation 0..3 cycles across a 4-bar phrase."""
    kicks = {
        0: [(0, 118), (10, 108)],
        1: [(0, 118), (3, 84), (10, 110)],
        2: [(0, 118), (7, 96), (10, 108)],
        3: [(0, 118), (6, 90), (11, 104)],
    }[variation]
    ghosts = {0: [7, 15], 1: [9, 14], 2: [5, 15], 3: [9, 13, 14, 15]}[variation]
    notes = [(beat(bar_in_clip, s), KICK, 0.5, v) for s, v in kicks]
    notes += [(beat(bar_in_clip, 4), SNARE, 0.5, 112), (beat(bar_in_clip, 12), SNARE, 0.5, 116)]
    notes += [(beat(bar_in_clip, s), SNARE, 0.25, 34 + 6 * (s % 3)) for s in ghosts]
    if clap:
        notes += [(beat(bar_in_clip, 4), CLAP, 0.5, 92), (beat(bar_in_clip, 12), CLAP, 0.5, 96)]
    notes += hats_16ths(bar_in_clip, open_on_14=(variation in (1, 3)))
    # Sci-fi metal: an off-beat rimshot (the cowbell answer was dropped by ear).
    notes.append((beat(bar_in_clip, 6), RIM, 0.25, 70 if variation % 2 == 0 else 58))
    return notes


def snare_roll(bar_in_clip: int, from_step: int = 0, start_vel: int = 40, end_vel: int = 120) -> list[tuple]:
    steps = list(range(from_step, 16))
    out = []
    for i, s in enumerate(steps):
        vel = start_vel + (end_vel - start_vel) * i / max(1, len(steps) - 1)
        out.append((beat(bar_in_clip, s), ESNARE, 0.2, int(vel)))
    return out


def drums_intro() -> list[tuple]:
    notes = []
    for b in range(4):
        for s in range(0, 16, 2):  # soft 8th-note hats with a pedal-hat lilt
            notes.append((beat(b, s), CL_HAT, 0.2, 62 if s % 4 == 0 else 44))
            notes.append((beat(b, s + 1), PED_HAT, 0.2, 30))
        for s in (2, 6, 10, 14):
            notes.append((beat(b, s), SHAKER, 0.25, 54))
        if b in (1, 3):
            notes.append((beat(b, 7), RIM, 0.25, 52))
    notes.append((beat(0, 0), CRASH, 2.0, 70))
    notes += snare_roll(3, from_step=8, start_vel=36, end_vel=118)
    return notes


def drums_groove(bars: int, clap: bool, crash_first: bool, fill_last: bool) -> list[tuple]:
    notes = []
    for b in range(bars):
        notes += breakbeat_bar(b, b % 4, clap)
    if crash_first:
        notes.append((beat(0, 0), CRASH, 2.0, 104))
    if fill_last:
        last = bars - 1
        notes = [n for n in notes if not (n[0] >= beat(last, 12) and n[1] in (SNARE, CL_HAT, OPEN_HAT, KICK, CLAP))]
        notes += [
            (beat(last, 12), HI_TOM, 0.25, 104),
            (beat(last, 13), HI_TOM, 0.25, 92),
            (beat(last, 14), MID_TOM, 0.25, 100),
            (beat(last, 15), LOW_TOM, 0.25, 110),
        ]
    return notes


def drums_break() -> list[tuple]:
    notes = [(beat(0, 0), CRASH, 3.0, 96)]
    conga = [(0, 92), (3, 60), (6, 76), (8, 70), (10, 84), (13, 58), (14, 72)]
    for b in range(4):
        for s in range(0, 16, 2):
            notes.append((beat(b, s), SHAKER, 0.25, 64 if s % 4 == 2 else 42))
        if b < 3:
            notes += [(beat(b, s), CONGA, 0.25, v) for s, v in conga]
            notes.append((beat(b, 12), RIM, 0.25, 64))
    # Bar 24: tom fill + crescendo snare roll back into the drop.
    notes += [
        (beat(3, 0), LOW_TOM, 0.25, 96),
        (beat(3, 1), LOW_TOM, 0.25, 72),
        (beat(3, 3), MID_TOM, 0.25, 92),
        (beat(3, 4), MID_TOM, 0.25, 74),
        (beat(3, 6), HI_TOM, 0.25, 96),
        (beat(3, 7), HI_TOM, 0.25, 80),
    ]
    notes += snare_roll(3, from_step=8, start_vel=50, end_vel=124)
    return notes


# ---------------------------------------------------------------------------------------------
# Bass: funky acid line, octave jumps, chromatic approach into the next root
# ---------------------------------------------------------------------------------------------


def bass_bar(bar_in_clip: int, chord: int, next_chord: int, variation: int) -> list[tuple]:
    r = BASS_ROOTS[chord]
    third = 3 if CHORD_QUALITY[chord] == "min" else 4
    seventh = 10 if CHORD_QUALITY[chord] in ("min", "dom") else 11
    pattern = [
        (0, 0, 2, 118),
        (3, 12, 1, 92),
        (4, 0, 1, 96),
        (6, 7, 1, 88),
        (7, 12, 1, 100),
        (8, 0, 2, 110),
        (10, seventh, 1, 84),
        (11, 12, 1, 98),
        (13, third + 12, 1, 86),
        (14, 7, 1, 90),
    ]
    if variation % 2 == 1:
        pattern[6] = (10, 10 if chord != 1 else 7, 1, 84)
        pattern[8] = (13, 12, 1, 96)
    notes = [(beat(bar_in_clip, s), r + iv, ln * STEP * 0.9, v) for s, iv, ln, v in pattern]
    # Chromatic approach note into the next root on the last sixteenth.
    nxt = BASS_ROOTS[next_chord]
    approach = nxt + 1 if nxt + 1 != r else nxt - 1
    notes.append((beat(bar_in_clip, 15), approach, STEP * 0.9, 94))
    if chord == 3 and variation == 1:
        # Octave "drop" glide at the end of every 8-bar phrase: a sci-fi zip down.
        notes = [n for n in notes if n[0] < beat(bar_in_clip, 12)]
        notes.append((beat(bar_in_clip, 12), r + 24, 1.0, 112, 0.0, -24.0))
    return notes


def bass_part(start_bar: int, bars: int) -> list[tuple]:
    notes = []
    for b in range(bars):
        absolute = start_bar + b
        notes += bass_bar(b, chord_index(absolute), chord_index(absolute + 1), (b // 4) % 2)
    return notes


def bass_break() -> list[tuple]:
    notes = []
    for b in range(3):
        r = BASS_ROOTS[chord_index(BREAK + b)]
        notes.append((beat(b, 0), r, 2.75, 104))
        notes.append((beat(b, 11), r + 12, 0.4, 84))
        notes.append((beat(b, 14), r + 7, 0.4, 80))
    r = BASS_ROOTS[3]
    notes.append((beat(3, 0), r, 1.75, 108))
    notes.append((beat(3, 8), r + 12, 2.0, 112, 0.0, -12.0))  # riser-in-reverse into the drop
    return notes


# ---------------------------------------------------------------------------------------------
# Stabs, pad, arp
# ---------------------------------------------------------------------------------------------


def stabs_part(start_bar: int, bars: int, busy: bool) -> list[tuple]:
    notes = []
    rhythm = [(3, 0.2, 96), (6, 0.45, 104), (14, 0.35, 100)]
    if busy:
        rhythm = [(3, 0.2, 98), (6, 0.45, 106), (10, 0.2, 88), (14, 0.35, 104)]
    for b in range(bars):
        c = chord_index(start_bar + b)
        for s, ln, v in rhythm:
            voicing = A7_RESOLVED if (c == 3 and s >= 8) else STAB_VOICINGS[c]
            for p in voicing:
                notes.append((beat(b, s), p, ln, v))
    return notes


def pad_part(start_bar: int, bars: int, vel: int = 80) -> list[tuple]:
    notes = []
    for b in range(bars):
        for p in PAD_VOICINGS[chord_index(start_bar + b)]:
            notes.append((beat(b, 0), p, 3.95, vel))
    return notes


ARP_ORDER = [0, 2, 4, 2, 1, 3, 4, 3, 0, 2, 4, 2, 1, 3, 2, 4]


def arp_part(start_bar: int, bars: int, vel_scale: float = 1.0) -> list[tuple]:
    notes = []
    for b in range(bars):
        tones = ARP_TONES[chord_index(start_bar + b)]
        for s, idx in enumerate(ARP_ORDER):
            pitch = tones[idx] + (12 if (b % 2 == 1 and s >= 8) else 0)
            vel = (100 if s % 4 == 0 else 78 if s % 2 == 0 else 62) * vel_scale
            notes.append((beat(b, s), pitch, 0.2, int(vel)))
    return notes


# ---------------------------------------------------------------------------------------------
# Lead: original 8-bar theme (two 4-bar phrases), Dorian colour (B natural over Dm)
# ---------------------------------------------------------------------------------------------

LEAD_THEME = [
    # Phrase A, bar 1 (Dm9)
    (0.00, 69, 0.45, 100), (0.75, 74, 0.20, 92), (1.00, 72, 0.45, 98), (1.50, 69, 0.20, 84),
    (2.00, 71, 0.45, 104), (2.50, 72, 0.45, 96), (3.00, 74, 0.70, 108), (3.75, 76, 0.20, 90),
    # bar 2 (Bbmaj7)
    (4.00, 77, 0.95, 112), (5.00, 76, 0.20, 88), (5.25, 74, 0.20, 86), (5.50, 77, 0.45, 98),
    (6.00, 81, 1.20, 114, -2.0, 0.0), (7.50, 79, 0.20, 90), (7.75, 77, 0.20, 88),
    # bar 3 (C6)
    (8.00, 76, 0.70, 106), (8.75, 72, 0.20, 88), (9.00, 67, 0.45, 92), (9.50, 72, 0.45, 96),
    (10.00, 76, 0.45, 102), (10.50, 79, 0.70, 110), (11.25, 76, 0.20, 86), (11.50, 77, 0.45, 98),
    # bar 4 (A7)
    (12.00, 76, 1.40, 110), (13.50, 73, 0.45, 94), (14.00, 69, 0.45, 96), (14.50, 67, 0.45, 90),
    (15.00, 69, 0.20, 88), (15.25, 73, 0.20, 92), (15.50, 76, 0.45, 102),
    # Phrase B, bar 5 (Dm9)
    (16.00, 74, 0.70, 110), (16.75, 69, 0.20, 88), (17.00, 77, 0.45, 104), (17.50, 76, 0.20, 90),
    (17.75, 74, 0.20, 88), (18.00, 72, 0.45, 96), (18.50, 74, 0.95, 106), (19.75, 81, 0.20, 96),
    # bar 6 (Bbmaj7)
    (20.00, 79, 0.45, 106), (20.50, 77, 0.45, 98), (21.00, 74, 0.45, 96), (21.50, 70, 0.45, 92),
    (22.00, 74, 0.20, 94), (22.25, 77, 0.20, 98), (22.50, 81, 1.20, 116),
    # bar 7 (C6)
    (24.00, 79, 0.45, 104), (24.50, 76, 0.20, 90), (24.75, 79, 0.20, 96), (25.00, 84, 0.95, 118, -1.0, 0.0),
    (26.00, 79, 0.45, 100), (26.50, 76, 0.45, 94), (27.00, 74, 0.45, 96), (27.50, 76, 0.45, 100),
    # bar 8 (A7)
    (28.00, 73, 0.70, 106), (28.75, 76, 0.20, 94), (29.00, 81, 0.95, 116), (30.00, 79, 0.45, 100),
    (30.50, 76, 0.20, 92), (30.75, 73, 0.20, 90), (31.00, 69, 0.85, 104),
]


def lead_drop() -> list[tuple]:
    notes = list(LEAD_THEME)
    # Octave doubling for the drop, a touch softer so it shimmers rather than shouts.
    notes += [(n[0], n[1] + 12, n[2], int(n[3] * 0.72)) + tuple(n[4:]) for n in LEAD_THEME]
    # The last note zips down two octaves into the loop restart.
    notes = [n for n in notes if n[0] < 31.0]
    notes.append((31.0, 74, 0.95, 104, 0.0, -12.0))
    return notes


def lead_break() -> list[tuple]:
    return [
        (0.0, 74, 3.4, 92),
        (4.0, 77, 1.9, 94), (6.0, 76, 1.4, 90),
        (8.0, 79, 3.4, 100, -2.0, 0.0),
    ]


# ---------------------------------------------------------------------------------------------
# Instrument sounds (normalized parameter values; see multi_synth_dsp.hpp for the mappings)
# ---------------------------------------------------------------------------------------------

SINE, SAW, SQUARE, TRI = 0.10, 1.0 / 3.0, 2.0 / 3.0, 1.0
LP, HP, BP = 0.0, 0.30, 0.55


def synth(**kw: float) -> dict[int, float]:
    names = [
        "osc1_wave", "osc1_oct", "osc1_fine", "cutoff", "reso", "env_amt", "attack", "decay",
        "sustain", "release", "gain", "vel_sens", "pwm", "osc2_wave", "osc2_oct", "osc2_detune",
        "osc2_mix", "unison", "unison_detune", "spread", "sub", "noise", "filter_mode", "drive",
        "lfo_rate", "lfo_depth", "glide",
    ]
    defaults = [
        1 / 3, 0.5, 0.5, 0.65, 0.20, 0.65, 0.05, 0.35, 0.70, 0.30, 0.75, 0.75,
        0.50, 1 / 3, 0.5, 0.58, 0.0, 0.0, 0.35, 0.60, 0.0, 0.0, 0.0, 0.10,
        0.25, 0.0, 0.0,
    ]
    values = dict(zip(names, defaults))
    for k, v in kw.items():
        if k not in values:
            raise KeyError(k)
        values[k] = v
    return {i: values[n] for i, n in enumerate(names)}


BASS_SOUND = synth(
    osc1_wave=SAW, osc1_oct=0.5, cutoff=0.40, reso=0.58, env_amt=0.80, attack=0.0,
    decay=0.24, sustain=0.30, release=0.10, gain=0.74, vel_sens=0.55,
    osc2_wave=SQUARE, osc2_oct=0.25, osc2_detune=0.52, osc2_mix=0.35, sub=0.45,
    drive=0.45, glide=0.14,
)
STAB_SOUND = synth(  # starts from "80s Synth Brass", snappier
    osc1_wave=SAW, osc1_fine=0.49, cutoff=0.50, reso=0.30, env_amt=0.84, attack=0.03,
    decay=0.30, sustain=0.40, release=0.20, gain=0.72, vel_sens=0.80,
    osc2_wave=SAW, osc2_detune=0.62, osc2_mix=0.75, unison=0.34, unison_detune=0.30,
    spread=0.75, sub=0.10, drive=0.28, lfo_rate=0.42, lfo_depth=0.06,
)
LEAD_SOUND = synth(
    osc1_wave=SQUARE, pwm=0.40, cutoff=0.66, reso=0.34, env_amt=0.70, attack=0.02,
    decay=0.38, sustain=0.72, release=0.22, gain=0.72, vel_sens=0.70,
    osc2_wave=SAW, osc2_oct=0.75, osc2_detune=0.53, osc2_mix=0.22, spread=0.50,
    drive=0.30, lfo_rate=0.50, lfo_depth=0.30, glide=0.20,
)
ARP_SOUND = synth(  # starts from "Pluck Arp"
    osc1_wave=SQUARE, cutoff=0.34, reso=0.40, env_amt=0.88, attack=0.0, decay=0.20,
    sustain=0.08, release=0.18, gain=0.74, vel_sens=0.85, pwm=0.30,
    osc2_wave=SAW, osc2_oct=0.75, osc2_detune=0.56, osc2_mix=0.35, spread=0.70,
    drive=0.18, lfo_rate=0.30, lfo_depth=0.0,
)
PAD_SOUND = synth(  # starts from "PWM Hollow Strings"
    osc1_wave=SQUARE, cutoff=0.54, reso=0.15, env_amt=0.56, attack=0.40, decay=0.50,
    sustain=0.88, release=0.50, gain=0.72, vel_sens=0.50, pwm=0.25,
    osc2_wave=SQUARE, osc2_oct=0.75, osc2_detune=0.57, osc2_mix=0.45, unison=0.67,
    unison_detune=0.32, spread=0.90, sub=0.05, drive=0.10, lfo_rate=0.22, lfo_depth=0.32,
)
DRUM_KIT = {  # "Punchy 909 Club" with a rounder kick and a little more grit
    0: 0.40, 1: 0.40, 2: 0.85, 3: 0.92, 4: 0.56, 5: 0.36, 6: 0.80, 7: 0.84, 8: 0.70, 9: 0.36,
    10: 0.76, 11: 0.66, 12: 0.62, 13: 0.50, 14: 0.42, 15: 0.80, 16: 0.72, 17: 0.30, 18: 0.90,
    19: 0.75,
}


def delay_time_norm(ms: float) -> float:
    return math.sqrt((ms - 10.0) / 1990.0)


DOTTED_EIGHTH_MS = 60000.0 / BPM * 0.75

# ---------------------------------------------------------------------------------------------
# Project assembly
# ---------------------------------------------------------------------------------------------


SECTION_MARKERS = [
    (INTRO, "Intro", 0x4EA3D9FF),
    (GROOVE, "Groove", 0xE0A030FF),
    (THEME, "Theme", 0x4EC9A0FF),
    (BREAK, "Breakdown", 0x7A68C8FF),
    (DROP, "Drop", 0xE05A47FF),
]


def build() -> dict:
    t_drums, t_bass, t_stabs, t_lead, t_arp, t_pad, t_rev, t_dly = (IDS.take("track") for _ in range(8))
    total_beats = BARS * BEATS_PER_BAR

    def sends(rev_db: float | None, dly_db: float | None) -> list[dict]:
        # Fixed layout: send 0 = Aux Plate, send 1 = Aux Ping-Pong (unused ones stay disabled).
        return [
            {"aux_track_id": aux, "enabled": db is not None, "gain_db": db if db is not None else -6.0,
             "pre_fader": False}
            for aux, db in ((t_rev, rev_db), (t_dly, dly_db))
        ]

    drums = {
        "id": t_drums, "kind": "instrument", "name": "Drums", "color": "#E05A47",
        "strip": strip(-9.0), "instrument": device("baccan.drums", DRUM_KIT), "inserts": [],
        "sends": sends(-18.0, None),
        "clips": [
            clip("Intro Hats", INTRO, 4, drums_intro()),
            clip("Breakbeat", GROOVE, 8, drums_groove(8, clap=False, crash_first=True, fill_last=False)),
            clip("Breakbeat + Clap", THEME, 8, drums_groove(8, clap=True, crash_first=True, fill_last=True)),
            clip("Breakdown Percussion", BREAK, 4, drums_break()),
            clip("Drop Breakbeat", DROP, 8, drums_groove(8, clap=True, crash_first=True, fill_last=True)),
        ],
    }

    bass = {
        "id": t_bass, "kind": "instrument", "name": "Acid Bass", "color": "#E0A030",
        "strip": strip(3.0), "instrument": device("baccan.synth", BASS_SOUND), "inserts": [],
        "sends": sends(None, -24.0),
        "clips": [
            clip("Bass Groove", GROOVE, 16, bass_part(GROOVE, 16)),
            clip("Bass Breakdown", BREAK, 4, bass_break()),
            clip("Bass Drop", DROP, 8, bass_part(DROP, 8)),
        ],
        "automation_lanes": [
            # Cutoff: grows through the groove, closes for the breakdown, sweeps open into the drop.
            lane("device_param", -1, 3, [
                (beat(GROOVE), 0.34), (beat(THEME), 0.42), (beat(BREAK), 0.42), (beat(BREAK, 1), 0.30),
                (beat(BREAK + 3), 0.32), (beat(DROP), 0.50), (float(total_beats), 0.46),
            ]),
        ],
    }

    stabs = {
        "id": t_stabs, "kind": "instrument", "name": "Brass Stabs", "color": "#C8508C",
        "strip": strip(-3.0, 0.18), "instrument": device("baccan.synth", STAB_SOUND), "inserts": [],
        "sends": sends(-10.0, -16.0),
        "clips": [
            clip("Stabs", GROOVE, 8, stabs_part(GROOVE, 8, busy=False)),
            clip("Stabs (Theme)", THEME, 8, stabs_part(THEME, 8, busy=False)),
            clip("Stabs (Drop)", DROP, 8, stabs_part(DROP, 8, busy=True)),
        ],
    }

    lead = {
        "id": t_lead, "kind": "instrument", "name": "Orbit Lead", "color": "#4EC9A0",
        "strip": strip(-1.0, -0.08), "instrument": device("baccan.synth", LEAD_SOUND),
        "inserts": [dict(device("baccan.chorus", {0: 0.14, 1: 0.40, 2: 0.30, 3: 0.10, 4: 0.85, 5: 0.30}),
                         slot_index=0)],
        "sends": sends(-9.0, -11.0),
        "clips": [
            clip("Theme", THEME, 8, LEAD_THEME),
            clip("Breakdown Call", BREAK, 4, lead_break()),
            clip("Theme (Drop)", DROP, 8, lead_drop()),
        ],
    }

    arp = {
        "id": t_arp, "kind": "instrument", "name": "Pluck Arp", "color": "#4EA3D9",
        "strip": strip(-6.0, -0.25), "instrument": device("baccan.synth", ARP_SOUND), "inserts": [],
        "sends": sends(-12.0, -6.0),
        "clips": [
            clip("Arp Intro", INTRO, 4, arp_part(INTRO, 4)),
            clip("Arp", GROOVE, 8, arp_part(GROOVE, 8)),
            clip("Arp (Theme)", THEME, 8, arp_part(THEME, 8, vel_scale=0.8)),
            clip("Arp Breakdown", BREAK, 4, arp_part(BREAK, 4)),
            clip("Arp (Drop)", DROP, 8, arp_part(DROP, 8)),
        ],
        "automation_lanes": [
            # The intro filter sweep, then a second sweep through the breakdown.
            lane("device_param", -1, 3, [
                (0.0, 0.18), (beat(GROOVE), 0.40), (beat(BREAK), 0.40), (beat(BREAK), 0.22),
                (beat(DROP), 0.46), (float(total_beats), 0.40),
            ]),
        ],
    }

    pad = {
        "id": t_pad, "kind": "instrument", "name": "Hollow Pad", "color": "#7A68C8",
        "strip": strip(-12.0), "instrument": device("baccan.synth", PAD_SOUND),
        # Kick-keyed ducking so the pad "breathes" with the breakbeat.
        "inserts": [dict(device("baccan.compressor", {0: 0.50, 1: 0.70, 2: 0.04, 3: 0.30, 4: 0.10, 5: 1.0, 6: 1.0},
                                sidechain=t_drums), slot_index=0)],
        "sends": sends(-6.0, None),
        "clips": [
            clip("Pad Intro", INTRO, 4, pad_part(INTRO, 4, vel=72)),
            clip("Pad", GROOVE, 16, pad_part(GROOVE, 16)),
            clip("Pad Breakdown", BREAK, 4, pad_part(BREAK, 4, vel=92)),
            clip("Pad (Drop)", DROP, 8, pad_part(DROP, 8)),
        ],
    }

    aux_rev = {
        "id": t_rev, "kind": "aux", "name": "Aux Plate", "color": "#408CE6", "strip": strip(-1.0),
        "inserts": [dict(device("baccan.reverb", {0: 0.74, 1: 0.30, 2: 1.0, 3: 1.0, 4: 0.20, 5: 0.32, 6: 0.80}),
                         slot_index=0)],
    }
    aux_dly = {
        "id": t_dly, "kind": "aux", "name": "Aux Ping-Pong", "color": "#5AB8C8", "strip": strip(0.0),
        "inserts": [dict(device("baccan.delay", {0: delay_time_norm(DOTTED_EIGHTH_MS), 1: 0.46, 2: 0.62,
                                                 3: 1.0, 4: 0.30, 5: 1.0, 6: 0.14}), slot_index=0)],
    }

    return {
        "format": "baccan-project",
        "format_version": 1,
        "title": "Scrapyard Orbit",
        "app": {"name": "Baccan Studio", "version": "0.3.0-alpha"},
        "transport": {
            "bpm": BPM,
            "time_signature": [4, 4],
            "loop": {"enabled": True, "start_beat": 0.0, "end_beat": float(total_beats)},
        },
        "markers": [{"id": i + 1, "beat": float(bar * BEATS_PER_BAR), "name": n, "color": c}
                    for i, (bar, n, c) in enumerate(SECTION_MARKERS)],
        "tracks": [drums, bass, stabs, lead, arp, pad],
        "aux_tracks": [aux_rev, aux_dly],
        "master": {
            "strip": strip(0.0),
            "inserts": [
                dict(device("baccan.eq3", {0: 0.04, 1: 0.56, 2: 0.50, 3: 0.48, 4: 0.58, 5: 0.10, 6: 0.50}),
                     slot_index=0),
                dict(device("baccan.compressor", {0: 0.72, 1: 0.25, 2: 0.45, 3: 0.40, 4: 0.12, 5: 1.0, 6: 1.0}),
                     slot_index=1),
            ],
        },
    }




def color_int(hex_color: str) -> int:
    return (int(hex_color.lstrip("#"), 16) << 8) | 0xFF


def apply_via_mcp(project: dict, socket_path: str | None, save_path: str | None = None) -> None:
    """Builds the project inside a running Baccan Studio through its MCP server (CommandBus,
    undoable). Existing tracks of the open project are removed first."""
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    from baccan_ctl import McpClient, default_socket_path  # noqa: PLC0415

    client = McpClient(socket_path or default_socket_path(), None)

    def call(name: str, args: dict) -> dict:
        res = client.call_tool(name, args)
        if isinstance(res, dict) and (res.get("ok") is False or "error" in res):
            raise RuntimeError(f"{name} failed: {res}")
        return res

    summary = client.read_resource("baccan://project/summary")
    summary = json.loads(summary["contents"][0]["text"]) if "contents" in summary else summary
    for trk in summary.get("tracks", []):
        call("track_remove", {"track_id": trk["track_id"]})

    call("project_set_title", {"title": project["title"]})
    tr = project["transport"]
    call("transport_set_state", {"bpm": tr["bpm"], "playing": False, "position_beats": 0.0})
    call("transport_set_loop", {"enabled": True, "start_beat": tr["loop"]["start_beat"],
                                "end_beat": tr["loop"]["end_beat"]})
    for bar, name, color in SECTION_MARKERS:
        call("marker_add", {"beat": float(bar * BEATS_PER_BAR), "name": name, "color": color})

    def set_params(track_id: int, role: str, slot: int, params: list[dict]) -> None:
        args = {"track_id": track_id, "slot_role": role,
                "params": [{"param_id": p["id"], "normalized_value": p["value"]} for p in params]}
        if role == "insert_fx":
            args["slot_index"] = slot
        call("plugin_set_params_batch", args)

    def load_inserts(track_id: int, inserts: list[dict]) -> list[tuple[int, int]]:
        pending_sidechains = []
        for ins in inserts:
            slot = ins["slot_index"]
            # replace: the Master of the project this runs in may already hold effects
            call("plugin_load", {"track_id": track_id, "slot_role": "insert_fx", "slot_index": slot,
                                 "plugin_id": ins["plugin_id"], "replace": True})
            set_params(track_id, "insert_fx", slot, ins["params"])
            if ins.get("sidechain"):
                pending_sidechains.append((slot, ins["sidechain"]))
        return pending_sidechains

    id_map: dict[int, int] = {}
    sidechains: list[tuple[int, int, int]] = []
    all_tracks = project["tracks"] + project["aux_tracks"]
    for trk in all_tracks:  # create every track first so sends / keys can be resolved
        res = call("track_create", {"name": trk["name"], "kind": trk["kind"], "color": color_int(trk["color"])})
        id_map[trk["id"]] = res["track_id"]
        print(f"  track {trk['name']!r} -> {res['track_id']}")

    for trk in all_tracks:
        tid = id_map[trk["id"]]
        if "instrument" in trk:
            inst = trk["instrument"]
            call("plugin_load", {"track_id": tid, "slot_role": "instrument", "plugin_id": inst["plugin_id"]})
            set_params(tid, "instrument", -1, inst["params"])
        for slot, key in load_inserts(tid, trk.get("inserts", [])):
            sidechains.append((tid, slot, id_map[key]))
        call("mixer_set_strip", {"track_id": tid, "gain_db": trk["strip"]["gain_db"], "pan": trk["strip"]["pan"]})
        for idx, snd in enumerate(trk.get("sends", [])):
            call("send_set_routing", {"source_track_id": tid, "aux_track_id": id_map[snd["aux_track_id"]],
                                      "send_index": idx, "enabled": snd["enabled"], "gain_db": snd["gain_db"],
                                      "pre_fader": snd["pre_fader"]})
        for clp in trk.get("clips", []):
            notes = []
            for n in clp["notes"]:
                item = {k: n[k] for k in ("pitch", "velocity", "start_beat", "length_beats")}
                if "bend_start" in n:
                    item["bend_start"], item["bend_end"] = n["bend_start"], n["bend_end"]
                notes.append(item)
            call("clip_create_midi", {"track_id": tid, "name": clp["name"], "start_beat": clp["start_beat"],
                                      "length_beats": clp["length_beats"], "notes_array": notes})
        for ln in trk.get("automation_lanes", []):
            args = {"track_id": tid, "target": ln["target"], "param_id": ln["param_id"],
                    "points": [{"beat": p["beat"], "value": p["value"]} for p in ln["points"]]}
            if ln["target"] == "device_param":
                args["slot_role"] = "instrument" if ln["slot_index"] < 0 else "insert_fx"
                if ln["slot_index"] >= 0:
                    args["slot_index"] = ln["slot_index"]
            call("automation_set_lane", args)

    for tid, slot, key in sidechains:
        call("plugin_set_sidechain", {"track_id": tid, "slot_index": slot, "key_track_id": key})

    load_inserts(0, project["master"]["inserts"])
    call("mixer_set_strip", {"track_id": 0, "gain_db": project["master"]["strip"]["gain_db"]})
    if save_path:
        saved = call("project_save", {"path": str(Path(save_path).resolve())})
        print(f"project built and saved to {saved['path']}")
    else:
        print("project built in the running Baccan Studio (not saved: use --save PATH or File > Save As…)")
    client.close()


def main() -> None:
    import argparse  # noqa: PLC0415

    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--json", metavar="FILE", help="write a .baccan file instead of driving the app")
    ap.add_argument("--socket", help="MCP socket path (default: ~/.config/baccan-studio/mcp.sock)")
    ap.add_argument("--save", metavar="FILE", help="after building, save the project there via MCP")
    args = ap.parse_args()
    project = build()
    if args.json:
        out = Path(args.json)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(project, indent=2) + "\n", encoding="utf-8")
        print(f"wrote {out}")
    else:
        apply_via_mcp(project, args.socket, args.save)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Builds and verifies the sound catalogue the preset player lays over SFZ libraries (docs/PLAYER.md).

The catalogue (assets/sound-catalog/catalog.json) holds names, categories, presets and a level for
each program of the CC0 libraries listed in docs/SOUND_PACKS.md. It holds no audio and the libraries
are only read. The tables below are the curated part; edit them and run again.

    python3 tools/sound_catalog.py build "<folder with the libraries>"   # survey, write, verify
    python3 tools/sound_catalog.py check "<folder with the libraries>"   # verify the file as it is

Both need the release build (baccan-catalog-check). No audio device is opened. `build` fails, writing
nothing else than the catalogue, when a program has no curated name and category.
"""

from __future__ import annotations

import argparse
import collections
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CATALOG = ROOT / "assets" / "sound-catalog" / "catalog.json"
REPORT = ROOT / "docs" / "SOUND_CATALOG.md"

TARGET_PEAK_DB = -8.0      # of the check's four-note chord, with the instrument's own settings
VOLUME_DB_RANGE = (-24.0, 7.5)
CLIP_DB = -0.3             # a preset peaking above this fails
SILENT_PEAK_DB = -40.0
SILENT_RMS_DB = -60.0


def preset(name: str, gain_db: float = 0.0, **params: float) -> dict:
    """`gain_db` is against the instrument's own volume, for settings that make it louder."""
    return {"name": name, "params": params, **({"gain_db": gain_db} if gain_db else {})}


# Presets of each category, in the order the player shows the categories. Parameter names are the
# player's slugs, values 0..1. None of them sets the volume (each instrument has its own level), and
# the names differ from the player's factory presets.
CATEGORIES: list[tuple[str, list[dict]]] = [
    ("Piano", [
        preset("Felt", tone=0.56, velocity_to_tone=0.45, attack=0.08, release=0.58),
        preset("Ballad", tone=0.78, velocity_to_tone=0.2, release=0.7),
        preset("Dreamy", tone=0.66, attack=0.2, release=0.84, vibrato=0.04, vibrato_rate=0.3),
        preset("Lo-Fi", tone=0.5, resonance=0.18, drive=0.3, decay=0.42, release=0.42),
    ]),
    ("Keys & Organs", [
        preset("Mellow", tone=0.62, release=0.55),
        preset("Overdriven", gain_db=-8.0, drive=0.55, tone=0.8),
        preset("Rotary Wobble", vibrato=0.16, vibrato_rate=0.74),
        preset("Short Stab", decay=0.26, release=0.18),
    ]),
    ("Drums", [
        preset("Dry", release=0.28, decay=0.4),
        preset("Vintage", tone=0.64, drive=0.22),
        preset("Crushed", gain_db=-9.5, drive=0.7, tone=0.76, velocity=0.6),
        preset("Muffled", tone=0.48, release=0.3),
    ]),
    ("Percussion", [
        preset("Close", release=0.25),
        preset("Ringing Out", release=0.88),
        preset("Crunch", gain_db=-7.5, drive=0.55, tone=0.82),
        preset("Dull", tone=0.76),
    ]),
    ("Bass", [
        preset("Round", tone=0.52, release=0.46),
        preset("Fuzz", gain_db=-7.5, drive=0.6, tone=0.7, resonance=0.1),
        preset("Tight Mono", voice_mode=1.0, release=0.2, decay=0.4),
        preset("Sub Glide", voice_mode=1.0, glide=0.3, tone=0.44),
    ]),
    ("Guitar", [
        preset("Clean Mellow", tone=0.64, velocity_to_tone=0.25),
        preset("Overdrive", gain_db=-8.5, drive=0.62, tone=0.8),
        preset("Palm Muted", decay=0.2, release=0.18, tone=0.55),
        preset("Ambient", attack=0.14, release=0.86, tone=0.72, vibrato=0.06),
    ]),
    ("Plucked", [
        preset("Gentle", tone=0.66, velocity_to_tone=0.3, release=0.6),
        preset("Crisp", contour=0.78, contour_time=0.3, tone=0.62),
        preset("Hazy", attack=0.18, tone=0.56, release=0.82),
        preset("Choked", decay=0.2, release=0.15),
    ]),
    ("Strings", [
        preset("Legato Pad", attack=0.36, release=0.72, velocity=0.45),
        preset("Expressive", vibrato=0.13, vibrato_fade_in=0.42, velocity_to_tone=0.3),
        preset("Dark Ensemble", tone=0.58, release=0.66),
        preset("Short Bite", release=0.22, drive=0.18),
    ]),
    ("Brass", [
        preset("Fanfare", release=0.42, drive=0.12),
        preset("Far Away", tone=0.54, attack=0.18, release=0.78),
        preset("Slow Swell", attack=0.42, contour=0.34, contour_time=0.5, tone=0.78),
        preset("Growl", gain_db=-7.0, drive=0.5, tone=0.76, vibrato=0.1, vibrato_rate=0.7),
    ]),
    ("Woodwind", [
        preset("Breathy", attack=0.22, tone=0.68),
        preset("Solo Line", voice_mode=1.0, glide=0.18, vibrato=0.12, vibrato_fade_in=0.4),
        preset("Shadow", tone=0.52, release=0.6),
        preset("Airy Tail", attack=0.14, release=0.86),
    ]),
    ("Mallets & Bells", [
        preset("Soft Mallet", tone=0.6, velocity_to_tone=0.35),
        preset("Let It Ring", release=0.9, decay=0.66),
        preset("Damped", release=0.18, decay=0.28),
        preset("Shimmer", vibrato=0.12, vibrato_rate=0.66, release=0.8),
    ]),
    ("Effects", [
        preset("Far Off", tone=0.52, attack=0.25, release=0.8),
        preset("Mangled", gain_db=-12.0, drive=0.75, resonance=0.4, tone=0.6),
        preset("Slow Fade", attack=0.5, release=0.9),
    ]),
]

# Programs left out. Keyswitch programs are left out by rule (the player loads one articulation of
# them, and each articulation is listed on its own); these are the others.
BROKEN = "none of its samples are in the library"
HIDDEN: dict[str, str] = {
    "Grand Piano, Kawai - Legacy.sfz": "older version of Kawai Grand Piano",
    "Bell Tree - Legacy.sfz": "older version; Bell Tree Individual and Stroke are listed",
    "Guiro - Legacy.sfz": "older version of Guiro",
    "Shaker - Legacy.sfz": "older version; the large and small shakers are listed",
}
# These keyswitch programs are the only ones whose name does not say so.
KEYSWITCH = re.compile(r"(keyswitch|keysw(_warm)?|_switched| - Keyswitch|-KS)\.sfz$", re.IGNORECASE)

# The smaller libraries, program by program: file name -> (name, category).
FIXED: dict[str, dict[str, tuple[str, str]]] = {
    "Black and Blue Basses": {
        "03-babyblue_all": ("Baby Blue Bass", "Bass"),
        "04-babyblue_warm": ("Baby Blue Bass - Warm", "Bass"),
        "05-darkblack_pluck": ("Dark Black Bass - Pluck", "Bass"),
        "06-darkblack_pluck_warm": ("Dark Black Bass - Pluck Warm", "Bass"),
        "07-darkblack_ghost": ("Dark Black Bass - Ghost Notes", "Bass"),
        "08-darkblack_ghost_warm": ("Dark Black Bass - Ghost Notes Warm", "Bass"),
        "09-darkblack_stac": ("Dark Black Bass - Staccato", "Bass"),
        "10-darkblack_btb": ("Dark Black Bass - Behind the Bridge", "Effects"),
        "11-darkblack_btb_open": ("Dark Black Bass - Behind the Bridge Open", "Effects"),
    },
    "Black and Green Guitars": {
        "04-green_twang": ("Green Electric Guitar - Twang", "Guitar"),
        "05-green_staccato": ("Green Electric Guitar - Staccato", "Guitar"),
        "06-green_hammer-on": ("Green Electric Guitar - Hammer-On", "Guitar"),
        "07-black_twang": ("Black Electric Guitar - Twang", "Guitar"),
        "08-black_staccato": ("Black Electric Guitar - Staccato", "Guitar"),
        "09-black_behind_the_bridge": ("Black Electric Guitar - Behind the Bridge", "Effects"),
        "10-combo_twang": ("Green and Black Guitars - Twang", "Guitar"),
        "11-combo_staccato": ("Green and Black Guitars - Staccato", "Guitar"),
    },
    "Osiris Piano": {
        "01-natural": ("Osiris Piano - Natural", "Piano"),
        "02-warm": ("Osiris Piano - Warm", "Piano"),
    },
    "Rubner Double Bass": {
        "d_smolken_rubner_bass_arco": ("Double Bass - Bowed", "Bass"),
        "d_smolken_rubner_bass_pizz": ("Double Bass - Pizzicato", "Bass"),
    },
    "Virtuosity Drums": {
        "01-basic-kit": ("Virtuosity Kit - Basic", "Drums"),
        "02-full-kit": ("Virtuosity Kit - Full", "Drums"),
        "03-kick-mic": ("Virtuosity Kit - Kick Mic", "Drums"),
        "04-snare-mic": ("Virtuosity Kit - Snare Mic", "Drums"),
        "05-oh-mic": ("Virtuosity Kit - Overhead Mics", "Drums"),
        "06-mid-mic": ("Virtuosity Kit - Mid Mic", "Drums"),
        "07-room-mic": ("Virtuosity Kit - Room Mics", "Drums"),
        "08-vintage-mic": ("Virtuosity Kit - Vintage Mic", "Drums"),
    },
}

# VSCO 2 CE: instrument prefix -> (name, category); the rest of the file name is the articulation.
VSCO_INSTRUMENTS = {
    "Bassoon": ("Bassoon", "Woodwind"), "CelloEns": ("Cello Section", "Strings"),
    "Clarinet": ("Clarinet", "Woodwind"), "Contrabass": ("Contrabass", "Strings"),
    "FHorn": ("French Horn", "Brass"), "Flute": ("Flute", "Woodwind"),
    "Glockenspiel": ("Orchestra Glockenspiel", "Mallets & Bells"),
    "GM-StylePerc": ("Orchestral Percussion (GM layout)", "Percussion"),
    "Harp": ("Orchestra Harp", "Plucked"), "Marimba": ("Orchestra Marimba", "Mallets & Bells"),
    "Oboe": ("Oboe", "Woodwind"), "Organ": ("Church Organ", "Keys & Organs"),
    "Piccolo": ("Piccolo", "Woodwind"), "SViolin": ("Solo Violin", "Strings"),
    "Timpani": ("Orchestra Timpani", "Percussion"), "Trombone": ("Trombone", "Brass"),
    "Trumpet": ("Trumpet", "Brass"), "Tuba": ("Tuba", "Brass"),
    "TubularBells": ("Orchestra Tubular Bells", "Mallets & Bells"),
    "UprightPiano": ("Upright Piano", "Piano"), "ViolaEns": ("Viola Section", "Strings"),
    "ViolinEns": ("Violin Section", "Strings"), "VSUpright1": ("Upright Piano 2", "Piano"),
    "Xylophone": ("Orchestra Xylophone", "Mallets & Bells"),
}
VSCO_ARTICULATIONS = {
    "": "", "Stac": "Staccato", "Sus": "Sustain", "Vib": "Vibrato", "SusVib": "Sustain Vibrato",
    "SusVB": "Sustain Vibrato", "SusNV": "Sustain Non-Vibrato", "ExpVib": "Expressive Vibrato",
    "Pizz": "Pizzicato", "Spic": "Spiccato", "Trem": "Tremolo", "Mute": "Muted",
    "HarmonMuteSus": "Harmon Mute", "StraightMuteSus": "Straight Mute", "Rolls": "Rolls",
    "Loud": "Loud", "Quiet": "Quiet", "LoudPedal": "Loud Pedals", "QuietPedal": "Quiet Pedals",
}

# VCSL: the part of the file name before " - " -> (name, category).
VCSL_INSTRUMENTS = {
    "Ball Whistle": ("Ball Whistle", "Effects"), "Train Whistle, Toy": ("Toy Train Whistle", "Effects"),
    "Siren": ("Siren", "Effects"), "Ocean Drum": ("Ocean Drum", "Effects"),
    "Baroque Alto Recorder": ("Alto Recorder", "Woodwind"), "Baroque Bass Recorder": ("Bass Recorder", "Woodwind"),
    "Baroque Soprano Recorder": ("Soprano Recorder", "Woodwind"),
    "Baroque Tenor Recorder": ("Tenor Recorder", "Woodwind"),
    "Ocarina, Small": ("Small Ocarina", "Woodwind"), "Ocarina, Typical": ("Ocarina", "Woodwind"),
    "Harmonica-Hohner-Special20-C": ("Harmonica Special 20 in C", "Woodwind"),
    "Harmonica-Hohner-Special20-F": ("Harmonica Special 20 in F", "Woodwind"),
    "Harmonica-Hohner-Super64": ("Chromatic Harmonica Super 64", "Woodwind"),
    "Didgeridoo": ("Didgeridoo", "Woodwind"), "Saxello": ("Saxello", "Woodwind"),
    "Tenor Saxophone": ("Tenor Saxophone", "Woodwind"),
    "Pipe Organ": ("Pipe Organ", "Keys & Organs"), "Renaissance Organ": ("Renaissance Organ", "Keys & Organs"),
    "Harpsichord, English": ("English Harpsichord", "Keys & Organs"),
    "Harpsichord, Flemish": ("Flemish Harpsichord", "Keys & Organs"),
    "Harpsichord, French": ("French Harpsichord", "Keys & Organs"),
    "Harpsichord, Italian": ("Italian Harpsichord", "Keys & Organs"),
    "Harpsichord, Unk": ("Harpsichord", "Keys & Organs"), "TX81Z": ("TX81Z FM", "Keys & Organs"),
    "Grand Piano, Kawai": ("Kawai Grand Piano", "Piano"),
    "Grand Piano, Steinway B": ("Steinway B Grand Piano", "Piano"),
    "Upright Piano, Knight": ("Knight Upright Piano", "Piano"),
    "Upright Piano, Yamaha": ("Yamaha Upright Piano", "Piano"),
    "Concert Harp": ("Concert Harp", "Plucked"), "Folk Harp": ("Folk Harp", "Plucked"),
    "Strumstick": ("Strumstick", "Plucked"), "Dan Tranh": ("Dan Tranh", "Plucked"),
    "Kalimba, Kenya": ("Kalimba (Kenya)", "Plucked"), "Kalimba, Tanzania": ("Kalimba (Tanzania)", "Plucked"),
    "Mbira dzaVadzimu Nyamaropa, Zimbabwe, Low B": ("Mbira dzaVadzimu (Zimbabwe, low B)", "Plucked"),
    "Mbira Mavembe (Gandanga), Zimbabwe, Low G": ("Mbira Mavembe (Zimbabwe, low G)", "Plucked"),
    "Nyunga Nyunga, Mozambique, Low F": ("Nyunga Nyunga (Mozambique, low F)", "Plucked"),
    **{name: (name, "Mallets & Bells") for name in (
        "Balafon", "Glockenspiel", "Marimba", "Vibraphone", "Xylophone", "Tubular Glockenspiel", "Hand Chimes",
        "Wine Glasses", "Bell Tree", "Tubular Bells 1", "Tubular Bells 2")},
    "Tubular Bells 3": ("Tubular Bells 3", "Mallets & Bells"),
    "Hand Bells, Nepalese": ("Nepalese Hand Bells", "Mallets & Bells"),
    **{name: (name, "Percussion") for name in (
        "Agogo Bells", "Anvil", "Brake Drum", "Cabasa", "Cajon", "Claps", "Clash Cymbals 1", "Clash Cymbals 2",
        "Claves", "Cowbells", "Finger Cymbals", "Flexatone", "Gong 1", "Gong 2", "Guiro", "Hi-Hat Cymbal",
        "Mark Trees", "Ratchet", "Slapstick", "Sleigh Bells", "Slit Drum", "Suspended Cymbal 1",
        "Suspended Cymbal 2", "Tambourine 1", "Tambourine 2", "Tambourine 3", "Tambourine 4", "Tambourine 5",
        "Triangles", "Vibraslap", "Woodblock", "Bass Drum 1", "Bass Drum 2", "Bass Drum 3", "Bongos", "Conga",
        "Darbuka", "Frame Drum", "Snare Drum, Rope Tension", "Timpani 1", "Timpani 2", "Tom 1", "Tom 2")},
    "Shaker, Large": ("Large Shaker", "Percussion"), "Shaker, Small": ("Small Shaker", "Percussion"),
    "Snare Drum, Modern 1": ("Modern Snare 1", "Percussion"),
    "Snare Drum, Modern 2": ("Modern Snare 2", "Percussion"),
    "Snare Drum, Modern 3": ("Modern Snare 3", "Percussion"),
    "Snare Drum, Rope Tension": ("Rope Tension Snare", "Percussion"),
    "Legacy Snares": ("Old Snare Set", "Percussion"), "Legacy Toms": ("Old Tom Set", "Percussion"),
}
VCSL_ARTICULATIONS = {
    "Sus": "Sustain", "SusVib": "Sustain Vibrato", "Vib": "Vibrato", "HandVib": "Hand Vibrato",
    "Stac": "Staccato", "LongBow": "Long Bow", "drum1": "1", "drum2": "2", "drum3_marching": "Marching",
    "OldSnare": "Vintage", "Legacy": "(old version)",
}
VCSL_EFFECT_ARTICULATIONS = {("Dan Tranh", "FX"), ("Dan Tranh", "Gliss")}


def describe(library: str, file: str) -> tuple[str, str] | None:
    """The curated name and category of a program, or None."""
    stem = Path(file).stem
    if library in FIXED:
        return FIXED[library].get(stem)
    if library == "VSCO 2 CE":
        quiet = stem.endswith("-Quiet")
        body = stem.removesuffix("-Quiet")
        for prefix in sorted(VSCO_INSTRUMENTS, key=len, reverse=True):
            if body.startswith(prefix):
                articulation = VSCO_ARTICULATIONS.get(body[len(prefix):])
                if articulation is None:
                    return None
                name, category = VSCO_INSTRUMENTS[prefix]
                name += f" - {articulation}" if articulation else ""
                return name + (" (quiet)" if quiet else ""), category
        return None
    if library == "VCSL":
        base, _, articulation = stem.partition(" - ")
        if base not in VCSL_INSTRUMENTS:
            return None
        name, category = VCSL_INSTRUMENTS[base]
        if (base, articulation) in VCSL_EFFECT_ARTICULATIONS:
            category = "Effects"
        if articulation:
            text = VCSL_ARTICULATIONS.get(articulation, articulation)
            name += f" {text}" if text.startswith("(") else f" - {text}"
        return name, category
    return None


def run_check(binary: Path, folder: Path, catalog: Path | None) -> list[dict]:
    with tempfile.TemporaryDirectory(prefix="baccan-catalog-") as work:
        command = [str(binary), "--render", "--work", str(Path(work) / "render")]
        if catalog is not None:
            command += ["--catalog", str(catalog)]
        done = subprocess.run(command + [str(folder)], capture_output=True, text=True, check=False)
    if done.returncode != 0:
        sys.exit(f"{binary.name} failed: {done.stderr.strip()}")
    return [json.loads(line) for line in done.stdout.splitlines() if line.startswith("{")]


def libraries_of(folder: Path) -> list[dict]:
    listing = json.loads((folder / "CREDITS.json").read_text())
    return [entry for entry in listing["libraries"] if (folder / entry["folder"]).is_dir()]


def build_catalog(folder: Path, survey: list[dict]) -> dict:
    by_path = {Path(row["path"]): row for row in survey}
    libraries = []
    unnamed = []
    for library in libraries_of(folder):
        root = folder / library["folder"]
        programs = []
        for path in sorted(p for p in by_path if p.is_relative_to(root)):
            row = by_path[path]
            relative = path.relative_to(root).as_posix()
            entry: dict = {"file": relative}
            if not row["ok"]:
                broken = "samples" in row["error"] or "regions" in row["error"]
                entry.update(hidden=True, reason=BROKEN if broken else row["error"])
            elif path.name in HIDDEN:
                entry.update(hidden=True, reason=HIDDEN[path.name])
            elif KEYSWITCH.search(path.name):
                entry.update(hidden=True, reason="keyswitch program: one articulation of it would load, "
                                                 "and the articulations are listed on their own")
            else:
                described = describe(library["folder"], relative)
                if described is None:
                    unnamed.append(f"{library['folder']}/{relative}")
                    continue
                entry["name"], entry["category"] = described
                measured = row["presets"][0]
                if "peak_db" in measured:
                    low, high = VOLUME_DB_RANGE
                    gain = min(high, max(low, TARGET_PEAK_DB - measured["peak_db"]))
                    if abs(gain) >= 1.0:  # the player's volume: 0 dB at 0.75, a cubic law
                        entry["defaults"] = {"volume": min(1.0, round(0.75 * 10 ** (gain / 60.0), 4))}
            programs.append(entry)
        if programs:
            libraries.append({"folder": library["folder"], "version": library["commit"], "programs": programs})
    if unnamed:
        sys.exit("No curated name for:\n  " + "\n  ".join(unnamed))
    names = collections.Counter(p["name"] for lib in libraries for p in lib["programs"] if "name" in p)
    twice = sorted(n for n, count in names.items() if count > 1)
    if twice:
        sys.exit("Names used twice: " + ", ".join(twice))
    return {
        "format": 1,
        "categories": [{"name": name, "presets": presets} for name, presets in CATEGORIES],
        "libraries": libraries,
    }


def write_catalog(catalog: dict) -> None:
    """One line per program and preset: the file is read in reviews."""
    line = lambda value: json.dumps(value, ensure_ascii=False)  # noqa: E731
    out = ["{", ' "format": 1,', ' "categories": [']
    for i, category in enumerate(catalog["categories"]):
        out += [f'  {{"name": {line(category["name"])}, "presets": [']
        out += [",\n".join("   " + line(p) for p in category["presets"])]
        out += ["  ]}" + ("," if i + 1 < len(catalog["categories"]) else "")]
    out += [" ],", ' "libraries": [']
    for i, library in enumerate(catalog["libraries"]):
        out += [f'  {{"folder": {line(library["folder"])}, "version": {line(library["version"])}, "programs": [']
        out += [",\n".join("   " + line(p) for p in library["programs"])]
        out += ["  ]}" + ("," if i + 1 < len(catalog["libraries"]) else "")]
    out += [" ]", "}", ""]
    CATALOG.write_text("\n".join(out))


def failures(folder: Path, catalog: dict, rows: list[dict]) -> tuple[list[str], int, list[float]]:
    """What is wrong with the verified catalogue, the number of renders and the default peaks."""
    shown = {}
    for library in catalog["libraries"]:
        for p in library["programs"]:
            if not p.get("hidden"):
                shown[folder / library["folder"] / p["file"]] = p
    wanted = {c["name"]: len(c["presets"]) + 1 for c in catalog["categories"]}
    problems, renders, peaks, seen = [], 0, [], set()
    for row in rows:
        path = Path(row["path"])
        if path not in shown:
            continue
        seen.add(path)
        entry = shown[path]
        if not row["ok"]:
            problems.append(f"{entry['name']}: {row['error']}")
            continue
        if row["name"] != entry["name"] or len(row["presets"]) != wanted[entry["category"]]:
            problems.append(f"{entry['name']}: the catalogue was not applied on loading")
            continue
        peaks.append(row["presets"][0].get("peak_db", -180.0))
        for measured in row["presets"]:
            renders += 1
            label = f"{entry['name']} / {measured['name']}"
            if "error" in measured:
                problems.append(f"{label}: {measured['error']}")
            elif measured["peak_db"] > CLIP_DB:
                problems.append(f"{label}: clips (peak {measured['peak_db']:.1f} dBFS)")
            elif measured["peak_db"] < SILENT_PEAK_DB or measured["rms_db"] < SILENT_RMS_DB:
                problems.append(f"{label}: silent (peak {measured['peak_db']:.1f}, RMS {measured['rms_db']:.1f} dB)")
    problems += [f"{shown[p]['name']}: not found in the folder" for p in sorted(set(shown) - seen)]
    return problems, renders, peaks


def write_report(catalog: dict, problems: list[str], renders: int, peaks: list[float]) -> None:
    programs = [(lib["folder"], p) for lib in catalog["libraries"] for p in lib["programs"]]
    shown = [p for _, p in programs if not p.get("hidden")]
    hidden = [(lib, p) for lib, p in programs if p.get("hidden")]
    count = collections.Counter(p["category"] for p in shown)
    peaks = sorted(peaks)
    out = [
        "# Sound catalogue",
        "",
        "Written by `tools/sound_catalog.py`; do not edit by hand. The catalogue itself is",
        "`assets/sound-catalog/catalog.json` ([PLAYER.md](PLAYER.md#the-sound-catalogue)).",
        "",
        f"**{len(shown)} instruments** from {len(catalog['libraries'])} libraries; {len(hidden)} programs left out.",
        "",
        "| Category | Instruments | Presets of the category |",
        "|---|---|---|",
    ]
    out += [f"| {c['name']} | {count[c['name']]} | {', '.join(p['name'] for p in c['presets'])} |"
            for c in catalog["categories"]]
    out += [
        "",
        "## Verification",
        "",
        "Each instrument is loaded as the player loads it, and each of its presets (and its own settings)",
        "plays four spread keys and then the four together at velocity 110, rendered offline.",
        f"A preset fails above {CLIP_DB} dBFS (clipping) or below {SILENT_PEAK_DB:.0f} dBFS peak /",
        f"{SILENT_RMS_DB:.0f} dB RMS (silent). **Nothing here says how an instrument sounds**; nobody has judged",
        "them by ear. Denser playing than the test can still exceed 0 dBFS.",
        "",
        f"- Renders: {renders}; failed: {len(problems)}.",
        f"- Peaks with each instrument's own settings: {peaks[0]:.1f} to {peaks[-1]:.1f} dBFS, "
        f"median {peaks[len(peaks) // 2]:.1f}." if peaks else "- Nothing was rendered.",
    ]
    out += [f"- {p}" for p in problems]
    out += ["", "## Programs left out", "", "| Library | Program | Reason |", "|---|---|---|"]
    out += [f"| {library} | `{p['file']}` | {p['reason']} |" for library, p in hidden]
    REPORT.write_text("\n".join(out) + "\n")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("command", choices=["build", "check"])
    parser.add_argument("folder", help="The folder holding the libraries and their CREDITS.json")
    parser.add_argument("--binary", default=str(ROOT / "build" / "release" / "baccan-catalog-check"))
    args = parser.parse_args()
    folder = Path(args.folder).expanduser().resolve()
    binary = Path(args.binary).resolve()
    if args.command == "build":
        catalog = build_catalog(folder, run_check(binary, folder, None))
        write_catalog(catalog)
    else:
        catalog = json.loads(CATALOG.read_text())
    problems, renders, peaks = failures(folder, catalog, run_check(binary, folder, CATALOG))
    if args.command == "build":
        write_report(catalog, problems, renders, peaks)
    for problem in problems:
        print(problem)
    print(f"{renders} renders, {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

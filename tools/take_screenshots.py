#!/usr/bin/env python3
"""Take the screenshots of the README and the website from the demo song, silently and offscreen.

usage: python3 tools/take_screenshots.py [--binary build/release/baccan-studio] [--keep DIR]

Runs Baccan Studio with SDL's offscreen video driver and no sound device (PipeWire, PulseAudio and
JACK pointed at names that do not exist, ALSA at a null device), in private config / cache / data
folders, so nothing plays and nothing of the user's own settings is read or written. Each shot is
`--frames=N --screenshot=FILE` with the scripted-run variables of docs/UI_DESIGN.md.

Writes media/screenshots/*.png (README), site/assets/*.webp plus site/assets/og.jpg (website) and
docs/images/*.png (the user guide; `--only guide` takes these alone). Run it before every release
(docs/HELP_AND_DOCS.md) so the pictures show the interface as it is. Needs Pillow.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image, ImageDraw

REPO = Path(__file__).resolve().parent.parent
PROJECT = REPO / "assets" / "demo" / "scrapyard_orbit.baccan"
SIZE = (1600, 972)

# Demo song ids (python3 tools/baccan_ctl.py --headless --project ... status).
LEAD_TRACK, LEAD_THEME_CLIP = 5, 12

# Each shot: name, scripted-run variables, crop box on the 1600 x 972 window (None = whole window).
SHOTS = [
    ("main", {"BACCAN_INSPECT": f"{LEAD_TRACK}:-1"}, None),
    ("timeline", {}, (276, 76, 1264, 600)),
    ("piano-roll", {"BACCAN_PIANO_ROLL": f"{LEAD_TRACK}:{LEAD_THEME_CLIP}"}, (276, 76, 1264, 600)),
    ("mixer", {}, (276, 604, 1264, 972)),
    ("inspector", {"BACCAN_INSPECT": f"{LEAD_TRACK}:-1"}, (1268, 454, 1600, 900)),
]

# The user guide's pictures (docs/images/<name>.png). Crop boxes on the 1600 x 972 window; None = all.
# A new panel or feature adds its picture here and links it from docs/USER_GUIDE.md.
GUIDE_SHOTS = [
    ("main-window", {"BACCAN_INSPECT": f"{LEAD_TRACK}:-1"}, None),
    ("help-search", {"BACCAN_COMMAND_SEARCH": "split"}, (380, 0, 1220, 700)),
    ("keyboard-shortcuts", {"BACCAN_SHORTCUTS": "1"}, (330, 40, 1270, 940)),
    ("transport", {}, (0, 20, 1600, 80)),
    ("browser", {}, (0, 76, 276, 972)),
    ("timeline", {}, (276, 76, 1264, 600)),
    ("piano-roll", {"BACCAN_PIANO_ROLL": f"{LEAD_TRACK}:{LEAD_THEME_CLIP}"}, (276, 76, 1264, 600)),
    ("mixer", {}, (276, 604, 1264, 972)),
    ("inspector", {"BACCAN_INSPECT": f"{LEAD_TRACK}:-1"}, (1268, 76, 1600, 972)),
    ("loudness", {"BACCAN_SHOW_PANEL": "loudness"}, (276, 604, 1264, 972)),
    # Sampler and Baciccia: the demo song has no track of theirs yet, so they would show empty windows.
    # teleprompter.png: the demo song has no lyrics; it was taken from a copy with a few lines added.
]


def silent_alsa_config(path: Path) -> None:
    """The system alsa.conf without its @hooks block, with a null default device."""
    text = Path("/usr/share/alsa/alsa.conf").read_text()
    start = text.find("\n@hooks")
    if start >= 0:
        depth, i = 0, text.index("[", start)
        while True:
            depth += {"[": 1, "]": -1}.get(text[i], 0)
            if depth == 0:
                break
            i += 1
        text = text[:start] + text[i + 1:]
    text += '\npcm.!default { type null }\npcm.silent { type null hint { show on description "silent" } }\n'
    path.write_text(text)


def shoot(binary: Path, work: Path, name: str, extra: dict[str, str]) -> Image.Image:
    env = dict(os.environ)
    env.update({
        "PIPEWIRE_REMOTE": "baccan-none", "PULSE_SERVER": "unix:/nonexistent", "JACK_NO_START_SERVER": "1",
        "ALSA_CONFIG_PATH": str(work / "alsa.conf"), "SDL_AUDIODRIVER": "dummy",
        "SDL_VIDEODRIVER": "offscreen", "SDL_DISPLAY_USABLE_BOUNDS": f"0,0,{SIZE[0]},{SIZE[1]}",
        "BACCAN_WINDOW_SIZE": f"{SIZE[0]}x{SIZE[1]}",
        "XDG_CONFIG_HOME": str(work / "xdg"), "XDG_CACHE_HOME": str(work / "cache"),
        "XDG_DATA_HOME": str(work / "data"),
    })
    env.update(extra)
    bmp = work / f"{name}.bmp"
    config = work / f"config-{name}"
    shutil.rmtree(config, ignore_errors=True)
    subprocess.run([str(binary), f"--config-dir={config}", f"--project={PROJECT}", "--frames=60",
                    f"--screenshot={bmp}"], env=env, check=True, timeout=120)
    return Image.open(bmp).convert("RGB")


def og_card(main: Image.Image, out: Path) -> None:
    """Social card (1200 x 630): keeps the logo and slogan of the card already there (left of
    x = 588) and puts the new window under its frame at the bottom right."""
    card = Image.open(out).convert("RGB")
    background = card.getpixel((1150, 100))
    draw = ImageDraw.Draw(card)
    draw.rectangle((588, 248, 1199, 629), fill=background)
    draw.rectangle((590, 250, 1199, 629), fill=(39, 43, 52))  # 2 px frame, cut by the card's edges
    width = 640
    shot = main.resize((width, round(width * main.height / main.width)), Image.LANCZOS)
    card.paste(shot.crop((0, 0, 1200 - 592, 630 - 252)), (592, 252))
    card.save(out, quality=88, optimize=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--binary", type=Path, default=REPO / "build" / "release" / "baccan-studio")
    ap.add_argument("--keep", type=Path, help="keep the raw BMPs and configs in this folder")
    ap.add_argument("--only", choices=["all", "readme", "guide"], default="all",
                    help="readme: README and website; guide: docs/images for the user guide")
    args = ap.parse_args()
    work = args.keep or Path(tempfile.mkdtemp(prefix="baccan-shots-"))
    work.mkdir(parents=True, exist_ok=True)
    silent_alsa_config(work / "alsa.conf")
    if args.only in ("all", "readme"):
        media = REPO / "media" / "screenshots"
        site = REPO / "site" / "assets"
        main_image = None
        for name, extra, box in SHOTS:
            image = shoot(args.binary, work, name, extra)
            if box is not None:
                image = image.crop(box)
            if name == "main":
                main_image = image
            image.save(media / f"{name}.png", optimize=True)
            image.save(site / f"{name}.webp", quality=88, method=6)
            print(f"{name}: {image.width} x {image.height}")
        assert main_image is not None
        og_card(main_image, site / "og.jpg")
    if args.only in ("all", "guide"):
        images = REPO / "docs" / "images"
        images.mkdir(exist_ok=True)
        for name, extra, box in GUIDE_SHOTS:
            image = shoot(args.binary, work, f"guide-{name}", extra)
            if box is not None:
                image = image.crop(box)
            image.save(images / f"{name}.png", optimize=True)
            print(f"docs/images/{name}.png: {image.width} x {image.height}")
    if args.keep is None:
        shutil.rmtree(work, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())

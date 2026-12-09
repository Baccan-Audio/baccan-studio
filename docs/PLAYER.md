# The preset player

Pick a sound, shape it with a few controls, play. The preset player (`baccan.player`) is the second
instrument on the [sampling engine](SAMPLER.md): it plays instruments from **sound packs** and from
**SFZ** files. Its shown name is **Baciccia** (a Genoese nickname; chosen by the maintainer on
2026-12-02), kept in one constant (`core::kPlayerName`); ids, file formats, MCP and CLI names do not
contain it, so projects saved earlier open unchanged.

## Code map

| Part | Where |
|---|---|
| Device, macro parameters, factory presets | `baccan-synth`: `include/baccan_sampler/player_device.hpp`, `player_parameters.hpp` (shared: `zone_instrument.hpp`) |
| Pack manifest | `src/core/sound_pack.{hpp,cpp}` |
| SFZ import | `src/core/sfz_import.{hpp,cpp}` |
| Sound folders | `src/core/sound_library.{hpp,cpp}` |
| Loading (background decode, one undo step) | `src/audio/player_service.{hpp,cpp}`, `CommandBus::set_player_instrument` |
| Window | `src/ui/panels/player_view.{hpp,cpp}` |
| MCP / CLI | `src/ai/mcp_player.{hpp,cpp}`, `tools/baccan_ctl.py player` |

## Using it

Load *Baciccia* on an instrument track (Inspector ▸ **Open Baciccia**), or open it from the View
menu and pick a sound: a track is created. The browser on the left opens on the **categories** (Piano,
Drums, Strings...) when [the sound catalogue](#the-sound-catalogue) knows some of the sounds; sounds it
does not know are under *Other sounds*, as a tree of libraries (without any catalogued sound the browser
is that tree). *Search sounds* looks through names, file names, categories and libraries. **One click
loads** an instrument. On the right:

- the sound's name, library, **authors and licence** (always in sight) and, when they have any, what the
  authors ask;
- the instrument's **presets** as buttons (*Default* and those of its category);
- the sample that sounds, with its loop and the play position;
- **Sound:** the envelope (drag attack, decay and release), the tone curve (drag tone and resonance) and
  the macro knobs; *Sound settings* offers the instrument's own presets and the player's;
- **Map:** which keys and velocities are covered; the sounding cell lights up; click to play;
- **About this sound:** authors, source with a link, version, licence, requests, the credits of every
  sample, and what the player does not reproduce from the original.

Every knob and every preset is one undo step. **Sounds tried one after another share one step**: undo
goes back to what the track had before you started. The zones are not edited here (that is the
sampler's job).

### The sound catalogue

SFZ libraries come with file names such as `01-darkblack_keysw` and no presets. The catalogue,
`assets/sound-catalog/catalog.json`, built into the application, lays over the CC0 libraries of
[SOUND_PACKS.md](SOUND_PACKS.md):

- a readable **name** and a **category** for each program;
- the **presets** of each category (player parameters only; `gain_db` lowers a preset that adds level);
- a **volume** for each instrument, so that they play at a similar level;
- the programs **left out**: broken ones (missing samples), keyswitch programs (one articulation of them
  would load, and the articulations are listed on their own) and old duplicates.

It holds no audio and changes nothing in the libraries. An entry applies only when the file lies in a
folder with the library's name **and** the library's credit files state the commit the entry was written
for; any other version is listed as it is. A program left out can still be opened with *Open file...*.

The catalogue is written by a tool from tables kept in it, and verified by rendering every instrument
with every preset offline; the counts, the result and the programs left out are in
[SOUND_CATALOG.md](SOUND_CATALOG.md). After changing the tables:

```bash
cmake --build build/release --target baccan-catalog-check
```

```bash
python3 tools/sound_catalog.py build "$HOME/Music/Baccan Studio/Libraries"
```

### Where sounds are looked for

- `<data>/packs` (`$XDG_DATA_HOME/baccan-studio/packs`, or `$BACCAN_DATA_DIR/packs`);
- `Libraries` beside the sample folder (`<music>/Baccan Studio/Libraries`);
- folders added with **Add folder...** (`sound_dirs` in the settings).

A folder with a `pack.json` is a pack. Elsewhere every `.sfz` is listed; the first folder below the
root names the library. Folders called `modules`, `mappings`, `includes`, `controls`, `maps` or
`keymaps` hold fragments and are passed over. **Sounds are never kept in git.**

### Add sounds on a fresh install

A fresh build or AppImage does not download instrument audio automatically. The catalogue becomes
playable as you install libraries.

**In the application:** select **Get sounds...** under Baciccia's browser. The window lists the
verified libraries with their licence and download size. **Install...** shows the authors, the
source URL, the destination folder and the free space needed, and downloads nothing until you
select **Download and install**. A progress bar under the browser shows the download and unpacking,
with **Cancel**; a cancelled or failed install leaves nothing behind. The library appears in the
browser when it is done. The same is available over MCP (`player_sound_downloads`,
`player_sound_install` with `consent: true`, `player_sound_status`, `player_sound_cancel`) and the
CLI (`baccan_ctl.py player downloads`, `player install ID --yes`). The application runs the same
setup helper as a separate process, so **Python 3.10 or newer must be installed**; when it is
missing or older, the install is refused with that reason. The helper and its manifest are read only
from `<prefix>/share/baccan-studio/baciccia/` next to the installed program (or from the source tree
when the program runs from its own build folder). If a cancelled install does not stop within
20 seconds it is killed, and a hidden `.baciccia-*` folder may remain in the packs folder: delete it.

**From a terminal**, the setup helper does not need Studio to be running. From the repository root:

```bash
python3 tools/setup_baciccia.py list
python3 tools/setup_baciccia.py install rubner-double-bass
```

`list` shows the available CC0 libraries. **Rubner Double Bass** (bowed and pizzicato, D. Smolken)
uses a 265 MB pinned upstream archive and needs about 554 MB of free space during setup.
**Osiris Piano**, **Black and Blue Basses**, **Virtuosity Drums** and **VSCO 2 CE** are also available.
The helper shows the source and destination and asks for consent; pass `--yes` only when you
intend to install without prompting. Use `--archive /path/to/archive.zip` for offline setup:
that ZIP must match the same [pinned manifest](../assets/sound-catalog/downloads.json) and is
verified before extraction. Existing user folders are not replaced. The CMake install also includes
`setup_baciccia.py` and its manifest under `<prefix>/share/baccan-studio/baciccia/` by default.

For other libraries, obtain a sound pack or compatible SFZ from its publisher. See
[Sound Sources](SOUND_SOURCES.md) for options and licences. Keep the directory structure intact
so programs can find their samples, and keep the licence and credits files.

Put the extracted library under `$XDG_DATA_HOME/baccan-studio/packs` (default
`~/.local/share/baccan-studio/packs`), or use **Add folder...** in Baciccia and select the library's
folder. Use **Rescan** after copying a library into an already watched folder. Select a discovered
sound, or use **Open file...** to verify a particular `.sfz` or `pack.json` directly.

## What a project keeps

The zones, **the decoded files they use** (embedded in `.baccan` like every sample) and the sound's
reference: pack id and version or SFZ path, authors, source, version, licence, requests, notes and the
instrument's presets. A project opens and sounds the same without the pack.

## Macro parameters

All are ordinary self-describing parameters (`plugin_set_param` by id, name or slug).

| Id | Name | Meaning |
|---|---|---|
| 0, 1 | Volume, Pan | |
| 2, 3, 19 | Transpose, Fine Tune, Bend Range | |
| 4 | Attack | seconds added to each zone's attack |
| 5, 6 | Decay, Release | each zone's time ×0.25–×4 and ×0.1–×10 (middle: as recorded) |
| 7, 8 | Tone, Resonance | 12 dB low pass; fully open: no filter |
| 9, 10 | Contour, Contour Time | the filter opens or closes at the start of a note |
| 11 | Velocity | how much of the instrument's velocity response is kept |
| 12 | Velocity to Tone | softer notes are darker |
| 13–15 | Vibrato, Vibrato Rate, Vibrato Fade In | |
| 16 | Drive | |
| 17, 18, 20 | Voice Mode, Glide, Polyphony | |

Twelve factory presets shape the sound only; the instrument stays. Catalogued instruments add the presets
of their category.

## Sound packs

A pack is a folder with `pack.json`. **Every sample must have authors, a source, a version and a
licence**; a pack that lacks any of them for any sample is refused as a whole, with the reason.

```json
{
  "format": 1,
  "id": "org.example.tones",
  "name": "Example Tones",
  "version": "1.0",
  "credits": {
    "authors": ["Ada Example"],
    "source": "https://example.org/tones",
    "version": "commit or release",
    "licence": "CC0-1.0",
    "requests": ["Please credit the project."]
  },
  "sources": { "strings": { "authors": "Bo Other", "source": "...", "version": "...", "licence": "..." } },
  "instruments": [
    {
      "id": "soft-keys",
      "name": "Soft Keys",
      "category": "Keys",
      "credits": "strings",
      "envelope": { "release": 0.4 },
      "defaults": { "release": 0.6 },
      "presets": [ { "name": "Dark", "params": { "tone": 0.45 } } ],
      "zones": [
        { "sample": "samples/c3.wav", "key_low": 0, "key_high": 53, "root_key": 48 },
        { "sample": "samples/c4.wav", "key_low": 54, "key_high": 127, "root_key": 60 }
      ]
    }
  ]
}
```

- **Credits** resolve per sample: the zone's `credits`, else the instrument's, else the pack's; each is
  an object or the name of an entry of `sources`.
- An instrument may live in its own file: `{"id": "...", "file": "instruments/x.json"}`.
- `defaults` and preset `params` are the player's parameters by slug, normalized 0–1.
- **Zones** use the project's fields: `key_low`, `key_high`, `root_key`, `velocity_low`,
  `velocity_high`, `key_track`, `tune_cents`, `gain_db`, `pan`, `start`, `end`, `loop`
  (`off` / `forward` / `until_release`), `loop_start`, `loop_end`, `crossfade_ms`, `one_shot`,
  `reverse`, `choke_group`, `rr_group`, `envelope` {`attack`, `hold`, `decay`, `sustain`, `release`},
  `group`, `off_by`, `off_release`, `sequence_length`, `sequence_position`, `random_low`,
  `random_high`, `velocity_track`. Positions are frames; `end` is one past the last frame. Without
  `root_key` or `loop` the WAV file's own (`smpl` chunk) apply. Unknown fields refuse the pack.
- Paths are relative and stay inside the folder (no `..`, no absolute paths, no links that lead out).

The [optional setup helper](#add-sounds-on-a-fresh-install) installs curated SFZ libraries using
pinned archive hashes. It does not yet manage arbitrary `pack.json` distributions.

## SFZ

### Reproduced

Headers `<control>`, `<global>`, `<master>`, `<group>`, `<region>` with inheritance; `#define`,
`#include`; `//` and `/* */` comments; paths with spaces, backslashes and wrong letter case.

`sample`, `default_path`, `note_offset`, `octave_offset`, `key`, `lokey`, `hikey`, `pitch_keycenter`
(also `sample`), `pitch_keytrack` (0 or 100), `lovel`, `hivel`, `tune`, `transpose`, `volume` (and the
`group_`, `master_`, `global_` forms), `amplitude`, `pan`, `offset`, `end`, `loop_mode`, `loop_start`,
`loop_end`, `loop_crossfade`, `ampeg_attack/hold/decay/sustain/release`, `amp_veltrack` (0–100),
`seq_length`, `seq_position`, `lorand`, `hirand`, `group`, `off_by`, `off_mode`. Without `loop_mode` a
loop stored in the file applies.

### Loaded in one fixed way (reported)

- **Keyswitches:** only the starting articulation (`sw_default`, else the first one met).
- **Controller conditions** (`loccN` / `hiccN`): judged at the starting value (`set_ccN`; 7 = 100,
  10 = 64, 11 = 127, others 0). Regions waiting for another value are left out.

### Left out (reported with counts and the first line)

Release, first and legato triggers; regions needing a key switch held or the pitch wheel moved;
generators (`sample=*sine`); missing samples and includes; every other opcode and header (filters,
LFOs, curves, controller modulation, polyphony limits, effects...). The envelope's decay and release
fall exponentially, which differs slightly from other players.

**Nothing is ignored silently:** the list is shown under *About this sound*, returned by `player_load`
and saved with the project.

### Credits of an SFZ library

SFZ files carry none, so they are read from files beside the library, nearest first: `credits.json`
(`authors`, `source`, `version`, `licence`, `requests`), a library list `CREDITS.json`
(`libraries[].folder`, `authors`, `url`, `commit`, `requests`; top-level `licence`) and `SOURCE.json`
(`name`, `repository`, `commit`). What nobody states stays empty and the window says so. Nothing is
guessed. (A pack, by contrast, cannot be made without complete credits.)

Includes and samples may lie at most three folders above the program's own folder.

### Coverage on the local CC0 libraries (2026-11-25)

356 `.sfz` files outside `modules` / `mappings` / `includes` folders: 289 import, 67 do not (fragments
without regions, and four Psaltery programs whose samples are not in the library). VSCO 2 CE, VCSL and
the double bass load almost completely; the Karoryfer guitars and basses, Virtuosity Drums and Osiris
Piano rely on controller modulation and curves, so they load with differences: their basic sound,
without those expressive controls. How close they sound to the original players has **not** been judged.

## MCP and CLI

Tools: `player_library` (`category`, `query`; returns the categories with their counts and how many
programs the catalogue leaves out), `player_load` (by path, or by the shown or file name),
`player_status`, `player_load_preset`, `player_open_editor` (`view` also takes a category);
resource `baccan://player/credits` (each player's sound, and the author, source and licence of every
sample in use). Parameters and factory presets use the `plugin_*` tools.

```bash
python3 tools/baccan_ctl.py player list cello
```

```bash
python3 tools/baccan_ctl.py player list --category Piano
```

```bash
python3 tools/baccan_ctl.py player load --name "Cello Section - Pizzicato"
```

```bash
python3 tools/baccan_ctl.py player credits
```

## Measured (2026-11-25, release build, Ryzen AI 9 HX 470, NVMe)

| Instrument | Zones | Decoded in memory | Load (first read / cached) | Save / reopen `.baccan` | Block with a note-on (mean / worst) |
|---|---|---|---|---|---|
| Generated pack, 500 MB of 16-bit stereo | 473 | 1.0 GB | not measured / 0.14 s | 0.17 s / 0.64 s | 0.15 / 0.30 ms |
| Virtuosity Drums full kit (FLAC and WAV, SFZ) | 2006 | 2.2 GB | 4.5 s / 0.75 s | 0.25 s / 2.4 s | 0.24 / 0.45 ms |
| Green and black guitars, twang (24-bit mono) | 1008 | 1.2 GB | 2.3 s / 0.25 s | 0.19 s / 0.71 s | 0.20 / 0.38 ms |
| Osiris Piano (FLAC) | 315 | 1.2 GB | 1.1 s / 0.46 s | 0.04 s / 1.25 s | 0.30 / 0.43 ms |

A block of 256 frames lasts 5.3 ms. *First read* is the first time the files were read in that session
(partly from disk; the cache was not flushed on purpose). The guitar's first-read time was taken while
its files still decoded as silence (fixed since).

## Limits

- **Memory:** samples are held decoded, as stereo 32-bit float: 2× the size of 16-bit stereo files,
  4× for 16-bit mono, 2.7× for 24-bit mono, more for FLAC. No streaming; more than 4 GiB is refused.
- **Undo history holds audio:** the sound before a run of picks, and every sound you edited before
  picking another, stay in memory until they leave the history (256 steps, or sooner when the audio
  only the history holds passes 4 GiB: the oldest steps go first and the status bar says so) or
  another project opens.
  Sounds only passed over are freed. Picking six large instruments one after another (0.9 to 2.2 GB
  each): the application reached 8.4 GB before loads in a row shared a step, 6.1 GB after. What remains
  is the sound before the run, the current one, the previous one until the next project change, and
  memory the C library keeps for reuse (5.2 GB when it is made to return it at once).
- Up to 16384 zones per instrument. All load; nothing is loaded on demand.
- An SFZ program may hold up to 2^20 opcodes (64 MB), its regions may see 16 M opcodes in all, a line
  may grow to 64 kB through `#define` and all `#define` values together to 1 MB; beyond that, the
  program is refused or the rest is left out and reported. A pack's instrument files may hold 32 MB in
  all. The local CC0 libraries stay at least 20 times below every limit.
- The sound folders are looked through on a worker thread in the window; MCP `player_library` reads
  them on the thread that serves MCP.
- Opening a project, the saved audio is read on the main thread.
- Not reproduced: release samples, legato, filters and LFOs per region, controller modulation.
- The catalogue covers the listed CC0 libraries at their pinned commits only, which must already be on the
  computer. The optional setup helper installs the curated downloads; not every catalogued library
  is available this way yet, and pack authoring tools are still pending (M32).

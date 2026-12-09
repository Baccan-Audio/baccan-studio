<div align="center">

<img src="packaging/io.github.Baccan_Audio.BaccanStudio.svg" width="120" alt="Baccan Studio logo: a ship's helm with a waveform at its hub">

# Baccan Studio

**A free, native digital audio workstation for Linux.**

Write, record, mix and master with a GPU-accelerated interface, a real-time safe audio engine, the plugins you already own, and an AI-ready control interface.

![status](https://img.shields.io/badge/status-early%20release-orange) ![platform](https://img.shields.io/badge/platform-Linux%20x86__64-informational) ![license](https://img.shields.io/badge/license-GPL--3.0-green) ![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)

[Features](#features) •
[Install](#install) •
[User guide](docs/USER_GUIDE.md) •
[Documentation](docs/README.md) •
[Roadmap](ROADMAP.md) •
[Contributing](CONTRIBUTING.md)

<img src="media/screenshots/main.png" alt="Baccan Studio with the Browser, Timeline, Mixer and Inspector open on the Scrapyard Orbit demo song" width="100%">

</div>

---

## What is Baccan Studio?

Baccan Studio is a **digital audio workstation (DAW)**: a program for making music on a computer. You write melodies and drums, record vocals and instruments, shape sounds with synthesizers and effects, balance everything in a mixer and export the finished song.

It is built **for Linux first**, in C++20, rather than ported to it. It borrows the habits producers already know:

- from **FL Studio**, flexible windows: every main view and every plugin editor can be detached into its own native window, across as many monitors as you have;
- from **Bitwig and Ableton**, a tidy mixer: every track has exactly one channel strip, and shared effects live on Aux returns fed by pre- or post-fader sends.

> **Early release (0.1.0).** Baccan Studio works and is used to make music, but it is young: expect rough edges, and file-format changes between versions. Keep backups of projects you care about.

## Features

### Write

- Timeline with MIDI and audio clips, split / merge / trim, fades, markers and a loop region.
- Piano Roll with velocity, glide notes, quantize, and controller lanes: pitch bend, aftertouch, mod wheel and any CC.
- Tempo map with tempo ramps and time-signature changes; MIDI file import and export.
- **Baciccia:** play instruments from sound packs and SFZ libraries with one click, always with the names of the people who made them ([docs/PLAYER.md](docs/PLAYER.md)).
- **Baccan Sampler:** record or load any sound and play it: slicing, multisample zones, envelopes, filter, modulation and credits for the authors of every sample ([docs/SAMPLER.md](docs/SAMPLER.md)).
- Built-in multi-wave synth, drum machine, EQ, compressor, reverb, delay and chorus, plus four analyzers with their own editors: spectrum and spectrogram, oscilloscope with zoom and freeze, stereo vectorscope with correlation, and peak / RMS / true-peak meters.
- Automation you draw or record by moving a knob, and MIDI learn for hardware controllers.

### Mix

- Group buses, Aux returns, pre/post-fader sends, solo and mute that follow the routing.
- Sidechain on any effect with a key input; automatic plugin delay compensation.
- Loudness meter (LUFS, loudness range, true peak) and a Master spectrum.
- Freeze, bounce to a new track and stem export.

### Plugins

- **CLAP** and **VST3**, scanned in a separate process, so a plugin that crashes during the scan does not take Baccan down.
- **Windows plugins** (Kontakt, Nexus, …) through Wine and [yabridge](https://github.com/robbert-vdh/yabridge).

### Record, import, export

- Multi-input recording with count-in, punch and input monitoring.
- Import FL Studio `.flp` projects, MIDI files and most audio formats (WAV, MP3, FLAC, Ogg, AAC, ALAC, Opus, …).
- Export WAV, FLAC, Ogg, Opus, MP3 and AAC, rendered offline at full speed.
- One-file `.baccan` projects (the song and its audio), autosave and crash recovery, unlimited undo.

### Drivable by AI

- An embedded **MCP server** lets an AI assistant such as Claude inspect the session, add tracks, write notes, set plugin parameters by name, record and render. Every change is undoable, exactly like a mouse edit.
- The same interface is available from a terminal with `tools/baccan_ctl.py`.
- A stable C ABI for third-party **extensions** ([Extension SDK](docs/EXTENSION_SDK.md)).

## Install

Baccan Studio needs **PipeWire** (with `pipewire-jack`), **JACK** or **ALSA** for sound, and a **Vulkan** or **OpenGL 4.6** driver for the interface.

**AppImage** (no installation): download it from the [latest release](https://github.com/Baccan-Audio/baccan-studio/releases/latest), then

```bash
chmod +x Baccan-Studio-*.AppImage
./Baccan-Studio-*.AppImage
```

**From source:** requirements and per-distribution packages are in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).

```bash
git clone --recursive https://github.com/Baccan-Audio/baccan-studio
cd baccan-studio
cmake --preset release
cmake --build --preset release
ctest --preset release
./build/release/baccan-studio
```

Other packaging options (Flatpak, Windows plugins, yabridge) are described in [docs/PACKAGING.md](docs/PACKAGING.md).

**Baciccia sounds are optional.** A fresh install includes the player and its catalogue metadata,
not the sample libraries. From the source checkout, install the first CC0 library with
`python3 tools/setup_baciccia.py install rubner-double-bass`. See the
[Baciccia setup guide](docs/PLAYER.md#add-sounds-on-a-fresh-install) for installed and offline setups.

## Getting started

The welcome song ("Scrapyard Orbit") loads on the first start: press **Space** to hear it. Then:

1. **File → New**, then **New MIDI clip** (in the middle of the empty Timeline), and double-click the clip to draw notes in the Piano Roll.
2. Shape the sound in the **Inspector** and balance it in the **Mixer**.
3. `Ctrl+S` saves the project; **File → Export Audio…** (`Ctrl+E`) renders the song.

The [user guide](docs/USER_GUIDE.md) goes from here to a finished track.

## How it works

Four ideas shape the code:

| Idea | In short |
|------|----------|
| **Lock-free, real-time safe audio engine** | The audio thread never allocates, locks or waits; it talks to the rest of the app through lock-free queues and immutable execution plans. |
| **One command path** | Every change to a project, from the mouse, an AI assistant or an extension, goes through a single `CommandBus` and is undoable. |
| **GPU-accelerated multi-window UI** | SDL3, Vulkan (OpenGL fallback) and Dear ImGui with docking; plugin editors are embedded through X11. |
| **Stable extension API** | A versioned C ABI lets third parties extend Baccan without recompiling it. |

The details are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/AUDIO_ENGINE.md](docs/AUDIO_ENGINE.md).

## Documentation

| Document | Content |
|----------|---------|
| [User guide](docs/USER_GUIDE.md) | Projects, making music, plugins, recording, export, MCP, shortcuts, troubleshooting |
| [Technical docs](docs/README.md) | Architecture, audio engine, plugin hosting, MCP server, project format, SDK |
| [SPEC.md](SPEC.md) | Technical specification with requirement IDs |
| [ROADMAP.md](ROADMAP.md) | Milestones and what is planned next |
| [CHANGELOG.md](CHANGELOG.md) | What changed in each version |
| [CONTRIBUTING.md](CONTRIBUTING.md) | How to contribute |
| [AGENTS.md](AGENTS.md) | Binding rules for AI agents working on the code |

## The name

**Baccàn** is a Genoese (*zeneize*) word with two meanings that suit a music workstation. One is *baccano*: racket, noise, sonic energy. The other, in the Ligurian maritime tradition, is **the captain**, the one who holds the helm. The logo is a ship's helm with a waveform at its hub, and the Master bus is the wheelhouse. *On board, o Baccàn is in command.*

## Contributing

Issues and pull requests are welcome. Read [CONTRIBUTING.md](CONTRIBUTING.md) first; the conventions are the ones in [AGENTS.md](AGENTS.md) (real-time safety, one command path, `-Wall -Wextra -Werror`, everything in English).

## License

Baccan Studio is free software released under the **[GNU General Public License v3.0](LICENSE)**.

The interface uses the **[Inter](https://rsms.me/inter/)** typeface by Rasmus Andersson (SIL Open Font License 1.1) and **[Lucide](https://lucide.dev)** icons (ISC; the icons derived from Feather are MIT). Both are bundled; their licences are in [assets/fonts](assets/fonts/README.md).

## Support the project

Baccan Studio is free and will stay free. If you find it useful and want to help with the time it takes, you can buy me a coffee on [Ko-fi](https://ko-fi.com/daino_selvatico). Bug reports, ideas and pull requests are just as welcome.

---

<sub>Made in Genoa (in spirit) by Daino Selvatico.</sub>

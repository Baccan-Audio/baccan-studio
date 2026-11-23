# Baccan Studio

> **Open-source Linux DAW** — C++20, fully GPU-accelerated UI, lock-free real-time audio engine for PipeWire/JACK.

![status](https://img.shields.io/badge/status-pre--alpha-orange) ![target](https://img.shields.io/badge/target-v0.1.0--alpha-blue) ![platform](https://img.shields.io/badge/platform-Linux%20x86__64-informational) ![license](https://img.shields.io/badge/license-GPL--3.0-green)

---

## ⚓ Why "Baccan"?

The name **Baccan Studio** comes from the Genoese (*zeneize*) word **baccàn**, a word with a double meaning that fits a music workstation perfectly: on one side it evokes *"baccano"* — racket, noise, sonic energy — but in the Ligurian maritime tradition **o Baccàn** is above all **the captain**, the one who holds the helm and commands the ship — a direct nod to the **Master** bus and to total control over your own sound.

---

## Vision

Baccan Studio is a native Linux Digital Audio Workstation that combines the best of two worlds:

- **FL Studio-style window management** — every main view (Timeline, Mixer, Piano Roll, Browser) and every plugin window can be *detached* at any time as an independent native OS window, across multi-monitor setups.
- **Bitwig / Ableton-style tidy track & mixer architecture** — automatic **1:1** link between every Timeline track and its Mixer channel, alongside dedicated **Aux / Return tracks** for parallel effects via **Pre/Post-Fader Sends**.

### The four pillars

| # | Pillar | In short |
|---|--------|----------|
| 1 | **Lock-free real-time audio engine** | PipeWire/JACK (+ ALSA fallback), 3-stage DAG: Source → Aux → Master |
| 2 | **GPU-accelerated multi-viewport UI** | SDL3 + Vulkan/OpenGL + Dear ImGui (docking), X11 embedding for native and Windows plugins via yabridge |
| 3 | **Baccan Extension SDK** | Stable, versioned C ABI for third-party extensions without recompiling the core |
| 4 | **Two-layer AI** | Embedded **MCP** server for semantic control of the DAW + async worker pool for heavy DSP/AI jobs |

## Tech stack

- **Language:** C++20 (`-Wall -Wextra -Werror`, no exceptions/RTTI in the real-time DSP path) — namespace `baccan`
- **Build:** CMake ≥ 3.25 + Ninja, dependencies via `FetchContent` / submodules
- **UI:** SDL3, Vulkan (OpenGL 4.6 fallback), Dear ImGui *docking branch*
- **Audio/MIDI:** libjack (PipeWire via `pipewire-jack`), ALSA fallback
- **Plugins:** CLAP (priority 1), VST3, Windows plugins via **yabridge** (Kontakt, Nexus…)
- **Serialization / IPC:** nlohmann/json, JSON-RPC 2.0 / MCP over stdio, Unix socket, HTTP SSE

## Project status

🚧 **Alpha (`v0.3.0` in preparation).** Baccan Studio is a working DAW: write songs with the built-in synth and effects, host CLAP/VST3 and Windows plugins, record, automate, import FL Studio projects and drive everything over MCP. Start with the [**User guide**](docs/USER_GUIDE.md); the plan is in the [**ROADMAP**](ROADMAP.md).

## Documentation

| Document | Content |
|----------|---------|
| [docs/USER_GUIDE.md](docs/USER_GUIDE.md) | **User guide**: projects, plugins, recording, export, MCP |
| [SPEC.md](SPEC.md) | Technical specification v0.1 (canonical) |
| [ROADMAP.md](ROADMAP.md) | Milestones, checklists and acceptance criteria up to v0.1.0-alpha |
| [CHANGELOG.md](CHANGELOG.md) | Change history |
| [CONTRIBUTING.md](CONTRIBUTING.md) | Conventions, workflow, how to keep roadmap and docs up to date |
| [AGENTS.md](AGENTS.md) | Binding rules for AI agents working on the code |
| [docs/](docs/README.md) | Technical docs (architecture, audio engine, UI, plugins, AI, SDK) |

## Build

Requirements and per-distro packages: [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).

```bash
cmake --preset release
cmake --build --preset release
ctest --preset release
./build/release/baccan-studio
```

## License

Baccan Studio is free software released under the **[GNU General Public License v3.0](LICENSE)**.

## Support the project

Baccan Studio is free and will stay free. If you find it useful and want to help with the time it takes, you can buy me a coffee on [Ko-fi](https://ko-fi.com/daino_selvatico). Bug reports, ideas and pull requests are just as welcome.

---

<sub>Made in Genoa (in spirit) by Daino Selvatico. *On board, o Baccàn is in command.*</sub>

# Technical documentation

| Document | Content |
|----------|---------|
| [../SPEC.md](../SPEC.md) | Canonical specification v0.1 with requirement IDs |
| [ARCHITECTURE.md](ARCHITECTURE.md) | Overview, modules, thread model, repository layout |
| [AUDIO_ENGINE.md](AUDIO_ENGINE.md) | Real-time rules, cross-thread communication, 3-stage graph, 1:1 + Aux routing, built-in devices |
| [UI_WINDOWING.md](UI_WINDOWING.md) | GPU app shell, docking, detached windows, X11 vs Wayland |
| [PLUGIN_HOSTING.md](PLUGIN_HOSTING.md) | CLAP, VST3, yabridge, scanner, X11 GUIs, out-of-process sandbox |
| [AI_LAYER.md](AI_LAYER.md) | Two-layer AI architecture, MCP server, Resources and Tools |
| [EXTENSION_SDK.md](EXTENSION_SDK.md) | C ABI for third-party extensions |
| [PROJECT_FORMAT.md](PROJECT_FORMAT.md) | `.baccan` project file format (JSON text, `format` marker, legacy `.baccan.json`) |
| [USER_GUIDE.md](USER_GUIDE.md) | **User guide**: projects, plugins, recording, export, MCP, shortcuts |
| [FEATURE_AUDIT.md](FEATURE_AUDIT.md) | Verified gaps after M20 (MIDI, audio editing, mixer, plugins, workflow) and the suggested next milestones |
| [PACKAGING.md](PACKAGING.md) | Install from source, AppImage, Flatpak, desktop integration, optional yabridge step |
| [RECORDING.md](RECORDING.md) | Multi-input recording: inputs, per-track input / arm / monitoring, count-in, punch |
| [SETTINGS.md](SETTINGS.md) | Settings window: audio/MIDI backend, plugins + Wine/yabridge, MCP transports (HTTP), UI, library |
| [FLP_IMPORT.md](FLP_IMPORT.md) | FL Studio `.flp` import: mapping, limits, file-format notes |
| [DEVELOPMENT.md](DEVELOPMENT.md) | System dependencies, build, tests, tooling, CI |
| [PROGRESS.md](PROGRESS.md) | Hand-off log: current state, how to verify, next steps |
| [DECISIONS.md](DECISIONS.md) | Architecture decision log and open questions |
| [reference/](reference/) | Original Italian v0.1 draft (archive, read-only) |

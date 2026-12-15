# Technical documentation

| Document | Content |
|----------|---------|
| [../SPEC.md](../SPEC.md) | Canonical specification v0.1 with requirement IDs |
| [ARCHITECTURE.md](ARCHITECTURE.md) | Overview, modules, thread model, repository layout |
| [AUDIO_ENGINE.md](AUDIO_ENGINE.md) | Real-time rules, cross-thread communication, the DSP graph (Sources, Groups, Aux, Master), sidechain, delay compensation, built-in devices |
| [UI_WINDOWING.md](UI_WINDOWING.md) | GPU app shell, docking, detached windows, X11 vs Wayland |
| [PLUGIN_HOSTING.md](PLUGIN_HOSTING.md) | CLAP, VST3, yabridge, scanner, X11 GUIs, out-of-process sandbox |
| [AI_LAYER.md](AI_LAYER.md) | The MCP server for AI assistants and scripts: resources and tools |
| [INSTRUMENT_DEFINITIONS.md](INSTRUMENT_DEFINITIONS.md) | Contributors: definition files that tell Baccan where a plugin's instrument libraries are and how to name them; what may be shared |
| [EXTENSION_SDK.md](EXTENSION_SDK.md) | C ABI for third-party extensions |
| [PROJECT_FORMAT.md](PROJECT_FORMAT.md) | `.baccan` project file format (JSON text, `format` marker, legacy `.baccan.json`) |
| [USER_GUIDE.md](USER_GUIDE.md) | **User guide**: projects, plugins, recording, export, MCP, shortcuts |
| [COMMANDS.md](COMMANDS.md) | Generated: every command, its shortcut, where it lives and the MCP tool that does the same |
| [HELP_AND_DOCS.md](HELP_AND_DOCS.md) | Help → Search commands, the command catalogue, and how to keep the user documentation current each release |
| [FEATURE_AUDIT.md](FEATURE_AUDIT.md) | Verified gaps after M20 (MIDI, audio editing, mixer, plugins, workflow) and the suggested next milestones |
| [ACTIVITY.md](ACTIVITY.md) | Background work and the activity indicator: what runs off the UI thread, what cannot and why, MCP / CLI |
| [AUDIO_EDITOR.md](AUDIO_EDITOR.md) | The Audio Editor (waveform editing of a clip): operations, non-destructive model, threads, measured cost, MCP / CLI, limits |
| [SAMPLER.md](SAMPLER.md) | Baccan Sampler and the sampling engine: zones, recording, slicing, measured quality, limits |
| [PLAYER.md](PLAYER.md) | Baciccia, the preset player: sound packs, the SFZ subset, credits, MCP / CLI, measured loading |
| [SOUND_SOURCES.md](SOUND_SOURCES.md) | Free (CC0) sound sources, the rules for using and crediting them, what is excluded |
| [SOUND_CATALOG.md](SOUND_CATALOG.md) | Generated: the catalogued instruments per category, their verification and the programs left out |
| [SOUND_PACKS.md](SOUND_PACKS.md) | The libraries fetched, their size, SFZ coverage, and the proposed pack format and hosting |
| [VOICE_AND_EQ.md](VOICE_AND_EQ.md) | Baccan Voice (de-esser, de-plosive, voice chain) and the graphical Baccan Equalizer: use, measured results, limits |
| [PITCH_EDITOR.md](PITCH_EDITOR.md) | Baccan Tune, the pitch and time editor: design, analysis, editor, renderer and clip integration (M26) |
| [PACKAGING.md](PACKAGING.md) | Install from source, AppImage, Flatpak, desktop integration, optional yabridge step |
| [RECORDING.md](RECORDING.md) | Multi-input recording: inputs, per-track input / arm / monitoring, count-in, punch |
| [SETTINGS.md](SETTINGS.md) | Settings window: audio/MIDI backend, plugins + Wine/yabridge, MCP transports (HTTP), UI, library |
| [FLP_IMPORT.md](FLP_IMPORT.md) | FL Studio `.flp` import: mapping, limits, file-format notes |
| [DEVELOPMENT.md](DEVELOPMENT.md) | System dependencies, build, tests, tooling, CI |
| [HEADLESS.md](HEADLESS.md) | Headless use (no window, no sound card): make, save and render a song from a script or an AI agent; ARM64 / Raspberry Pi build in Docker; limits |
| [PUBLICATION_AUDIT.md](PUBLICATION_AUDIT.md) | Fresh setup, release hardening, tracked files and remaining publication checks |
| [AUDIT.md](AUDIT.md) | Pre-publication audit: what was checked and fixed, and what is still open |
| [AUDIT_2.md](AUDIT_2.md) | Second pre-publication audit (27 November 2026): findings by severity, what was run, what is still open |
| [AUDIT_MCP.md](AUDIT_MCP.md) | MCP and command line coverage audit: can a client do everything a person can, and what is still open |
| [PROGRESS.md](PROGRESS.md) | Hand-off log: current state, how to verify, next steps |
| [DECISIONS.md](DECISIONS.md) | Architecture decision log and open questions |
| [reference/](reference/) | Original Italian v0.1 draft (archive, read-only) |

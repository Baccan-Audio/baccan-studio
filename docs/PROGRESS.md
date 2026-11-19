# Development progress log (hand-off)

> **Purpose:** let any developer or AI agent resume work in a new session without prior context.
> Update this file at every step (start of a task, decisions, end of a task, before committing).
> Rules for agents: [AGENTS.md](../AGENTS.md). Plan: [ROADMAP.md](../ROADMAP.md).

## Current state (keep at the top, overwrite as you go)

- **Released:** `v0.3.0-alpha.4` (M15 performance). `main` is pushed to `origin`.
- **Release goal:** `v0.3.0` = first publishable release = milestones **M14 → M20** (see ROADMAP).
- **Current milestone:** **M16 — FL Studio import, part 2** (automation clips first).
- **Current task:** see "Log" below (last entry).
- **Next tasks:** M17 multi-source recording, M18 ALSA, M19 native Wayland,
  M20 release readiness.

## How to build, test, run

```bash
cmake --preset release && cmake --build build/release -j$(nproc)   # also: debug, asan
ctest --test-dir build/release -j8                                  # all tests must pass
./run.sh                                                            # GUI (prefers PipeWire libjack)
./build/release/baccan-studio --help                                # CLI options
```

Useful verification tricks (no mouse needed):

- Separate instance that does not touch the user's session:
  `--config-dir=/tmp/x --mcp-socket=/tmp/x/mcp.sock`
- Screenshots: `--frames=120 --screenshot=/tmp/x/shot.bmp` (+ `--settings=SECTION` to open a
  Settings page); works with Vulkan and OpenGL.
- Drive the app through MCP: `python3 tools/baccan_ctl.py --socket /tmp/x/mcp.sock status`, or
  `McpClient` from `tools/baccan_ctl.py` in a Python snippet (`call_tool`, `read_resource`).
- Engine telemetry (backend, rate, buffer, CPU, xruns): `baccan://project/summary` → `engine`.
- Crashes: run under `gdb -batch -ex run -ex 'thread apply all bt 15' --args …`; memory bugs:
  `cmake --build build/asan --target baccan-studio` (the `baccan-plugin-worker` target does not
  link under the asan preset: UBSan vptr vs `-fno-rtti`, pre-existing).
- Careful with `pkill -f PATTERN`: it also matches your own shell command line. Kill by PID.

## Architecture pointers (most edited files)

| Area | Files |
|------|-------|
| App shell, menus, frame loop, settings apply | `src/ui/app_shell.cpp` |
| Renderer (Vulkan / OpenGL) | `src/ui/renderer*.{hpp,cpp}` |
| Settings window / model | `src/ui/settings_window.*`, `src/core/app_settings.*` |
| Timeline / Piano roll / Mixer | `src/ui/panels/*.cpp` |
| Project model, undo/redo | `src/core/project_model.*`, `src/core/command_bus.*`, `src/core/project_io.cpp` |
| Audio engine (JACK/PipeWire), graph | `src/audio/audio_engine.*`, `src/audio/audio_graph.*` |
| Plugins (CLAP/VST3/yabridge/Wine) | `src/plugins/*` |
| MCP server (+ HTTP) | `src/ai/mcp_server.cpp`, `src/ai/mcp_http.cpp` |
| FL Studio import | `src/core/flp_reader.*`, `src/core/flp_import.*` |
| CLI | `tools/baccan_ctl.py` |

Invariants that bit us before (read before touching those areas):

- MCP requests run on the **UI thread** (`McpServer::pump_main_thread_requests`); never mutate
  `ProjectModel` from another thread. Side effects that stop MCP transports must be deferred.
- `PanelHost` keeps references into `AppSettings::panels` → never replace that map wholesale.
- Iterating `engine.graph().strips()` while issuing CommandBus edits invalidates iterators
  (`MixerView` snapshots pointers).
- VST3: host context must outlive plugin objects; pass the plugin's real bus layout; never call
  `createView()` / `getParamStringByValue()` per UI frame (IPC to Wine with yabridge).

## Log (newest last)

- 2026-11-19 — M12 Settings, FLP import, MCP HTTP, VST3/yabridge fixes → `v0.3.0-alpha.1`.
- 2026-11-19 — M13 Vulkan renderer (+ OpenGL fallback, D-010) → `v0.3.0-alpha.2`.
- 2026-11-19 — ROADMAP: v0.3.0 release plan M14–M20 (added M17 multi-source recording and M20
  release readiness: file dialogs, recent projects, autosave, packaging, user docs). Started M14.
- 2026-11-19 — M14 step 1 done: `MarkerModel` + `ProjectModel::markers` (sorted by beat), CommandBus
  `add_marker / update_marker(coalesce) / delete_marker`, `.baccan.json` "markers" array, tests
  `[m14]`. Next: Timeline ruler UI (marker lane, loop strip, time strip), shortcuts, transport
  bar loop button, MCP/CLI, FLP time markers.
- 2026-11-19 — M14 done → `v0.3.0-alpha.3`: ruler with marker lane + loop strip + time strip
  (`TimelineView::handle_ruler`, `draw_ruler_popups`), global shortcuts in `AppShell::draw_frame`
  (Ctrl+L, Ctrl+M, Ctrl+←/→), transport *Loop* button, MCP/CLI tools, FLP markers (event 148/205).
  Gotcha found while testing: if a test config has `mcp.enabled=false`, `baccan_ctl.McpClient`
  silently spawns a headless instance instead of failing — check the socket file exists first.
- 2026-11-19 — M15 step 1 done: async VST3 instantiation (`AudioGraph::sync_slot`, loader
  threads, `poll_async_loads()` called each UI frame via `AudioEngine::poll_async_loads`; slots
  show "Loading..."), pre-activation on the loader thread + idempotent `Vst3Host::activate`,
  `has_gui` hint from the scan cache, thread-safe `PluginEventLoop`. Nexus: `plugin_load` 1230 ms
  → 4 ms, worst UI round-trip during load 4 ms, 0 xruns. CLAP stays synchronous (spec).
  Next M15 steps: UI frame profiling (many tracks/clips), idle frame cap, CPU/xrun in transport bar.
- 2026-11-19 — M15 done → `v0.3.0-alpha.4`: idle throttling `AppShell::Impl::throttle_wait_ms()`
  (+ `McpServer::set_wake_callback` → `SDL_EVENT_USER`), setting `idle_power_saving`. Measured UI
  frame cost ~0.4 ms CPU on big FLP imports (no hotspot). Started M16.

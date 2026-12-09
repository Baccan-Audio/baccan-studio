# Settings & Preferences (M12)

**Edit → Settings…** (`Ctrl+,`, or `baccan-studio --settings[=SECTION]`) manages every per-user
preference. Values live in `~/.config/baccan-studio/settings.json`, are validated on load
(out-of-range values fall back to defaults) and are also reachable by AI agents and scripts:

- MCP resource `baccan://settings` (full JSON) and tool `settings_set`
  (`{"path": "audio.requested_buffer_size", "value": 256}` or `{"patch": {...}}` — JSON merge-patch)
- CLI: `python3 tools/baccan_ctl.py settings [get|set] [path] [value]`

Changes made through MCP are applied on the next UI frame (so a request can even disable the
transport it arrived on).

## Sections

| Section | Settings | Applied |
|---------|----------|---------|
| **Audio** | Backend status (JACK / PipeWire / simulated clock), sample rate, buffer, latency, CPU, xruns; requested buffer size and sample rate; master out L/R and the 8 recording inputs in_1…in_8 (automatic = physical ports in order) | *Apply & restart audio engine* (≈ 100 ms, project kept) |
| **MIDI** | Connect all MIDI sources automatically, or pick devices; live status | Immediately; hot-plugged devices are reconnected automatically |
| **Plugins** | Default + custom CLAP/VST3 folders, out-of-process scan, background rescan with progress/cancel, crashed/failed list | Rescan |
| **Plugins → Windows plugins** | Wine prefix detection, plugin folders found, yabridge status, *Add to yabridge & sync* | On demand |
| **MCP** | Enable server (SPEC AI-4), socket path, HTTP transport + port (SPEC AI-2), client config snippet | Immediately |
| **Interface** | Video driver and renderer (Auto/Vulkan/OpenGL) + Vulkan GPU (next start), VSync, power saving when idle, theme (`theme` = `graphite` or `daylight`, see [UI_DESIGN.md](UI_DESIGN.md)), UI scale (or follow display), reset layout, *Save layout as...* and *Manage layouts...* (View → Layouts) | Immediately (driver/renderer: next start) |
| **Library** | Browser sample folders, FL Studio import sample folders | Immediately |

The **Interface** page also holds the crash-recovery **Autosave** switch and interval (`autosave_enabled`, `autosave_interval_s`). `settings.json` additionally remembers `recent_projects`, `last_project_dir` and `last_export_dir`, and `window`: the main window's normal size, position (not on Wayland) and whether it was maximised or full screen, restored at the next start. The application writes `window` itself; `settings_set` refuses it (read it in `baccan://window`). Named layouts are files of their own in `layouts/` next to `settings.json` ([UI_WINDOWING.md](UI_WINDOWING.md#layouts)).

## Audio backend notes

- **Backend** (`audio.backend` = `auto` | `jack` | `alsa`, M18): `auto` tries **JACK / PipeWire**
  (`libjack`), falls back to **direct ALSA** (`libasound`, PCM playback/capture + ALSA sequencer
  MIDI), and finally to a simulated clock (no sound). In ALSA mode you can pick the playback and
  capture devices (`audio.alsa_playback`, `audio.alsa_capture`), sample rate, period size and
  number of periods (`audio.alsa_periods`).
- **Buffer size:** on PipeWire it is requested per application via `PIPEWIRE_LATENCY=<frames>/<rate>`
  (the graph runs at the smallest request); on plain JACK `jack_set_buffer_size()` changes the
  server buffer. Requests are rounded to a power of two between 32 and 4096 frames.
- **Sample rate:** requested via `PIPEWIRE_RATE=1/<rate>`; PipeWire switches only to rates listed in
  `default.clock.allowed-rates` and when no other stream holds the device. Plain JACK uses the
  server rate.
- If the JACK server disappears while running, the status bar reports it; use *Restart audio
  engine* once the server is back.

## Windows plugins (Wine + yabridge)

Baccan cannot load Windows `.dll`/`.vst3` binaries directly. [yabridge](https://github.com/robbert-vdh/yabridge)
creates Linux bridge plugins for them:

1. Baccan looks for Wine prefixes: `$WINEPREFIX`, `~/.wine`, `~/.local/share/wineprefixes/*`,
   Bottles (`~/.local/share/bottles/bottles/*`, Flatpak `~/.var/app/com.usebottles.bottles/…`),
   Lutris (`~/Games/*`), PlayOnLinux (`~/.PlayOnLinux/wineprefix/*`) and any extra prefix you add.
2. In each prefix it lists the standard plugin folders (`Common Files/VST3`, `Common Files/CLAP`,
   `VstPlugins`, `Steinberg/VstPlugins`, …) with the number of plugins found.
3. A folder is **bridged** when it (or a parent) is registered in yabridgectl
   (`~/.config/yabridgectl/config.toml`, `plugin_dirs`).
4. *Add to yabridge & sync* runs `yabridgectl add <folder>` for each unbridged folder and
   `yabridgectl sync`, then rescans. Bridged plugins appear in `~/.vst3/yabridge` and
   `~/.clap/yabridge` (always scanned).

VST2 folders are listed but marked unsupported: yabridge bridges VST2 plugins as VST2, a format
Baccan does not host.

## MCP HTTP transport

Disabled by default. Before enabling it in **Settings → MCP**, set `BACCAN_MCP_HTTP_TOKEN` in the
application's environment. Use a randomly generated secret (for example, `openssl rand -hex 32`),
32–256 characters from `A–Z`, `a–z`, `0–9`, `-`, `_`, `.`, `~`. HTTP refuses to start without it;
the token is not stored in Baccan's settings. The Unix socket and CLI do not need this token.

The HTTP listener binds only to `127.0.0.1:<port>` (default 8765). Send `Authorization: Bearer <token>`
on every MCP request, including both legs of SSE. Missing or incorrect credentials get `401`:

- **Streamable HTTP:** `POST /mcp` with one JSON-RPC message or a batch → `application/json`
  response (`202 Accepted` for notifications). `GET /mcp` → 405 (no server-initiated stream).
- **Legacy HTTP+SSE:** `GET /sse` opens an event stream announcing
  `event: endpoint` → `/messages?session_id=…`; `POST` JSON-RPC there, responses arrive as
  `event: message`.
- `GET /health` → `ok` without credentials; it does not expose project data.
- A missing or non-loopback `Host`, or a non-loopback `Origin`, gets `403`.

In clients that support custom headers, set `url` to `http://127.0.0.1:8765/mcp` and set
`headers.Authorization` to `Bearer <token>`. Keep the client configuration private. Do not expose
this unencrypted loopback service through a network listener or proxy.

## Power saving (M15)

With **Power saving when idle** (default on) the UI no longer redraws at the monitor refresh
rate when nothing happens: 60 fps while playing (30 in the background), 30 fps when stopped and
focused, 10 fps when stopped in the background. Any input, plugin loading or an MCP request
(the transport threads push an `SDL_EVENT_USER`) wakes the loop immediately.

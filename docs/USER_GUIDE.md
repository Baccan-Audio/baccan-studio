# Baccan Studio — user guide

This guide gets you from a fresh install to a finished song. Technical details live in the
linked documents.

- [1. First start](#1-first-start)
- [2. Projects: new, open, save, recover](#2-projects-new-open-save-recover)
- [3. Making music](#3-making-music)
- [4. Plugins (CLAP, VST3, Windows plugins)](#4-plugins-clap-vst3-windows-plugins)
- [5. Recording](#5-recording)
- [6. Exporting audio](#6-exporting-audio)
- [7. Importing FL Studio projects](#7-importing-fl-studio-projects)
- [8. Controlling Baccan with an AI assistant (MCP) and the CLI](#8-controlling-baccan-with-an-ai-assistant-mcp-and-the-cli)
- [9. Keyboard shortcuts](#9-keyboard-shortcuts)
- [10. Troubleshooting](#10-troubleshooting)

## 1. First start

Baccan Studio plays through **PipeWire (JACK API)** or **JACK**, and falls back to **direct ALSA**
when neither answers. The status line under the transport bar shows the backend, sample rate and
buffer; **Edit → Settings… → Audio** lets you pick the backend, buffer size and sample rate.

On the first start the demo song ("First Playable") is loaded: press **Space** or **Play** to hear
it. Everything you see can be docked, rearranged and detached; **View → Reset layout** restores the
default arrangement.

| Panel | Use |
|-------|-----|
| **Transport** | Play, Stop, Rec, Count-in, Punch, BPM, Click, Loop, Undo/Redo |
| **Browser** | Samples, Plugins and Presets; double-click a sample to audition it |
| **Timeline** | Tracks and clips; add tracks with **+ Inst**, **+ Audio**, **+ Aux**; loop region and markers |
| **Piano Roll** | Edit the notes of a MIDI clip (double-click the clip) |
| **Mixer** | One strip per track (1:1 with the Timeline), Aux returns with sends, and the Master |
| **Device Rack** | The instrument and four effect slots of the selected track |

Video driver: Baccan uses X11/XWayland by default, also on Wayland sessions, because plugin
editors need X11. Native Wayland is optional (Settings → Interface); see
[UI_WINDOWING.md](UI_WINDOWING.md#native-wayland-m19-opt-in) for its limitations.

## 2. Projects: new, open, save, recover

A project is **one self-contained file**, `*.baccan`: it holds the project and every audio clip it
uses (your recordings, imported samples, generated clips), so you can copy, back up or send it
without a folder of loose WAVs. (It is a standard ZIP archive: `unzip -p song.baccan project.json`
shows the readable project.) Third-party sample libraries (Kontakt and similar) stay where they are.
Projects from earlier versions (`*.baccan.json`, audio next to the file) still open; saving one asks
for a new `.baccan` name and leaves the old file untouched.

| Action | How |
|--------|-----|
| New project (one empty instrument track) | **File → New** (`Ctrl+N`) |
| Demo song | **File → New Demo Song** |
| Open | **File → Open…** (`Ctrl+O`), **File → Open Recent**, or `baccan-studio song.baccan` |
| Save / Save As | `Ctrl+S` / `Ctrl+Shift+S` (the first save asks for a name) |

The window title shows the project name and an asterisk (`song * - Baccan Studio`) while there are
unsaved changes. New, Open and Quit ask **Save / Don't save / Cancel** when something would be lost.

**Crash recovery.** While a project has unsaved changes Baccan writes an autosave every two minutes
(not while playing or recording) to `~/.config/baccan-studio/autosave/`. A clean exit removes it. After
a crash the next start offers **Recover / Discard / Ask later**. The interval can be changed (or
autosave switched off) with `autosave_interval_s` / `autosave_enabled` in `settings.json`.

New recordings go to a working folder in the cache and are put into the project file when you save,
so nothing is left behind next to it.

## 3. Making music

1. **Add a track:** *+ Inst* creates an Instrument track with the built-in **Baccan Multi-Wave
   Synth**; *+ Audio* an Audio track; *+ Aux* an Aux/return track for shared effects.
2. **Write notes:** *+ MIDI Clip*, then double-click the clip to open the Piano Roll. Draw notes with
   the mouse; `Delete` removes the selection.
3. **Play with the keyboard:** the computer keyboard works as a piano (`Z S X D C V G B H N J M`,
   upper row `Q 2 W 3 E R 5 T 6 Y 7 U I`); `[` / `]` change the octave. The *Live MIDI Target* in the
   Device Rack selects the track that plays. USB/MIDI keyboards are connected automatically (Settings → MIDI).
4. **Shape the sound:** the Device Rack shows the synth parameters and four effect slots; the
   built-in effects include reverb, delay and chorus. Presets are under *Presets…*.
5. **Mix:** faders, pan, mute/solo per strip; the sends on a Source track feed the Aux tracks
   (pre- or post-fader). Everything is undoable with `Ctrl+Z`.
6. **Loop and sections:** `Ctrl+L` toggles the loop region; `Ctrl+M` drops a named marker at the
   playhead; `Ctrl+Left/Right` jump between markers.
7. **Automation:** automation lanes (volume, pan, plugin parameters) are created from the CLI/MCP
   (`baccan_ctl.py set-automation`) and shown on the Timeline.

## 4. Plugins (CLAP, VST3, Windows plugins)

Baccan hosts **CLAP** and **VST3** plugins. They are scanned in the standard folders
(`~/.clap`, `~/.vst3`, `/usr/lib/...`) and any folder added in **Settings → Plugins**; scanning runs
out of process, so a crashing plugin cannot take the session down. Use the Browser's *Plugins* tab or
the slots of the Device Rack to load one; **Open GUI** shows its editor in its own window.

### Windows plugins (reFX Nexus, Kontakt, …)

Windows plugins run through **Wine + [yabridge](https://github.com/robbert-vdh/yabridge)**:

1. Install your Windows plugins in a Wine prefix (default `~/.wine`, or Bottles/Lutris prefixes).
2. **Settings → Plugins → Windows plugins** lists the prefixes and plugin folders found.
   **Add to yabridge & sync** registers them and rescans.
3. If the editor opens but **mouse clicks land in the wrong place**, you are hitting a Wine 10 +
   yabridge 5.1.1 bug on XWayland. Use a yabridge build that contains PR #462; the steps are in
   [PLUGIN_HOSTING.md](PLUGIN_HOSTING.md#wine-10--yabridge-511-mouse-offset-xwayland), and the
   helper script `packaging/yabridge/install_yabridge.sh` automates them.

More: [SETTINGS.md](SETTINGS.md#windows-plugins-wine--yabridge), [PLUGIN_HOSTING.md](PLUGIN_HOSTING.md).

## 5. Recording

Every Audio track has its own input (**In N+M**), **R** (record arm), **IN** (input monitoring) and
a level meter in the Mixer. **Rec** records all armed tracks at once; **Count** adds a one-bar
count-in; **Punch** records only inside the loop region. Takes appear as WAV clips at the position
where recording started. The eight engine inputs are mapped in **Settings → Audio**. Full details:
[RECORDING.md](RECORDING.md).

## 6. Exporting audio

**File → Export Audio…** (`Ctrl+E`) opens the export dialog:

| Option | Choices |
|--------|---------|
| Range | Whole project (plus a two-beat reverb tail) or the loop region |
| Format | WAV 16 / 24-bit / 32-bit float, **FLAC**, **Ogg Vorbis**, **Opus**, **MP3**, **AAC (M4A)** (lossy ones with a bit rate slider; formats whose encoder is missing are greyed out) |
| Sample rate | 44100, 48000, 88200 or 96000 Hz; Opus and MP3 use the nearest rate they allow (the song is resampled) |

*Export…* then asks for the file name. The song is rendered offline at full speed, so the result does
not depend on your audio interface or buffer size.

**Importing audio:** besides WAV, MP3, FLAC and Ogg, Baccan reads AAC / M4A, ALAC, Opus, WMA,
AIFF, WavPack, APE, AC-3 and the audio track of video files (MP4, MKV, WebM, …) through FFmpeg: drag
them from the Browser into the Timeline like any sample. The format is recognised from the file
contents, so a misnamed file still opens.

## 7. Importing FL Studio projects

**File → Import FL Studio Project (.flp)…** converts a `.flp` (FL Studio 12 → 26) into a Baccan
project in one undo step and shows a report of what was converted and what was not (samples that
could not be found, unsupported plugins). Add the folders holding the project's samples with *Add
sample folder & re-import*. Details: [FLP_IMPORT.md](FLP_IMPORT.md).

## 8. Controlling Baccan with an AI assistant (MCP) and the CLI

Baccan embeds an **MCP server**, so an AI assistant can inspect and change the session. Every
change goes through the same undoable command path as the mouse. The server listens on a Unix
socket (`~/.config/baccan-studio/mcp.sock` by default) and, if enabled in **Settings → MCP / AI**, on
a local HTTP port. The Settings page shows a ready-to-paste client configuration snippet.

The same interface is available from a terminal:

```bash
python3 tools/baccan_ctl.py status                       # tracks and loaded plugins
python3 tools/baccan_ctl.py catalog                      # built-in and scanned plugins
python3 tools/baccan_ctl.py set-param --instance 5 cutoff 0.7   # parameter by name, value 0..1
python3 tools/baccan_ctl.py record --help                # recording control
```

See [AI_LAYER.md](AI_LAYER.md) for the list of resources and tools.

## 9. Keyboard shortcuts

**Help → Keyboard Shortcuts** lists them in the application.

| Shortcut | Action |
|----------|--------|
| `Ctrl+N` / `Ctrl+O` | New / Open |
| `Ctrl+S` / `Ctrl+Shift+S` | Save / Save As |
| `Ctrl+E` | Export audio |
| `Ctrl+Z` / `Ctrl+Y` (`Ctrl+Shift+Z`) | Undo / Redo |
| `Space` | Play / pause |
| `Ctrl+L` | Toggle loop |
| `Ctrl+M`, `Ctrl+Left`, `Ctrl+Right` | Add marker, previous / next marker |
| `Delete` / `Backspace` | Delete the selected clips or notes |
| `Ctrl+,` | Settings |
| `F1` | This guide |
| `Ctrl+Q` | Quit |

## 10. Troubleshooting

| Problem | What to try |
|---------|-------------|
| No sound | Check the backend in Settings → Audio. With PipeWire make sure `pipewire-jack` is installed (the status line shows `JACK: fallback` when the `libjack` on your system is the one from `jackd2`); otherwise select *ALSA* and your device. |
| Crackles (xruns counter increases) | Increase the buffer size (Settings → Audio), close other audio applications, or use ALSA directly. |
| A plugin does not appear | Settings → Plugins → *Rescan*; the list of crashed/failed plugins is shown there. |
| A Windows plugin does not appear | Settings → Plugins → Windows plugins → *Add to yabridge & sync*; check that `yabridgectl` is installed. |
| Windows plugin: clicks in the wrong place | See section 4. |
| Plugin editor does not open on native Wayland | Editors need XWayland; make sure `DISPLAY` is set or use the default X11/XWayland driver. |
| Panels cannot be detached on native Wayland | Known limitation: they float inside the main window; use the X11/XWayland driver for real OS windows. |
| Settings or layout in a bad state | Start with `--reset-layout`, or delete `~/.config/baccan-studio/imgui.ini`. |

Bug reports: <https://github.com/Baccan-Audio/baccan-studio/issues>

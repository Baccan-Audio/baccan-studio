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
   built-in effects include EQ, compressor, reverb, delay and chorus. Presets are under *Presets…*:
   the factory presets, plus **your own** (*Save current settings as preset…*, right-click a preset
   to delete it). User presets work for every plugin, third-party ones included (the plugin state is
   stored), are shared between projects and live in `~/.local/share/baccan-studio/presets/`.
5. **Mix:** faders, pan, mute/solo per strip; the sends on a Source track feed the Aux tracks
   (pre- or post-fader). **Group (bus) tracks** (*+ Group*) sum other tracks: pick *Out:* on a
   mixer strip, or *Output ▸* / *Group into new bus* in the track menu (right-click the track
   header). A Group has its own inserts, fader, pan and sends and can sit inside another Group;
   muting a Group silences everything routed through it, soloing one plays all its tracks.
   **Sidechain:** on an effect that has a key input (the Bus Compressor), pick *Key:* in the
   Device Rack header: the effect then reacts to that track's signal instead of its own, e.g. a
   compressor on the bass ducking on the kick. The key is taken before the key track's fader, so it
   keeps working when that track is muted. **Loudness:** the *Loudness* tab (next to the Mixer)
   shows momentary, short-term and integrated LUFS, loudness range, true peak, a history graph with
   the -23 LUFS EBU target and a spectrum of the Master output; it restarts when you press Play
   (switch off *Reset on play* to keep measuring). **Freeze and bounce:** right-click a track header:
   *Freeze track* renders it (instrument and effects included, before the fader) and plays the audio
   instead, which saves CPU; its clips and devices are locked until *Unfreeze track*. *Bounce to new
   audio track* does the same render into a normal audio clip on a new track and mutes the original.
   **File ▸ Export Stems…** writes one file per track (after its fader and pan), plus Group and Aux
   returns and the master mix, all lined up with the timeline. **Plugin delay compensation** is automatic: plugins that
   add latency (look-ahead limiters, linear-phase EQs) no longer shift a track against the others;
   the Master strip shows the resulting *PDC* delay. Live input monitoring and live playing are
   delayed by that amount too. Everything is undoable with `Ctrl+Z`.
6. **Tempo and time signature:** the strip at the top of the Timeline ruler is the tempo map.
   Double-click it to add a tempo change, drag a point to move it (sideways) or change its tempo
   (up / down), right-click for the exact value, *Ramp to the next point* (the tempo then glides)
   and the time signature from that bar on (3/4, 6/8, 7/8, …). The BPM field in the transport bar
   is the tempo at the start of the song. Audio clips keep playing at their natural speed whatever
   the tempo does; MIDI follows the map.
   **MIDI files:** *File ▸ Import MIDI File…* adds one Instrument track with a MIDI clip per track
   of a `.mid` file (and takes its tempo changes and time signatures); *Export MIDI File…* writes
   the MIDI clips of the project, with the tempo map, to a `.mid` file.
   **Automation:** click *A* on a track header to open its automation lane; *Target…* lists every
   lane of the track and every parameter that can be automated (volume, pan, send levels, every
   knob of the instrument and the effects). Click the lane to add a point, drag to move, right-click
   a point to delete it. **Recording:** switch *Auto* in the transport bar to *Write* (records until
   Stop) or *Touch* (records only while you move a control), press Play and move a fader, pan, send
   or plugin knob; the move becomes a curve, as one undo step. While you record, that lane stands
   aside so it does not fight your hand.
   **Controller curves:** the label at the bottom-left of the Piano Roll (*Vel*) is a menu: switch the
   lane to *Pitch bend*, *Mod wheel*, *Volume*, *Pan*, *Expression*, *Sustain* or any CC, click to
   add a point, drag to move, right-click to delete. The curve plays with the clip, is kept by
   split / trim / merge and travels in MIDI files.
   **MIDI learn:** right-click a plugin knob, a mixer fader, a pan knob or a send level and choose
   *MIDI learn*, then move a knob or fader on your controller: it is bound (the control shows
   *CC n*). From then on the hardware control moves it, and the controller no longer goes to the
   instrument. *Forget MIDI mapping* in the same menu unbinds it. Mappings are saved in the
   project, and recorded by *Auto* like any other move.
7. **Loop and sections:** `Ctrl+L` toggles the loop region; `Ctrl+M` drops a named marker at the
   playhead; `Ctrl+Left/Right` jump between markers.
7. **Automation:** automation lanes (volume, pan, plugin parameters) are created from the CLI/MCP
   (`baccan_ctl.py set-automation`) and shown on the Timeline.

### Editing clips and tracks

Select clips with a click, `Ctrl`/`Shift`+click or a box (`Ctrl`/`Shift`+drag); right-click a clip
for its menu.

| Action | How |
|--------|-----|
| Move / resize | Drag the clip; drag the right edge to resize, the **left edge to trim** (audio stays aligned, MIDI notes are cut) |
| **Split** | `Ctrl+B` at the playhead (every selected clip, or the clip under it on the selected track); *Split here* in the clip menu. MIDI notes crossing the cut are cut on the left and continue in the right clip |
| Copy / cut / paste | `Ctrl+C` / `Ctrl+X` / `Ctrl+V` (pastes at the playhead, onto the selected track when you copied from a single track) |
| Duplicate | `Ctrl+D`: the copy goes right after the selection |
| **Merge** | `Ctrl+J` joins the selected clips of a track into one; right-click the track header → **Merge all clips**. MIDI clips always merge; audio clips merge when they are pieces of the same file that touch each other (e.g. after a split) |
| Rename | Clip menu |
| **Gain and fades** (audio clips) | Drag the small white handles at the top corners of the clip, or use the sliders in the clip menu. Gain, fade-in and fade-out also apply to the exported file |
| Reorder / duplicate / recolour a track | Right-click the track header: *Move up*, *Move down*, *Duplicate track* (instrument, effects with their settings, clips, sends), colour swatches |
| **Glide** notes | In the Piano Roll click *Glide* (or `Ctrl+G`), then drag a note's **left half** (start) or **right half** (end) up or down: the pitch slides in a straight line, in whole semitones (`Shift` = free). Double-click a note to flatten it. No pitch-bend events or automation are needed, and chords stay in tune because each note is tuned on its own. Plays on the built-in synth and on CLAP instruments with note-expression tuning (VST3 not yet) |
| **Quantize** MIDI | In the Piano Roll: *Quantize* (or `Ctrl+U`) moves the selected notes, or all notes, to the snap grid; `Shift`+click moves them half way |

Every edit is one undo step and is also available as an MCP tool / `baccan_ctl.py` command
(`clip split|merge|merge-all|duplicate|paste|rename|trim|params`, `track move|duplicate|color`, `quantize`, `glide`).

**Reset / Type value:** right-click a knob, fader, pan, send, the BPM field or a clip slider for *Reset to default* or *Type value…* (type `1.2k`, `-6 dB`, `30% L`, a preset name…). Each is a separate undo step.

### Playing and recording MIDI

- Pitch bend (±2 semitones), the mod wheel (vibrato) and the sustain pedal of a MIDI keyboard work
  with the built-in synth; CLAP plugins receive them as MIDI events and **VST3 plugins** (Windows
  plugins through yabridge included) through their MIDI mapping: pitch bend, mod wheel, sustain and
  every other controller the plugin maps to one of its parameters. A plugin without a MIDI mapping
  receives notes only.
- **Record MIDI:** arm an *Instrument* track with its **R** button, press **Rec** (optionally with
  **Count** and **Punch**), play, then **Stop**: the notes become a MIDI clip on that track (one undo
  step). Arm audio tracks as well to record audio at the same time. Timing is quantized to the audio
  block (about 10–20 ms): use *Quantize* afterwards.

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
| `Ctrl+C` / `Ctrl+X` / `Ctrl+V` / `Ctrl+D` | Timeline: copy / cut / paste / duplicate clips |
| `Ctrl+B` | Timeline: split clips at the playhead |
| `Ctrl+U` | Piano Roll: quantize notes to the grid |
| `Ctrl+G` | Piano Roll: toggle glide mode |
| `Ctrl+J` | Timeline: merge the selected clips |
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

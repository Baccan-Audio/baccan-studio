# Baccan Studio — user guide

This guide gets you from a fresh install to a finished song. Technical details live in the
linked documents. Every command, with its shortcut and where it lives, is listed in the
[command reference](COMMANDS.md); in the application, **Help → Search commands** (`Ctrl+Shift+P`)
finds it for you.

![Baccan Studio with the welcome song](images/main-window.png)

- [Quick start](#quick-start)
- [Finding a command: Help and search](#finding-a-command-help-and-search)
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

## Quick start

1. Start Baccan Studio. On the first start the welcome song ("Scrapyard Orbit") loads; press **Space** to hear it.
2. **File → New** (`Ctrl+N`): the empty song shows **New MIDI clip** in the middle of the Timeline.
   Click it to draw notes in the Piano Roll (or play them on the computer keyboard).
3. Change the sound in the **Inspector** (right), balance it in the **Mixer**.
4. `Ctrl+S` saves everything into one `.baccan` file; **File → Export Audio…** (`Ctrl+E`) renders
   WAV, FLAC, MP3 and more.

## Finding a command: Help and search

You do not need to know where a command is, or its shortcut:

1. Press `Ctrl+Shift+P`, or open **Help** in the menu bar and type in the search field at its top.
2. Type what you want to do, in your own words: *save*, *split*, *export mp3*, *autotune*,
   *where is the mixer*, or a shortcut such as *ctrl+b*.
3. The list shows each command with its **shortcut** (on the right) and **where it lives** (under
   its name: a menu, a button, or *right-click a clip*). Move with `Up` / `Down`; the bottom of the
   window explains the selected command.
4. Press `Enter` (or click it):
   - a command that works from anywhere **runs**: *Save*, *Export Audio...*, *Toggle loop*;
   - a command that lives in a panel (*Split clips at the playhead* in the Timeline, *Quantize* in the
     Piano Roll) **brings that panel to the front** and the menu bar says the shortcut and where to
     click. Panel shortcuts work while that panel has the keyboard focus: click inside it first.
   - **Read in the guide** opens the section of this guide that explains it.

![Help → Search commands, looking for "split"](images/help-search.png)

The **Help** menu also has:

| Item | What it does |
|------|--------------|
| **Search commands...** (`Ctrl+Shift+P`) | The window above |
| **User Guide** (`F1`) | This guide |
| **Command Reference** | Every command, its shortcut, where it lives and the AI tool that does the same ([COMMANDS.md](COMMANDS.md)) |
| **Keyboard Shortcuts** | The shortcuts, grouped by where they work |
| **About Baccan Studio** | Version and licence |

Every panel can be found the same way: search *mixer*, *loudness* or *sampler* and press `Enter`
to bring it to the front, even if you closed it. Commands added by extensions appear too.

An AI assistant asks the same question with the `help_search_commands` tool, and the command line
with `python3 tools/baccan_ctl.py commands export mp3`.

## 1. First start

Baccan Studio plays through **PipeWire (JACK API)** or **JACK**, and falls back to **direct ALSA**
when neither answers. The two chips at the right end of the Transport show the audio state (a green
dot for PipeWire / JACK, amber for the internal clock; sample rate in kHz and block size) and the
DSP load; hover either for the backend, XRuns and the interface frame rate. XRuns (audio dropouts)
light the load chip in red. **Edit → Settings… → Audio** lets you pick the backend, buffer size and
sample rate.

On the first start, and again after an update that changes the minor version, the welcome song
("Scrapyard Orbit") is loaded: press **Space** or **Play** to hear it. **File → Demo Songs** reopens it
and the other bundled demos at any time. Everything you see can be docked, rearranged and detached; **View → Reset layout** restores the
default arrangement, which follows the size of the window when you reset it: wide windows have the
Browser on the left and the Inspector on the right; narrower ones put the Browser beside the
Inspector; small ones keep the Timeline on top and show Mixer, Loudness, Inspector and Browser as
tabs under it.

The window opens at the size and place it had when you closed it (maximised if it was), with the
panels as you left them. On Wayland the desktop decides where the window goes; the size is kept.

**Layouts.** Arrangements you like can be kept under a name: **View → Layouts → Save current layout
as...** (for example *Mixing*, *Editing*, *Laptop*). Click a name in **View → Layouts** to arrange the
panels that way again; the window keeps its size and the panels keep their proportions.
**Manage layouts...** loads, renames, deletes, or updates one with the current arrangement (it asks
first). Up to 50 layouts, names up to 64 characters (no `/` or `\`). **Reset to the default layout**
in the same menu (or **View → Reset layout**) gives the arrangement for the window's size; your saved
layouts stay.

![The Transport](images/transport.png)

| Panel | Use |
|-------|-----|
| **Transport** | Undo/Redo · Stop, Play, Record · position, tempo (drag or double-click to type) and metre · Loop, Metronome, Count-in, Punch, Automation recording · audio state and load |
| **Browser** | Search, then a filter chip: Samples, Plugins, Presets, My presets, Instruments; double-click a sample to audition it |
| **Timeline** | Tracks and clips; add tracks with the **+** menu (Instrument, Audio, Aux, Group); loop region and markers |
| **Piano Roll** | Edit the notes of a MIDI clip (double-click the clip); a tab beside the Timeline |
| **Mixer** | One strip per track (1:1 with the Timeline), Aux returns with sends, and the Master |
| **Inspector** | The selected track: its instrument, effects, routing and selected clip, then the chosen device's plugin, presets and knobs (the former Inspector) |

**Panels.** Each panel is a tab. Move the pointer over a panel and two buttons appear at its top
right: **pop out** (*Open in its own window*, or *Dock back*) and **⋯**, the panel menu (*Hide panel*).
A tab's close button shows while you hover the tab; **View** lists every panel to show or hide it
again. Dragging a tab moves the panel or floats it.

**Transport.** Every button has a tooltip. Count-in (timer), punch (arrow to a line) and automation
recording (curve: off, red for *Write*, amber for *Touch*) are icons beside Loop and Metronome. When
the window is narrow the Transport stays on one row and folds its least used parts into the **⋮**
menu (count-in, punch, automation, then loop and metronome, then the status), and leaves Undo / Redo
to the Edit menu and `Ctrl+Z` / `Ctrl+Y`.

**Track headers** show the name, the instrument (or input, or effect) and a small level meter. The
**R** (record arm), **A** (automation lanes), **M** and **S** buttons appear when you hover the
header, and stay visible while they are on; a dot on **A** means the track has automation folded away.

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
| Demo songs | **File → Demo Songs** |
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

### What Baccan is doing: the activity indicator

Saving, opening, exporting, scanning plugins and the like run in the background: the window keeps
responding. At the top of the window, left of the project name, an indicator says what is running:
one job by name and progress ("Saving project: song.baccan 62%"), several by number ("2 background
actions"). Hover it to see every job, its progress and how long it has taken; **Cancel** stops the
ones that can stop (the plugin scan, instrument loads, pitch analysis). A tick or a cross shows for
a moment when a job ends, with the reason if it failed.

Some work has to hold the window because third-party plugins (CLAP, VST3, Windows plugins) need it:
reading their state when saving, creating them when a project opens, rendering a project that uses
them. For these the indicator gets a brass outline and says "The window waits for it", and it
appears *before* the work starts. Not yet for a plugin chosen in the Inspector or the Browser:
the window still waits for it without saying so ([ACTIVITY.md](ACTIVITY.md) lists what is left). While a project opens a small window says so and edits wait.
Quitting while a project is being written waits for it to finish. Details: [ACTIVITY.md](ACTIVITY.md).

## 3. Making music

### 3.1 Tracks and notes

![The Timeline with the welcome song](images/timeline.png)

1. **Add a track:** the Timeline's **+** menu: *Instrument track* creates one with the built-in
   **Baccan Multi-Wave Synth**; *Audio track* an Audio track; *Aux return* a return track for shared
   effects; *Group track* a bus that sums other tracks.
2. **Write notes:** the Timeline's *New MIDI clip* button (a page with a +), then double-click the clip to open the Piano Roll. Draw notes with
   the mouse; `Delete` removes the selection. A note sounds when you add it, click it or drag it to
   another pitch (not while recording).
   - **Move the playhead:** click or drag on the Piano Roll's ruler (`Shift` snaps to the grid); the
     Timeline follows.
   - **Hear only this clip:** switch *Song* to *Clip* at the left of the Piano Roll's toolbar.
     Playback then repeats the clip shown there and plays nothing else of the song: only its track,
     even if it is muted, through its effects, Groups and sends. You can still play other tracks
     live (an effect keyed from one of them gets no signal from its clips). Show another clip and it
     plays that one. The transport bar
     shows *Clip: name* while this is on; click it, or *Song*, to hear everything again. Your loop,
     mute and solo settings are not changed, nothing is saved, exports ignore it, and recording plays
     the whole song. It ends if the clip is deleted or muted.
3. **Play with the keyboard:** the computer keyboard works as a piano (`Z S X D C V G B H N J M`,
   upper row `Q 2 W 3 E R 5 T 6 Y 7 U I`); `[` / `]` change the octave. The keyboard strip at the
   bottom of the Inspector names the track that plays (the active instrument track) and has the octave
   arrows and **Panic** (stop every note). USB/MIDI keyboards are connected automatically
   (Settings → MIDI).
![The Piano Roll](images/piano-roll.png)

4. **Loop and sections:** `Ctrl+L` toggles the loop region; `Ctrl+M` drops a named marker at the
   playhead; `Ctrl+Left/Right` jump between markers.

### 3.2 Sounds and presets

![The Inspector](images/inspector.png) ![The Browser](images/browser.png)

The Inspector shows the track's instrument and four effect slots (click one to edit it, or **Add
effect** for the first free slot), then the chosen device; the built-in effects include EQ,
compressor, limiter, reverb, delay and chorus.

**To hear what an effect does, switch it off and on:** every effect has a power button (⏻) on its row
in the Inspector's *Effects* list and at the left of its line in the Mixer strip, whatever the
plugin, without opening or removing it. A click bypasses the effect (the button and the name turn
dim, the Inspector row says *Bypassed*); another turns it back on. Each click is one undo step and is
saved with the project; a frozen track must be unfrozen first.

Every device has the same **header** at the top of its editor, in the Inspector and in an editor's
own window:

- its name, with **Bypassed** when it is off;
- the **preset browser**: **‹** and **›** load the previous and next preset, the name in the middle
  opens the list (your favourites first, then the factory presets and *My presets*; it says *Custom*
  when the settings match no saved preset), and the **star** marks the preset in use as a favourite;
- **A** / **B**: two settings to compare. The first click on B makes it a copy of A; change B, then
  click A and B to hear the difference. Both are saved with the project; each switch is one undo step;
- **randomise** (sparkles): moves every parameter a little, at random (switches and output levels
  such as makeup, output or master gain are left alone, so it never makes the sound much louder; the
  amount is in the ⋯ menu). Undo brings the previous sound back, also on third-party plugins;
- **bypass** (power): an effect passes its input through untouched, keeping its settings (instruments
  cannot be bypassed: mute the track). Turned back on, a built-in or CLAP effect starts clean: a delay
  or reverb does not replay what it held before (a VST3 or sandboxed one may);
- **⋯**: *Save preset…*, *Delete this preset*, *Copy A to B*, the randomise amount, and *Open in its
  own window* for editors with a display.

The compressor, limiter, equalizer, Voice and analyzers draw their own display right in the Inspector. The
other devices show one card per group of controls, with a picture of what the group does: the
oscillator's waveform, the filter's curve, the envelope, the reverb's tail, the delay's echoes, the
chorus's sweep. User presets work for every plugin, third-party ones included (the plugin state is
stored), are shared between projects and live in `~/.local/share/baccan-studio/presets/`.

**The Bus Compressor** shows what it does: the history scrolls the last five seconds in two lanes.
The top lane is the gain reduction (red: how much the compressor turns the level down, violet under
it: what the soft limiter rounds off); the bottom lane is the level (grey area: input, amber line:
output, teal line: the sidechain key when one drives it, dashed: the threshold, whose value is
highlighted at the right). Bypassed, it says so and shows no activity. The rest: the transfer curve shows input against output
with a dot for the level now (drag the knee for the threshold, the ring above it for the ratio), and
the meters show input, both reductions and output with held peaks and the deepest reduction since
*Reset max*. Under them: the output's peak, true peak and loudness. The soft limiter is a gentle
saturation, not a brickwall limiter: it has no ceiling, so keep a true-peak check on the Master. The
compressor's preset *Soft Safety Limiter* (called *Brickwall Safety Limiter* before; the old name
still loads it from scripts and keeps its star) is this soft limiter after a fast, high-ratio
compressor: it rounds peaks off but sets no ceiling. For a level that is never passed, use the
**Baccan Limiter** below.

**The Baccan Limiter** is a true-peak brickwall limiter: whatever goes in, the output never passes
the *Ceiling*. Put it last, usually on the Master (or on a bus or a voice you want to keep under a
level). It looks a few milliseconds ahead, so the gain is already down when a peak arrives and the
peak is not clipped; that delay is the limiter's latency, and the mixer delays the other tracks by
the same amount so everything stays in time (Mixer → Master shows the total).

- **Input Gain** (0 to +24 dB): pushes the signal into the limiter. More gain, more reduction, a
  louder result at the same ceiling. Start at 0 and raise it while watching the reduction: a few dB
  on peaks is transparent, a steady 6 dB or more starts to flatten the music.
- **Ceiling** (-12 to 0 dBTP): the highest level that leaves the limiter, as a *true peak* (the
  peak between the samples too), measured as the ITU-R BS.1770 4x true-peak meter measures it. A
  finer reconstruction can read a little higher on dense or very bright material, so keep -1 dBTP
  before an MP3 / AAC encoder. -1 dBTP is the usual choice for streaming; -0.3 for a loud master that will not be encoded again; lower on a
  bus or a voice. It is also the output level: Randomise never moves it (nor the Input Gain or the
  Look-ahead).
- **Release** (1 ms to 1 s) and **Auto release**: how fast the gain comes back after a peak, after a
  short hold (half the release, at most 10 ms) so it does not bounce between close peaks. With
  *Auto* on (the default) single peaks come back quickly (in about a sixth of the release time) and
  long loud passages at the release time, so neither pumps. Turn *Auto* off for a fixed release: short
  (10 to 50 ms) for drums, longer (100 to 300 ms) for a whole mix.
- **Look-ahead** (1 to 5 ms): how long before a peak the gain starts to come down. Longer is
  smoother and more transparent on dense material; shorter keeps more of a drum's attack and adds
  less latency. The editor shows the latency it adds in milliseconds and samples. Change it before
  playing: a change while playing makes a small jump.
- **Stereo Link** (0 to 100 %): at 100 % both channels get the same reduction and the stereo image
  stays where it is; lower lets a loud side be limited more than the quiet one.

The editor shows what the limiter is doing and how:

- **History**: the last five seconds. The top lane is the gain reduction (red, from the top); the
  bottom lane is the level: grey area the input after the Input Gain, amber line the output, blue
  line the ceiling, with its value at the right. The output line never crosses the blue line. Drag
  the blue line up or down to set the ceiling.
- **Close-up**: the last peak the limiter caught, sample by sample, over 10 to 25 ms: the input wave
  (grey), the output wave (amber), the ceiling on both sides (blue) and, shaded red, the part of the
  wave the limiter removed. Above it the gain: it comes down during the look-ahead (the short blue
  bar before the peak), so it is fully down when the peak arrives, then holds and recovers. While the
  song plays it follows the newest peaks; stopped, it keeps the last one.
- **Meters**: input true peak, gain reduction (with its deepest value since *Reset max* as a red
  tick) and output true peak with the ceiling marked; under them the deepest reduction and the
  **over lamp**, which stays dark: it lights only if the output's true peak (4x, BS.1770) passed the
  ceiling by more than 0.1 dB, which the limiter is built never to do.
- **Readings**: reduction now and deepest, the latency in ms and samples, the output's highest true
  peak and its loudness (momentary and short-term, EBU R128).

Its presets: *Transparent Master* (+2 dB, -1 dBTP, 5 ms look-ahead, slow auto release),
*Streaming (-1 dBTP)* (no extra gain, catches peaks only), *Loud Master* (+6 dB, -0.3 dBTP),
*Drum Catch* (+3 dB, fast manual release, 1 ms look-ahead), *Vocal Safety* (-3 dBTP ceiling to keep
a voice under a level). The same readings are available over MCP (`analyzer_read`) and from the
command line (`baccan_ctl.py readings --track N --slot S`).

### Drum pads: your own samples

Select a track with the **Baccan Drum Machine** and open the Inspector: above the knobs there is a
grid of 16 pads (the first one, *Kick*, is bottom left; pads answer to MIDI notes 36–51). A pad plays
its built-in synth voice until you give it a sample.

- **Hear a pad:** click it and it plays through the track, effects included (*Audition* does the same).
- **Load a sample:** drag a file from the Browser's *Samples* tab onto the pad, or select the pad and
  press **Load...** (also in the pad's right-click menu). Any audio format Baccan can import works,
  including a file you made with **Save as sample** from an audio clip.
- **Clear:** gives the synth voice back. Loading, clearing and every change below can be undone.
- **Clean-up:** *Trim silence*, *Normalize* (peak at -1 dBFS), *Remove DC* and *Fade edges* (0.5 ms in,
  5 ms out). Tick them before loading, or change them on a loaded sample: your file is never modified.
- **Gain, Tune, Start, Decay:** per pad. Tune changes pitch and length together (like a sampler);
  Decay at *Full* plays the whole sample, shorter values fade it out.
- Samples still go through the pad group's *Level* (for example *Kick Level*) and the kit's *Drive*,
  *Master Tone* and *Master Gain*. For a sample as it is on disk, set Drive to 0 % and Master Tone to
  its maximum (a gentle high-frequency roll-off remains). Factory kits change the synth voices only.
- Choosing the drum machine again from the device list (or dropping it from the Browser onto the same
  track) loads a fresh one, without samples; undo brings them back. User presets store the pad
  settings (gain, tune, start, decay) but not the audio.
- The project stores the audio inside the `.baccan` file. If a file referenced by a text project is
  missing, the pad says *missing* and plays the synth voice until you load it again.

From a terminal (or an assistant):

```bash
python3 tools/baccan_ctl.py drums pads
```

```bash
python3 tools/baccan_ctl.py drums set-pad 1 kick ~/Music/kick.wav --trim --normalize
```

```bash
python3 tools/baccan_ctl.py drums clear-pad 1 kick
```

### 3.3 Mixing

![The Mixer](images/mixer.png)

- **Strips:** faders, pan and mute/solo per track. Every Source track has exactly one strip in the
  Mixer, in the same order as the Timeline.
- **Sends:** the sends on a Source track feed the Aux tracks (pre- or post-fader).
- **Group (bus) tracks** sum other tracks: pick *Out:* on a mixer strip, or *Output ▸* / *Group into
  new bus* in the track menu (right-click the track header). A Group has its own inserts, fader, pan
  and sends and can sit inside another Group; muting a Group silences everything routed through it,
  soloing one plays all its tracks.
- **Sidechain:** on an effect that has a key input (the Bus Compressor), pick *Key:* in the Device
  Rack header: the effect then reacts to that track's signal instead of its own, e.g. a compressor
  on the bass ducking on the kick. The key is taken before the key track's fader, so it keeps
  working when that track is muted.
- **Plugin delay compensation** is automatic: plugins that add latency (look-ahead limiters,
  linear-phase EQs) no longer shift a track against the others; the Master strip shows the resulting
  *PDC* delay. Live input monitoring and live playing are delayed by that amount too.

Everything is undoable with `Ctrl+Z`.

### 3.4 Loudness, freeze, render in place and stems

![The Loudness panel](images/loudness.png)

- **Loudness:** the *Loudness* panel (under the Browser) shows momentary, short-term and integrated
  LUFS, loudness range, true peak, a history graph with the -23 LUFS EBU target and a spectrum of
  the Master output; it restarts when you press Play (switch off *Reset on play* to keep measuring).
- **Freeze:** right-click a track header → *Freeze track* renders it (instrument and effects
  included, before the fader) and plays the audio instead, which saves CPU; its clips and devices
  are locked until *Unfreeze track*.
- **Render in place** turns sound into a normal audio clip on a **new track right below**, with the
  same fader, pan, output, sends and their automation but **no effects**, since they are already in
  the audio. One `Ctrl+Z` undoes it (one per source track when clips of several were selected).
  - **A whole track:** right-click the track header → *Render in place (new track)*. The original
    track is muted.
  - **A part of it:** select one or more clips (`Ctrl+click`), right-click → *Render in place*. Only
    those clips are rendered and **muted**; the rest of the track keeps playing. To render part of a
    clip, split it first (`Ctrl+B`).
  - Four beats are added at the end for reverb and release tails. An effect on *another* track that
    is keyed (sidechain) from the original stops reacting while muted clips pass.
- **Mute clips:** right-click a clip → *Mute clip* switches it off without deleting it (greyed,
  marked *(muted)*); *Unmute clip* brings it back.
- **Stems:** **File ▸ Export Stems…** writes one file per track (after its fader and pan), plus
  Group and Aux returns and the master mix, all lined up with the timeline.

### 3.5 Analyzers: Spectrum, Scope, Vectorscope and Meter

Load one of the four analyzers in any effect slot (the Master's included) and click *Open editor*
in the Inspector. They do not change the sound: what goes in comes out, sample for sample. The
editors adapt to their window, from a small one to full screen, and can be docked like any panel.

In every editor, drag a slider to change it (right-click or double-click resets it) and hover a
button for its name. Every change is one undo step.

- **Baccan Spectrum:** *View* chooses the picture.
  - *Curve*: the amber curve is the level per frequency (a full-scale sine reads 0 dB), with the
    peak-hold line above it; *Smooth* sets how fast the curve falls, *Hold* the peak line.
  - *Spectrogram*: the same analysis scrolling in time (newest on the right), brighter meaning
    louder; *History* is the time shown (2 to 20 seconds).
  - *Both*: the curve above and the spectrogram below, flowing downwards under the same frequency
    axis.

  *FFT* trades detail (16k: bass) for speed (1k: transients); *Channel* looks at L+R, Mid, Side,
  Left or Right; *Slope* tilts the display so a typical mix looks flat (4.5 dB/oct); *Range* sets
  the lowest level drawn. Hover for frequency, note and level (and, in the spectrogram, how long
  ago). The history starts again when the FFT size, channel or history length changes, after the
  application was blocked for about a second, and when a closed editor is opened again.
- **Baccan Scope:** *Wave* shows the left (amber) and right (blue) channel with a trigger that
  keeps a periodic signal still; *M / S* shows Mid and Side; *XY* is a goniometer (vertical = Mid,
  left and right channels on their diagonals) with a fading trail. The line below shows peak, RMS
  and the L/R correlation of what is on screen.
  - **Zoom:** the mouse wheel over the picture changes the time shown (1 to 200 ms); with `Ctrl` or
    `Shift` it changes the vertical gain. Double-click goes back to the default view. Zoomed in far
    enough, the single samples appear as dots.
  - **Freeze:** holds about the last second of signal (at 48 kHz), as it was on screen. Drag the
    picture, or the highlighted frame in the overview strip below it, to move through it; the wheel
    zooms around the middle of the view. Press *Frozen* to go back to the live signal; the next
    *Freeze* starts on the newest signal again. Freezing through the Inspector knob, MCP or the
    CLI keeps the saved *Position* instead (100 % is the newest signal). The frozen audio is not
    saved: a project saved while frozen holds the first sound it receives when it is opened again,
    shown at the saved position.
- **Baccan Vectorscope:** the stereo picture of a mix.
  - *Goniometer*: mono is a vertical line, the left channel alone points to the upper left, the
    right one to the upper right, an out-of-phase signal lies flat. *Polar* folds the same picture
    into a half disc. *Auto gain* enlarges quiet material to fill the picture.
  - **Correlation:** +1 is mono, 0 completely unrelated channels, -1 out of phase (it cancels in
    mono). The triangle and *lowest* show the worst value of the last 20 seconds; *Window* is the
    time each reading is taken over. *Balance* is the level difference of the two channels, *Width*
    the share of the Side signal.
- **Baccan Meter:** two bars (L, R) with the peak level (dim), the RMS level (bright) and the held
  peak line. **MAX PK** and **MAX TP** are the highest sample peak and true peak (4x oversampled:
  what a converter may reconstruct between the samples) since the last reset, **RMS** is the level
  over the *RMS* window. *OVER* turns red and counts samples that reached full scale. *Hold* sets
  how long the peak line stays (*Off* to *Infinite*), *Fall* how fast the bars fall, *Range* the
  bottom of the scale. A wide window draws horizontal strips, a tall one vertical bars. *Reset* (or
  a click on an over light) starts a new measurement; MCP and the CLI do the same by flipping the
  *Reset* parameter between 0 and 1 (`set-param ... reset 1`, the next time `reset 0`). The meter
  also measures while its editor is closed; *audio missed* appears if the application was blocked
  long enough (about a second) to skip audio.

### Voice cleaning and the equalizer

- **Baccan Voice** reduces sibilance (S, Z, SH) and pops (P, B) only while they happen, and adds a
  high-pass, gate, compressor and tone controls. Load it on the voice track (Inspector, effect
  slot), click *Open editor*, pick a factory preset (*Spoken - Podcast*, *Sung - Lead Vocal* ...),
  then use *Listen* to hear what is being removed.
- **Baccan Equalizer** (the former 3-Band EQ & Drive) has a graphical editor: drag the nodes, turn
  the wheel for Q, double-click to add or switch off a band, over a live spectrum.

Details, presets and measured results: [VOICE_AND_EQ.md](VOICE_AND_EQ.md).

### Vocoder (Baccan Vocoder)

The **Baccan Vocoder** makes a voice sing the notes of a synth: the words and the vowels come from
the voice, the notes and the tone from the *carrier*. It is an effect; where you put it decides what
it listens to.

- **Play it from MIDI (the usual way).** Make an instrument track (no instrument is needed), load
  *Baccan Vocoder* in one of its effect slots and, under *Sidechain* in the Inspector, choose the
  **voice track** as the key. Play notes on that track (a MIDI clip or a live keyboard) while the
  voice plays: the vocoder's own synth sings them with the voice. Mute the voice track to hear only
  the vocoder; it still hears the voice.
- **Your own synth as the carrier.** On a track with an instrument (Baccan Synth, a plugin...), set
  *Carrier* to **Track**: the instrument's sound is what the voice shapes.
- **Vocoder on the voice track.** Put it on the voice track, set *Voice* to **Track** and *Carrier* to
  **Sidechain**, and key it from the synth track.
- **From the Pitch Editor**, without a keyboard: see [Sending the notes to a vocoder](#sending-the-notes-to-a-vocoder).

The controls: *Bands* (8 to 32: fewer sound retro, more sound clearer), *Low* / *High* (the range of
the bands), *Width*, *Formant* (moves the voice's resonances down for a giant, up for a small voice,
without changing the notes), *Attack* / *Release* (how fast the bands follow the voice), *Consonants*
(the voice's own "s" and "t" mixed back in), the synth's *Wave* (saw to pulse), *Noise* (all the way
for a whisper), *Detune* and *Octave*, *Stereo* (alternate bands left and right), *Dry Voice* and
*Output*. Ten factory presets, from *Classic Robot* to *Choir Pad* and *Whisper (Noise Carrier)*.

### Live pitch correction (Baccan Live Tune)

**Baccan Live Tune** corrects the pitch of a voice while it plays, for singing live into a microphone
or on a vocal track you don't want to edit note by note. Put it in an effect slot of the voice track.

- **Key** and **Scale**: the notes the voice is pulled to (*Chromatic* uses all twelve).
- **Speed**: how fast it gets there. Around 50 ms sounds natural; **0** jumps at once, the hard
  "robot" effect.
- **Humanize**: the longer a note is held, the more gently it is corrected, so vibrato and slides
  stay. **Amount** pulls only part of the way; **Transpose** moves everything by semitones.
- **Range**: pick the one that fits the singer (*Bass*, *Low*, *Mid*, *High*). A lower range delays
  the sound a little more (about 20 ms on *Mid*); Baccan Studio compensates for it on playback.
- **Mix** blends the corrected voice with the original (*Doubled (Half Wet)*), **Output** sets the level.

Presets: *Natural*, *Tight Pop*, *Hard Tune (Robot)*, *Gentle Guide*, *Live Safety Net* and
*Doubled (Half Wet)*. To fix single notes of a recording by hand, use
[Baccan Tune](#39-editing-pitch-baccan-tune) instead; both can be used on the same track.

### 3.6 Tempo and time signature

The strip at the top of the Timeline ruler is the tempo map. Double-click it to add a tempo change,
drag a point to move it (sideways) or change its tempo (up / down), right-click for the exact value,
*Ramp to the next point* (the tempo then glides) and the time signature from that bar on (3/4, 6/8,
7/8, …). The BPM field in the transport bar is the tempo at the start of the song. MIDI follows the
map, and so do audio clips that know the tempo they were made at (below).

#### Audio and the tempo

- **What follows:** recordings, freeze and bounce renders remember the tempo
  they were made at and **follow the project tempo**. At another BPM they play faster or slower, stay
  on the same beats with the same length in beats, and keep their pitch. A followed clip shows its
  own tempo in its lower-left corner (*120 BPM*).
- **What keeps its speed:** imported files, and everything recorded or rendered before this feature
  existed.
- **Clip menu ▸ Tempo** (all selected audio clips, one undo step):
  - *Follow project tempo* / *Keep natural speed* (the speed of the file);
  - *Keep pitch* (time stretch) / *Pitch follows speed* (like tape: faster is higher);
  - *Source tempo*: type the BPM the audio was made at and press *Set and follow* (*Set* on clips
    that follow already). The clip keeps playing the same audio, so its length in beats changes.
- **Recordings you made earlier:** select them (`Ctrl`+click), open *Tempo*, type the BPM they were
  recorded at (for example 120) and press *Set and follow*. This also works when the project is
  already at another tempo: an untouched take, or one trimmed at its front, keeps all its beats. A
  take trimmed at its **end** keeps exactly what it plays now: set it before changing the tempo, or
  drag its right edge afterwards. While the project is still at the original tempo, *Follow project
  tempo* alone is enough.
- **Right after a tempo change**, and right after opening a project saved at another tempo than its
  takes, a followed clip plays in time at once, with its pitch moving with the speed until the stretch
  is ready (about 1.5 s of work for 5 minutes of stereo audio on the
  development machine); the clip shows *stretching %*. Export, freeze, bounce and stems always use
  the finished stretch.
- **Tempo changes inside the song:** followed clips follow steps and ramps and stay on their beats. A
  take recorded across tempo changes remembers all of them.
- **Limits:**
  - Time stretching is not free. Single notes and voices hold up best; chords and very low bass can
    get rough, large changes (half or double speed) the most. Drum hits are kept whole and on time.
    (Measured on synthetic signals.) For the best sound of a MIDI part, unfreeze and freeze again at the new tempo
    instead of stretching its render (reverb tails and delays in a render are stretched with it).
  - A take during which the tempo was edited keeps its natural speed.
  - A clip at natural speed keeps its length in **beats**: at a higher tempo less of the file fits.
  - Pitch edits (Baccan Tune) of a followed clip at another tempo are heard on the timeline once the
    clip has been stretched again; until then *Solo* and the drag preview play the take at its own
    speed. The Pitch Editor draws a clip that crosses a tempo change at its average speed. (When two
    clips share one take with different tempo settings, *Solo* may use the other clip's stretch.)
  - A project with followed clips opened in an older version of the application plays them at their
    own speed, and trimmed ones from the wrong place.
- MCP: `clip_set_tempo`, `follow_tempo` / `source_bpm` in `clip_create_audio`. CLI:
  `baccan_ctl.py clip tempo 3:1 --follow --source-bpm 120` (also `--no-follow`, `--no-keep-pitch`).

**MIDI files:** *File ▸ Import MIDI File…* adds one Instrument track with a MIDI clip per track of a
`.mid` file (and takes its tempo changes and time signatures); *Export MIDI File…* writes the MIDI
clips of the project, with the tempo map, to a `.mid` file.

### 3.7 Automation

Click *A* on a track header to show **every automation lane** of the track, one row each; *Add…*
lists every parameter that can be automated (volume, pan, send levels, every knob of the instrument
and the effects). Click a lane to add a point, drag to move, right-click a point to delete it.

**Removing automation** (all undoable with `Ctrl+Z`):

- *Delete* on a lane removes that lane; *On* / *Off* only mutes it.
- *Delete all* above the lanes removes every lane of the track (also in the track's right-click menu,
  *Delete all automation*).
- Right-click on a lane (away from its points) offers the same, plus *Delete all automation in the
  project*, for a recording made by mistake on several tracks.

When the rows do not fit, scroll them with the mouse wheel over the track headers, or drag the bar
on the right edge of the Timeline.

**Recording:** click the automation icon in the Transport (a curve) once for *Write* (red: records until Stop) or twice for *Touch*
(amber: records only while you move a control), press Play and move a fader, pan, send or plugin knob; the
move becomes a curve, as one undo step. While you record, that lane stands aside so it does not
fight your hand.

Lanes can also be created and filled from the CLI / MCP (`baccan_ctl.py set-automation`); they show
on the Timeline like drawn ones.

### 3.8 MIDI controllers and MIDI learn

- **Controller curves:** the label at the bottom-left of the Piano Roll (*Vel*) is a menu: switch
  the lane to *Pitch bend*, *Aftertouch*, *Mod wheel*, *Volume*, *Pan*, *Expression*, *Sustain* or
  any CC, click to add a point, drag to move, right-click to delete. The curve plays with the clip,
  is kept by split / trim / merge and travels in MIDI files.
- **MIDI learn:** right-click a plugin knob, a mixer fader, a pan knob or a send level and choose
  *MIDI learn*, then move a knob or fader on your controller: it is bound (the control shows
  *CC n*). From then on the hardware control moves it, and the controller no longer goes to the
  instrument. *Forget MIDI mapping* in the same menu unbinds it. Mappings are saved in the project,
  and recorded by automation recording like any other move.

### 3.9 Editing pitch (Baccan Tune)

Right-click an **audio clip** and choose **Edit pitch...**: the **Pitch Editor** opens as a tab next to
the Timeline (the panel menu ⋯ → *Open in its own window* gives it more room). Baccan finds the notes in the background (a
progress card with *Cancel*; a few minutes of audio take seconds, and reopening is instant). It works on
**one melody at a time**: voice, bass, lead instruments; chords give wrong notes.

You hear your edits: on the timeline in the mix, with **Play** and **Solo**, and in every export,
freeze, bounce, stem and *Save as sample*. They never change the original audio.

- While you drag a note during playback, the new sound follows within a fraction of a second; playback
  never stops or stutters for it.
- When a render takes a moment (many notes at once, a long clip), the editor header and the clip show
  **Rendering** with a percentage; **Preparing** means the notes are still being analysed. Until it
  finishes you hear the previous version.
- Right after opening a project the clip plays its **original** audio for a moment, until its edits are
  rendered again. The waveforms on screen show the original audio.
- Baccan Tune works best on a dry, single voice or instrument. Large shifts (more than about seven
  semitones) sound more and more artificial; use **formant** to keep a voice natural.

- Each **blob** is a note: its height on the piano grid is the pitch you will hear, its shape follows the
  loudness. The **white line** is the pitch curve; a faint **ghost** shows where an edited note was.
  Under the grid: the audio and an overview of the clip (drag it, or its edges, to scroll and zoom).
- **Pitch** (`Ctrl+1`): drag notes up and down. *Snap* chooses semitones, notes of the **Key / Scale**
  you picked, or free; `Shift` is fine adjustment, `Alt` free. Double-click a note to put it on the
  scale. **Time** (`Ctrl+2`): drag notes sideways. In both, drag a note's **edges** to change where it
  starts or ends (a touching neighbour follows). **Split** (`Ctrl+3`): click to cut a note.
- **Boundary** (`Ctrl+4`): drag where a note starts or ends **without moving audio**: the note takes in
  (or gives back) the audio next to it, for example the "s" before a syllable, so it moves and changes
  pitch with it. A note that shares the edge gives that audio up. (Dragging an edge with Pitch or Time
  stretches the audio instead.) **Add** (`Ctrl+5`): drag over audio that has no note to add one, at
  the pitch where you start.
- Select with a click, `Ctrl` / `Shift`+click or a box on empty space.
- **Preview** (top bar): clicking a note, or dragging it up and down, plays it. *Voice* plays the note
  itself at its new pitch, *tone* a plain reference tone at the target pitch, *off* nothing. While the
  song is playing the voice preview stays quiet: you hear the change in the mix.
- **Style...** (top bar, or a note's right-click menu) applies a ready-made sound to the selected notes,
  or all of them, in one undo step: *As sung* (back to the recording), *Gentle*, *Tight*,
  **Robot (hard tune)** — the autotune effect: the voice is held exactly on the scale and jumps from
  note to note — *Robot, one pitch*, and *Deeper* / *Brighter voice* (voice colour only). Choose
  **Key and scale** first: robot snaps to them. The inspector has the same per note as **Robotic**.
- **Correct pitch** (top bar) pulls the selected notes, or all of them, towards the scale by the amount
  you set. The **inspector** on the right sets pitch offset, correction, pitch drift, vibrato, formant,
  level, mute and exact timing; with nothing selected it offers *remove drift*, *Reset all edits* and
  *Detect notes again*.
- **Play** plays the clip in the mix from its start (or the selected note) and stops at its end;
  **Solo** plays the selection (or the clip) on its own, without the track's effects. Clicking the bar
  ruler or the audio moves the playhead.
- Wheel: scroll; `Shift`+wheel: sideways; `Ctrl`+wheel: zoom in time; `Ctrl+Shift` (or `Alt`)+wheel:
  zoom in pitch; middle-drag: pan; `Ctrl+0`: show the whole clip.

#### Missing notes and audio without a note

Short, quiet or half-spoken words can come out with **no note**. They are not lost:

- Audible audio without a note is drawn as a **hatched block** marked *no pitch*. Click it to select
  it, drag it to move it in time (for example a little earlier), split it with the Split tool, set its
  level in the inspector. It is never re-pitched: correction, styles and harmony leave it alone.
  *Convert to note* (right-click or inspector) turns it into a note when it has a clear pitch.
- **Detection: Normal** (top bar) sets how eagerly this clip's notes are found: **Strict** (fewer,
  safer notes), **Normal** (as always) or **Sensitive** (short, quiet and half-spoken words too), and
  under **Advanced** the minimum note length, how easily audio counts as sung, the quietest level,
  where notes split and merge, and how far a note reaches into the audio around it (each with a tip;
  *Reset* goes back to Normal). The clip is analysed again in the background (progress bar,
  *Cancel*), then the new notes replace the old ones in one undo step. Your edits stay on the notes
  that still match; if some would be lost, Baccan asks first and lists them. The setting is saved with
  the project; projects saved before open as Normal and sound the same.

| In the Pitch Editor | Action |
|---------------------|--------|
| `Up` / `Down` (`Shift`: 10 cents) | Move the selected notes by a step |
| `Left` / `Right` | Previous / next note |
| `Alt+Left` / `Alt+Right` | Move in time by 10 ms |
| `Ctrl+1` ... `Ctrl+5` | Pitch, Time, Split, Boundary, Add tool |
| `Ctrl+B` / `Ctrl+J` | Split at the playhead / merge neighbouring notes |
| `Ctrl+U` | Correct to the scale (100 %) |
| `Delete` | Reset the selected notes |
| `Enter` / `Shift+Enter` | Solo the selection / play in the mix |
| `Ctrl+A` / `Esc` | Select all / deselect (cancels a drag) |

Every change is one undo step, and an assistant or the terminal can do the same
(`baccan_ctl.py tune analyze|notes|set|split|merge|correct|reset|wait|open`, with `set --hard` and
`correct --style robot`; `wait` returns once playback has your latest edit; `analyze --sensitivity
sensitive --wait`, `unpitched`, `edit-unpitched --at 12.4 --move -0.03`, `add-note`, `boundary`). Details: [PITCH_EDITOR.md](PITCH_EDITOR.md#stage-4-clip-integration).

#### Harmony voices

Turn one sung or played melody into several voices: press **Harmony...** in the Pitch Editor.

1. **Key.** Baccan suggests one and says where it comes from: the **MIDI in your project**, else the
   scale you chose for the clip, else the melody itself. Check it: you can change it, or click one of
   the other suggestions. If it cannot tell, choose the key yourself.
2. **Chords.** If the project has chords in MIDI under the clip, *Follow the chords* keeps the voices
   from clashing with them (a third can become a fourth where the chord asks for it).
3. **Voices.** Pick a preset (*Third above*, *Third and fifth above*, *Small choir*, *Octaves*,
   *Doubled lead*...) or set each voice's interval, level, pan and formant, and add up to 8.
4. *Natural variation* moves each voice's note timing and tuning a little. *Group the voices on one
   fader* routes them into a new group track.
5. Press **Create harmony track**. Each voice appears as a **new audio track** under yours, with an
   editable copy of the clip: open it with *Edit pitch...* to adjust any note. One **Undo** removes
   all of them.

- The voices are rendered one after the other (*Rendering harmony, 1 of 3 voices ready*). Until a voice
  is ready it plays your melody unchanged.
- The new tracks get your track's output and sends, but not its effects or automation: group the lead
  and the voices to share effects.
- Breaths and consonants sound the same in every voice, and a voice made from one singer sounds less
  like a choir than real singers: keep harmonies a few dB under the lead, pan them and use a little
  formant shift. Octaves sound the most artificial.
- Changes you make to the melody afterwards do not change the voices: undo, or delete them and create
  them again.
- From the terminal: `baccan_ctl.py tune harmony-suggest T C`, then for example
  `baccan_ctl.py tune harmony T C --preset third_and_fifth --wait` or
  `--voice third_up:-6:-0.3 --voice octave_down:-9 --key D --scale natural_minor`.

#### Sending the notes to a vocoder

Press **Vocoder...** in the Pitch Editor, then **Send notes to vocoder**: the notes as you corrected
them become a MIDI clip on a new track under yours, with a [Baccan Vocoder](#vocoder-baccan-vocoder)
whose synth plays them and whose sidechain is your voice. The vocoder sings exactly your corrected
melody with your voice: a robot or choir version of the take, no MIDI keyboard needed.

- *Mute this voice* (on by default) mutes your track, so only the vocoder is heard; the vocoder
  still hears it. *Octave* moves the notes up or down.
- Each note is sent at its corrected pitch, rounded to the nearest semitone, with its timing.
- After more corrections press **Send notes to vocoder** again: the same track gets the new notes.
  One **Undo** takes a send back.
- The notes are a normal MIDI clip: edit them in the Piano Roll, or play the vocoder track from a
  keyboard instead.
- From the terminal: `baccan_ctl.py tune vocoder T C` (`--octave -1`, `--keep-voice`).

### 3.10 Editing audio (Audio Editor)

**Double-click an audio clip**, or right-click it and choose **Edit audio...**. The Audio Editor opens
as a tab over the Timeline (panel menu ⋯ → **Open in its own window** gives it its own window; in a small panel the buttons
fold into the *Edit*, *Process*, *Level* and *View* menus, and a right click on the wave offers them
too).

#### Look and select

- Mouse wheel zooms (down to single samples), `Shift`+wheel scrolls, `Alt`+wheel changes the height,
  middle-drag pans; the bar under the wave shows where you are.
- Drag to select, drag an edge to adjust it, `Shift`+click extends, double-click selects all. The
  **Selection** fields take exact sample numbers. *Snap to zero crossings* avoids clicks when cutting.
- Under the wave: peak, true peak, RMS and loudness (LUFS) of the selection, or of the whole clip.

**Listen:** **Play** (`Enter`) plays the selection, or from the cursor to the end; **Loop**
(`Ctrl+L`) repeats it. `Space` stops it.

**Edit** (without a selection, level operations apply to the whole clip)

| Button | What it does |
|--------|--------------|
| Trim | Keeps only the selection (`Ctrl+T`) |
| Split at cursor / To new clip | Two clips at the cursor (`Ctrl+B`) / the selection becomes its own clip |
| Cut, Copy, Paste, Delete | `Ctrl+X`, `Ctrl+C`, `Ctrl+V`, `Delete`; after cut or delete what follows moves up |
| Silence, Fade in, Fade out, Reverse, Remove DC | On the selection |
| Mono... | Mix, left or right, for the whole clip |
| Apply gain / Normalize peak / Normalize loudness | By the value in the field next to it. Loudness needs at least 0.4 s; *Limit to -1 dBTP* stops short of the target rather than clip |
| Save as sample | Writes the selection (or clip) to your sample folder |
| Clip gain | The clip's volume, as on the Timeline: the audio is not changed |

**Your files are safe:** an edit never overwrites audio on disk. It writes a new file next to the
project's recordings, only for this clip, and **Undo** (`Ctrl+Z`) goes back one edit at a time.
Other pieces of a split clip keep the old audio.

- **Frozen track:** you can look, listen, measure, copy and save, but not edit.
- **Clips with pitch edits** (Pitch Editor): level changes and fades keep them. To cut, delete, paste or
  reverse, press **Print pitch edits** first (it can be undone).
- **Stretched clips:** you edit the original recording; the speed is applied again afterwards.
- **Clips that follow the tempo:** you edit the take itself, and the clip stays on its beats: cutting or
  pasting makes it shorter or longer by what you removed or added. With *Keep pitch* the preview plays
  the take at its own speed; the Timeline plays it stretched.
- **Very long takes** (several minutes): each edit writes the whole clip again and keeps the previous
  version in memory for undo (about 230 MB per edit for ten minutes of stereo). Use *To new clip* on
  the part you want to work on first.

From the terminal: `baccan_ctl.py audio list` (the numbers T and C), `baccan_ctl.py audio info T C`, `baccan_ctl.py audio edit T C normalize_loudness
--lufs -16` ([AUDIO_EDITOR.md](AUDIO_EDITOR.md#mcp-and-cli)).

### 3.11 Baccan Sampler

**Baccan Sampler** plays your own recordings. Load it like any instrument (Inspector or Browser ▸ Plugins), then press **Open Sampler**; or right-click an audio clip on the Timeline and choose **Send to Sampler**. The Sampler window opens over the Timeline (it can be floated or detached like the other editors).

#### Get a sound in

- **Load sample...**, or drag a file from the Browser onto the waveform (or onto *Open Sampler* in the Inspector). One file plays across the whole keyboard; its pitch is detected and sets the **root key**.
- **Record:** choose an input (a microphone, an instrument) or *Master (live)*, press **Record**, play, press **Stop**. The take is saved with the project's recordings, trimmed to the sound and tuned. *Cancel* throws it away. Recording does not need the transport, and cannot run while the transport records.
- **Resample loop:** renders the loop region of the Master or of a track straight into the sampler.

**Classic: one sample.** Drag the **Start** and **End** markers on the waveform; with **Loop** on, drag the loop markers (grab them in the upper half where markers overlap). Points snap to zero crossings (Alt: free). The wheel zooms, Shift+wheel or the middle button scrolls, a right click sets points where you click. *Forward* loops while the note sounds; *Until release* loops while the key is held and then plays the rest. **Crossfade** smooths the loop point. **One-shot** plays to the end whatever the note length; **Reverse** plays backwards. *Auto trim* and *Detect root* set the points and the tuning from the audio.

**Slice: chop a loop.** Choose *Transients* (with a sensitivity), *Beats* (the loop's BPM and a division) or *Equal parts*, then **Slice**. Slices land on consecutive keys from C2; click one to hear it, drag its boundary to adjust it. With **Write MIDI** a clip that plays the slices in order is added at the loop start (or the playhead); give **Clip tempo** the loop's BPM and it follows the project tempo.

**Zones: many samples.** *Add samples...* (or drop files) puts each on the keyboard around its detected pitch. On the map, drag a zone to move it with its root key, drag its sides for the key range and its top and bottom for the velocity range. Zones that overlap sound together; zones in the same **Round robin** group take turns; a **Choke** group cuts its earlier notes (open and closed hi-hat). *Spread keys* re-fits the ranges to the roots.

**Shape the sound.** *Sound preset* at the top is a starting point. Below the waveform:

- **Envelopes:** drag the nodes of the amplitude and filter envelopes (attack, decay / sustain, release); gain, pan, velocity, transpose, voices, glide and mono / legato are underneath.
- **Filter:** choose a type and drag the point on the curve (cutoff across, resonance up); add **Drive**, envelope amount, key tracking, velocity and LFO.
- **Mod:** two LFOs (shape, rate, fade-in) and a matrix of four slots: pick what moves (velocity, key, envelopes, LFOs, mod wheel, pressure, random) and what it moves (pitch, cutoff, resonance, level, pan, sample start, LFO rates, drive) and how much. *Random* to *Sample Start* scatters a long recording into grains.
- **Effects:** add Equalizer, Compressor, Limiter, Reverb, Delay, Chorus or Voice; these are the track's insert effects.

All of it acts on every zone, is in the Inspector too and can be automated.

**Credit the authors.** A file from a sound library that says who made it (a `CREDITS.json`,
`credits.json` or `SOURCE.json` beside it or above) is credited by itself, on the sampler and the drum
pads. For anything else, under **About**, name the author, source and licence of each sound; Baccan shows them with the instrument and keeps them in the project. Credit authors also when the licence (for example CC0) does not require it.

**Edit the audio itself** with **Edit audio...**: the zone opens in the [Audio Editor](#310-editing-audio-audio-editor), where cuts, fades, level and reverse write a new file (the original is kept) and every zone using that file follows. Undo (Ctrl+Z) reverts any of it.

The `.baccan` project holds a copy of every sample the sampler uses. Technical details: [SAMPLER.md](SAMPLER.md).

### 3.12 Baciccia, the instrument player

**Baciccia** (a Genoese nickname) plays ready-made instruments. Add it to an instrument track and press **Open Baciccia** in the Inspector (or open the window from the View menu): choose a category on the left (Piano, Drums, Strings...), then an instrument, and play. One click loads it; *Search sounds* finds it by name.

- **Where the sounds come from:** put sound packs or SFZ libraries in `Music/Baccan Studio/Libraries`, or press **Add folder...**. The CC0 libraries Baccan knows get readable names, categories and presets; other sounds are listed under *Other sounds* with their file names. *Open file...* loads a single `.sfz`.
- **Who made it:** the authors and the licence are shown under the name; **About this sound** adds the source, what the authors ask, and what could not be reproduced from the original instrument.
- **Shape it:** drag the points of the envelope and the tone curve, or turn the knobs. The buttons under the name are presets for that kind of instrument (*Sound settings* holds more); every change can be undone (sounds tried one after another count as one step).
- Your project saves the samples it uses, so it opens even without the library.

Large instruments use a lot of memory (a full drum kit here: 2 GB). Details and limits: [PLAYER.md](PLAYER.md).

### 3.13 Scoring to picture (Video)

The **Video** panel (**View → Video**, or search *video*) plays a video file in sync with the
Timeline, so you can write music against picture. One video per project; it is saved with the
project as a reference to the file.

1. **Open video...** (or the folder button in the panel's toolbar): MP4 with H.264 works everywhere;
   MOV, MKV and WebM too.
2. **Timeline start** is the beat where the video's first frame plays (drag, double-click to type, or
   **At playhead**). A blue *Video* tag marks it in the Timeline's marker row.
3. **Start in file** skips the head of the file; **Use current frame** makes the frame on screen the
   one at the Timeline start.
4. **Opacity** dims the picture. **Import sound** puts the file's sound on a new audio track, lined
   up with the picture. The **×** button removes the video from the project.

Every change is one undo step. Technical details: [VIDEO.md](VIDEO.md).

### Singing with the lyrics (Teleprompter)

The **Teleprompter** panel (**View → Teleprompter**, or search *lyrics*) shows the song's words in
big type while you sing or record, so you don't have to read them from your phone or a sheet of
paper. It works like subtitles in a video editor: each line of the text is a block on the Timeline.

![The Lyrics lane in the Timeline and the Teleprompter counting in to the next line](images/teleprompter.png)

1. **Paste the text**: in the panel's **Edit** tab, paste the lyrics (one line per line; blank
   lines between verses are skipped), put the playhead where the singing starts and press
   **Place on the Timeline**. The lines go one after the other, each *bars per new line* long.
2. **Place the lines**, in whichever way is quicker:
   - **Tap sync** (the timer button): play the song and press `Enter` as each line begins. The line
     starts there and the one before it ends there. `Backspace` ends a line without starting the
     next (an instrumental break), `Esc` stops. Start the playback from the verse you want to redo:
     syncing begins with the line under the playhead.
   - The **Lyrics lane** in the Timeline, under the bar numbers (it appears once the song has
     lyrics): drag a line to move it, drag its left or right edge to change where it starts or
     ends, double-click it to retype it, double-click an empty spot to add a line. Right-click a
     line to start or end it at the playhead or delete it. Lines snap to the grid (`Alt` = free).
3. **Read**: the **Prompt** tab shows the line being sung in large white letters with a bar that
   fills up as the line goes by, the line just sung above it and the next one under it. Between
   lines it shows the next one dimmed with a count-in (*3, 2, 1*). Make the text bigger or smaller
   with the zoom buttons or `Ctrl`+mouse wheel; pop the panel out to put it on another screen.

To fix a word, edit the text in the **Edit** tab and press **Apply changes**: the lines you keep stay
where they are, a retyped line keeps its place, and added lines go right after the line before them.
The **Lines** list under the text shows where each line starts (click: go there). The lyrics are
saved in the project and every change is one undo step. Technical details: [LYRICS.md](LYRICS.md).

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
| **Convert to mono** (audio clips) | Clip menu: *Mix left + right*, *Left channel only* or *Right channel only*. Baccan writes a new mono file and leaves the original alone; the selected clips change in one undo step. Stereo clips show two waveforms (left above right), mono clips one |
| **Gain and fades** (audio clips) | Drag the small white handles at the top corners of the clip, or use the sliders in the clip menu. Gain, fade-in and fade-out also apply to the exported file |
| Reorder / duplicate / recolour a track | Right-click the track header: *Move up*, *Move down*, *Duplicate track* (instrument, effects with their settings, clips, sends), colour swatches |
| **Glide** notes | In the Piano Roll click the *Glide* button (a rising line; or `Ctrl+G`), then drag a note's **left half** (start) or **right half** (end) up or down: the pitch slides in a straight line, in whole semitones (`Shift` = free). Double-click a note to flatten it. No pitch-bend events or automation are needed, and chords stay in tune because each note is tuned on its own. Plays on the built-in synth and on CLAP instruments with note-expression tuning (VST3 not yet) |
| **Quantize** MIDI | In the Piano Roll: the *Quantize* button (a grid; or `Ctrl+U`) moves the selected notes, or all notes, to the snap grid; `Shift`+click moves them half way |

Every edit is one undo step and is also available as an MCP tool / `baccan_ctl.py` command
(`clip split|merge|merge-all|duplicate|paste|rename|trim|params`, `track move|duplicate|color`, `quantize`, `glide`).

**Reset / Type value:** right-click a knob, fader, pan, send, the BPM field or a clip slider for *Reset to default* or *Type value…* (type `1.2k`, `-6 dB`, `30% L`, a preset name…). Each is a separate undo step.

### Playing and recording MIDI

- Pitch bend (±2 semitones), the mod wheel and channel aftertouch (both add vibrato) and the sustain
  pedal of a MIDI keyboard work with the built-in synth; CLAP plugins receive them as MIDI events and
  **VST3 plugins** (Windows plugins through yabridge included) through their MIDI mapping: pitch
  bend, aftertouch, mod wheel, sustain and every other controller the plugin maps to one of its parameters. A plugin without a MIDI mapping
  receives notes only.
- **Record MIDI:** arm an *Instrument* track with its **R** button, press **Record** (optionally with
  count-in and punch on), play, then **Stop**: the notes become a MIDI clip on that track (one undo
  step). Arm audio tracks as well to record audio at the same time. Timing is quantized to the audio
  block (about 10–20 ms): use *Quantize* afterwards.

## 4. Plugins (CLAP, VST3, Windows plugins)

Baccan hosts **CLAP** and **VST3** plugins. They are scanned in the standard folders
(`~/.clap`, `~/.vst3`, `/usr/lib/...`) and any folder added in **Settings → Plugins**; scanning runs
in a separate process, so a plugin that crashes during the scan does no harm. Use the Browser's *Plugins* tab or
the slots of the Inspector to load one; **Open GUI** shows its editor in its own window. Loaded
plugins run inside Baccan Studio: one that crashes while you use it ends the program.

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

### Preset library and installed instruments

Two tabs of the Browser work with the sounds of **any** plugin, Windows ones included.

**My Presets** lists every preset you saved, of every plugin, without loading any. Hover one to see what it is;
a greyed one cannot be used here and says why (its plugin is not installed, its scan failed, or the file it was
made from is gone). **New track** puts the plugin with that preset on a new track in one step, **On selected
track** on the track you are working on; one *Undo* takes it away again. *Description*, *Category* and *Tags*
describe a preset for later searches (an assistant can add more: playable range, keyswitches, the controllers
the sound follows). Save presets as before, from the Inspector's *Presets…*.

**Instruments** lists the instrument files of the libraries your plugins have installed, for example the Kontakt
libraries Native Access put on your disk: *16 Violins - Spiccato* from *Nucleus*, with its family and category
taken from the folders. Baccan finds them through small **instrument definition** files; one for Kontakt comes
with Baccan, and you can write your own for other plugins ([INSTRUMENT_DEFINITIONS.md](INSTRUMENT_DEFINITIONS.md)).
Nothing appears if you have none of these libraries.

Baccan cannot load a file inside another company's plugin, so the first time takes one step from you:

1. Select an instrument and press **Load on a new track**. The plugin goes on a new track and its window opens.
2. In the plugin, load the file shown (for Kontakt: its *Library* or *Files* browser). *Copy file path* puts its
   path on the clipboard.
3. Press **Capture**. Baccan saves what the plugin now holds as a preset named after the instrument, with its
   library, instrument and articulation filled in.

From then on the instrument is *ready*: **Load on a new track** brings it back in one step, in any project, and an
AI assistant can ask for it by name ("the violins of Nucleus"). *Capture* refuses when the plugin seems to hold
nothing new since its window was opened (*Open plugin window* if it did not open by itself, a Windows plugin takes
a few seconds to start); *Capture anyway* saves it all the same. When Baccan could not look before, the capture
says so: play the preset to check it. *Rescan* looks through the libraries again after you install
one. Presets hold the plugin's own data: keep them for yourself, do not share them.

## 5. Recording

Every Audio track has its own input in the Mixer: **Mono / Stereo**, the source menu (microphone or
interface channel), **R** (record arm), **IN** (input monitoring) and level bars (one for mono, two for
stereo). Use **Mono** for a single microphone or instrument: it is heard in the centre. A stereo track with
one microphone records it on one side only. **Record** records all armed tracks at once; **count-in** (the
timer icon) adds a one-bar count-in; **punch** (the arrow to a line) records only inside the loop region. Takes appear as WAV clips at the position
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

### Exporting a video with the visualizer

**File → Export Video…** writes the song as an **MP4** (H.264 picture, AAC sound) with a music
visualizer as the picture, ready for YouTube or social media.

1. Load **Baccan Visualizer** in an effect slot: on the **Master** it follows the whole mix, on a
   track it follows that track (the video's sound is always the Master mix).
2. *Open editor* shows the live preview while the song plays. Choose the *Style* (Bars, Mirror,
   Radial, Wave), the *Palette*, the *Background* (Black, Gradient, Pulse, Stars), the number of
   *Bands*, *Sensitivity*, *Smoothing*, *Glow* and *Beat Pulse* (how much the picture jumps with the
   kick), or start from a preset.
3. **File → Export Video…**: choose the range (whole project or loop region), the size (1280 x 720,
   1920 x 1080, 4K, square 1080 x 1080 or vertical 1080 x 1920) and the frame rate (24, 30 or 60),
   then the file name.

The video is rendered offline, so every frame matches the music exactly whatever your computer's
speed. The activity indicator shows the progress and can cancel it. Without a visualizer in the
project, the video uses the default look on the Master. From an AI assistant or the CLI:
`python3 tools/baccan_ctl.py do export_video --path /home/me/song.mp4`.

### Sample libraries

**Settings → Library** (or **Libraries...** in the Browser's *Samples* tab):

- **Sample libraries**: add as many folders as you like; their audio files appear in the Browser. With none
  added, the Browser lists the demo assets, your music folder and the current folder.
- **Save new samples to**: one folder (default `<music folder>/Baccan Studio/Samples`), always listed in
  the Browser.
- **Save as sample**: right-click an audio clip on the Timeline. The file contains what the clip plays
  (trim, speed, gain and fades, without track effects) and never overwrites an existing one. For a MIDI
  clip, bounce the track first. The saved file can then be loaded onto a drum pad
  ([Drum pads](#drum-pads-your-own-samples)).

## 7. Importing FL Studio projects

**File → Import FL Studio Project (.flp)…** converts a `.flp` (FL Studio 12 → 26) into a Baccan
project in one undo step and shows a report of what was converted and what was not (samples that
could not be found, unsupported plugins). Add the folders holding the project's samples with *Add
sample folder & re-import*. Details: [FLP_IMPORT.md](FLP_IMPORT.md).

## 8. Controlling Baccan with an AI assistant (MCP) and the CLI

Baccan embeds an **MCP server**, so an AI assistant can inspect and change the session. Every
change goes through the same undoable command path as the mouse. The server listens on a Unix
socket (`~/.config/baccan-studio/mcp.sock` by default) and, if enabled in **Settings → MCP**, on
a local HTTP port. The Settings page shows a ready-to-paste client configuration snippet.

The same interface is available from a terminal:

```bash
python3 tools/baccan_ctl.py status                       # tracks and loaded plugins
python3 tools/baccan_ctl.py catalog                      # built-in and scanned plugins
python3 tools/baccan_ctl.py set-param --instance 5 cutoff 0.7   # parameter by name, value 0..1
python3 tools/baccan_ctl.py open-editor --track 0 --slot 0      # show a first-party effect's editor
python3 tools/baccan_ctl.py record --help                # recording control
python3 tools/baccan_ctl.py harmony                      # key and chords of the project's MIDI
python3 tools/baccan_ctl.py presets list strings         # saved presets of every plugin
python3 tools/baccan_ctl.py instrument list violins nucleus   # installed library instruments
python3 tools/baccan_ctl.py layout save Mixing           # keep the panels' arrangement (also list, load, rename, delete, reset)
python3 tools/baccan_ctl.py layout window                # the window's size and what the next start uses
python3 tools/baccan_ctl.py tools midi                   # every tool, with what it takes
python3 tools/baccan_ctl.py do export_mix --path song.wav   # any tool, from the terminal
```

See [AI_LAYER.md](AI_LAYER.md) for the list of resources and tools.

An assistant can do everything you can: open and start projects, write and edit notes, move clips, load and
shape every Baccan plugin, listen through measurements and export. When the application is not running the
terminal tool stops and says so; `--headless` works in a separate, temporary session.

## 9. Keyboard shortcuts

**Help → Keyboard Shortcuts** lists them in the application, grouped by where they work; the
[command reference](COMMANDS.md) has every command with its shortcut. The ones you use most:

![Help → Keyboard Shortcuts](images/keyboard-shortcuts.png)

| Shortcut | Action |
|----------|--------|
| `Ctrl+Shift+P` | **Search commands**: find anything, see its shortcut, run it |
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

The Pitch Editor has its own shortcuts: see [3.9](#39-editing-pitch-baccan-tune). The Audio Editor's
are in [3.10](#310-editing-audio-audio-editor): `Enter` play / stop, `Ctrl+L` loop, `Ctrl+A` select
all, `Ctrl+0` / `Ctrl+E` zoom out / to the selection, `Ctrl+T` trim, `Ctrl+B` split, `Ctrl+X/C/V`,
`Delete`, arrows and `Home` / `End` (with `Shift`: extend).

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
| Settings or layout in a bad state | **View → Reset layout**, or start with `--reset-layout` (the default window size and arrangement), or delete `~/.config/baccan-studio/imgui.ini`. Saved layouts are in `~/.config/baccan-studio/layouts/`. |
| The window opens off screen or too large | It is brought onto a display at start; if not, start with `--reset-layout`, or remove `"window"` from `~/.config/baccan-studio/settings.json`. |

Bug reports: <https://github.com/Baccan-Audio/baccan-studio/issues>

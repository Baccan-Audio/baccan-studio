# Interface design system

> Commit hashes and internal version numbers in this document refer to the development history before
> the first public release (0.1.0); that history is not part of this repository.

The interface is Dear ImGui, redesigned in stages ([UI_STUDY.md](UI_STUDY.md), section 6). This
page describes what stages 0 to 3 built, and the rules every panel follows. Stage 2 is the main
window (Transport, panel chrome, track headers, mixer strips, the Inspector, Browser, editor
toolbars, responsive layout, the empty-song card); stage 3 is the first-party plugin editors (the
editor frame, the Bus Compressor's editor, parameter cards with pictures).

## Rules

1. **Every colour is a theme token.** Read `ui::tokens()` (`src/ui/theme.hpp`); never write an
   `IM_COL32(...)` in a panel. Overlays and grid lines that must read on dark and light use
   `ink(alpha)`; user colours used as a fill go through `tint_for_fill()`, with `text_on()` for
   their text.
2. **Nothing is drawn outside its container.** Text that may not fit is elided (`kit::elide`,
   `kit::text_fit`) with the full text in a tooltip; toolbar items are separated with
   `kit::same_line_or_wrap` instead of a bare `SameLine`; choices that do not fit as a row become
   a drop-down (`kit::segmented`, `kit::adaptive_tabs`). Canvases size themselves from
   `GetContentRegionAvail()`.
3. **Sizes scale.** Multiply design pixels by `ImGui::GetStyle().FontScaleDpi` (or
   `kit::scale()`): it holds the whole UI scale, display scale times the *UI scale* setting.
4. **The accent means "active".** Selected, on, playing. Not decoration.
5. **Fewer buttons.** Prefer an icon button with a tooltip, a menu, or a context menu to a row of
   text buttons. Panel chrome is tabs only: pop-out (*Open in its own window* / *Dock back*) and the
   panel menu (⋯: the same, *Hide panel*) appear at the top right of a panel while the pointer is
   over it; their room on the first toolbar row is always kept, so nothing moves when they appear.
   A panel without a toolbar gets them over its top-right corner. Dragging a panel's tab also moves
   or floats it; a tab's close button shows while the tab is hovered.
6. **A row that is short of room folds, it does not wrap,** when its height is fixed by the layout
   (the Transport): the least used parts go into a menu first.
7. **Every live number has a slot** (`kit::readout`, or a fixed width for a value drawn by hand):
   a changing value never moves what is beside it.

## Themes

Two themes, chosen in **Settings → Interface → Theme**, through MCP / CLI
(`settings_set path=theme value=daylight`, `baccan_ctl.py settings set theme daylight`) or in
`settings.json` (`"theme": "graphite" | "daylight"`). The change applies at once.

| Token group | Graphite (dark) | Daylight (light) |
|---|---|---|
| Surfaces | canvas `#0E0F12`, window `#141519`, frame `#1E2025`, raised `#2C2F36` | canvas `#FAFAFB`, window `#EEEFF2`, frame `#FFFFFF`, raised `#DEE0E5` |
| Text | `#E8EAEE`, dim `#8A909C` | `#1A1C22`, dim `#5C626E` |
| Accent | amber `#E0A030` | deeper amber `#C47A0A` |
| Meaning | record, mute, solo, danger, warning, success, info | the same, darker for contrast |

The first-party effect editors (`plugins/baccan-fx`) do not include host headers: they read the
same colours from the ImGui style (`ImGuiCol_*`) at draw time, so they follow the theme too.

## Fonts and icons

- **Inter 4.1** Regular and SemiBold (SIL OFL 1.1) for all text; the type scale is in
  `src/ui/fonts.hpp` (body 15, caption 11.5, title 16, readout 24, all scaled).
- **Lucide 1.84.0** icons (ISC; the Feather-derived icons MIT), merged into both weights, so
  `icons::kPlay` etc. draw inline with text. Only the icons in `assets/fonts/icons.txt` are
  bundled; `tools/subset_icons.py` rebuilds the subset and `src/ui/icons.hpp`.
- A system sans-serif (Noto, DejaVu or Liberation) is merged last for scripts Inter lacks.
- **Digits are tabular.** Inter's own digits differ in width ("1" is about two thirds of "4") and
  ImGui applies no OpenType features, so `fonts.cpp` takes `0`-`9` from a second source of the
  same font with one advance for all (`GlyphMinAdvanceX`, the widest digit of each weight).
- The fonts are compiled into the binary (`cmake/embed_file.cmake`); their licences are in
  `assets/fonts/` and are installed with the documentation. Sources and checksums:
  [assets/fonts/README.md](../assets/fonts/README.md).

## The kit (`src/ui/kit.hpp`)

| Widget | Use |
|---|---|
| `icon_button` | square icon with tooltip; `active` paints it with the accent (toggles) |
| `button` | text button that elides its label to the room it has |
| `toggle_pill`, `pill` | rounded on/off toggle; read-only status badge |
| `segmented` | mutually exclusive choices; a drop-down when the row does not fit |
| `adaptive_tabs` | tabs that never hide: labels, then icons, then a drop-down |
| `begin_card` / `end_card`, `caption`, `title` | grouped content with a caption; text hierarchy |
| `fader` | vertical fader with a cap; 0 dB at three quarters of the travel |
| `widgets::knob`, `widgets::level_meter` (`src/ui/widgets.hpp`) | arc knob (bipolar ranges fill from the centre), label elided to its cell; gradient meter |
| `same_line_or_wrap`, `elide`, `text_fit` | layout helpers behind the overflow rule |
| `readout`, `readout_width` | a changing value in a slot sized from a sample ("000.0.000"): nothing beside it moves. Use it for any live number with something after it on the row |
| `snap_control` | grid snap: a magnet toggle that remembers its step, and the step drop-down |
| `zoom_buttons` | zoom out / zoom in icon buttons (x 1.25, clamped) |
| `routing::output_combo`, `routing::send_row` (`src/ui/panels/routing_controls.hpp`) | a track's output and one send (on / off, pre / post, level with value menu and MIDI learn); shared by the Mixer and the Inspector |

## The main window (stage 2)

What the mockup (`ui-study/mockups/main-window.html`, Graphite and Daylight) asked for, as built:

- **Transport** (`panels/transport_bar.cpp`): one row, in a dock node without a tab bar (no
  triangle). Undo / redo; stop, play, record; one
  readout block for position (bar . beat . tick), tempo (drag, double-click to type, right-click
  for the value menu) and metre; loop, metronome, count-in, punch and automation recording as icons
  with tooltips; the *Clip: name* pill while the Piano Roll plays one clip alone; the audio state
  (dot, kHz, block size) and the DSP load (bar, %) as two chips, XRuns lit in red on the load chip,
  backend, XRuns and frame rate in their tooltip. The second status row is gone. A lost-frames chip
  appears after a take that dropped frames. Its dock node keeps the height of the row (also for
  layouts saved before, and after a UI-scale change).
- **Panel chrome** (`panel_host.cpp`, `theme.cpp`): tabs only, as in rule 5.
- **Track headers** (`panels/timeline_view.cpp`): name, an icon for the kind of track with its
  instrument (or input, or first effect), the number of effects and the routing, and a small level
  meter (drawn only for rows in view). R A M S are smaller and quiet: shown while the row is hovered
  or when on; a dot on A marks automation folded away.
- **Mixer strips** (`panels/mixer_view.cpp`): cards; the instrument and inserts as a compact list
  with a + line; the output as a small combo, the sends behind a pill; one pan knob; the fader with
  its cap beside gradient meters; the level in a fixed slot; M / S pills. The track shown in the
  Inspector has an accent edge. A strip is never shorter than its contents: the panel scrolls.
- **Effect power buttons** (`routing::power_button`, shared like the sends): each effect line in a
  Mixer strip (left) and each row of the Inspector's effects list (right) has a power button, apart
  from the area that selects the device. On: a green mark; bypassed: dim mark and name, *Bypassed*
  first on the Inspector row. One click is one `set_device_bypass` step (MCP `plugin_set_bypass`,
  CLI `bypass`). Frozen tracks show it disabled, with the reason. Instruments have none.
- **Inspector** (`panels/device_panel.cpp`, the former Device Rack; id `device`): the selected
  track's instrument, effects (+ *Add effect*), routing (output, sends) and the clip selected on the
  Timeline, then the selected device as before (plugin chooser, presets, sidechain, editor and
  plugin window buttons, knobs with value menu and MIDI learn, drum pads, Open Sampler / Player),
  then the keyboard strip. It follows the track selected on the Timeline.
- **Browser** (`panels/browser_panel.cpp`): a search field with a magnifier that names its
  source, and filter chips (Samples, Plugins, Presets, My presets, Instruments) that wrap.
- **Timeline and Piano Roll toolbars**: kit controls (snap, loop toggle, zoom buttons, icons for
  new clip, add / delete note, quantize, glide, help). The Piano Roll's *Song / Clip* switch stays
  first.
- **Empty song**: until the song has a clip, a card over the lanes offers *New MIDI clip*,
  *Instrument track*, *Audio track*, *Open a project...* and *Open the demo song* (the File menu's
  own actions); a short Timeline shows the buttons alone.

### Responsive rules

- **Default layout by size class** (`layout_rules.hpp`, applied when the layout is built: first
  start or *View → Reset layout*; resizing later keeps the arrangement). Design pixels = window
  pixels / UI scale.
  - *Wide* (>= 1300, e.g. 1920 × 1080 at 100 or 125 %): Browser left (17 %), Inspector right (25 % of the rest), Timeline with the
    Piano Roll and the audio editors as tabs in the centre, Mixer and Loudness under them (40 %).
  - *Narrow* (760-1300, e.g. 1280 x 800 at 100 or 125 %, 1920 x 1080 at 150 %): no Browser column; the Browser is a tab beside
    the Inspector.
  - *Compact* (< 760, e.g. 1024 x 700 at 150 %): Timeline (and its tabs) on top; Mixer, Loudness,
    Inspector and Browser as tabs under it (40 %), the Mixer in front.
- **Transport** folds by priority instead of wrapping: count-in / punch / automation into the ⋮
  menu, the two chips into one, undo / redo to the Edit menu, loop and metronome into the menu, the
  status into the menu, the clip name to "Clip" (`TransportBar::folded()`).
- **Timeline**: a short Timeline gets slimmer ruler strips; the empty-song card shows short labels
  on one row (the demo song stays in *File → Demo Songs*).
- **Inspector**: in a short panel the on-screen keys give way to the scrolling body; the row with
  target, octave and panic stays.
- **Mixer**: strips take the panel's height. What does not fit folds into the ⋯ menu on the strip's
  name row, in this order: the device list, output and sends, the pan knob, the recording block of
  Audio tracks; the shortest strips put the dB value between M and S. The name, the fader with its
  value and M / S always show (`tests/ui/test_main_window_ui.cpp` checks it at three scales down to
  a 150-design-pixel panel). Only a Mixer under about 110 design pixels (contents) has to scroll.
  When not every strip fits across, the strips share the width so the last visible one is whole.
- **Track headers** take about a third of a narrow Timeline (170-222 design px); a quiet header
  gives the name the room of its hidden buttons.
- **Browser**: chips wrap; the search hint shortens ("Search", then the magnifier alone, the full
  hint in its tooltip) and the field takes its own row in a narrow column. **Toolbars** wrap with `kit::same_line_or_wrap` as before.

### Where every control went

No function was removed. What moved, from where to where:

| Control | Stage 1 | Stage 2 |
|---|---|---|
| Play, stop, record | Transport, first | Transport, second group |
| Undo, redo | Transport, end of the row | Transport, first group; very narrow windows: Edit menu, `Ctrl+Z` / `Ctrl+Y` |
| Count-in | Transport text toggle *Count* | Transport icon (timer); narrow: ⋮ menu |
| Punch | Transport text toggle *Punch* | Transport icon (arrow to a line); narrow: ⋮ menu |
| Automation recording | Transport text toggle *Auto / Auto: Write / Auto: Touch* | Transport icon (curve; red = Write, amber = Touch, the mode in the tooltip); narrow: ⋮ menu with the three modes |
| Loop, metronome | Transport icons | the same, after the readout block; very narrow: ⋮ menu |
| BPM | drag field with the label *BPM* | tempo cell of the readout block (drag, double-click to type, right-click menu) |
| Position, time signature | readouts on the row | cells of the readout block |
| CPU, XRuns, UI FPS, audio backend | second status row | audio chip and load chip (XRuns lit in red); all of it in the chips' tooltip; narrow: one chip; very narrow: ⋮ menu |
| *Rec lost N frames* | red text | red chip with the same tooltip |
| *Clip: name* | pill | the same pill ("Clip" when very narrow) |
| Window menu (▾) of a dock node | tab bar | removed; the View menu lists every panel; a tab bar too narrow for its tabs scrolls |
| Close (✕) of a dock node | tab bar, always | a tab's close button while hovered; panel menu → *Hide panel*; View menu |
| Float / dock | panel menu ⋯ | pop-out button on hover, and the panel menu |
| Panel menu ⋯ | always visible | on hover |
| Track R, A, M, S | always visible, 22 px | on hover or when on, 18 px, same clicks and tooltips |
| Track subtitle | "Instrument Track" | the device line (instrument / input / effect, FX count, routing) |
| Mixer instrument and *+ FX 1* buttons | full-width buttons | device list lines and a + line |
| Mixer *Out: Master* combo | combo | "→ Master" small combo |
| Mixer send rows (S1, Pst, level) | on every strip | the sends pill opens the same controls; also Inspector → Routing |
| Mixer pan label | "Pan" under the knob | the knob alone; "Pan" and its value on hover |
| Mixer M, S | buttons beside the pan knob | pills under the fader (in a short Mixer: M, the value, S on one row) |
| Mixer device list, output, sends, pan, recording block | always in the strip | in the strip when it is tall enough, otherwise in the strip's ⋯ menu (devices, sends and routing also in the Inspector) |
| Device Rack | panel at the bottom right | Inspector, right column (same panel id, same View menu entry) |
| Rack *Inst / FX 1-4* selector | toolbar | the same selector above the device in the Inspector (any slot, also an empty one); the Instrument and Effects rows (+ *Add effect*); the mixer's device lines |
| Live MIDI target, *Oct -*, *Oct +*, *Panic* | text row with small buttons | one row: target, ‹ C4 ›, panic icon; the keys under it (note names only where they fit, all of them in the keys' tooltips) |
| Browser tabs | tabs, icons or a drop-down | filter chips |
| Timeline *+ MIDI Clip* | text button | icon (page with a +) |
| Timeline and Piano Roll *Snap* | combo | magnet toggle and step drop-down |
| Timeline *Loop* | checkbox | icon toggle |
| Timeline and Piano Roll *Zoom* | slider | zoom-out / zoom-in buttons (`Ctrl`+wheel unchanged) |
| Piano Roll *+ Note*, *Del Note*, *Quantize*, *Glide*, *(?)* | text buttons | icons with the same tooltips and shortcuts |
| Piano Roll | panel beside the Timeline | a tab beside the Timeline in the default layout (double-clicking a clip brings it forward) |

Nothing new is persisted: the arrangement lives in `imgui.ini` as before, so no `settings_set`
path was added. No user action was added either: the new buttons call existing ones (track and clip
creation, *Open*, the demo songs), which MCP and the CLI already reach.

### Window and layouts

The window reopens at its size and state, and arrangements can be kept under names
([UI_WINDOWING.md](UI_WINDOWING.md#layouts) has the behaviour and the file format). The interface
(`src/ui/layouts.cpp`):

- **View → Layouts:** the saved layouts by name (elided at 20 font sizes, the whole name and the
  date in the tooltip; the one loaded or saved last is ticked), *Save current layout as...*,
  *Manage layouts...*, *Reset to the default layout*, and a dimmed line when files could not be read
  (the reasons in its tooltip). *View → Reset layout* stays where it was.
- **Save layout** (modal): a short explanation, the name field (focused; Enter saves a new name),
  one message line under it that follows the typing: the limits and the count when empty, the reason
  in the danger colour when the name cannot be used, a warning when it exists (the button then reads
  *Replace*; Enter never replaces), the limit of 50 when reached. *Cancel* or Escape closes.
- **Manage layouts** (modal, fixed size within the window): a scrolling list (name, date at the
  right when there is room; the current one in the accent colour; double-click loads), then the
  selected layout's line (date and window size) and its actions *Load*, *Update...*, *Rename...*,
  *Delete...* as kit buttons that wrap. *Update* and *Delete* turn the action line into a question
  with the answer buttons (warning / danger colour); *Rename* into a field with its own message line.
  Escape steps back out of a question, then closes. The bottom row: *Save current as...* and *Close*.
- Dialog widths are font sizes (26 and 30) bounded by the window; heights are bounded by it too, so
  at 1024 × 700 / 150 % they shrink and the list scrolls instead of anything running off.
- Both dialogs and the menu use theme tokens only (text, text_dim, danger, warning, accent).
- The menu lists as many layouts as fit in about 60 % of the window; the rest are behind
  *N more...*, which opens *Manage layouts* (a menu does not scroll).
- At start every panel appears at once; the first frames draw them without taking focus, so the tab
  saved in front of each dock node stays in front (before, the Inspector, submitted last, came to
  the front at every start). Loading a layout clears the focus for the same reason.

Checked on 2026-12-02 in screenshots (offscreen, both themes, 1920 × 1080, 1280 × 800 and
1024 × 700 at 100, 125 and 150 %, each looked at in contact sheets, the tightest one at full size):
the menu with five layouts and an unreadable file, the Save dialog with a 64-character name that
exists (the warning wraps, the field shows the whole name), the Manage dialog, and a layout saved at
1024 × 700 / 150 % loaded at every size. Nothing ran off. A *wide* layout (three columns, saved at
1920 × 1080 / 100 %) loaded at 1024 × 700 / 150 % keeps its proportions, which leaves the Inspector a
212-pixel column whose rows are cut by about 22 pixels: the same as shrinking that window by hand.
*Reset layout* gives the compact arrangement.

## The first-party editors (stage 3)

### The editor frame (`panels/editor_frame.cpp`)

One header for every device, drawn by the Inspector and by an editor's own window
(`PluginEditors`). Left to right: the kind icon and the name (*Bypassed* pill when off); ‹ preset ›
with the preset in use (*Custom* when the values match no saved preset) and a favourite star; A / B;
randomise, bypass and ⋯ right-aligned. Below `EditorFrame::one_row_width()` it takes two rows: name,
A / B and the three icons, then the preset browser across the whole width.

| Control | Does | Project change | MCP | CLI | Setting |
|---|---|---|---|---|---|
| ‹ › | previous / next preset (factory, then user presets) after the one in use | one undo step | `plugin_load_preset` `step` | `preset-step next/prev` | |
| preset name | the list: favourites, factory, *My presets*; save, delete | one undo step | `plugin_list_presets` (`current`, `favorite`), `plugin_load_preset`, `plugin_save_preset` | `load-preset`, `presets` | |
| star | favourite preset | no | `settings_set favorite_presets` | `favorite` | `favorite_presets` |
| A / B | switch setting; the first switch copies A; ⋯ → *Copy A to B* | one undo step, saved (`compare` in the device) | `plugin_compare` | `compare` | |
| randomise | every randomisable parameter moves up to the amount | one undo step | `plugin_randomize` (`amount`, `seed`) | `randomize` | `randomize_amount` |
| bypass | an effect insert is skipped on the audio thread (no CPU, no latency) | one undo step, saved (`bypassed`) | `plugin_set_bypass` | `bypass` | |
| ⋯ | save / delete preset, copy A ↔ B, randomise amount, own window / back | as above | `plugin_open_editor` | `open-editor` | |

The functions behind these are shared by the frame and the MCP tools (`audio/device_editing.hpp`).
Randomise leaves alone MIDI-controller stand-ins, pad sample settings, on / off switches (a parameter
whose value at 0 and 1 reads *Off* / *On*), triggers (a meter's Reset) and output levels (makeup,
output and master gain, *Volume*, a drum voice's *Level*). Undo of randomise, a preset or an A/B
switch on a third-party plugin restores its earlier values: the graph remembers a plugin parameter's
own value when the project first sets it. A bypassed insert is reset on the audio thread when it is
turned back on (CLAP: the plugin's `reset()`; VST3: held notes only, no processor reset; the
out-of-process sandbox host: nothing). The preset in use is found
by comparing values: factory presets through a fresh instance of the device, user presets without a
plugin state through their file (cached by modification time).

### The Inspector's device body

- **First-party editors with a display** (Bus Compressor, Limiter, Equalizer, Voice, the analyzers) are
  drawn in place. The compressor and the limiter size themselves from the width; the others get a height from the width
  (1.3 × the width, 420-680 design px). *Open in its own window* (⋯) shows it in a window instead;
  the Inspector then says so and offers *Back to the Inspector*.
- **Other devices** (the Multi-Wave synth, the drum machine, reverb, delay, chorus, third-party
  plugins) get one card per parameter group, in the order the groups first appear (a group declared
  in two runs is one card), 3 → 2 → 1 columns. Cards whose group has a picture draw it on top: an
  oscillator's waveform, a filter's curve (synth), an envelope (ADSR), the reverb's tail, the delay's
  echoes (left / right for ping-pong), the chorus sweep.
- Clicking a device line in the Inspector or the Mixer scrolls the Inspector to the device.
- The drum pads show the whole pad name on two lines; Load, Clear and Audition are icon buttons.

### The Bus Compressor's editor (`baccan-fx/src/compressor_ui.cpp`)

The device is a hard-knee peak compressor followed by an optional soft limiter (tanh) and a parallel
mix; the soft limiter is not a brickwall (no ceiling, no look-ahead, no latency). The editor tells
the two stages apart everywhere:

- **History** (5 s, newest at the right, one column per pixel taking the maximum of its slices so
  short peaks stay), in two lanes that never cover each other: on top the gain reduction with its
  own 0..-24 dB scale (red: the compressor, violet under it: the soft limiter); below, the levels:
  input as a grey area, output as a continuous amber line, the sidechain key's level as a teal line
  when a key drives the detector, the threshold dashed. The dB scales sit in a gutter at the right,
  the threshold's value highlighted there. Bypassed, the history is dimmed and says so; the meters
  and `analyzer_read` show no activity and `bypassed: true`.
- **Transfer curve** (-60 to +6 dBFS both ways): what leaves the processor (makeup, soft limiter and
  mix included, amber) and the compressor alone (dashed); a dot at the detector's level now (teal with
  a key, the caption says *KEY*). Drag the knee for the threshold, the ring for the ratio.
- **Meters** IN, GR, LIM, OUT with held peaks and their values; the deepest compressor and limiter
  reductions since *Reset max*.
- **Readings:** output peak, true peak (4× oversampled), momentary and short-term loudness, each in
  a slot of fixed width.
- Controls: threshold, ratio, attack, release, makeup, mix, the soft-limiter switch, the detector
  mark (*own input* / *sidechain key*), *Reset max*.

Layout: in a window the controls come first and the cards fill the height (three columns from 860
design px, two from 460, else one); in the Inspector the cards come first, sized from the width
(history, then the curve beside the meters from 300 px), then the controls.

Telemetry: `baccan_fx/dynamics_telemetry.hpp`. The audio thread folds every 2.5 ms into a slice
(peaks of input, detector, pre-limiter, wet, output; deepest gain change; envelope; keyed and
limiter flags) and publishes it in a wait-free ring of 4096 slices (no allocation, no lock); the
output goes on a `SignalTap`. The UI thread (`DynamicsAnalyzer`, pumped every frame even with the
editor closed) turns them into the meters, holds, maxima and loudness (`core::LoudnessMeter`).
The audio path is untouched: `tests/audio/test_compressor_telemetry.cpp` compares it bit for bit
with the previous processor. MCP `analyzer_read` and `baccan_ctl.py readings` give the same values.

The output's loudness and true peak cost K-weighting and 4× oversampling per sample, so they are
measured only while the editor is drawn (and for about four seconds of pumps after) or MCP reads the
device, never in digital silence, and the true peak only in 64-sample blocks above -12 dBFS. The
meters, holds and deepest reductions come from the slices and are always exact.

### The Limiter's editor (`baccan-fx/src/limiter_ui.cpp`)

The device is a look-ahead true-peak brickwall limiter (`baccan_fx/limiter.hpp`). One glance must
show what it is doing and how; the same colours mean the same thing in every card: grey the input
after the Input Gain, amber the output, **blue the ceiling**, red the gain reduction and what was
removed.

- **History** (5 s, one column per pixel, the maximum of its slices): the reduction in its own lane
  from the top (0..-18 dB), the levels below (+12..-36 dB): input true peak as a grey area, output
  true peak as an amber line, the ceiling as a solid blue line with its value highlighted in the
  gutter. The line can be dragged (0.1 dB steps, -12..0); hovering it says so. A slice whose output
  passed the ceiling by more than the tolerance would get a red mark on top (never expected).
- **Close-up** (10-24 ms: five times the look-ahead): a picture of the deepest reduction of the last
  80 ms, the peak at 35 % from the left, frame by frame from `LimiterCloseUpTap`: the input wave
  (grey line), the output wave (amber), the ceiling at ± its level (blue), the part removed shaded
  red column by column, and a gain lane on top (reduction from the top, scale rounded to 6 dB) with
  a blue bar the length of the look-ahead before the peak: the gain is down before the peak
  arrives. The channel with the louder input in the picture is shown. A new picture at most every
  120 ms (readable, not flickering); silence keeps the last one (*held: the last peak*), new audio
  says *live*. Hover reads time, input, output and gain at the pointer.
- **Meters** IN (true peak), GR (with a red tick at the deepest since *Reset max*), OUT (true peak,
  the ceiling as a blue mark across the bar), their held values, *Max GR*, and the **over lamp**:
  dark and reading *no over* while the output's true peak stays within 0.1 dB of the ceiling, red
  *OVER* for three seconds after one, *over (since reset)* in red text afterwards.
- **Readings:** reduction now and deepest, the latency (ms and samples), the output's highest true
  peak, momentary and short-term loudness, each in a slot of fixed width.
- Controls: Input Gain, Ceiling, Release, Auto release, Look-ahead (its tooltip gives the latency),
  Stereo Link, *Reset max*.

Layout as the compressor's: in a window the controls come first and the cards fill the height
(history | close-up | meters from 860 design px; history over close-up | meters from 460; else the
three stacked); in the Inspector the cards come first, sized from the width, then the controls.

Telemetry: `baccan_fx/limiter_telemetry.hpp`, a sibling of the compressor's (which is unchanged).
Every 2.5 ms slice holds the input and output sample and true peaks (the output's measured on the
audio thread with two more 4x detectors, so the over lamp and the maxima are exact also with the
editor closed), the deepest gain, the ceiling and the safety-stage count; the close-up tap keeps the
last 16384 frames (input, output, gain per channel); the output goes on a `SignalTap` for the
loudness, measured only while someone looks, as for the compressor.

The close-up keeps a picture of the biggest peak it caught for up to two seconds while smaller ones
pass (drums: the kick, not the hi-hat after it), then follows the newest.

Frame cost (same method as stage 3 below, 1600 × 972, playing, UI CPU per loop, median of 3 runs;
load average 10-13 on 24 threads). The compressor's editor, whose code and telemetry did not change,
before (`e65b29d`) and after, in three alternating rounds: 1.66 → 1.90 ms, 2.96 → 3.55 ms (load
peaked), and with the order reversed 2.97 → 2.22 ms: the differences are the machine's noise. The
limiter's editor in the Inspector while playing (drums through the limiter at +9 dB): 2.94 ms
[1.78-3.41]; idle 0.45 ms, the same as the compressor.

### Performance (stage 3)

Same method as stage 0 (frame shim, Vulkan on the Radeon 890M, offscreen, 1600 × 972, focus forced),
a small project (drums into the Bus Compressor, keys through four effects, a keyed bass). The shim
clicks the compressor's line in the Mixer's Drums strip, which selects it in the Inspector in both
builds (checked with a screenshot of each, OpenGL, same script: before shows the knob grid, after the
designed editor). Before = `main` at `3968a25`, after = this branch. Median of 3 alternating runs
[range], UI CPU per loop; load average 10-13 on 24 threads.

| Phase | Before: UI CPU per loop | After | Before: UI-thread load | After |
|---|---|---|---|---|
| Idle, stopped, editor shown | 0.37 ms [0.31-0.67] | 0.40 ms [0.34-0.66] | 1.1 % | 1.2 % |
| Playing (60 fps) | 1.09 ms [1.02-2.12] | 1.68 ms [1.44-2.07] | 6.5 % | 10.2 % |

Idle frames are skipped in both (the editor asks for nothing while the sound is stopped). The
figures published here earlier were measured without the compressor selected (the Inspector showed
the synth) and are withdrawn.

### Scripted runs

`BACCAN_INSPECT=<track>:<slot>` shows that slot in the Inspector (scrolled to it),
`BACCAN_OPEN_EDITOR=<track>:<slot>` opens a first-party editor in its own window,
`BACCAN_PIANO_ROLL=<track>:<clip>` opens a MIDI clip in the Piano Roll and
`BACCAN_PLAY=1` starts playback, a few frames after the start. They exist for screenshots and
measurements with signal. [tools/take_screenshots.py](../tools/take_screenshots.py) uses them to
take the README and website screenshots from the demo song, offscreen and without sound.

## Checking for overflow

Scripted runs can list every window whose content is cut off:

    BACCAN_CHECK_OVERFLOW=1 baccan-studio --frames=40 --screenshot=out.bmp

prints `baccan: overflow: "<window>" by X x Y px` for each and a total. It flags content past a
window's right edge without a horizontal scrollbar, or past its bottom when it cannot scroll. It
does not see custom drawing that ignores the layout, so screenshots are still needed.

The check is not enough on its own: a custom-drawn canvas can be squeezed to nothing without any
window reporting it. Stage 2 was checked with the screenshots as well: `BACCAN_WINDOW_SIZE=WxH`
gives the window an exact size for such runs.

On 2026-12-01 the stage-2 default layout was checked in both themes at 1920 × 1080, 1280 × 800
and 1024 × 700, each at 100, 125 and 150 % (18 screenshots, each looked at), plus the Piano Roll in
front and the empty song at the smaller sizes: the Transport on one row, whole track names, whole
mixer strips with name, fader, value and M / S, the Piano Roll grid with notes (about six rows at
1024 × 700 / 125-150 %). What still scrolls instead of showing everything: the Inspector's body
(it is a list) and the Timeline's rows. A layout saved by
stage 1 still opens as it was (with the Transport one row tall); at 1024 × 700 / 150 % its
183-pixel Loudness column still cuts the readings, and its narrow Piano Roll wraps its toolbar over
the grid: *View → Reset layout* gives the new arrangement.

## Performance (stage 0)

Measured with the study's method (`docs/ui-study/measure`, Vulkan on the Radeon 890M, the
56-track stress project, window about 1600 × 970, the same input script for every build). Other
builds kept the machine busy (load average 5 to 23 on 24 threads) and the numbers move with it, so
each build was measured three times at different moments; the table gives the range of the
3-run medians. UI CPU per frame for the drags, UI-thread load for idle and playing.

| Scenario | Before (main `69b6f55`) | Stages 0 + 1 (this branch) |
|---|---|---|
| Idle, stopped, focused | 10.6–18.0 % of a core (3.6–6.0 ms per frame) | 0.9–1.6 % (0.3–0.5 ms per loop) |
| Playing (60 fps) | 10.2–18.8 % (1.7–3.1 ms) | 4.8–9.1 % (0.8–1.5 ms) |
| Dragging a clip | 4.3–9.4 ms | 0.6–1.7 ms |
| Dragging a pan knob | 1.7–9.7 ms | 0.4–0.9 ms |
| Hover, scrubbing the ruler | 0.9–2.0 ms | 0.3–0.6 ms |

Not improved: the p99 frame time while playing (about 4–20 ms in both builds, offscreen) and the
p99 during drags (about 10–18 ms, the 50 ms graph sync). GPU time was not measured.

What changed: the Master analysis (its spectrum tail moved 4096 samples per sample) is now
O(1) per sample and runs on its own thread; a drag no longer copies the whole project per mouse
move and re-syncs the audio graph at most every 50 ms; idle frames that would not change are not
built or presented; mixer strips out of view are not drawn; Vulkan buffers grow in 1 MiB steps.

## Performance (stage 2)

Same method and stress project as stage 0 (Vulkan, Radeon 890M, offscreen). Both builds ran from
the same saved layout (the stage-1 default at 1600 × 972, so the panels sit in the same places),
with the drags aimed at the same targets in each build's widgets (a Drums clip, the Drums pan
knob, the ruler). Median of 3 runs [range], UI CPU per frame; load average 11-16 on 24 threads.

In that project the stage-1 Device Rack showed "No track selected" (its default track did not
exist), while the Inspector shows the first track, a drum machine with its pads and knobs: the
first two columns compare unequal screens. The last two hide that panel in both builds (runs
alternated between the builds), which compares the rest of the main window.

| Scenario | Stages 0 + 1 | Stage 2 | Stages 0 + 1, rack hidden | Stage 2, Inspector hidden |
|---|---|---|---|---|
| Idle, stopped, focused | 1.11 ms [0.96-1.30] | 1.25 ms [1.06-1.48] | 1.07 ms [0.76-1.26] | 0.76 ms [0.54-1.10] |
| Playing (60 fps) | 2.61 ms [2.42-2.98] | 3.42 ms [3.29-3.46] | 2.77 ms [2.33-2.92] | 2.28 ms [2.07-2.36] |
| Hover over the Timeline | 0.68 ms [0.50-0.70] | 1.23 ms [0.83-1.32] | 0.71 ms [0.58-0.79] | 0.59 ms [0.46-0.62] |
| Dragging a clip | 4.66 ms [2.51-5.04] | 4.27 ms [3.84-4.58] | 1.51 ms [1.23-3.14] | 1.32 ms [0.72-1.33] |
| Dragging a pan knob | 2.39 ms [1.73-2.81] | 3.21 ms [2.79-4.95] | 0.83 ms [0.80-2.66] | 0.52 ms [0.50-1.13] |
| Scrubbing the ruler | 0.89 ms [0.56-0.99] | 0.93 ms [0.92-1.07] | 0.45 ms [0.38-0.49] | 0.38 ms [0.36-0.70] |

With the same panels on screen stage 2 costs the same or less (track headers draw only the rows in
view, the mixer cards draw fewer widgets). A large device in the Inspector costs about as much as
it did in the Device Rack; what is new is that the Inspector shows a track from the start. The
drag numbers of the two pairs come from different machine loads and are not comparable across
pairs. GPU time was not measured.

## Known limits

- Layouts saved before stage 2 are kept (only the Transport's height is adjusted); the new
  arrangement comes with *View → Reset layout*.
- With the window menu gone, the tabs of a crowded dock node are reached with the tab bar's scroll
  arrows or the View menu.
- At 1024 × 700 and 150 % the Inspector (a tab under the Timeline) shows about two lines of its
  body at a time and scrolls; the Piano Roll shows about six note rows.
- Mixer strips with folded sections elide a long name to make room for their ⋯ button.
- The XRuns part of the load chip appears the first time there is an XRun, which moves the two
  chips once (their numbers then keep their place).
- The Transport's dock node keeps the height of its row: dragging its splitter has no lasting
  effect while the Transport sits alone at the top.
- Combo boxes clip a preview longer than the box (ImGui's own behaviour), e.g. the renderer
  choice in Settings.
- `io.ConfigDpiScaleFonts` is off (the UI scale lives in `FontScaleDpi`): with monitors of
  different scale, a panel moved to the other monitor keeps its font size.
- In the window the loudness readings (panel and `baccan://master/loudness`) are up to ~33 ms old.
- Vulkan p99 frame spikes are not solved (buffers now grow in 1 MiB steps, p99 unchanged).

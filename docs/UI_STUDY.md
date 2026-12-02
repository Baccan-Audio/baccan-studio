# UI study: a better-looking, still fast Baccan Studio

> **Decisions taken after this study override it.** The maintainer chose to stay on Dear ImGui
> and redesign, with **two themes from the start**: Graphite (dark) and Daylight (light). The
> light theme is therefore part of stage 1, not of the optional stage 4 below. Nothing may
> overflow or be cut off outside its container, at any window size or UI scale. The panel
> Float / Detach button goes into a panel menu. The fonts are Inter 4.1 and Lucide 1.84.0. What
> was built is described in [UI_DESIGN.md](UI_DESIGN.md).
>
> Study only, dated 2026-11-30. Nothing in the application was changed.
>
> - Measurements use the release build of the main checkout (`build/release/baccan-studio`, RelWithDebInfo, 0.4.0-alpha, built 2026-11-30 17:51).
> - Images, mockups and the prototype are in [ui-study/](ui-study/).
> - Each claim is marked **measured**, **read in the code** or **researched**. Researched claims come from primary sources, linked in §4.

## Answer in brief

**Stay on Dear ImGui and redesign.** The evidence points one way.

- **Performance is not the limit.** The frames that are slow today are slow because of application logic, not ImGui. Dragging a clip spends 70 % of the frame copying the project and re-syncing the audio graph on every mouse move.
- **The look is not limited by ImGui either.** What makes the interface feel cluttered is design: text button rows, no icons, one font weight, no hierarchy, layouts that do not adapt to space. All of it can be fixed in ImGui. A scratch restyle of the mixer and of the synth editor, built with the same ImGui version, costs an extra 0.3–0.4 ms of CPU per frame.
- **No alternative wins.** Every candidate that passes the hard constraints means rewriting about 21,000 lines of UI code. Several also lack built-in docking, or add a second runtime and a binding layer. None of them is visibly faster.

Do the redesign in stages (§6), starting with the quick wins in §3.4.

---

## 1. Baseline (measured)

### Method

Everything ran headless, with no window on the desktop and no sound:

- SDL offscreen video driver;
- integrated Radeon 890M for both renderers (Vulkan via RADV; OpenGL via radeonsi, after forcing the Mesa EGL vendor);
- audio on Baccan's internal clock (no JACK);
- a fresh `--config-dir`, so neither the user's settings nor their plugins were touched.

A small `LD_PRELOAD` shim, [ui-study/measure/frameshim.c](ui-study/measure/frameshim.c), interposes `SDL_PollEvent` and `SDL_WaitEventTimeout`. It does four things:

- times every frame on the UI thread (CPU time and wall time);
- injects scripted input: Space to play, mouse drags, hover;
- optionally samples main-thread stacks every 1 ms of CPU;
- forces keyboard focus on or off.

A runner samples RSS and PSS. The stress project, made with [ui-study/measure/make_large.py](ui-study/measure/make_large.py), is the Scrapyard Orbit demo ×8 and 4× longer:

- 56 tracks: 48 synth or drum tracks and 8 audio tracks;
- 2 aux tracks, 864 clips, 69,728 notes;
- automation, sends and inserts.

The window was the default 1600×972. Power saving (M15) was on, as it is by default. Other agents were building at the same time, with a load average of 9.5–16 on 24 threads. Each figure below is the median of 3 runs; the range is in brackets.

| Scenario, large project | Vulkan: UI-thread CPU per frame | Vulkan: UI-thread load | OpenGL: UI CPU per frame | OpenGL: UI load |
|---|---|---|---|---|
| Idle, stopped, focused (30 fps) | 3.1 ms [2.7–3.8] | 9.3 % of a core | 3.3 ms [2.3–3.5] | 9.9 % |
| Idle, window in background (10 fps, 1 run) | 5.6 ms | 5.6 % | — | — |
| Playing (60 fps) | 2.6 ms [2.3–3.0] | 15.7 % | 2.8 ms [2.2–3.2] | 17.0 % |
| Hover, mouse moving (unthrottled) | 0.72 ms [0.70–1.22] | — | 0.66 ms | — |
| Scrubbing the playhead in the ruler | 0.98 ms [0.94–1.16] | — | 0.81 ms | — |
| Dragging a pan knob | 3.9 ms [2.4–4.9] | — | 2.8 ms [2.8–10.8] | — |
| **Dragging a clip** | **6.8 ms [5.8–7.5]** | — | **6.8 ms [5.0–6.9]** | — |
| p99 of frame wall time, throttled phases | ≈ 15 ms | — | ≈ 4.5 ms | — |

What the per-frame costs mean at a given refresh rate:

- **Clip drag, 6.8 ms:** 41 % of a core at 60 Hz, 82 % at 120 Hz. At 144 Hz the budget is 6.9 ms, so the drag is already at the limit.
- **Hover, 0.7 ms:** under 10 % of a core even at 144 Hz.
- **Why idle frames cost more than hover frames:** the CPU clocks down and caches go cold between frames 33 ms apart. The load column is the honest number for idle.

**Not measured:**

- GPU time and compositor present cost (offscreen has no vsync);
- real 4K frame buffers (offscreen keeps the creation-time surface when resized);
- the X11 / XWayland path with plugin editors open.

| Other figures | Large project | Small project (6-track demo) |
|---|---|---|
| Time from exec to first frame (the project is loaded before it) | 0.41–0.92 s (Vulkan), 0.53–0.65 s (GL); 1.02 s on the first, cold-cache run | 0.08–0.19 s |
| Time until the UI settles to its idle rate | First frame + 0.78 s in every run: the M15 750 ms activity window after start, so no loading continues after the first frame | Same |
| Memory | RSS 576 MiB, PSS 505 MiB (Vulkan); 594 / 515 MiB (GL) | RSS 116 MiB, PSS 45 MiB |
| Whole-process CPU, idle | 26 % | 11 % |
| Whole-process CPU, playing | 56–63 % | 25 % |

Most of the large project's memory and process CPU is not UI:

- the memory is audio clips, the project model and synth state;
- the CPU is 48 synth instances on the internal clock, and about 16 % stays even when stopped.

For comparison, measured: headless Chrome showing the static HTML mockup used **17 processes, 323 MiB PSS and 11 % of a core while idle**. That is the web stack before any audio-engine bridge. It is one run, under the same load, with Chrome only; WebKitGTK was not measured.

Two early OpenGL runs landed on the RTX 4070 Ti eGPU before the Mesa EGL vendor was forced. Their numbers were discarded and are not in this document.

### Where the UI time goes (measured, main-thread sampling, Vulkan, one run)

| Share of UI-thread CPU | Idle | Playing | Clip drag | Knob drag |
|---|---|---|---|---|
| `MixerView::draw`: no visibility test in `mixer_view.cpp`, 56 strips | **26 %** | 30 % | 9 % | 78 %¹ |
| `AudioEngine::pump_master_analysis`: loudness, true-peak and FFT on the UI thread | **15–21 %** | 16 % | 4 % | 4 % |
| Renderer: Vulkan submit and driver | 23 % | 24 % | 8 % | 9 % |
| `CommandBus::execute` → `AudioEngine::sync_from_project`: project copy, graph recompile, MIDI sort | 0 % | 0 % | **70 % / 45 %** | **66 % / 41 %** |
| ImGui library code: `NewFrame`, `Begin`/children, draw lists, text, `Render` | ≈ 35–40 % of self time | ≈ 40 % | ≈ 14 % | ≈ 17 % |
| `TimelineView::draw` with 69 k notes | 4 % | 4 % | 71 %² | 1 % |

¹ It includes the CommandBus work triggered from the strip.
² It includes the CommandBus work triggered by the drag.

**Reading:** ImGui itself costs about 1 ms per frame for this whole layout. The heavy frames come from:

- a full project sync on every mouse-move tick of a drag;
- drawing all mixer strips, including the invisible ones;
- metering DSP on the UI thread.

These costs would move with the code to any toolkit. They are fixable now (§3.4).

Two more findings, read in the code:

- **Vulkan spikes.** Vulkan shows 15 ms p99 spikes that OpenGL does not. `CreateOrResizeBuffer` appears in the idle profile, so vertex buffers are probably being reallocated.
- **Background frame rate works.** The 10 fps background rate works once focus is really lost. In offscreen mode SDL reports focus, so the shim had to force it off.

## 2. The interface today (critique)

Screenshots were taken from the running app, with the demo project and the sandboxed configuration.

| Main window (first impression) | View menu: every panel is a two-level submenu |
|---|---|
| ![main](ui-study/img/current-main.png) | ![view menu](ui-study/img/current-view-menu.png) |

| Device Rack: a "floating" window with a **Dock** text button | Equalizer editor |
|---|---|
| ![rack](ui-study/img/current-device-rack-synth.png) | ![eq](ui-study/img/current-eq.png) |

More screenshots:

- [Voice](ui-study/img/current-voice.png)
- [Spectrum](ui-study/img/current-spectrum.png)
- [Scope and Vectorscope](ui-study/img/current-scope-vectorscope.png)
- [Meter](ui-study/img/current-meter.png)
- [Sampler opened as a tab that hides the Timeline](ui-study/img/current-sampler-tab.png)
- [Audio Editor](ui-study/img/current-audio-editor.png)
- [Pitch Editor (Baccan Tune)](ui-study/img/current-pitch-editor.png)
- [Baccan Player, empty state](ui-study/img/current-player.png)
- [Drum Machine pads in the Device Rack](ui-study/img/current-drums.png)
- [Clip context menu](ui-study/img/current-clip-menu.png)
- [Settings](ui-study/img/current-settings.png)
- [UI scale 125 %, i.e. a 1280×800 logical laptop](ui-study/img/current-ui-scale-125.png). This configuration was reused from an earlier session, so the floating Device Rack and the Sampler tab are leftovers.

### What a newcomer meets first

The demo song opens in seven panels at once: Transport, Browser, Timeline, Piano Roll, Mixer, Loudness and Device Rack. There are about 60 text buttons on screen and every element has the same visual weight. Nothing says "press Play" or "this is your song". The Browser says "No .wav samples found". The Device Rack says "No track selected".

### Clutter

The UI code has 106 `ImGui::Button` and 21 `SmallButton` calls, against 114 menu items (read in the code). Most controls that sit idle on screen are text buttons:

- **Transport:** 11 equal buttons in a row (Play, Stop, Rec, Count, Punch, Click, Loop, Auto, Undo, Redo, Float). Status text sits on a second line.
- **Panel headers:** a **Float / Detach / Dock** text button on every panel (`panel_host.cpp:243`), plus a tooltip explaining the video driver.
- **Timeline toolbar:** `+ Inst`, `+ Audio`, `+ Aux`, `+ Group` (and `+ MIDI Clip` when a clip is selected).
- **Track headers:** R A M S on every track, always visible, and an "Instrument Track" subtitle that says nothing.
- **Mixer strips:** insert buttons with truncated names ("Baccan Multi-W..."), `+ FX 1`, an output combo, and `S1 Pst [-18]` / `S2 Pst [-6]` rows.
- **Plugin editors:** rows of segmented text buttons, for example Off / In / Out / Both, 6 / 12 / 18 / 30, 1k / 2k / 4k / 8k / 16k, L+R / Mid / Side / L / R.

### Inconsistency

The same kind of choice appears in several forms:

- a radio button: Device Rack's Inst / FX 1–4;
- a segmented row: analyzers;
- a combo: snap value;
- a checkbox: Snap, Loop.

Value controls also come in several forms: knobs (synth), flat progress-bar sliders (EQ, Voice, Meter), ImGui sliders with the value inside (mixer sends).

The same command can have different names, for example "Float" and "Detached (Independent Window)".

### Weak hierarchy

- There is one font, one size and one weight. Section titles are the same size as values.
- Panel titles, tabs and buttons share the same grey.
- The accent colour (amber) means "on", "selected", "slider value", "loop" and "playhead" at the same time.

### Layout that does not adapt

- **Fixed widths.** Strips are fixed at 136 px and labels are clipped by hand:
  - at 125 % scale you get "Instrument Trac", "Out: ...", "Baccan D...", "Integrat";
  - in the synth panel, knob labels overlap ("ResonanceEnv Amount").
- **Tabs that hide things.** Opening the Sampler adds a tab that covers the Timeline.
- **Floating windows.** Device Rack and plugin editors float over the work area instead of having a home.

### First-party plugin editors

The analyzers, EQ and Voice editors work well: good curves, drag handles, spectrum overlay. What they lack is identity and framing: no header, no preset browser, no bypass or A/B.

The instruments are uneven:

- **Multi-Wave synth:** uses the generic Device Rack panel, a list of knob rows with overlapping labels plus 13 text buttons for an on-screen keyboard. This is the "shabby" part.
- **Drum Machine:** the pads live in the Device Rack. They are a grid of text buttons with truncated names ("Ride Cy…", "High To…"), next to Load / Clear / Audition buttons and checkboxes.
- **Sampler and Player:** they have their own panels (`sampler_view.cpp`, `player_view.cpp`) with reasonable empty states ("Drop an audio file here…", "Pick a sound on the left"). They open as tabs in the Timeline's dock node and hide it. Their toolbars are rows of text buttons.

### Editors on audio

- **Audio Editor:** a clean waveform. Its toolbar has six text buttons and a selection row.
- **Pitch Editor:** the densest panel. Two toolbar rows hold about 20 text buttons, combos and toggles (Pitch / Time / Split, Free / Semitone / Scale, Fit, Follow, Inspector…). It also opens as a third tab over the Timeline.

## 3. Is Dear ImGui the limit?

### 3.1 Design or toolkit? (read in the code, verified in the prototype)

| Problem | Design or toolkit | How to fix it in ImGui |
|---|---|---|
| Text button rows, Float / Dock buttons | Design | Icon font, a panel ⋯ menu, tab drag-out, a pop-out icon shown on hover (prototype) |
| One flat font | Design | 1.92 dynamic fonts: two or three weights of one UI font, a tabular mono for numbers, an icon font merged in |
| No hierarchy | Design | Tokens for size, weight and colour; a section caption style; accent reserved for "active" |
| Generic widgets (knobs, faders, meters, segmented choices) | Design | Custom `ImDrawList` widgets (prototype: arc knob, fader with cap, gradient meter, animated segmented control, pills) |
| Layouts that do not adapt | Design | Compute layout from `GetContentRegionAvail()`: compact strips, reflowing editor cards (prototype at 1280 / 720 and 1100 / 600 px) |
| No animation | Design | Per-ID eased state in `ImGuiStorage`, or ImAnim (MIT). It must request frames only while moving (prototype flag `g_animating`) so M15 throttling still works |
| Soft shadows, blur, glass | Partly toolkit | No blur or shadow primitive in master. Stacked translucent rects (prototype) or a 9-slice pre-blurred texture are cheap. Real backdrop blur would need a custom shader pass in the renderer (doable: we own the Vulkan/GL backends) |
| Rich text, wrapping, CSS-style layout | Toolkit | ImGui has no box model. That is acceptable for a DAW, which is mostly canvases. A help or welcome page is the only place it would hurt |
| Detached OS windows under native Wayland | Toolkit (SDL3 backend) | Already documented: falls back to in-window floating. Every toolkit faces the same Wayland positioning rules |
| Accessibility / screen readers | Toolkit | ImGui has no accessibility tree. Neither do Visage, Vizia or most audio UIs. Qt and Slint are better here |

### 3.2 Prototype (measured)

[ui-study/prototype/proto.cpp](ui-study/prototype/proto.cpp) is a stand-alone program. It compiles the app's own ImGui 1.92.9b sources (read-only from `build/release/_deps`) with SDL3 and OpenGL 3, and renders offscreen on the Radeon 890M. Fonts are Lato and FontAwesome 4, both already installed on the system; they stand in for a chosen UI font and icon set.

| Mixer, today's style rebuilt from stock widgets | Mixer, restyled (same data) |
|---|---|
| ![proto-mixer-current-style](ui-study/img/proto-mixer-current-style.png) | ![proto-mixer-restyled](ui-study/img/proto-mixer-restyled.png) |

| Synth, today's generic panel | Synth editor, restyled |
|---|---|
| ![proto-synth-current-style](ui-study/img/proto-synth-current-style.png) | ![proto-synth-restyled](ui-study/img/proto-synth-restyled.png) |

Narrow widths and the panel menu that replaces Float / Detach / Dock:

- [mixer at 720 px](ui-study/img/proto-mixer-restyled-720px.png)
- [synth at 600 px](ui-study/img/proto-synth-restyled-600px.png)
- [⋯ panel menu](ui-study/img/proto-mixer-panel-menu.png)

| Scene (600 frames, the mouse moving to drive hover animations) | CPU per frame (median / p95) | Wall incl. `glFinish` | Vertices |
|---|---|---|---|
| Mixer, 8 strips, current style | 0.16 / 0.61 ms | 0.61 ms | 5.3 k |
| Mixer, 8 strips, restyled, 1280 px | 0.58 / 1.16 ms | 1.53 ms | 19.0 k |
| Mixer restyled, 720 px (compact strips) | 0.37 / 0.96 ms | 1.12 ms | 14.9 k |
| Synth, current generic panel | 0.06 / 0.13 ms | 0.36 ms | 4.2 k |
| Synth editor, restyled | 0.32 / 0.63 ms | 0.95 ms | 20.2 k |

A full restyle costs about 0.05 ms per visible mixer strip and well under 1 ms for an editor. That is affordable only if invisible strips are culled: today all 56 are drawn. Shadows and gradients add vertices, not passes; nothing here needs a new render pass.

### 3.3 Real limits, honestly

- **Accessibility.** This is the strongest argument against ImGui in the long run.
- **No built-in vector shapes beyond anti-aliased lines and polygons.** Stroked Béziers, gradients along paths and Lottie / Rive animations would need a vector library underneath (§4, hybrid).
- **Visual quality depends on discipline.** Every widget is code, so a design system must be enforced by a small widget layer, not left to each panel.

None of these blocks the redesign the maintainer asked for.

### 3.4 Quick wins that could ship now

| # | Change | Expected effect |
|---|---|---|
| 1 | Coalesce drag edits: preview locally during a drag, commit one `CommandBus` command on release. Or make `sync_from_project` incremental for clip moves and parameter changes. Today every mouse-move tick copies the project and recompiles the graph | Clip drag from ~6.8 ms toward <1.5 ms per frame; removes the 144 Hz problem; less allocation churn |
| 2 | Cull mixer strips outside the scroll view (`IsRectVisible`). Same check for timeline lanes and clips | About 26 % of idle UI time with 56 tracks |
| 3 | Move `pump_master_analysis` (true-peak, FFT, loudness) off the UI thread to a worker, or make it lighter; the UI only reads results | 15–21 % of idle UI time |
| 4 | When stopped and nothing changes (no input, no meter movement, no animation), skip rendering entirely instead of 30 fps | Idle UI load from ~9 % toward ~1 % |
| 5 | Investigate the Vulkan p99 spikes (`CreateOrResizeBuffer` in the idle profile) | Smoother frames on the default renderer |
| 6 | Replace the panel Float / Detach / Dock button with a ⋯ menu entry, tab drag-out and double-click on the tab | The single most visible clutter item gone |
| 7 | Bundle one UI font (two weights) and one icon font. Use icons for transport, toggles and headers | Immediate visual upgrade, no layout change |
| 8 | Restyle tokens in `theme.cpp`: background steps, a hairline border, accent only for active state, an 11 px uppercase caption style | Hierarchy without new widgets |
| 9 | Hide M / S / R / A on track headers until hover or active, and drop the "Instrument Track" subtitle. Merge `+ Inst`, `+ Audio`, `+ Aux`, `+ Group` into one "+" menu | The timeline reads as music, not as controls |

## 4. Alternatives (researched from primary sources)

### What the hard constraints really mean here

- **Plugin editors are not embedded in the widget tree.** `plugin_window.cpp` gives each third-party editor its own SDL3 top-level window. Under native Wayland it gets a raw X11 window on XWayland instead. The real requirement is therefore: the app can own X11 windows next to the toolkit's and pump plugin fds and timers in its loop. That is easier than embedding an XID inside a widget (read in the code).
- **`-fno-exceptions -fno-rtti` affects only future editors.** None of the three CLAP modules implements `clap.gui`. The first-party editors (`baccan_fx_ui`) are linked into the host and drawn by its ImGui context. The constraint only matters if first-party plugins someday ship editors for other hosts (read in the code).

| Candidate | Licence (GPL-3.0?) | Own X11 windows / plugin hosting | Detached windows + docking | Binding / RT boundary | In a CLAP module | Custom high-refresh drawing | Headless tests | HiDPI | Maturity | Migration | Verdict |
|---|---|---|---|---|---|---|---|---|---|---|---|
| **Dear ImGui (redesigned)** | MIT ✓ | Done today | Docking branch + viewports (X11); Wayland floats | None (C++) | ✓ (no exceptions or RTTI required) | `ImDrawList` | Own `baccan_ui_tests`; imgui_test_engine is free for OSI-licensed projects | 1.92 dynamic fonts, `FontScaleDpi` | v1.93.1 (26 Nov), very active | Restyle only | **Recommended** |
| ImGui + vector layer (ThorVG / Rive runtime / Blend2D / NanoVG) | MIT / MIT / zlib / zlib ✓ | Same as ImGui | Same | C++ | ThorVG and Rive: C++, exceptions use unverified | Adds Bézier paths, gradients, Lottie / Rive | Same | Same | ThorVG 1.1.4 (2026-11-19); NanoVG unmaintained | Add-on, per widget | Optional later, only where shapes demand it |
| RmlUi (HTML/CSS-like, C++) | MIT ✓ | App-owned windows possible (host owns the window); not documented | No built-in docking or multi-window found | C++; renders through our `RenderInterface` (same Vulkan/GL) | RTTI optional; `-fno-exceptions` unverified | No canvas; custom decorators or our own GPU pass | Visual tests; synthetic input undocumented | Only with the SDL3 backend (README) | 6.3 (2026-08-22), active | Full rewrite of 21 k lines; build docking | Viable but no net gain; maybe for Settings / Welcome pages |
| Qt 6 Widgets / QML | LGPL / GPL ✓ (some modules GPL-only) | `QWindow::fromWinId`, own windows ✓ | `QDockWidget` docking + floating ✓ (Widgets) | C++, but a second event loop and object model to bridge | Qt inside a plugin: heavy, `QApplication` per process (risk, unverified) | `QQuickRhiItem`, Canvas Painter (GPL-only) | QTest ✓, offscreen plugin | Good | 6.12 LTS (Sept 2026) | Full rewrite, retained paradigm | Viable host toolkit, highest cost; no visual gain that ImGui cannot reach |
| Slint (Rust core, C++ API) | GPL-3.0-only option ✓ | No X11 getter on `Window`, but the platform API takes `NativeWindowHandle::from_x11_xlib`; plugin windows stay app-owned ✓ | No docking or multi-window API documented ✗ | C++ API; Rust ≥ 1.95 to build from source, or 23 MB binary package | Unverified | Rendering notifier (one per window); C++ renderers are Skia or software | Testing backend; C++ header experimental | `scale_factor()` | 1.19.1 (2026-11-24), active | Full rewrite in `.slint`; build docking | Viable on paper, too costly; no docking |
| egui + egui_dock (Rust) | MIT / Apache ✓ | winit child windows on X11 | ✓ egui_dock + viewports | Rust FFI for the whole UI | Separate staticlib, C ABI | `PaintCallback` | egui_kittest ✓ | ✓ | 0.37 (2026-10-15), pre-1.0 | Full rewrite + FFI | **Eliminated**: same immediate-mode paradigm as ImGui, so no look advantage, only FFI cost |
| Vizia (Rust, CSS) | MIT ✓ | baseview / winit | No docking found ✗ | Rust FFI | — | Skia | Not documented | Not documented | 0.4.0, pre-1.0 | Full rewrite + FFI | **Eliminated** for the host (no docking, pre-1.0) |
| Iced (Rust) | MIT ✓ | winit | `pane_grid`; detached docking unverified | Rust FFI | — | `canvas`, `shader` | Headless tests ✓ (0.14) | ✓ | 0.14, "experimental" | Full rewrite | **Eliminated** (experimental, no docking) |
| Xilem, Floem, Freya, Blitz | MIT / Apache ✓ | — | ✗ | Rust FFI | — | Vello / Skia | Freya only | — | All "experimental" or alpha | — | **Eliminated** (maturity) |
| Visage (C++, audio) | MIT ✓ | Attaches to host windows ✓ | Docking not found | C++20 | Exceptions / RTTI unverified | GPU, redraws dirty regions | Not found | ✓ | No tagged releases | Full rewrite | Watch it for first-party editors if they ever ship standalone GUIs; not a host toolkit today |
| JUCE 9 (GUI) | AGPLv3 or commercial | ✓ (native child windows since 9.0.5) | Not built-in | C++ | — | ✓ | — | ✓ | Active | Full framework adoption | **Eliminated**: AGPLv3 combined with GPL-3.0 is allowed, but it pulls the network clause in, for a whole framework |
| Web UI: system webview (WebKitGTK), CEF | MIT / LGPL; BSD-3 ✓ | Separate app-owned windows | Build it in JS | JS ↔ C++ bridge, IPC; CEF is multi-process | ✗ (a browser in a plugin) | Canvas / WebGL, with GC pauses | Browser tooling | ✓ | Mature | Full rewrite in two languages | **Eliminated** on "performance first": measured 17 processes, 323 MiB PSS, 11 % idle CPU for a static page |
| Ultralight, Sciter, NoesisGUI | Proprietary ✗ | — | — | — | — | — | — | — | — | — | **Eliminated** (licence) |

**Motion and CSS animation libraries without a DOM.**

- Motion (MIT) can animate plain values only in its "hybrid" build.
- Its frame loop uses `requestAnimationFrame` and becomes a no-op without it. Outside a browser it needs a host-supplied rAF shim and a JavaScript runtime.
- What it offers (springs, easing, interruptible tweens) is small and already available natively. ImAnim (MIT, 1.0.0) is an ImGui animation engine with 30+ easings, springs, clips and OKLCH colour blending. The prototype's 15-line eased state shows the pattern.

**Hybrid (ImGui + vector renderer).** Worth it only if the design calls for shapes that ImGui's polygons render poorly: thick Bézier automation curves, path gradients, designer-made animated widgets (Rive state machines). ThorVG (MIT, software or GL) or the Rive C++ runtime (MIT, Vulkan/GL) can render into a texture that ImGui draws. Defer it until a concrete widget needs it.

Sources (read 2026-11-30):

- Dear ImGui: [releases](https://github.com/ocornut/imgui/releases), [FONTS.md](https://github.com/ocornut/imgui/blob/master/docs/FONTS.md), [imgui_test_engine licence](https://raw.githubusercontent.com/ocornut/imgui_test_engine/main/imgui_test_engine/LICENSE.txt), [ImAnim](https://github.com/soufianekhiat/ImAnim)
- RmlUi: [README](https://github.com/mikke89/RmlUi), [render interface](https://mikke89.github.io/RmlUiDoc/pages/cpp_manual/interfaces/render.html)
- Qt: [licensing](https://doc.qt.io/qt-6/licensing.html), [QWindow](https://doc.qt.io/qt-6/qwindow.html), [QDockWidget](https://doc.qt.io/qt-6/qdockwidget.html), [QTest](https://doc.qt.io/qt-6/qtest-overview.html)
- Slint: [LICENSE.md](https://raw.githubusercontent.com/slint-ui/slint/master/LICENSE.md), [C++ Window](https://docs.slint.dev/latest/docs/cpp/api/slint/window/), [NativeWindowHandle](https://docs.slint.dev/latest/docs/cpp/api/slint/platform/nativewindowhandle/), [releases](https://github.com/slint-ui/slint/releases)
- Rust toolkits: [egui](https://github.com/emilk/egui), [egui_dock](https://github.com/Adanos020/egui_dock), [egui-baseview (archived)](https://github.com/BillyDM/egui-baseview), [Vizia](https://github.com/vizia/vizia), [Iced 0.14](https://github.com/iced-rs/iced/releases/tag/0.14.0), [Xilem](https://github.com/linebender/xilem), [Floem](https://github.com/lapce/floem), [Freya](https://github.com/marc2332/freya), [Blitz](https://github.com/DioxusLabs/blitz)
- C++ and vector libraries: [Visage](https://github.com/VitalAudio/visage), [ThorVG](https://github.com/thorvg/thorvg), [Rive runtime](https://github.com/rive-app/rive-runtime), [NanoVG](https://github.com/memononen/nanovg), [Blend2D](https://blend2d.com/)
- JUCE: [licence](https://github.com/juce-framework/JUCE/blob/master/LICENSE.md), [GPL FAQ](https://www.gnu.org/licenses/gpl-faq.html)
- Web: [webview](https://github.com/webview/webview), [wry](https://github.com/tauri-apps/wry), [CEF](https://chromiumembedded.github.io/cef/general_usage)
- Proprietary: [Ultralight pricing](https://ultralig.ht/pricing/), [Sciter prices](https://sciter.com/prices/), [Noesis EULA](https://www.noesisengine.com/legal/eula.php)
- Motion: [animate docs](https://motion.dev/docs/animate), [frame loop source](https://raw.githubusercontent.com/motiondivision/motion/main/packages/motion-dom/src/frameloop/frame.ts)

**Unverified:**

- exceptions and RTTI requirements of Qt, Slint, Visage and ThorVG;
- RmlUi docking and synthetic input; Iced detached docking.

**Read only in the delegated research pass, not re-checked:** JUCE "native child windows since 9.0.5", the Qt 6.12 date, the Vizia, egui, Iced and Visage details.

**Checked again first-hand:** the imgui_test_engine licence, Slint's C++ `Window` handles and `NativeWindowHandle`, RmlUi HiDPI, the JUCE licence, Ultralight pricing, the ImGui release list and ImAnim.

## 5. Visual direction (mockups)

The mockups are self-contained HTML with no network access, responsive through media queries. Each offers three directions; switch with the buttons in the page or with `#graphite`, `#console` or `#daylight`.

- [ui-study/mockups/main-window.html](ui-study/mockups/main-window.html): the main window. Below 1100 px the browser becomes an icon rail. Below 760 px the inspector hides and the mixer moves under the arrangement. Below 520 px only the arrangement and a compact transport remain.
- [ui-study/mockups/plugin-editor.html](ui-study/mockups/plugin-editor.html): the Multi-Wave editor. Cards reflow from 3 columns to 2, then 1.

| Graphite (calm, warm accent) | Console (dense, high contrast, mono numerics) | Daylight (light theme, mode switcher) |
|---|---|---|
| ![mockup-main-graphite](ui-study/img/mockup-main-graphite.png) | ![mockup-main-console](ui-study/img/mockup-main-console.png) | ![mockup-main-daylight](ui-study/img/mockup-main-daylight.png) |

![responsive widths](ui-study/img/mockup-main-responsive.png)

![plugin editor directions](ui-study/img/mockup-plugin-directions.png)

How today's button rows become something clean:

- **Transport:** icon groups (undo / redo · stop / play / record · loop, metronome, count-in, punch, automation) around one readout for position, tempo and metre. Audio state and DSP load shrink to two status chips.
- **Panels:** tabs only. Pop-out and ⋯ appear on hover. Float / Detach / Dock move to the ⋯ menu, to dragging the tab out, and to a shortcut.
- **Inspector:** a context column for the selection (instrument, effects, routing, clip) replaces per-strip combos and the floating Device Rack.
- **Track headers:** name, a device icon, a small meter. M / S appear on hover or when lit; R only on audio tracks.
- **Mixer strips:** cards with inserts as a compact list, one pan knob, a fader with a cap, a gradient meter, M / S pills.
- **Plugin editors:** a header with identity, a preset browser (◀ name ▶, favourite), A/B, randomise, bypass and ⋯. Each section is a card that shows what it does: waveform, filter curve, envelope. Arc knobs show the value under the label. A drawn keyboard replaces the 13 text buttons.

These are proposals, not copies of a product. Graphite is closest to today's identity (amber), so it is the low-risk path.

## 6. Recommendation and staged plan

**Stay on Dear ImGui and redesign.** Fix the three performance hot spots first, so the richer visuals start from a lower baseline.

| Stage | Content | Rough effort | Risk |
|---|---|---|---|
| 0 | Quick wins 1–5 (drag coalescing or incremental sync, culling, analysis off the UI thread, no-redraw idle, Vulkan spikes) | 1–2 weeks | Drag coalescing touches undo and CommandBus semantics; MCP parity must stay (AGENTS.md rule 8) |
| 1 | Design system in code: tokens (`theme.cpp`), UI and icon fonts, a `ui::kit` with knob, fader, meter, segmented control, pill, icon button, card and panel header; quick wins 6–9 | 2–3 weeks | Fonts and icons need approval (downloads below) |
| 2 | Main window: transport, panel chrome, track headers, mixer strips, inspector replacing the floating Device Rack; responsive rules; first-run state (an empty project with a clear call to action) | 3–5 weeks | Layout persistence (`imgui.ini`) migration; `baccan_ui_tests` updates |
| 3 | First-party editors: shared editor header (presets, A/B, bypass); Multi-Wave, drums and player get designed editors; analyzers, EQ and Voice keep their canvases inside the new frame | 3–4 weeks | Every new control needs MCP / CLI parity and tests |
| 4 (optional) | Vector layer (ThorVG or Rive) for widgets that need it; a custom blur pass; a light theme | 1–2 weeks each | Only if stages 1–3 show a real need |

**What would change my mind:**

- **Accessibility.** If it becomes a requirement (screen readers), Qt or Slint gain weight, and the cost of a rewrite must be weighed against it.
- **Standalone editors.** If first-party plugins must ship editors for other hosts, a toolkit that attaches to a host window inside a `-fno-exceptions` module matters. Visage, or ImGui plus a small platform layer, would then be evaluated in a prototype.
- **Stage 1 results.** If stage 1 shows frame costs that culling and caching cannot keep under 2 ms on the 890M.

### Downloads that need approval

| What | Source | Size | What it answers |
|---|---|---|---|
| Inter 4.1 (UI font, OFL-1.1) | [rsms/inter release v4.1](https://github.com/rsms/inter/releases/tag/v4.1) `Inter-4.1.zip` | 33.7 MB zip (only two TTF weights would be bundled) | Final typography; needed for stage 1 |
| Lucide icon font 1.84.0 (ISC) | [lucide-icons/lucide release](https://github.com/lucide-icons/lucide/releases/latest) `lucide-font-1.84.0.zip` | 5.9 MB zip | Final icon set (FontAwesome 4 from the system was only a stand-in) |
| Slint C++ 1.19.1 binary package | [slint-ui/slint release](https://github.com/slint-ui/slint/releases/tag/v1.19.1) `Slint-cpp-1.19.1-Linux-x86_64.tar.gz` | 23.3 MB | Only if the maintainer wants Slint judged with a prototype (docking gap, C++ integration cost) |
| RmlUi 6.3 source | [mikke89/RmlUi tag 6.3](https://github.com/mikke89/RmlUi/releases/tag/6.3) (source archive; the release lists only Windows binaries) | Not published | Only to prototype a CSS-styled page inside our renderer |
| ThorVG 1.1.4 | [thorvg release](https://github.com/thorvg/thorvg/releases/tag/v1.1.4) `thorvg-1.1.4.tar.xz` | 3.0 MB | Only for stage 4 (vector widgets) |

## Appendix: files

- [ui-study/img/](ui-study/img/): screenshots of the current app (`current-*`), prototype renders (`proto-*`) and mockup renders (`mockup-*`).
- [ui-study/mockups/](ui-study/mockups/): HTML mockups.
- [ui-study/prototype/proto.cpp](ui-study/prototype/proto.cpp): the ImGui restyle prototype. Build: compile the six ImGui sources from `build/release/_deps/imgui-src` plus `proto.cpp`, and link with `-lSDL3 -lGL`. Run: `proto mixer_new|mixer_flat|mixer_menu|synth_new|synth_flat W H out.ppm [frames]` with `SDL_VIDEODRIVER=offscreen`.
- [ui-study/measure/](ui-study/measure/): measurement tools.
  - `frameshim.c`: frame timing, input script, sampler.
  - `run.py`: runner. `BACCAN_BIN` selects the binary; `UISTUDY_DIR` selects the work directory (default `build/ui-study`), which holds `alsa.conf` (with `pcm.!default { type null }`), `shim/frameshim.so` and `results/`.
  - `prof.py`: symbolises samples with `addr2line`.
  - `agg.py`: medians.
  - `make_large.py`: the stress project.

# UI and window management

> Normative requirements: [SPEC.md §4.4, §8](../SPEC.md#8-user-interface).

## Stack

- **SDL3** for windows, input and events.
- **Vulkan** as primary rendering backend, **OpenGL 4.6** as fallback, behind `ui::Renderer` (`src/ui/renderer.hpp`, `renderer_vk.cpp`, `renderer_gl.cpp`; see [D-010](DECISIONS.md#d-010--vulkan-renderer-with-opengl-fallback-m13)). Selectable in Settings → Interface, `--renderer=auto|vulkan|opengl`, `$BACCAN_RENDERER`.
- **Dear ImGui** *docking branch* with `ImGuiConfigFlags_DockingEnable` and `ImGuiConfigFlags_ViewportsEnable`.
- Custom drawing with `ImDrawList` for timeline, waveforms, meters and knobs at 60/120 FPS.

## AppShell

`src/ui/app_shell.*` handles:

- SDL3 + GPU backend + ImGui context initialization;
- main loop: events → new ImGui frame → panels → render → `UpdatePlatformWindows()`;
- integration of the **POSIX file descriptors and timers** required by plugin GUIs (M4);
- layout persistence (`imgui.ini` or equivalent under `~/.config/baccan-studio/`);
- the main window's size and state, restored at start (below), and the named layouts.

## The main window opens as it was left

The window's normal size, whether it was maximised or full screen, and (where the platform lets a
program place its window) its position are kept in `settings.json` under `"window"`
(`src/core/window_state.*`):

```json
"window": { "width": 1300, "height": 850, "x": 120, "y": 64, "maximized": false, "fullscreen": false }
```

- **When it is written:** after the window has settled from a resize, move, maximise or full-screen
  change (0.4 s), through the usual settings save (at most once a second), and on quit. Only the
  main window counts: panels in their own windows are SDL windows too and are ignored. Sizes are
  window coordinates (`SDL_GetWindowSize`), not pixels, so a scaled display does not make the window
  grow or shrink from one start to the next.
- **Maximised or full screen** keeps the size it had before, so un-maximising returns to it. The
  window is created maximised or full screen (`SDL_WINDOW_MAXIMIZED`, `SDL_WINDOW_FULLSCREEN`).
  Baccan Studio has no full-screen command of its own: full screen is restored only when the window
  manager put the window there and SDL reported it.
- **At start** (`core::plan_window`): nothing saved → today's default (1600 × 1000 design pixels at
  the display's scale, at most 90 % of the usable area, centred). A saved size is brought within the
  usable area of the display whose area holds most of the window's top edge (where the title bar
  is); when that display is gone, or the position is unknown, within the primary display, centred.
  The size is never below 640 × 480 unless the display is smaller. A position is used only when at
  least 64 pixels of the title bar are on a display; the window is then moved fully onto it.
- **Wayland** does not let a program place its window: there the position is neither saved nor
  restored (size and maximised state are).
- **Scripted runs:** `BACCAN_WINDOW_SIZE=WxH` and `--reset-layout` ignore the saved state at start,
  and a run with `BACCAN_WINDOW_SIZE` never writes it. `BACCAN_RESIZE_WINDOW=WxH` resizes the window
  a few frames after the start, as a person would (it is saved like any resize).
- The default layout's size class (wide / narrow / compact, [UI_DESIGN.md](UI_DESIGN.md#responsive-rules))
  follows the restored size.
- **Reading it:** MCP `baccan://window` (size, pixel size, maximised, full screen, position, video
  driver, UI scale, and `saved` = what the next start uses), CLI `baccan_ctl.py layout window`.
  `settings_set` refuses to change `window`: the application writes it.

## Layouts

**View → Layouts** keeps arrangements of the panels under names of your own (`src/ui/layouts.*`,
`src/core/layout_store.*`). The last arrangement is always restored at start (`imgui.ini`), named or
not; old saved arrangements are never reset automatically.

- **What a layout holds:** the dock tree with its sizes and the place of every panel window (the
  `[Window]` and `[Docking][Data]` sections of Dear ImGui's settings; tables and the rest are left
  out), which panels are shown, and the ones in their own windows with their geometry (the
  `panels` block of `settings.json`). The two belong together: a panel's `last_dock_id` names a node
  of that dock tree.
- **What it does not hold:** the window's size. It is written into the file for information
  (`window`) but loading a layout never resizes the window. Dear ImGui keeps the dock nodes' sizes
  in pixels (a node beside the central one keeps its width when the window changes), so the file also
  records the room the tree was measured in (`work_area`) and loading scales every node's `SizeRef`
  to the room there is now: a layout saved at 1920 × 1080 opens with the same proportions at
  1024 × 700. The Transport's node is then fitted to its one row, as for any layout.
- **Loading** happens between two frames (after `ImGui::Render()`, before the next
  `ImGui::NewFrame()`): `LoadIniSettingsFromMemory` replaces the dock tree, then the panels take the
  layout's states (`PanelHost::apply_states`, which keeps the `settings.panels` map nodes the panels
  point into). A panel the layout does not name (an extension's, or one added in a later version)
  keeps its state. A panel in its own window whose saved place is on no display now opens at its
  default place.
- **Names:** free text up to 64 characters, trimmed, unique ignoring the case of A-Z; no `/`, `\`
  or control characters; valid UTF-8. The name is kept inside the file; the file name is made from
  it (`Mix & Edit` → `layouts/mix-edit.json`, lower-case ASCII letters, digits and dashes, at most 40,
  `layout` when nothing is left, `-2`, `-3`... when taken), so any name is safe on disk.
- **Files:** one per layout in `<config folder>/layouts/`, written through a temporary file and a
  rename (`core/atomic_file.hpp`). A file that cannot be read (not JSON, not a layout, a newer format,
  an unusable name, a name another file already has) is skipped with its reason, shown in the menu
  and returned by `layout_list`; it is never overwritten.
- **At most 50 layouts.** The Save dialog counts them and says when the limit is reached.

```json
{
  "format": "baccan-layout",
  "format_version": 1,
  "name": "Mixing",
  "saved_at": 1764670000,
  "window": { "width": 1920, "height": 1080 },
  "work_area": { "width": 1920, "height": 1046 },
  "panels": { "mixer": { "visible": true, "detached": false, "last_dock_id": 4 }, "...": {} },
  "imgui_ini": "[Window][Mixer###mixer]\nPos=...\n\n[Docking][Data]\nDockSpace ID=... Split=Y\n..."
}
```

The interface: *View → Layouts* lists the saved layouts (click one to load it; the one loaded or saved
last is ticked), then *Save current layout as...*, *Manage layouts...* and *Reset to the default
layout* (the same as *View → Reset layout*, which stays). *Save current layout as...* asks for a name
and checks it as you type (empty, too long, a `/`, a name that exists: *Replace* then overwrites it;
Enter saves a new name but never replaces). *Manage layouts...* lists them with the date; select one
to *Load*, *Update...* (replace it with the current arrangement, after a question), *Rename...* or
*Delete...* (after a question; it cannot be undone); a double-click loads. Settings → Interface →
Layout opens the same dialogs.

Over MCP: `layout_list`, `layout_save` (`replace: true` to overwrite), `layout_load`,
`layout_rename`, `layout_delete`, `layout_reset`, resources `baccan://layouts` and `baccan://window`;
CLI `baccan_ctl.py layout list|save|load|rename|delete|reset|window`. Layouts are application
preferences, not project data: they are not undo steps, and like `settings_set` they cannot be
changed over HTTP. A headless session (`--mcp-stdio`) lists, renames and deletes the files of its
settings folder; saving, loading and the reset need the window and say so.

Scripted screenshots: `BACCAN_LAYOUT=<name>` loads a layout a few frames after the start;
`BACCAN_LAYOUTS_PREVIEW=menu` opens *View → Layouts* (by moving the pointer and clicking),
`save` or `save:<text>` the Save dialog (with that text typed), `manage` the Manage dialog,
`manage:rename:<text>` or `manage:delete` with that question asked about the first layout.

## Detached windows (FL Studio style)

Each main panel (Transport, Timeline, Mixer, Piano Roll, Browser) and each plugin window can be:

- **docked** in the main window's dockspace, or
- **detached** as an independent OS window (ImGui viewport), placeable on any monitor.

The panel menu (⋯, top right of every panel: *Open in its own window* / *Dock back into the main window*, also in View → panel) persists state and geometry (position, size, monitor). Dragging a panel's tab out floats it too.

## X11 vs Wayland

| Problem on Wayland | Consequence |
|--------------------|-------------|
| Clients cannot set the absolute position of their own windows | ImGui viewports cannot be positioned reliably across monitors |
| Plugin GUIs (including Win32 via Wine/yabridge) expect an **X11 Window ID** parent | Embedding is impossible without XWayland |

**MVP choice:** on Wayland sessions SDL3 is initialized preferring the X11/XWayland backend:

```cpp
SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11"); // configurable via settings / environment variable
```

This guarantees absolute multi-monitor positioning and plugin GUI embedding via XID (`clap_gui->set_parent()`, `IPlugView::attached()`).

### Native Wayland (M19, opt-in)

Select **Native Wayland** in Settings → Interface (or `BACCAN_VIDEO_DRIVER=wayland`, `--renderer=vulkan|opengl`; applied at next start). X11/XWayland stays the default on Wayland sessions. Verified with both renderers (Vulkan and OpenGL). Limitations:

- **Detached panels:** ImGui's SDL3 backend does not support platform viewports on Wayland (no global mouse state, no client-side window positioning). A "detached" panel therefore becomes a **floating window inside the main window** (the panel menu reads *Float over the main window*); state and geometry are still persisted, and the panel becomes a real OS window again when running on X11.
- **Plugin editors:** they need an X11 parent window. Under native Wayland Baccan creates the editor host window itself on **XWayland** (libX11 loaded at runtime; close and resize are handled), so CLAP/VST3 and yabridge/Wine editors keep working. If no XWayland display is available the editor refuses to open (clear message on stderr) instead of handing the plugin a bogus parent id.
- Windows plugins additionally need a yabridge build with the XWayland mouse-offset fix, see [PLUGIN_HOSTING.md](PLUGIN_HOSTING.md#wine-10--yabridge-511-mouse-offset-xwayland).

## Panels

| Panel | File | Content |
|-------|------|---------|
| Transport Bar | `panels/transport_bar.cpp` | Play, Stop, Rec, BPM, CPU load, xrun counter |
| Timeline View | `panels/timeline_view.cpp` | 1:1 tracks + Aux lanes, MIDI/audio clips, GPU zoom |
| Mixer View | `panels/mixer_view.cpp` | 1:1 strips, Aux Returns section, Send knobs, Master |
| Piano Roll View | `panels/piano_roll_view.cpp` | Note and velocity editor, detachable |
| Plugin Window | `panels/plugin_window.cpp` | Native X11 host window for plugin GUIs, always detachable |
| Device Panel | `panels/device_panel.cpp` | Generic knob/slider panel for built-in devices (M2) |

## Theme

`theme.*`: dark high-contrast style, crisp fonts (oversampling / FreeType), track colour palette shared between Timeline and Mixer.

## Timeline ruler: markers & loop (M14)

The ruler has three strips:

| Strip | Mouse | Keyboard |
|-------|-------|----------|
| **Markers** (top) | Double-click: add · click: jump · drag: move (Alt: no snap) · right-click: rename / colour / loop to next marker / delete | `Ctrl+M` add at playhead · `Ctrl+←` / `Ctrl+→` previous / next marker |
| **Loop** (middle) | Drag on empty space: new loop region · drag edges: resize · drag body: move · double-click: on/off · right-click: loop selected clips / whole song / this bar | `Ctrl+L` loop on/off (also the *Loop* button in the transport bar) |
| **Time** (bottom) | Click / drag: move the playhead (Shift: snap) | `Space` play/stop |

Note: plain `M` is a note key of the computer-keyboard piano, hence `Ctrl+M` for markers.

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
- layout persistence (`imgui.ini` or equivalent under `~/.config/baccan-studio/`).

## Detached windows (FL Studio style)

Each main panel (Transport, Timeline, Mixer, Piano Roll, Browser) and each plugin window can be:

- **docked** in the main window's dockspace, or
- **detached** as an independent OS window (ImGui viewport), placeable on any monitor.

The "Detached (Independent Window)" toggle on every panel persists state and geometry (position, size, monitor).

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

- **Detached panels:** ImGui's SDL3 backend does not support platform viewports on Wayland (no global mouse state, no client-side window positioning). A "detached" panel therefore becomes a **floating window inside the main window** (button reads *Float*); state and geometry are still persisted, and the panel becomes a real OS window again when running on X11.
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

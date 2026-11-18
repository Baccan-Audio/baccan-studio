# UI and window management

> Normative requirements: [SPEC.md §4.4, §8](../SPEC.md#8-user-interface).

## Stack

- **SDL3** for windows, input and events.
- **Vulkan** as primary rendering backend, **OpenGL 4.6** as fallback (see [D-002](DECISIONS.md#d-002)).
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
Native Wayland support is in the post-0.1 backlog.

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

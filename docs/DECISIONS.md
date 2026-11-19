# Decision log

Lightweight format: each decision has a stable ID, a status and a rationale.
Statuses: **Accepted** · **Proposed** · **Open** · **Superseded**.

---

## D-001 — License: GPL-3.0

- **Status:** Accepted (2026-11-18)
- **Decision:** the project is released under the **GNU GPL v3.0** (text in [LICENSE](../LICENSE)).
- **Notes:**
  - The repository stays **private** until there is minimally working software; it will be made public afterwards.
  - Dependency compatibility: SDL3 (zlib), Dear ImGui (MIT), nlohmann/json (MIT), CLAP (MIT), vst3sdk (MIT since 3.8) → all GPL-3.0 compatible.
  - Open: whether the **Extension SDK** header should carry a more permissive license or exception for non-GPL extensions. See D-005.

## D-002 — Rendering backend for M1

- **Status:** Accepted (2026-11-18)
- **Context:** the spec calls for Vulkan with an OpenGL 4.6 fallback. The ImGui OpenGL3 backend is simpler to bring up and supports multi-viewport without friction; Vulkan needs more setup code (a swapchain per viewport).
- **Decision:** M1 ships on **OpenGL** (4.6 core requested, 3.3 core fallback). Vulkan becomes a selectable backend later (tracked in the ROADMAP backlog). Rendering code stays behind `AppShell` so the backend can be swapped.
- **Update (M13, 2026-11-19):** superseded by [D-010](#d-010).

## D-003 — Test framework

- **Status:** Accepted (2026-11-18)
- **Options:** Catch2 v3, GoogleTest, doctest.
- **Decision:** **Catch2 v3**, fetched via `FetchContent`, tests registered with CTest through `catch_discover_tests`.

## D-004 — Drawing API for extension panels

- **Status:** Open
- **Context:** `register_custom_panel` passes `void* imgui_ctx`, tying extensions to the exact Dear ImGui version of the core.
- **Options:** (a) document the ImGui version and accept the constraint; (b) own C drawing API; (c) both.

## D-005 — Extension SDK licensing

- **Status:** Open
- **Context:** under plain GPL-3.0, extensions loaded as `.so` in the same process are likely derivative works.
- **Options:** SDK header under MIT, or a GPL linking exception for extensions.

## D-006 — X11 video backend under Wayland

- **Status:** Accepted (from the spec)
- **Decision:** on Wayland, use XWayland (`SDL_HINT_VIDEO_DRIVER="x11"`), configurable, for multi-monitor positioning and XID embedding of plugin GUIs. Details in [UI_WINDOWING.md](UI_WINDOWING.md).

## D-007 — Scope of v0.1.0-alpha

- **Status:** Accepted
- **Decision:** out of scope for the alpha: direct ALSA backend, full out-of-process sandbox (skeleton only), AI Layer 2, Browser view, audio recording, automation. Full list in the [ROADMAP](../ROADMAP.md) backlog.

## D-008 — First Playable gate, built-in devices and WAV export

- **Status:** Accepted (2026-11-18)
- **Context:** the first real objective is a basic working DAW that can produce a short song with a built-in synth, before any third-party plugin hosting.
- **Decision:**
  - Promote the spec's "internal test synth" to a proper built-in instrument, **Baccan Basic Synth** (`builtin.basic_synth`), plus built-in Delay and Reverb (SPEC §7).
  - Built-in devices share a CLAP-like internal device interface so M4 hosting reuses the same slots.
  - Add **offline WAV export** to M3 (not in the original draft) so a song can actually leave the DAW.
  - Define the **First Playable** gate at the end of M3 (ROADMAP).

## D-009 — Repository language

- **Status:** Accepted (2026-11-18)
- **Decision:** all repository content (docs, code, comments, commits, issues) is in **English**. The original Italian draft is kept unchanged in `docs/reference/` as an archive.

## D-010 — Vulkan renderer with OpenGL fallback (M13)

- **Status:** Accepted (2026-11-19)
- **Context:** SPEC ST-6 asks for Vulkan with an OpenGL fallback; D-002 postponed it. Rendering is now isolated behind `ui::Renderer` (`src/ui/renderer*.cpp`).
- **Decision:**
  - Setting `renderer` = `auto` (default) | `vulkan` | `opengl`, overridable with `--renderer=` / `$BACCAN_RENDERER`. `auto` tries Vulkan and falls back to OpenGL when the loader, driver, surface or swapchain is unavailable (the window is recreated with the right flags). Changing it applies at the next start.
  - Vulkan device selection prefers the **integrated GPU** (it usually drives the panel on laptops/APUs, saves power and avoids waking a dedicated GPU for a 2D UI); `vulkan_gpu` (device-name substring) overrides it from Settings → Interface.
  - Vulkan support is optional at build time (`find_package(Vulkan)`); without it a stub keeps OpenGL-only builds working.
  - Present mode: FIFO with VSync, MAILBOX/IMMEDIATE without (swapchain rebuilt at runtime). The main swapchain has `TRANSFER_SRC` usage so `--screenshot` works on both backends.
- **Consequences:** both backends render the same ImGui draw data, including detached panels (multi-viewport, backend-managed swapchains). Plugin editor windows are plain X11/SDL windows and are unaffected.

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
- **Update (M13, 2026-11-19):** superseded by [D-010](#d-010--vulkan-renderer-with-opengl-fallback-m13).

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

## D-011 — Windows plugin editors: yabridge from source, X11-only embedding (M19/M20)

- **Status:** Accepted (2026-11-20)
- **Context:** with Wine 10.0 and yabridge 5.1.1 under XWayland (GNOME/mutter), embedded Windows editors (reFX Nexus) registered mouse input as if the window were at screen position (0,0). Verified with real pointer events (`/dev/uinput`): moving the editor window made clicks land at the wrong widget. Synthetic `ConfigureNotify` events sent from Baccan (to the host window and every descendant, incl. the Wine window) reached Wine with correct root coordinates but were ignored, and `editor_coordinate_hack` / `editor_xembed` did not help, so the defect is not fixable host-side. Upstream: Wine regression since 9.22 ([Wine #57603](https://bugs.winehq.org/show_bug.cgi?id=57603)); fixed in yabridge master by [PR #462](https://github.com/robbert-vdh/yabridge/pull/462) (merged 2026-01-11), not yet part of a release (latest is 5.1.1, 2024-11-04).
- **Decision:**
  - No workaround code in Baccan. Windows plugin support requires a yabridge build containing PR #462 (verified with master `7529c2d`).
  - The (optional) installer builds a pinned yabridge commit from source on the user's machine (GPL-3: no binaries are redistributed), with backup/restore of `~/.local/share/yabridge`, a dependency check and no implicit `sudo`. It prefers an official release newer than 5.1.1 when available.
  - Native Wayland (M19) does not change this: Wine/yabridge editors are X11 windows embedded by reparenting into an X11 parent, so plugin windows stay on XWayland.
- **Consequences:** Windows plugins work on Wayland sessions through XWayland; a pure-Wayland build must provide an XWayland path for plugin windows or refuse to open them.

## D-012 — Native Wayland: floating panels instead of detached OS windows (M19)

- **Status:** Accepted (2026-11-20)
- **Context:** M19 asked for native Wayland "with detached panels". ImGui's SDL3 backend does not enable platform viewports on Wayland (no global mouse state, clients cannot position windows), so no extra OS windows can be created (verified: one viewport only, with Vulkan and OpenGL).
- **Decision:** reduced acceptance. On drivers without platform viewports a "detached" panel is a **floating window inside the main window** (button *Float*); the persisted `detached` flag means "not docked" there, geometry saved on X11 is clamped into the main window. Plugin editors are unaffected: they use X11 windows created on XWayland (D-011). X11/XWayland remains the default.
- **Consequences:** real detached OS windows on native Wayland would require a patched SDL3 backend with virtual viewport positions (compositor-managed windows, per-window mouse coordinates). Tracked as a possible follow-up, not part of `v0.3.0`.

## D-013 — Own project file type: `.baccan` (post-M20)

- **Status:** Accepted (2026-11-20)
- **Context:** projects were plain JSON named `*.baccan.json`, which the system treats as a generic JSON document. A DAW project should be a type of its own. `.bsp` was considered and rejected: it is the extension of Quake / Half-Life / Source maps (and has an IANA media type for Valve maps), so file managers would associate it with games. A search for `.baccan` found no existing use.
- **Decision:**
  - The extension is `.baccan`, MIME `application/x-baccan-project` (glob `*.baccan`, plus the legacy glob `*.baccan.json` so old files keep their association).
  - Level 1 (done): the content stays UTF-8 JSON text, now with `"format": "baccan-project"` (other values are rejected, a missing member is accepted for legacy files). Text keeps projects diffable and inspectable by tools and AI agents, and needs no new dependency.
  - Legacy `.baccan.json` files open normally; Baccan only writes `.baccan`. *Save* on a legacy project goes through *Save As…* (default name `.baccan`) so it never overwrites a possibly newer file silently.
  - Level 2 (planned): a ZIP container (`project.json` + embedded audio) under the same extension, to make projects self-contained. It needs a ZIP library and a working-folder model for recordings; the loader will detect the variant from the first bytes (ZIP magic vs `{`).
- **Consequences:** the format identity is ours and can evolve without renaming; readers must keep accepting both extensions.

## D-014 — `.baccan` becomes a self-contained archive by default (M21)

- **Status:** Accepted (2026-11-20). Supersedes the "text by default" part of D-013.
- **Context:** D-013 shipped `.baccan` as JSON text and planned a ZIP container later. The product owner dislikes the way FL Studio leaves a project's audio outside the project file by default, and wants wide codec support on input. A project should be one file that can be moved, backed up and opened elsewhere.
- **Decision:**
  - `.baccan` is a ZIP archive: `project.json` (the existing format) plus every audio source of the project (original bytes, stored uncompressed when already compressed, zip64-safe). Save and Save As always write it. The loader detects the variant by magic bytes (`PK\x03\x04` archive, `{` text), so text `.baccan` and legacy `.baccan.json` files still open.
  - Audio is extracted on open to a content-addressed cache, never into the user's folders. Recordings of a container project are written to a per-project working directory and embedded at save time, so takes are never stored twice. Autosave stays light: it writes the text form that references the working/cache files.
  - FFmpeg is a required dependency of the audio layer (decode everything, encode FLAC / Ogg / Opus / MP3 / AAC where the linked FFmpeg has the encoder); `-DBACCAN_WITH_FFMPEG=OFF` gives a minimal build with only the built-in decoders.
- **Consequences:** projects are no longer plain text in git (`unzip -p song.baccan project.json` still extracts the JSON; MCP/CLI keep working on the live model). Third-party sample libraries (Kontakt, …) are outside the project and cannot be embedded.

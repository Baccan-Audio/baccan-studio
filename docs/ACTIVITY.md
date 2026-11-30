# Background work and the activity indicator

Slow work (saving, opening, rendering, scanning) runs off the UI thread wherever the rules allow
it, and the window says what is running. This document covers how that works, what still has to
run on the UI thread and why, and how an MCP client or the command line sees the same information.

## What the user sees

An indicator at the top of the window, in the menu bar, to the left of the project title:

- **Nothing** while nothing runs.
- **One job:** a turning arc and what it does ("Saving project: Song.baccan  62%"), with a thin
  progress line along its bottom edge. When the progress is unknown, a band sweeps along the line.
- **Several jobs:** "3 background actions", with the count inside the arc.
- **Hover** opens a list of every job: what it does, the file or plugin it works on, its progress
  and how long it has taken, and **Cancel** where the work can stop (plugin scan, instrument
  loads, pitch analysis; audio edits cannot be stopped yet). The list scrolls once it is taller than half the window, so
  ten or a hundred jobs fit. It stays open while the mouse is over the indicator or the list.
- A job that just **ended** stays a moment with a tick (3 s) or, if it failed, a cross and the
  reason (8 s).
- Work that **must** hold the window (see below) has a brass outline and the line "The window
  waits for it (plugins need this thread)". The indicator is drawn *before* that work starts, so
  the window never freezes without saying why.

Frequent short work (pitch renders while a note is dragged, stretching to the tempo, pitch
analysis) is *quiet*: it shows only once it has run for half a second.

## What moved off the UI thread

| Work | Where it runs now | Notes |
|------|-------------------|-------|
| Saving (Ctrl+S, Save As, the unsaved-changes prompt, MCP `project_save`) | project I/O worker | The project is captured on the UI thread, compressed and written by the worker. |
| Autosave | project I/O worker | Skipped while another file is written. |
| Opening, demo songs, crash recovery | project I/O worker reads; UI thread replaces | The project is replaced in one step; nothing is half-replaced in between. |
| Export Audio, Export Stems (menu and MCP), `export_mix`, `audio_analyze` | a background thread | Only when every device is one of Baccan's own (see below). |
| Settings file | settings writer thread | Serialised on the UI thread, written (with `fsync`) by the writer. |
| Wine prefix search (Settings > Plugins) | its own thread | Walks the prefixes' plugin folders. |

Already in the background before, and now listed: plugin scan, yabridge sync, plugin loading on the
loader threads (VST3, Wine), Audio Editor edits and *Save as sample*, Baccan Tune analysis and
pitch renders, the tempo stretch, preset player loads.

### The project I/O worker

One thread runs saves, autosaves and project reads **in order**, so two writes never overlap and
an autosave can never land after a save that superseded it. A save records the project revision
when it was captured; changes made while the file is written stay marked unsaved. A save that
finishes after the project was replaced (New, Open) writes its file but does not rename the new
project. **Quitting** while a file is written waits for it, then asks about unsaved changes again.
On exit the worker finishes what is queued before the autosave is removed.

While a project is being **read**, a small modal says so, the keyboard shortcuts are off, and MCP
tool calls wait in their queue (resources stay readable, so `baccan://activity` can be followed).

## What stays on the UI thread, and why

CLAP requires plugin creation, activation and state access on the main thread; VST3 edit
controllers and Wine-bridged plugins are kept there as their hosts expect. So these stay, but the
indicator is shown first and the work runs right after that frame is on screen:

- reading the state of third-party plugins for a save or autosave (bridged plugins can take
  seconds);
- creating the plugins of a project that was just read;
- renders (`export_mix`, `audio_analyze`, Export Audio, stems) of a project that holds any CLAP,
  VST3 or Wine plugin: the offline render creates its own instances of them;
- `plugin_load` of a third-party plugin, and reading `baccan://plugins/catalog` (it creates every
  installed plugin to list its parameters);
- `track_freeze` and `track_bounce`: the render is followed by an undoable edit of the project,
  and rendering a project that keeps changing on another thread would freeze or bounce something
  other than what the user sees. Kept on the UI thread by choice.

Not moved, and not announced first (the window waits without saying so):

- loading a third-party plugin from the Device Rack or the Browser (a CLAP is created on the spot);
- installing a VST3 / Wine plugin once its loader thread has created it (its state is restored on
  the UI thread; the job shown ended on the loader thread);
- importing an audio file into a clip (about 50 ms for a 65 s WAV, more for compressed files);
- FL Studio import; the Timeline's freeze, bounce and render in place; *Save as sample* from the
  Timeline;
- MCP `player_library` (10 ms for 400 SFZ files; large libraries not measured);
- loading a project given on the command line (before the window exists).

## The slow-frame logger

Every UI frame longer than 50 ms is written to stderr with the parts that took the time, nested
where they are (`panels > Timeline`), for example:

```text
baccan: slow frame 2006.5 ms: work after the frame 2005.3 ms
```

The latest twenty are also in `baccan://activity` (`slow_frames`). MCP requests are named by
method and tool (`mcp tools/call export_mix`). `BACCAN_SLOW_FRAME_MS=N` changes the threshold;
`0` turns the logger off.

## MCP and the command line

- **`baccan://activity`** lists the running jobs and those that just ended (every job, quiet ones
  included): `id`, `kind`, `label`, `detail`, `state` (`running`, `done`, `failed`,
  `cancelled`), `progress` (0..1 or null), `cancellable`, `cancel_requested`, `on_ui_thread`,
  `elapsed_s`, and for ended jobs `message` and `finished_ago_s`; plus `busy`, `running`,
  `summary` and `slow_frames`.
- **`activity_cancel`** `{id}` asks a running job to stop. Refused, with the reason, for an
  unknown id, a job that has ended or one that cannot be cancelled.
- **`baccan_ctl.py activity`** prints the same; `--watch SECONDS` repeats it every second while
  something runs, `--json` prints the resource, `--cancel ID` asks a job to stop.

**Replies of slow tools.** In the window, `project_save`, `project_open`, `project_new` with a demo,
`autosave_recover`, `export_mix`, `audio_analyze` and `export_stems` take the project at once and
answer when the work is done: the client waits as before, the window does not. Over `--mcp-stdio`
and from extensions everything still happens before the reply. Requests that need the UI thread
(see above) run after the next frame. If the application quits before such work ran, the client
gets an error ("the request was abandoned") instead of waiting forever.

The Unix socket serves one client at a time: a second client cannot read `baccan://activity`
while the first waits for a long call. Use the same connection after the reply, or the HTTP
transport.

## Debugging aids

`BACCAN_ACTIVITY_PREVIEW=N` starts N stand-in jobs that run until the program ends, and
`BACCAN_ACTIVITY_PREVIEW_OPEN=1` keeps the list open; used for screenshots of the indicator only.

## Code

- `src/core/job_registry.*`: the registry (no Dear ImGui), `summarize_activity`.
- `src/core/background_tasks.*`: `BackgroundTasks`, `SerialWorker`, `AfterFrameQueue`.
- `src/core/frame_profiler.*`: the slow-frame logger.
- `src/ui/activity_indicator.*`: the indicator; `src/ui/background_work.*`: the window's wiring.
- `src/ui/project_workflow.*`: saving, opening, autosave, exports in the background.
- `src/ai/mcp_activity.*`: the resource, `activity_cancel`, replies that come later.
- Tests: `tests/core/test_job_registry.cpp`, `tests/ai/test_mcp_audit.cpp` (`[activity]`),
  `tests/ui/test_activity_indicator_ui.cpp`, `tests/ui/test_project_workflow_async.cpp`.

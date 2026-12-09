# Second pre-publication audit (November 2026)

> Commit hashes and internal version numbers in this document refer to the development history before
> the first public release (0.1.0); that history is not part of this repository.

Made on 26–27 November 2026 by a separate agent, on `main` after the sampler, the preset player, the
Audio Editor, tempo following, the voice processor and render in place. The first audit is
[AUDIT.md](AUDIT.md). Line numbers refer to the state that was audited.

## Scope

- Everything after the first audit: `git diff 2f6d43a` against the working tree (`5c0f143` plus the
  then uncommitted render-in-place work).
- `plugins/baccan-synth` `28512fe..cd2f612` and `plugins/baccan-fx` `1ae5493..f6efac6`.
- About 32,000 added lines.

"Confirmed" means the path was followed in the code end to end, or reproduced in a harness.
"Plausible" means it needs a timing window or a path that was not executed.

## What was run

| Check | Result |
|---|---|
| AddressSanitizer + UBSan build (clang 21) | `baccan-fx.clap` fails to link (L17); builds with `-shared-libsan`, no warnings |
| All test suites under ASan, UBSan and LeakSanitizer | 603 / 603, 75 / 75 and 42 / 42 test cases pass, no reports. With the default 8 MB stack `test_equalizer.cpp:282` overflows under ASan (test only: about 10 MB of local `Equalizer` objects) |
| ASan / UBSan harnesses on the sampler engine, SFZ, pack and credits readers | H1, H3, H4, H5, M1, L1, L2, L4, L5 reproduced |
| Three code reviews: audio-thread safety; threads, lifetime and `CommandBus`; hostile input and growth | Findings below |

## Status after the audit

**Fixed** right after it (with tests): **H2**, **M8** and **L14** in render in place, and **M1**; then
**H1** (`8919862`), **H3** and **H4** (`285bd14`) and **H5** (`3837825`, with what is left noted there).
H1 was narrower than reported: only the sampler and the preset player dropped the release; the
built-in synth and the drum machine already handle events left at the end of a block.
Then, uncommitted on `main`: **M2** to **M7**, `ai_auto_mix`, and the two H5 leftovers in the player
window (MCP `player_library` still scans on the MCP thread). Everything else is **open**.

## High

**H1. Notes that end at the loop end are never released.** `src/audio/audio_graph.cpp:1558`. Confirmed
(harness: offset 256 still sounds after 2 s, offset 255 releases).

- When the loop end falls exactly on a block boundary, `emit_all_notes_off_rt(seg1)` stamps the
  release with `sample_offset == nframes`. The sampler and player (`zone_instrument.hpp:108-118`), the
  built-in synth (`basic_synth.cpp:528-533`) and the drum machine (`drum_machine_dsp.hpp:461`) only
  handle offsets below `nframes`, and the note-off at the loop-end beat is cut by `ev.beat >= beat_end`.
- A 4-bar loop at 120 BPM and 48 kHz is 384000 frames, a multiple of 256, 512 and 1024: every wrap
  triggers it, and a looping sampler or player zone rings for ever. CLAP plugins are not affected.
- Older bug, much more audible with sustained looping zones.
- Fix: clamp the offset to `nframes - 1`, or let the instruments handle left-over events.
- **Fixed** (`8919862`): the channel strip keeps every event inside the block before its instrument
  runs, whatever the instrument. Correction: the built-in synth and the drum machine were not affected
  (both handle events left at the block end); the sampler and the player were. The other producers of
  events (MIDI scheduling, live input, transport resets) already stay below the block length.
  Test `tests/audio/test_loop_wrap_notes.cpp` (the sampler case fails without the fix).

**H2. Render in place and freeze could overwrite an earlier render's file** (two renders of a track
within one second), and a save then embedded the wrong audio. `src/audio/track_render.cpp`.
Confirmed. **Fixed:** the file name now gets a suffix when it exists.

**H3. An SFZ file can demand unbounded memory**: every region copies all inherited opcodes.
`src/core/sfz_import.cpp:440-448`. Confirmed: an 8 MB `<global>` value and 200 regions used 1.6 GB; an
11 MB file with 131072 regions would need about 1 TB. It runs on the player's loading thread, cannot be
cancelled, and quitting waits for it. Fix: share the parent maps and cap the opcode bytes per program.
**Fixed** (`285bd14`): regions hold shared parent maps that never change once a region holds them. A
program may hold 2^20 opcodes and 64 MB of them, and its regions may see 16 M opcodes in all (beyond
that, further regions are left out and reported). The crafted files now take 62 MB and 106 MB.
**Left:** L2 is not fixed: one 9 MB line of a million opcodes still takes about 55 s on the loading
thread, cannot be cancelled, and quitting waits for it.

**H4. `#define` expansion grows quadratically.** `src/core/sfz_import.cpp:204-222`, `:294-296`.
Confirmed: a 235 KB file reached 7.8 GB in 24 s. The size check runs before each replacement and 4096
definitions are allowed. Fix: check after replacing, cap definition bytes and line length.
**Fixed** (`285bd14`): a replacement that would make a line longer than 64 kB is not made (reported),
and all `#define` values together stay under 1 MB (further ones are left out and reported). The crafted
file now takes 34 MB and 0.08 s.

All 889 `.sfz` files of the local CC0 libraries import exactly as before the H3 / H4 fix (same zones,
same report, compared by digest; 289 load). Their largest program has 48946 opcodes (2.1 MB), 8902
regions seeing 621140 opcodes in all, and 72 `#define` values of 149 bytes: every limit is at least
20 times above that. Tests: `tests/core/test_sfz_limits.cpp`.

**H5. A `pack.json` in a sound folder freezes the interface.** Confirmed. `scan_sound_folders` runs on
the interface thread (first draw of the player window, Rescan, every MCP `player_library`).

- Author lists are searched linearly for every zone (`sound_pack.cpp:248-251`, `:309-317`): 200000
  authors and 2 zones took 31 s.
- Up to 2000 instruments may name the same 32 MB file, parsed again each time (`sound_pack.cpp:215-216`):
  20 instruments with a 16 MB file took 11 s.
- Fix: deduplicate with a set and cap lists, parse each file once with a byte budget, scan off the
  interface thread.
- **Fixed** (`3837825`): every credits block is taken into the instrument's lists once, through sets,
  and its zone credit is made once (the crafted packs: 31 s to 0.15 s, the "days" one to 0.23 s).
  Instrument files are read within one manifest's size (32 MB) in all, counting each time a file is
  named: the crafted pack is now refused in 0.7 s. The player window scans on a worker thread and is
  cancelled between folders when it closes. Tests in `test_sound_pack.cpp` and `test_player_ui.cpp`.
- **Left:** MCP `player_library` still scans on the thread that serves MCP, which is the interface
  thread when the window is open (`player_load` hands the reading to the player's loading thread).
  Opening a `pack.json` with *Open file...* read that pack on the interface thread: **fixed** (its first
  instrument is read on the loading thread; the folder joins the list once it loaded). A scan stays linear in what the folders
  hold: many large packs still take seconds there. A pack's zone paths are each checked on disk
  (`inside`), about 9 µs per zone. M4 (defaults × presets) is unchanged.

## Medium

| # | Problem | Where | Status |
|---|---|---|---|
| M1 | A credits file whose read fails ends the application (`std::ios_base::failure` is not caught). Trigger: a symbolic link `credits.json` to `/proc/self/pagemap` next to a sample; git and tar keep links. Fix: catch in `read_json`, do not follow links for metadata | `sfz_import.cpp:708-720` | Confirmed (harness). **Fixed:** links are skipped and read errors caught |
| M2 | Undo history is limited by count (256), not bytes: about 1.4 GB per Audio Editor step on a 60-minute take, up to 4 GiB per player load. Fix: byte budget for audio held only by undo / redo | `command_bus.cpp:138` | Confirmed. **Fixed:** each step records the audio it added or removed; audio only the history holds stays under 4 GiB (`kMaxUndoAudioBytes`), the oldest steps go first and the newest never, and the status bar says when it happened. What stays undoes exactly. 4 GiB keeps more than one replaced large player sound (0.9 to 2.2 GB each, see PLAYER.md) or about 40 edits of a 4-minute stereo take (92 MB each); the amount is the maintainer's to choose. MCP clients are not told |
| M3 | Clicking quickly through player sounds starts unbounded concurrent loads (each with up to 4 decode threads and 4 GiB). Cancellation is only checked between files. Fix: at most one abandoned job | `player_service.cpp:287-303`, `:377-385`, `:150-157` | Confirmed (eight quick picks: eight load threads). **Fixed:** a new pick waits for the given-up load to stop at its next file, and a later pick replaces the waiting one: one load reads at a time |
| M4 | Pack `defaults` times `presets` blow up load notes and CPU (a 31 MB `pack.json` means about 2.5×10⁹ strings). Needs one real WAV. Fix: cap both, report each unknown name once | `player_service.cpp:47-63`, `:187-195` | Confirmed (20000 defaults and 200 presets: 9.5 s). **Fixed:** defaults are applied once and each preset starts from them, parameters are found by slug through a map, each unknown name is noted once, and presets past the 63 the sound keeps are left out with a note (they were dropped silently before). Now well under a second |
| M5 | A slice or marker drag in the sampler rebuilds zones from a snapshot, silently reverting changes made meanwhile (MCP, Audio Editor) | `sampler_view.cpp:527`, `:575`, `:701-702` | Confirmed (UI test). **Fixed:** when the zones are not as the drag left them, the drag stops and the window says so; the other change stays |
| M6 | Tempo-follow stretching has no output cap (up to about 50 times a 2 h source, about 138 GB); `followed_clip_as_heard` reserves from an unclamped `length_beats` on the interface thread. Fix: refuse more than 1 h, clamp on load | `audio_stretch.cpp:253-260`, `tempo_stretch.cpp:111`, `:166-167` | Confirmed (a 2 h + 1 s warp ran out of a 2.5 GB limit). **Fixed:** `time_warp` refuses an output longer than 2 hours (`kMaxStretchedSeconds`, the longest decoded file); the clip shows the stretch as failed with that reason. `followed_clip_as_heard` refuses the same length. **Left:** the older `playback_rate` stretch (`time_stretch`, rate clamped to 0.25..4) can still make four times a 2 h file |
| M7 | Zones loaded from a project skip the 4 GiB decode cap, and asset extraction has no disk budget | `project_io.cpp:283-310`, `asset_cache.cpp:65-83` | Plausible. **Fixed:** a sampler or player loaded from a project decodes at most 4 GiB (`kMaxInstrumentAudioBytes`, as from a pack); further zones keep their reference without audio and the player's sound notes how many. Extraction always leaves 1 GB free on the cache's disk, else the project does not open and says why. **Left:** audio clips of a project still have no total decode limit (a project-wide memory limit is a decision for the maintainer) |
| M8 | Muting any clip released every note on its track | `audio_graph.cpp` | Confirmed. **Fixed:** only when the muted clip is under the playhead |

## Low

| # | Problem | Where | Status |
|---|---|---|---|
| L1 | SFZ `sample=` paths are contained only as text: a symbolic link escapes the library, and an SFZ opened from `~/Downloads` is limited only to `/`. Decodable files are then embedded at save. Fix: `weakly_canonical` plus `inside()` as in `sound_pack.cpp` | `sfz_import.cpp:54-94` | Confirmed (harness) |
| L2 | One long SFZ line costs quadratic time (4 MB: 15.7 s, not cancellable) | `sfz_import.cpp:353` | Confirmed |
| L3 | Non-UTF-8 SFZ names pass sanitising; MCP player tools then fail in `dump()` | `sampler_zones.cpp:77-115`, `mcp_server.cpp:248`, `:2017` | Confirmed (code) |
| L4 | Undefined behaviour on huge SFZ numbers (`static_cast<int>(1e300)`, `12*step` overflow) | `sfz_import.cpp:414`, `:417`, `:531` | Confirmed (UBSan) |
| L5 | A NaN bend, tuning or pressure passes `std::clamp` and ends in an out-of-bounds read. No application path producing NaN was found. Fix: `isfinite` | `engine.hpp:278-313`, `:921-926`, `:1001`; `interpolator.hpp:122` | Crash confirmed, trigger plausible |
| L6 | Recording start race between `capture_from_master_` and `capture_active_` | `audio_engine.cpp:1236`, `:1147-1148`, `:1337` | Plausible |
| L7 | Denormals: sampler voice filters and the equalizer's one-pole states are never flushed | `engine.hpp:1037-1043`, `:1086-1092`; `equalizer.hpp:405-413` | Plausible |
| L8 | A full graveyard ignores a failed `retire()`: the object leaks | `audio_engine.cpp:1019,1028,1048,1073`; `audio_graph.cpp:1147`; `engine.hpp:1127` | Confirmed (code) |
| L9 | An audio edit finishing after a project reload is still committed | `audio_edit_service.cpp:280-302`, `audio_stretch.cpp:279-301` | Plausible |
| L10 | Shutdown: workers may push events during `SDL_Quit`; quitting during a long bake hangs | `app_shell.cpp:494`, `audio_edit_service.cpp:107-122` | Plausible |
| L11 | The sampler's file-dialog request survives File → Open | `sampler_view.cpp:216-246` | Confirmed (code) |
| L12 | A finished edit's selection can be applied to another clip of the same track | `audio_editor_view.cpp:251` | Confirmed (code) |
| L13 | Gain row: a reset or typed value keeps the merge key, so the value in between is lost from undo | `audio_editor_view.cpp:1270-1292` | Confirmed (code) |
| L14 | Rendering clips of several tracks made one undo step each but the message promised one | `timeline_view.cpp` | Confirmed. **Fixed:** the message and the guide say so |
| L15 | A `bad_alloc` outside the `try` blocks ends a worker thread | `audio_edit_service.cpp:201`, `tempo_stretch.cpp:383` | Plausible |
| L16 | Edit, mono and render files are never deleted; the stretch cache keeps its keys | `recording_session.cpp:298`, `asset_cache.cpp:88`, `audio_stretch.cpp:285-302` | Confirmed (partly documented) |
| L17 | `-Wl,--no-undefined` on `baccan-fx.clap` breaks clang sanitizer builds, so the RealtimeSanitizer check no longer builds as it is. Fix: `-shared-libsan`, or drop the flag with a sanitizer | `plugins/baccan-fx/CMakeLists.txt` | Confirmed with clang 21 |

## Checked and found clean

- **Real-time safety:** no heap, locks, I/O or frees on the audio thread in the new code. Sampler and
  player programs change hands through atomics and a lock-free ring (20,000 swaps under ASan clean);
  loop, crossfade, reverse, round-robin and voice stealing stay in range; stretch slots and range
  audition are sound; voice and equalizer DSP do not allocate and zero non-finite input; no new routing
  edges.
- **Threads and lifetime:** workers are joined before their members go; edit commits refuse stale
  targets and delete the new file; the player drops results after a project change.
- **`CommandBus`:** every new interface and MCP mutation goes through it; undo merging keeps the
  original state.
- **Hostile input:** WAV `smpl` and extensible bounds, zone JSON reads, project-load diff, pack path
  containment, `#include` limits, output file names, new MCP arguments, the `baccan_ctl.py` changes.

## Open items from the first audit

| Item | Status |
|---|---|
| HTTP MCP has no authentication | Open (off by default) |
| Received projects referencing external audio, embedded at save | Open, widened by L1 |
| Supply chain: no `URL_HASH` in the dependency fetches | Open |
| Asset cache keyed by CRC32 | Open |
| `stb_vorbis` reports | Not checked again |
| CLAP multi-port buffers, plugin destruction thread, slot / parameter table races, plugin windows | Open (those files did not change) |
| Unused sandbox and RT thread pool, unreachable `ModelManager::verify`, uncalled `simplify_alsa_list` | Still true |
| Leftover publish script, demo WAV, ImGui demo menu | Still present |
| `ai_auto_mix` with `apply_eq` writes the wrong equalizer parameters (0 / 1 / 2 instead of 1 / 3 / 4) | **Fixed:** the bands are found by slug (`low_gain`, `high_gain`) and their values set through the equalizer's own scale as -3.6 dB / +3.6 dB, what the old normalized values meant; the mid band and everything else stay as they were (it used to switch on the high-pass filter and set the mid gain to 0 dB). Each change is still its own undo step |

## Not covered

- The application was not run (no sanitizer session, MCP, CLI or interface); no real plugins, hardware
  or listening. No ThreadSanitizer or RealtimeSanitizer run.
- FFmpeg demuxers that can open other local files (playlists).
- Not read in depth: `time_warp` internals, `tune/edit.cpp` and most of the `mcp_tune.cpp` changes,
  `sample_analysis.cpp` beyond the slice limits, `param_text.cpp`, the cost of `combined_credit`, the
  `baccan-fx` editor code, headless MCP.

The harnesses and crafted inputs were kept outside the repository; several of the inputs would crash or
exhaust the memory of a running application.

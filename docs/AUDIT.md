# Pre-publication audit (November 2026)

> Commit hashes and internal version numbers in this document refer to the development history before
> the first public release (0.1.0); that history is not part of this repository.

Code review, security, memory and real-time safety, dead and duplicated code, on `main` after the
merge of Baccan Tune stage 5 (`fe3628c`). Line numbers refer to that state.

## What was run

| Check | Result |
|-------|--------|
| Whole test suite with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer | No memory errors or leaks. Three tests failed only because of the sanitizer's speed or signal handling; fixed |
| Whole test suite with RealtimeSanitizer | The preset had been checking nothing (no function was marked). With the audio callbacks marked, no violations; a deliberate allocation is reported |
| clang-tidy 21 (`bugprone`, `clang-analyzer`, `concurrency`, `cert`, `performance`) | The flagged places that were read turned out harmless, except one redundant expression |
| Build with extra unused / unreachable warnings | One unused test helper |
| Silent run of the app under AddressSanitizer (demo song, analyzers loaded with editors open, tracks removed, MIDI export, save) | No errors; the only leaks reported come from the system's window decoration and font libraries |
| Three code reviews: untrusted input; threads and lifetime; dead and duplicated code | Findings below |
| Search of the tree and of the git history for keys, tokens and personal paths | Nothing found |

"Confirmed" means the path was followed in the code or reproduced; "plausible" means it needs a
timing window or an external program that was not available.

After the fixes below, all 492 tests pass in the normal build, with AddressSanitizer and with
RealtimeSanitizer.

## Fixed

| Severity | Problem | Commit |
|----------|---------|--------|
| High | Two graph changes between two audio blocks destroyed tracks and devices the audio thread was still using (reproduced) | `6580d84` |
| High | Saving a received project copied any file it named (for example a private key) into the `.baccan` | `3f12e0c` |
| High | Over HTTP, any local user could change the plugin folders and so run code as the app's user (partly fixed, see below) | `04fbdd3` |
| High | Direct ALSA with more than 8 capture channels wrote out of bounds (confirmed, no hardware to test) | `310cf5e` |
| High | Plugin parameter queues had several writers: lost changes, or an endless loop on the audio thread | `9285b8e` |
| High | The VST3 edit controller was called from the audio thread (under yabridge, a round trip to Wine on every automated block) | `9285b8e` |
| Medium | Project paths could be URLs opened by FFmpeg (network access on load) | `3f12e0c` |
| Medium | ZIP entries could inflate far past their declared size | `3f12e0c` |
| Medium | Crafted FLP header read out of bounds | `3f12e0c` |
| Medium | Wrong JSON types in a project, preset, MCP request or AI manifest ended the app | `3f12e0c`, `04fbdd3` |
| Medium | A name that is not UTF-8 (old MIDI files) made save and autosave fail | `3f12e0c` |
| Medium | Settings, presets and autosave data could be replaced by a truncated file on a full disk | `3f12e0c` |
| Medium | A plugin state over 16 MiB read past the buffer when saved | `310cf5e` |
| Medium | CLAP `request_callback` ran the plugin's main-thread code on the audio thread | `9285b8e` |
| Medium | ACE-Step model parameters accepted paths | `04fbdd3` |
| Medium | `midi_export` could overwrite any file | `158da6f` |
| Low | MCP socket permissions and unbounded lines; sockets and pipes inherited by child processes; shutdown order; a client that stops reading could block quitting | `04fbdd3`, `158da6f` |
| Low | Extensions could load from the current directory when `HOME` was unset; `baccan_ctl.py` ran a binary found under the current directory | `3f12e0c`, `04fbdd3` |
| Low | CI workflows had more token access than needed | `aa8b5a3` |
| Docs | Broken decision links; README, guide and site overstated plugin crash isolation | `3204015`, `9c6f45c` |

The yabridge change may be related to the stuck notes reported with Windows plugins earlier. This
was not verified.

## Open: to decide before publishing

### Security

1. **The HTTP MCP transport has no authentication.** It is off by default and must stay off until a
   per-user token exists: any local user who can reach it can edit the project and save, export and
   import files with the app's rights. Only settings changes are refused now.
2. A project received from someone else may still reference *audio* files outside its own folder,
   and saving embeds them. Proposal: ask the user to relink or confirm external references.
3. Release supply chain: pin `linuxdeploy` and third-party actions, add `URL_HASH` to every
   `FetchContent`, check out a fixed ACE-Step commit in `workers/acestep/install.sh`, require HTTPS
   and checksums for model downloads, split the release job so only publishing can write.
4. The extracted-audio cache is keyed by CRC32, size and name: use SHA-256.
5. `stb_vorbis` is pinned at 1.25, newer than the version the 2023 reports describe; whether each
   report is covered was not checked. Decoding Ogg through FFmpeg when available would reduce the
   exposure.

### Stability (real plugins and hardware)

| Severity | Problem | Proposal |
|----------|---------|----------|
| High | CLAP plugins with several audio ports get fewer buffers than they declare (`clap_host.cpp`): a multi-output instrument can write through invalid pointers | Preallocate every declared port, as the VST3 host does; test with a real multi-out plugin |
| High | Plugins are destroyed on the graveyard thread, including their editor (`graveyard.cpp`, `audio_graph.cpp`) | Hand plugin destruction to the main thread; close editors before retiring strips. **Try by hand:** delete a track while its plugin editor is open |
| Medium | Device slots and parameter tables change while the audio thread reads them (`channel_strip.cpp`, preset and state loading) | Load state before installing; publish slots atomically |
| Medium | Plugin windows may call a device that was just freed (`app_shell.cpp`, `plugin_window.cpp`) | Close orphaned windows before processing window events |
| Low | A lingering wineserver can hang the yabridge thread; CLAP `init`/`deinit` per instance; extensions calling the host from their own thread; a hung `nvidia-smi` defeats its timeout; a full graveyard leaks | Individually small |

### Claims that do not match the code

Fix the code or the text before publishing.

- The out-of-process plugin sandbox (`sandbox_host.*`) is not used by the application, although the
  ROADMAP (M10), the CHANGELOG and the SPEC present it as done.
- Multi-core processing (`rt_thread_pool.*`) is never switched on.
- Installed-model checksum verification (`ModelManager::verify`) cannot be reached from the UI, MCP
  or CLI.
- ALSA device de-duplication (`simplify_alsa_list`) is not called: Settings lists `hw:` and
  `plughw:` for the same card.
- Automation tests exercise `evaluate_automation_lane`, while the engine has its own copy.

### Dead code and leftovers

Nothing was removed. Candidates, largest effect first:

- `tools/publish_baccan_org_submodules.sh`: a one-off script that force-pushes, with outdated names.
  Delete before publishing.
- `assets/demo/first_playable_demo.wav` (1.7 MB, installed, referenced only by the CHANGELOG).
- Old engine API used only by tests (`setup_default_m2_session`, `add_track`/`remove_track`,
  `render_offline_to_wav`, `begin`/`stop_recording_capture`, about 90 lines); the `SetBpm` command;
  `CommandBus::enqueue_async` and its queue (the SPEC still requires it); small unused methods and
  fields in the UI, plugin and audio headers.
- The "Dear ImGui demo" menu item ships in release builds.
- `baccan-plugin-worker --version` printed an outdated version string; the CLAP host URL, the dummy plugins, the
  CHANGELOG links and the ROADMAP still point to the old GitHub account; the `baccan_ctl.py` header
  names the wrong XDG variable; `project_session.hpp` says autosaves are `.baccan.json`.
- The standalone `baccan-synth` CLAP build assumes 48 kHz.

### Duplication

In order of value: atomic file writing in `tune_service.cpp` and `zip_archive.cpp` (could use
`core/atomic_file.hpp`); a second pitch tracker and a loudness estimate without K-weighting in the
AI DSP worker; the CLAP wrapper code shared by the three plugin suites (about 320 lines); device
parameter and preset boilerplate (about 300); XDG folder helpers (about 8 places); five file-name
sanitizers; repeated blocks in the MCP server and the export dialogs; test helpers (about 250).

### Smaller notes

- `SIGTERM` does not quit the app while the project has unsaved changes.
- A Baccan Spectrum whose spectrogram is hidden but open keeps computing on the UI thread.
- Making the repository public also publishes the author e-mail address stored in every commit.
  Decide before publishing whether to keep it.

## Not verified

- No real third-party plugin (native CLAP / VST3 or yabridge) was run against the host changes:
  only the test plugins.
- No real audio hardware, no listening, no use with a mouse.
- RealtimeSanitizer sees only what the tests execute, and only what is reached from the two marked
  functions (`process_block_inputs` and the JACK process callback, which the tests do not drive with
  a server). The ALSA thread loop and its live MIDI handling are not marked.
- With `--mcp-stdio` there is no frame loop, so main-thread plugin work that is now deferred is not
  served there: a CLAP `on_main_thread` asked for from another thread never runs, and a VST3 edit
  controller learns of automated values only when the state is saved.
- Undo and redo were not part of the sanitized app run (the unit tests cover them).
- Builds without FFmpeg, and the compiler versions used by CI.

# Changelog

All notable changes to this project are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project adheres to [Semantic Versioning](https://semver.org/).
Pre-releases follow the `v0.1.0-alpha.N` scheme (one per milestone, see [ROADMAP.md](ROADMAP.md)).

## [Unreleased]

### Baciccia sound setup

- Optional setup helper installs the CC0 Rubner Double Bass, Osiris Piano, Black and Blue Basses,
  Virtuosity Drums and VSCO 2 CE directly from their pinned upstream archives or from the same ZIPs
  offline. Checksums, explicit consent, source credits and installation outside Git.

### Publication hardening

- Optional MCP HTTP now requires a bearer token (`BACCAN_MCP_HTTP_TOKEN`). Unix socket and stdio clients are unchanged.
- Downloaded build dependencies, linuxdeploy and the AppImage runtime are checked against pinned SHA-256 digests. GitHub Actions are pinned to commit SHAs.
- Source installs include and locate the SDL3 runtime when built from source; AppImage build and release publication have separate permissions.
- The CLAP host supplies preallocated buffers for all declared audio ports, keeping auxiliary outputs out of the stereo mix.
- Native plugin windows close before slot replacement or track removal, and retired hosted plugins are destroyed on the graph owner thread.
- Received containers must embed their audio. Legacy text projects can only resolve audio within
  their folder; private autosave recovery still resolves the user's recording paths.
- Extracted audio uses a SHA-256 cache key instead of CRC32 and is staged in unique temporary files.
- SFZ parsing avoids repeated scans of long opcode lines, bounds MIDI control values before integer conversion, keeps sample symlinks inside the library root, and converts non-UTF-8 metadata to UTF-8.
- Sampler and EQ DSP guard non-finite MIDI expressions and interpolator fractions, flush denormals, prevent program retirement overflow, and allow `baccan-fx.clap` to link under sanitizers.
- Fixed a `PlayerView` use-after-free during parameter drags; discarded stale audio-edit results and pending Sampler dialog results across project reloads; ordered recording capture flags; stopped wake callbacks and workers before `SDL_Quit()`.
- Deduplicated ALSA card choices in Settings, hid the Dear ImGui demo in Release builds, updated `baccan-plugin-worker --version` and repository URLs.
- Documented manual sound setup for Baciccia and the outstanding downloadable pack work.
- **Get sounds in Baciccia:** the verified CC0 libraries can be installed from the player window (with a consent step showing authors, licence, source, destination and space needed), over MCP (`player_sound_downloads`, `player_sound_install`, `player_sound_status`, `player_sound_cancel`) and with `baccan_ctl.py player downloads | install | install-status | install-cancel`. The app runs the same verified setup helper in its own process (Python 3 needed); progress is shown, cancel removes temporary files, and an installed library joins the browser.

### Limiter follow-ups

- **Typed values over MCP are exact for the Baccan Limiter:** `value_text` "5 ms" sets 5.0 ms (it was the nearest step of the
  generic reader, 4.95 ms), as the app's own *type a value* box does. The unit and the range are still checked, and a
  value out of range is still reported as clamped. Plugins that read their own text (VST3, CLAP) get the same.
- **The compressor's preset *Brickwall Safety Limiter* is now *Soft Safety Limiter*** (it is a soft limiter after a fast
  compressor, not a brickwall). The old name still loads it (`plugin_load_preset`, the CLI) and saved favourites follow the new name.
- **FL Studio import:** a limiter (Fruity Limiter, L1, Pro-L, any effect named limiter that is not also a compressor) becomes the
  Baccan Limiter at its defaults instead of the compressor.

### The preset player is called Baciccia

- The instrument that plays sound packs and SFZ libraries is now shown as **Baciccia** (a Genoese
  nickname, chosen by the maintainer): in the Inspector, the View menu, the Browser, the new track's
  name, the guide and the MCP / CLI descriptions. Its id `baccan.player`, file formats and tool
  names are unchanged, so earlier projects open as they were (their tracks keep the names they had).

### Switch any effect off and on from the lists

- Every effect, whatever its format, has a **power button** on its line in the Mixer strip and on its
  row in the Inspector's effects list: bypass it and turn it back on without opening or removing it
  (one undo step each, saved with the project; disabled on a frozen track). A bypassed effect is
  dimmed, and the Inspector row says *Bypassed*.

### Window and layouts

- **The window opens as it was left:** its size, whether it was maximised or full screen, and its
  position where the platform allows it (not on Wayland), kept in `settings.json` (`window`) and
  brought onto a display that is there (a saved size larger than the screen, a monitor that is gone,
  a different scale). The first start opens as before; `BACCAN_WINDOW_SIZE` and `--reset-layout`
  ignore the saved state. Read it over MCP (`baccan://window`) or `baccan_ctl.py layout window`.
- **Named layouts (View → Layouts):** save the arrangement of the panels under a name (dock tree and
  sizes, which panels are shown, the ones in their own windows), load one with a click (applied
  between two frames, scaled to the window as it is), rename, delete, update one with the current
  arrangement, and *Reset to the default layout*. Up to 50, names up to 64 characters checked as you
  type; one file each in `layouts/` next to the settings, written atomically; a damaged file is
  listed with its reason and skipped. Settings → Interface → Layout opens the same dialogs. The last
  arrangement is still restored at every start, and old arrangements are never reset automatically.
- **MCP / CLI:** `layout_list`, `layout_save` (`replace: true` to overwrite), `layout_load`,
  `layout_rename`, `layout_delete`, `layout_reset`, resources `baccan://layouts` and
  `baccan://window`; `baccan_ctl.py layout list|save|load|rename|delete|reset|window`. A headless
  session lists, renames and deletes layout files; saving, loading and the reset need the window.
  Changes are refused over HTTP, as for `settings_set`, which now refuses `window`.

### Baccan Limiter

- **A true limiter** (`baccan.limiter`, also in the `baccan-fx.clap` bundle): a look-ahead
  true-peak brickwall with Input Gain, a Ceiling in dBTP (-12 to 0, default -1), Release with an
  *Auto* (program-dependent) switch and a short hold, Look-ahead 1-5 ms and Stereo Link. The output's
  sample peak never passes the ceiling and its true peak (4x, ITU-R BS.1770) stays within 0.1 dB of it (tested on square
  waves, sine bursts, inter-sample peaks and +12 dB noise, 44.1-192 kHz). The look-ahead is reported
  as latency, so the mixer keeps the other tracks aligned; below the ceiling the audio passes bit for
  bit. Five presets: *Transparent Master*, *Streaming (-1 dBTP)*, *Loud Master*, *Drum Catch*,
  *Vocal Safety*.
- **Its editor shows what it does and how:** a five-second history with the ceiling as a line you
  can drag, the input, the output under the ceiling and the reduction in its own lane; a close-up of
  the last peak it caught (input and output waves, the ceiling, the removed part shaded, the gain
  coming down during the look-ahead; held when the song stops); meters with the ceiling marked and an
  over lamp that stays dark; the latency in ms and samples, the output's true peak and loudness.
- MCP `analyzer_read` and the CLI `readings` report it (ceiling, true peaks, reduction, `over`,
  `overs`, `safety_clips`, look-ahead, latency, loudness, `bypassed`). Randomise never moves the
  Ceiling, the Input Gain or the Look-ahead. The Bus Compressor is unchanged; its preset *Brickwall
  Safety Limiter* is a soft limiter, as the user guide now says.

### First-party plugin editors (interface stage 3)

- **One header for every editor**, in the Inspector and in an editor's own window: name, previous /
  next preset with the preset in use (*Custom* when edited) and a favourite star, **A/B compare**
  (saved with the project), **randomise**, **bypass** (effects; skipped on the audio thread, no
  latency) and a ⋯ menu. New MCP tools `plugin_set_bypass`, `plugin_compare`, `plugin_randomize`,
  `plugin_load_preset` with `step`, `plugin_list_presets` with `current` and `favorite`; settings
  `favorite_presets` and `randomize_amount`; CLI `bypass`, `compare`, `randomize`, `preset-step`,
  `favorite`.
- **The Bus Compressor has a designed editor:** a five-second history with the gain reduction from
  the top (compressor and soft limiter told apart), the transfer curve with the live operating point
  and draggable threshold and ratio, meters with peak hold and the deepest reduction, a clear mark
  when a sidechain key drives the detector, and the output's peak, true peak and loudness. The sound
  is unchanged bit for bit. Readings over MCP (`analyzer_read`) and the CLI (`readings`). Its labels
  now say what it is: a compressor with a soft (tanh) limiter, not a brickwall limiter.
- **Inspector:** the compressor, EQ, Voice and analyzers draw their display in place; other devices
  get one card per parameter group (the Multi-Wave synth's *OSC 1* is one card again) with a picture
  of what the group does (waveform, filter curve, envelope, reverb tail, echoes, chorus sweep),
  reflowing 3 → 2 → 1 columns. Clicking a device line scrolls to its editor.
- **Drum Machine:** pad names wrap onto two lines instead of being cut; Load, Clear and Audition are
  icon buttons.
- `baccan_ctl.py`'s headless child now ends with the script (also when a test times out).
- **Review fixes:** a built-in or CLAP effect turned back on after a bypass starts clean (no old
  echoes; VST3 and sandboxed ones are not reset yet); a bypassed
  compressor shows no activity and `analyzer_read` says `bypassed`; undo of randomise, a preset or
  A/B on a third-party plugin restores its earlier values; randomise leaves output levels alone; the
  compressor's history has a reduction lane above the levels and the output as a continuous line.

### A redesigned main window (interface stage 2)

- **Transport on one row:** undo / redo, stop / play / record, one block for position, tempo (drag
  or double-click to type) and metre, then loop, metronome, count-in, punch and automation recording
  as icons with tooltips. The audio state and the DSP load are two chips at the right (XRuns light
  the load chip in red; backend, sample rate, block size and frame rate on hover). The second status
  row is gone. In a narrow window the row folds its least used parts into a menu instead of wrapping.
- **Panels are tabs:** no triangle and no close button on the dock nodes; pop-out and the panel menu
  appear at the top right of a panel while the pointer is over it, and a tab's close button while the
  tab is hovered.
- **The Inspector** replaces the Device Rack (same panel, right column): the selected track's
  instrument, effects (with *Add effect*), output and sends, and the selected clip, then the chosen
  device with its plugin, presets and knobs as before, and the keyboard strip on one row.
- **Track headers** show the instrument and a small meter; R A M S appear on hover or when on.
- **Mixer strips** are cards: a compact device list, one pan knob, the fader with its dB value, M / S
  pills; the sends open from a pill (and are in the Inspector).
- **Browser:** a search field and filter chips. **Timeline and Piano Roll:** snap as a magnet with
  its step, loop and zoom as icons, the note tools as icons.
- **Responsive default layout:** *View → Reset layout* builds it for the window's size: Browser left
  and Inspector right in wide windows, the Browser beside the Inspector in narrower ones, and
  everything but the Timeline as tabs under it in small ones. The Piano Roll is a tab beside the
  Timeline. Layouts saved before are kept; the Transport takes the height of its one row.
- **An empty song** shows how to start: *New MIDI clip*, *Instrument track*, *Audio track*, *Open a
  project...*, *Open the demo song*.
- **Fixed:** the tempo value and the time signature no longer overlap at the start of the Timeline.
- Every control that moved is listed in [docs/UI_DESIGN.md](docs/UI_DESIGN.md#where-every-control-went).

### Numbers that change no longer move the interface

- **Fixed:** the Transport shook while playing: CPU, XRuns, frame rate and the position counter
  pushed the controls beside them by a few pixels. All digits are now equally wide and each live
  value has its own slot; the Master loudness readings and the progress of a background job keep
  their place too.

### Piano Roll: play one clip, move the playhead, hear the notes

- **New:** *Song / Clip* in the Piano Roll repeats the clip shown there with its track alone (MCP `transport_set_play_scope`, `play_scope` in the project summary, CLI `play-scope`).
- **New:** click or drag on the Piano Roll's ruler to move the playhead; the Timeline scrolls to it.
- **New:** notes sound when added, clicked or dragged to another pitch in the grid.
- **Fixed:** starting from a beat, or repeating a loop, could skip a note that begins exactly there.

### A redesigned interface, stages 0 and 1: faster, two themes, nothing cut off

- **Faster:** idle UI work on a 56-track project fell from about 18 % to 3 % of a core (frames that
  would not change are no longer drawn; the Master loudness and spectrum analysis runs on its own
  thread and no longer moves 4096 samples per sample); dragging a clip or a knob costs about a third
  of what it did (no project copy per mouse move, the audio graph re-synced at most every 50 ms
  during a drag); mixer strips out of view are not drawn ([docs/UI_DESIGN.md](docs/UI_DESIGN.md)).
- **Two themes:** Graphite (dark) and Daylight (light), in Settings → Interface → Theme and over
  MCP / CLI (`settings_set path=theme`). Every colour, including the effect editors', follows it.
- **Fonts and icons:** Inter and Lucide icons are bundled (licences in `assets/fonts`).
- **Nothing overflows:** toolbars wrap, long names are shortened with "…" and shown in full on
  hover, the Browser's tabs turn into icons and then a drop-down instead of hiding behind arrows,
  the Device Rack's *Presets...* menu moves to the next row in a narrow panel. Sizes now follow the
  UI-scale setting everywhere (strips and canvases stayed at 100 % while the text grew).
- **Fewer buttons:** the *Float* / *Detach* / *Dock* button became a panel menu (⋯); the Transport
  shows icons for play, stop, record, metronome, loop, undo and redo; the Timeline's four
  *+ Inst / + Audio / + Aux / + Group* buttons became one *+* menu.

### The window keeps responding, and says what it is doing

- **Background work:** saving, autosave, opening a project, crash recovery, demo songs, Export Audio /
  Stems, the settings file and the Wine plugin search run off the UI thread. Changes made while a
  file is written stay unsaved; quitting waits for a save in progress; nothing can edit a project
  while another one is being opened. Work that third-party plugins need on the UI thread (their
  state when saving, creating them on open, renders that use them) is announced before it starts;
  a plugin chosen in the Device Rack is not yet ([docs/ACTIVITY.md](docs/ACTIVITY.md)).
- **Activity indicator** at the top of the window: one job by name and progress, several by number;
  hover for the list of every job with progress and Cancel; a tick or a cross when one ends.
- **MCP / CLI:** `baccan://activity`, `activity_cancel`, `baccan_ctl.py activity`. In the window,
  `project_save`, `project_open`, `export_mix`, `audio_analyze`, `export_stems` and recovery answer
  once done without holding the UI thread; tool calls wait while a project opens.
- **Slow-frame logger:** UI frames over 50 ms are written to stderr with the part that took the time
  (`BACCAN_SLOW_FRAME_MS`).

### Preset library and installed instruments of third-party plugins (D-028)

- **New:** the presets saved for every plugin are listed without loading any (`preset_library`, Browser → *My Presets*, CLI `presets list`), with a description to compose with (category, tags, instrument, articulation, playable range, keyswitches, controllers) and, when one cannot be used here, the reason. `preset_apply` puts one on a track in **one undo step**, loading its plugin when needed; `preset_set_info`, `preset_delete`; `plugin_save_preset` takes `info`.
- **New:** an instrument catalogue built from declarative **instrument definitions** (`assets/instrument-definitions/`, plus your own folder): library instruments such as Kontakt's, named from their paths (`instrument_catalog`, `instrument_load`, `instrument_capture`, Browser → *Instruments*, CLI `instrument`). The first time, a person loads the file in the plugin and Baccan captures it; afterwards it loads in one step. One definition ships, for Kontakt libraries installed by Native Access; how to write more: [docs/INSTRUMENT_DEFINITIONS.md](docs/INSTRUMENT_DEFINITIONS.md).
- `plugin_open_editor` also opens a third-party plugin's own window.
- **Fixed:** loading a user preset of reFX Nexus (and any VST3 plugin with MIDI controller parameters) wrote its "MIDI CC" parameters back as 0, which silenced it in renders and after reopening the project. Such parameters are no longer saved in presets and are marked `midi_controller` over MCP. `plugin_save_preset` no longer saves a plugin's defaults while it is still loading.
- **Fixed:** a captured Kontakt instrument came back silent: parameters read before it was loaded were written over its state. With a plugin state, a preset now keeps only the parameters set from Baccan, and applying it replaces the project's settings of that plugin; a VST3 plugin's values and names are re-read when it announces a change.
- Preset files are now `format_version` 3 (optional `meta`); version 1 and 2 files still load, and when they hold a plugin state only the state is applied.

### Complete control over MCP and the command line

- **New:** edit the notes of an existing clip (`midi_add_notes`, `midi_update_notes`, `midi_delete_notes`), move clips in time and between tracks, set their length, delete several; start and open projects; `audio_analyze`, `export_mix`, `audio_waveform` with zero crossings; parameters by the text they show, with the choices of every switch; metronome, audition, undo history, player zone map, sampler spread / move slice, drum pad clean-up and credits.
- **CLI:** `tools`, `do`, `call`, `resources`, `read` and `batch` reach every tool and resource. Without a running application it now **stops** instead of working on a throw-away project; `--headless` asks for that. Headless sessions have settings, automation recording and projects too.
- **Behaviour changes for clients:** unknown arguments refuse the call; consecutive changes of one parameter are one undo step; an instrument can no longer go into an effect slot; trimming past a clip's end is refused; finished audio edits and player loads stay readable by job number; `export_mix` takes an absolute path and a standard sample rate; `clip_duplicate` and `clip_paste` do all or nothing (the window still pastes what fits).
- **Fixed:** about 28 tools failed without saying why; unknown settings answered `ok`; two invalid tool schemas; `player_library` did not say it was cut; batch parameter changes skipped unknown names in silence; zone positions of the Audio Editor are described correctly.
- **New after the second audit ([docs/AUDIT_MCP.md](docs/AUDIT_MCP.md)):** `transport_panic`, `audio_preview`, `analyzer_read` (live Meter readings), `autosave_recover` / `autosave_discard`, `extension_action_run`, `plugin_scan`, `midi_edit_controller_point`, `snap_to_zero` for zone points and selections; the project summary gives the file and the unsaved flag; `midi_add_notes` takes note names.
- **Fixed after the second audit:** `audio_waveform` counted trimmed clips from another origin than the Audio Editor; CLI `audio edit` crashed after a whole-clip edit; a value typed in a foreign unit was applied; duplicating or pasting onto a frozen track reported clips that were not made; several tools answered `ok` for what they did not do; settings accepted wrong types; one undo step could reach across a save.

### Sound catalogue and a browser by category (M32, first part)

- The preset player knows the CC0 libraries of [docs/SOUND_PACKS.md](docs/SOUND_PACKS.md): **245 instruments** with readable names in **12 categories**, **presets** for each category as buttons, and a similar level from one instrument to the next. 48 broken or redundant programs are left out ([docs/SOUND_CATALOG.md](docs/SOUND_CATALOG.md)). The libraries are not changed, and must already be on the computer.
- The player's browser opens on the categories; search also finds file names. MCP `player_library` takes `category` and reports counts; `player_open_editor` and CLI `player open` take a category; `player list --category`.

### Removed: generative AI inside the application (D-027)

- The AI panel, the ACE-Step backend, AI jobs, the model manager and the GPU probe are gone, with MCP `ai_job_*`, `ai_backend_install`, `ai_suggest_params` and `baccan://ai/*`, and CLI `ai`. None of it was in a release. The MCP server, the CLI and the model-free helpers (`ai_audio_to_midi`, `ai_separate_stems`, `ai_auto_mix`) stay; Settings → *MCP / AI* is now *MCP*.

### Fixed: sampler and player windows

- Giving a track the preset player while the sampler window showed it (or the other way round) left the old window in front, with no instrument in it. The other window now takes its place.

### Render in place

- **A part of a track can be rendered in place:** *Render in place* on the selected clips writes them, effects included, to an audio clip on a new track below and mutes them; the rest of the track keeps playing. The whole-track *Bounce* is now called *Render in place (new track)*.
- **Mute clips:** a clip can be switched off without deleting it (MCP `clip_set_muted`, CLI `clip mute` / `clip unmute`; `track bounce --clips`).
- **Fixed:** bouncing a track dropped its volume, pan and send automation from the new track.

### Fixed after the second audit ([docs/AUDIT_2.md](docs/AUDIT_2.md))

- **Stuck notes at the loop end:** a sampler or player note that ended exactly at the loop end kept sounding when the loop end fell on a block boundary (for example a 4-bar loop at 120 BPM and 48 kHz).
- **SFZ programs with limits:** regions no longer copy what they inherit (a crafted file could ask for terabytes); `#define` values and the lines they make are bounded, and a program with more than 2^20 opcodes is refused. Every local CC0 library program imports exactly as before.
- **Sound packs:** a pack with very many authors, or with instruments naming one large file many times, no longer takes minutes to read; the player window looks through the sound folders without freezing.
- **`ai_auto_mix` equalizer:** with `apply_eq` it set the high-pass filter and the mid frequency instead of the low and high shelves; it now changes only the low and high shelves, by name.
- **Undo memory:** audio held only by the undo history (replaced sounds, edited-away audio) stays under 4 GiB; the oldest steps go first, never the newest, and the status bar says so.
- **Player loads:** quick picks read one instrument at a time; many default values and presets in a pack load in one pass; presets past the 63 a sound keeps are reported.
- **Sampler drags** stop, with a message, when the zones change under them (MCP, Audio Editor) instead of undoing that change.
- **Limits for received projects:** a tempo stretch longer than two hours is refused and shown as failed; a sampler or player loaded from a project holds at most 4 GiB of audio (the rest is noted); opening a project always leaves 1 GB free on the cache's disk.
- **Opening a pack's `pack.json`** reads it on the loading thread instead of the window's.

### Preset player and sound packs (M31, D-026)

- **A new instrument, Baccan Player** (`baccan.player`, working name): pick a sound, one click, play. A browser of your sound folders, the authors and licence always shown, drawn envelope and tone curves, a few macros, a key / velocity map and *About this sound*. 21 parameters, 12 presets plus the instrument's own.
- **Sound packs:** a folder with `pack.json`; a pack that does not name authors, source, version and licence for every sample is refused.
- **SFZ import** (a documented subset); everything it cannot reproduce is listed, never dropped silently. Credits come from files beside the library.
- Projects keep the samples they use and the sound's credits. MCP `player_*` tools, `baccan://player/credits`; CLI `baccan_ctl.py player`. See [docs/PLAYER.md](docs/PLAYER.md).
- The sampling engine gained per-zone envelopes with hold, exclusive groups, round robin by count, random layers and per-zone velocity sensitivity.

### Fixed: audio loading

- **24-bit (and other "extensible") WAV files loaded as silence** everywhere in the application: audio clips, drum pads and the sampler.

### Baccan Sampler (M30, D-025)

- **A new instrument, Baccan Sampler** (`baccan.sampler`): up to 512 zones with key and velocity ranges, root key, tuning, gain, pan, start / end, forward and until-release loops with crossfade, one-shot, reverse, choke and round-robin groups; 64-voice polyphony, windowed-sinc interpolation, amp and filter envelopes, multimode filter, mono / legato with glide.
- **Sound in:** load or drop files, *Send to Sampler* from an audio clip, record an input or the live mix on the fly (auto trim, root key detection), resample the loop region of a track or the Master.
- **Three views:** Classic (start, end and loop points on the waveform), Slice (transients, beats or equal parts onto the keys, optional MIDI clip), Zones (multisample map over keys and velocities). *Edit audio...* opens the zone's sample in the Audio Editor.
- **Sound shaping:** drawn amp and filter envelopes, filter curve, drive, two LFOs with six shapes, a four-slot modulation matrix, the track's effects from the instrument; 44 parameters and 12 presets.
- **WAV `smpl` chunk:** loop points are read when a file is loaded, and the root note when the file names one; single-cycle waveforms load looped and in tune.
- **Credits:** author, source and licence on every sample (sampler zones and drum pads), filled for recordings and resamples, editable under *About*, readable over MCP and the CLI.
- **Library credits come by themselves:** a sample loaded into the sampler or a drum pad from a library with a `credits.json`, `CREDITS.json` or `SOURCE.json` takes its authors, source and licence; the Player looks up to ten folders above instead of six.
- Zones are saved in the project and embedded in `.baccan`; every change is one undo step. MCP `sampler_*` tools, `baccan://sampler/zones`, `zone_id` on the Audio Editor tools; CLI `baccan_ctl.py sampler`. See [docs/SAMPLER.md](docs/SAMPLER.md).

### MCP fixes

- **MCP tools no longer answer `ok` to requests they did not follow** (found by testing local models). `clip_create_midi` refuses a clip with a wrong, missing or unknown note field instead of putting a default note in its place; `automation_set_lane` refuses a missing or misspelt `points` and an unknown target; `track_set_color` also takes `color_hex` (`#RRGGBB`) and refuses a fully transparent colour; `plugin_load` lists the valid built-in ids for an unknown one and says why a slot refused. `mixer_set_strip` says to silence a track with `mute`.
- **`plugin_load` no longer swaps an effect unasked** (behaviour change for MCP clients and `baccan_ctl.py`). Without `slot_index` an effect goes into the first free slot instead of slot 0; a slot that holds one is refused unless `replace: true` (CLI `--replace`); emptying needs a `slot_index`, and `insert_fx` with `slot_index` -1 no longer reaches the instrument. Loading an instrument still swaps it. Replies name what left the slot (`replaced`), and Master loads report their `instance_id`.
- **`clip_split` and `track_move` say why they changed nothing.** `clip_split` needs `at_beat`; `track_move` needs a whole `to_index` (a negative one used to send the track to the end, a missing one to the top), returns the `index` the track ended at and lists a limited one in `clamped`.
- **`plugin_load` refuses a plugin that does not exist** (it used to answer `ok` and leave an empty device), and a call without `plugin_id` no longer empties the slot.
- **MCP refuses normalized values outside 0..1** in `plugin_set_param`, `plugin_set_params_batch` and `automation_set_lane` instead of clamping them (a fade written in dB became silence); nothing changes when one value is refused. `mixer_set_strip` and `send_set_routing` still limit dB and pan, and now say so in `clamped`.
- **Automation units are documented** in the tool schema and in [docs/AI_LAYER.md](docs/AI_LAYER.md); `send_gain` is listed as a target.

### Audio follows the project tempo (D-022)

- **Recordings and freeze / bounce renders follow the project tempo.** They remember the tempo they were made at; at another BPM they play faster or slower, keep their place and length in beats and their pitch. Tempo steps and ramps are followed too, also by takes recorded across them. Imported files and existing projects keep their natural speed and sound as before.
- **Clip menu ▸ Tempo** (selected audio clips, one undo step): follow the project tempo or keep natural speed, keep the pitch or let it follow the speed, and set the source BPM by hand. MCP `clip_set_tempo`, `follow_tempo` / `source_bpm` on `clip_create_audio`; CLI `baccan_ctl.py clip tempo`.
- **Stretching happens in the background:** a tempo change returns at once (also while dragging the BPM over 5-minute takes), the clip plays in time from its source until the new stretch is ready, then crossfades to it. Export, freeze, bounce, stems and *Save as sample* render the same stretch.
- **The new stretch keeps drum hits whole and on time** (within 1 ms from 0.5x to 2x in the tests); the older fixed-rate stretch, used by FL Studio imports, is unchanged.
- **Fixed:** changing the tempo moved the audio inside clips that had been trimmed at the front.

### Security and stability (pre-publication audit, see [docs/AUDIT.md](docs/AUDIT.md))

- **Files from other people:** a received project can no longer make a save embed files that are not audio, or open URLs; damaged or crafted projects, presets, FLP and ZIP data are errors instead of crashes or runaway extraction; names that are not UTF-8 no longer break saving; settings, presets and autosaves are written atomically.
- **MCP:** malformed requests no longer end the app; settings cannot be changed over HTTP (which still has no authentication: keep it off); the socket is owner-only; `midi_export` writes only MIDI files.
- **Audio engine:** fixed a use-after-free when the project changed twice between two audio blocks, an out-of-bounds write with ALSA cards that have more than 8 capture channels, and a read past the buffer when a plugin state exceeded 16 MiB.
- **Plugins:** parameters can be changed from several threads safely, and VST3 / CLAP main-thread functions are no longer called from the audio thread.

### Added

- **Baccan Voice** (`baccan.voice`): a voice chain with a **dynamic de-esser** (S, Z, SH; level independent; shelf, bell or wideband) and a **dynamic de-plosive** (P, B; 5 ms look-ahead, compensated), then gate, compressor and tone, *Listen* to what a cleaner removes, gain-reduction meters and history, 10 presets for spoken and sung voice and its own editor. On synthetic voices: "S" -9.2 dB, a lone pop -22 dB below 120 Hz (-14 dB on a vowel), vowels untouched; not yet judged by ear. See [docs/VOICE_AND_EQ.md](docs/VOICE_AND_EQ.md) and D-023.
- **Graphical equalizer.** *Baccan 3-Band EQ & Drive* is now **Baccan Equalizer** (same id): response curve over the live spectrum, draggable nodes (wheel for Q, double-click to add or switch off, right-click for the type) and **six parametric bands** (bell, shelves, 12 / 24 dB cuts, notch) appended after the original parameters. They are off by default: old projects, presets and automation sound exactly as before. Six new presets; a user preset saved earlier switches the new bands off.
- **Fixed:** `baccan-fx.clap` could not be loaded (an unresolved symbol since the device factory was added to it).
- **Automation lanes can be seen and deleted.** *A* on a track now shows every lane (before, one at a time behind *Target…*), each with its own *Delete*; *Delete all* removes a track's lanes in one undo step, and the lane's right-click menu can clear the whole project. The Timeline scrolls vertically (wheel over the track headers, or the bar on the right).
- **Audio Editor** (a waveform editor for one audio clip, in the spirit of Edison): double-click an audio clip or *Edit audio...*. Zoom to single samples, sample-accurate selection, preview of the selection with loop; trim, split, selection to new clip, cut, copy, paste, delete, silence, fades, gain, normalize to peak or LUFS (with a true-peak limit), remove DC, reverse, convert to mono, print pitch edits, save as sample; peak, true peak, RMS and loudness of the selection. Files are never overwritten (each change writes a new file for that clip), every change is one undo step, long files are processed in the background. Clips that follow the project tempo are edited on the take and stay on its beats. MCP `audio_clip_info`, `audio_clip_edit`, `audio_edit_status`, `audio_editor_open`; CLI `baccan_ctl.py audio ...`. Tested with synthetic signals and input, not yet by ear. See [docs/AUDIO_EDITOR.md](docs/AUDIO_EDITOR.md) and D-024.
- **Pitch editor: robotic correction and styles.** A per-note *Robotic* (hard tune) switch holds the pitch exactly on the note with instant jumps; the *Style...* menu applies *As sung*, *Gentle*, *Tight*, *Robot*, *Robot, one pitch*, *Deeper* or *Brighter* to the selected notes. MCP `tune_correct` `style` / `tune_set_note` `hard`, CLI `tune correct --style`, `tune set --hard`.
- **Pitch editor: drag preview.** Clicking or dragging a note plays the voice at its new pitch, a reference tone, or nothing (remembered setting).
- **Convert to mono** in the audio clip menu (*Mix left + right*, *Left channel only*, *Right channel only*): writes a new one-channel file, keeps the original, one undo step for the selected clips.
- **More analyzers** (M26, `baccan-fx`), all pass-through (bit-exact), with their own editors that adapt from a small window to a large one, factory presets and MCP / CLI control:
  - **Baccan Vectorscope** (`baccan.vectorscope`): goniometer or polar picture, correlation meter with the history and the lowest value of the last 20 s, balance and width, auto gain.
  - **Baccan Meter** (`baccan.meter`): peak and RMS bars with held peaks, maximum sample peak and true peak since reset, over counter; horizontal or vertical by window shape. It reads every sample, also with the editor closed. *Reset* in the editor, or flip the `reset` parameter.
  - **Spectrogram** in Baccan Spectrum: *View* = Curve / Spectrogram / Both (the curve over a waterfall on the same frequency axis), 2–20 s of history that scrolls with audio time.
  - **Zoom and freeze** in Baccan Scope: wheel zoom, *Freeze* holds about a second of signal at 48 kHz, pan it by dragging or from an overview strip.
  - MCP `plugin_open_editor` and CLI `open-editor` show an analyzer's window.
- **Baccan Tune, stage 5: harmony tools.** *Harmony...* in the Pitch Editor turns a melody into extra voices; **Create harmony track** writes each one to a new audio track as an editable, pitch-edited copy of the clip (same audio, one undo step, optionally into a group). Intervals are steps of the key (thirds, fifths ...), exact octaves or fixed semitones, with presets (third above, third and fifth, small choir, octaves, doubled lead ...), level, pan, formant and a seeded timing / tuning variation. The key is suggested from the project's MIDI (else the clip's scale, else the melody) and can always be changed; voices give way to the project's chords where the sung note is a chord note. The editor shows how many voices are rendered. MCP `tune_suggest_harmony`, `tune_create_harmony`; CLI `baccan_ctl.py tune harmony-suggest | harmony`. Tested on synthetic voices only, not judged by ear. See [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md#stage-5-harmony-tools) and D-021.
- **Baccan Tune, stages 3 and 4: pitch edits are heard.** Edited clips play from the timeline in sync with everything else, in the editor's Play / Solo, and in export, stems, freeze, bounce and *Save as sample*. The renderer uses TD-PSOLA for voiced audio (formants preserved, optional formant shift) and overlap-add with locked onsets for moved unvoiced audio; untouched notes stay bit identical. While a note is dragged a background worker re-renders only what changed, previews long changes around the playhead and swaps the new audio in with a crossfade, with no lock or allocation on the audio thread. Splitting, duplicating, undoing and unfreezing keep the rendered sound; the editor and the timeline show *rendering* while it catches up. MCP `tune_get_notes` reports `render`; CLI `baccan_ctl.py tune wait`. Rendered audio is rebuilt after loading, never saved. Measured on synthetic voices only (pitch within 0.1 cents on steady tones, about 600x real time, a dragged note on a 60 s clip audible after about 4 ms plus a block); not yet judged by ear. See [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md#stage-3-the-renderer-and-the-live-preview) and D-020.
- **Fixed: frozen tracks lost their rendered audio.** Reopening a `.baccan` with a frozen track did not extract that audio, and the next save dropped it from the file.
- **Your own samples on the drum pads** (M29). Any audio file Baccan can read (recorded, saved with *Save as sample*, or from anywhere) can replace the synth voice of any of the 16 pads of the **Baccan Drum Machine**. The Device Rack has a pad editor: click or hold a pad to hear it, drop a Browser sample on it or use *Load...*, *Clear*, optional clean-up (trim silence, normalize to -1 dBFS, remove DC, short fades; non-destructive, can be changed afterwards) and per-pad **Gain, Tune, Start and Decay**, which are ordinary parameters (automation, MIDI learn, `plugin_set_param`). Every change is one undo step; the audio is saved inside the `.baccan` file; a missing file is shown as such, keeps its reference and plays the synth voice. Samples go through the pad group's level and the kit's Drive, Master Tone and Master Gain. MCP: `drums_set_pad_sample`, `drums_clear_pad_sample`, resource `baccan://drums/pads`; CLI `baccan_ctl.py drums pads | set-pad | clear-pad`. Not part of the standalone `baccan-drums.clap`, which keeps its 20 synth parameters.
- **Project harmony** (read-only): key and mode, chords per bar and the progression of the project's MIDI; MCP `baccan://analysis/harmony`, CLI `baccan_ctl.py harmony`.
- **Baccan Spectrum and Baccan Scope** (in the `baccan-fx` suite): two pass-through analyzers with their own editor window (Device Rack → *Open editor*). The spectrum has 1k–16k FFT, a logarithmic axis, L+R / Mid / Side / Left / Right, smoothing, peak hold, display slope and range, and a hover read-out with frequency, note and level. The scope has a waveform view (L/R or Mid/Side) with rising / falling trigger, an XY goniometer with a phosphor-style trail, and peak / RMS / correlation read-outs. Both have factory presets and the usual MCP / CLI control; the audio path is bit-exact. See D-018 for how first-party editors are drawn.
- **Design of Baccan Tune** (the pitch and time editor, in the spirit of Melodyne / Newtone): [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md), with the stages in the ROADMAP (M26). Stages 1 to 5 are implemented, see here; polyphonic analysis is not.
- **Baccan Tune, stage 1: the pitch-analysis library** (`src/tune/`, static library `baccan_tune`, pure C++20 with no UI or engine dependency, not used by the audio thread yet). `analyze()` turns a mono (or stereo / interleaved) buffer into a pitch track and a list of notes: probabilistic YIN with a Viterbi search over 10-cent pitch bins (50 Hz–1.6 kHz, 5 ms hop, frame error under 1 cent on clean harmonic tones), note segmentation with hysteresis, slides, level-dip splits and onset / release timing (within a few ms on clean material), and per note median pitch, deviation, drift, vibrato rate and depth. Offline and deterministic; cancel and progress hooks for a background thread; about 140× faster than real time. 31 tests on synthetic signals with a known pitch (`ctest -L tune`) and the `baccan_tune_report` developer tool that prints the cents-error table. Details, parameters, measured accuracy and limits: [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md#stage-1-the-analysis-library).
- **Baccan Tune, stage 2: the Pitch Editor.** *Edit pitch...* on an audio clip opens a dockable editor: the notes found in the clip as loudness-shaped blobs on a piano grid with the scale highlighted, the detected and edited pitch curves, ghosts of moved notes, a bar ruler, the waveform, an overview, smooth zoom and scroll and the playhead; pitch, time and split tools with semitone / scale / free snapping and fine drag, note edges, box selection, *Correct pitch*, key and scale, an inspector (offset, correction, drift, vibrato, formant, level, mute, timing), keyboard shortcuts and playback in the mix or on its own. Edits are non-destructive, undoable (a drag is one step) and saved on the clip, only once something was changed (older projects load and save unchanged); clip split, trim, merge and duplicate keep them. The analysis runs in the background with progress and cancel and is cached on disk. MCP `tune_analyze`, `tune_get_notes`, `tune_set_note`, `tune_split_note`, `tune_merge_notes`, `tune_correct`, `tune_reset`, `tune_cancel`, `tune_open_editor` and `baccan://tune/{track}/{clip}`, CLI `baccan_ctl.py tune ...`. Tried on synthetic recordings only. See [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md#stage-2-the-editor-and-the-edit-model).
- **MIDI recording keeps controllers:** the mod wheel, pitch bend, channel pressure and any CC you move while recording an Instrument track become lanes of the new MIDI clip (only where the value changes), in the same undo step as the notes.
- **Aftertouch (channel pressure):** a new event type reaches every instrument. Hardware channel pressure (`0xD0`) is played live, the Piano Roll's lane menu has an *Aftertouch* lane, curves play back (and rest at 0 when playback stops), survive split / trim / merge, are saved in the project and travel in MIDI files. The built-in synth adds vibrato with it (like the mod wheel; the larger of the two wins); CLAP plugins get a raw `0xD0` message and VST3 plugins get it through `IMidiMapping` (controller 128). MCP `midi_set_controller` kind `channel_pressure`, CLI `controller TRACK CLIP pressure ...`. Polyphonic (per-key) pressure is not included. Needs the plugin submodules at their M26 commits (the CLAP wrapper passes `0xD0`; the drum machine ignores pressure).

- **MCP / CLI: save the project and set its title.** `project_save` saves to the current file or, with a `path`, does a Save As (`.baccan` appended; the file becomes the current project, clears the modified flag and joins the recent list); `project_set_title` renames the project (one undo step). CLI: `baccan_ctl.py save [PATH]`, `baccan_ctl.py title "My Song"`. Before this an agent could build a whole project but not save it.
- **"Scrapyard Orbit" demo song** (`assets/demo/scrapyard_orbit.baccan`): an original sci-fi big-beat piece made only with built-in devices, generated by `tools/demo_songs/scrapyard_orbit.py` through MCP. It is now the **welcome song**: it opens on the very first start and again after a minor or major update (never after a patch release); the version stamp is kept in `settings.json` (`welcome_shown_for`). **File → Demo Songs** lists every bundled demo (Scrapyard Orbit and the First Playable test loop, which stays for quick tests); demos open untitled, so *Save* never overwrites the installed file. New demos are only ever added to the list (`src/core/demo_projects.cpp`).
- **Sample libraries and one save folder** (**Settings → Library**, also a *Libraries...* button in the Browser): add any number of library folders to list in the Browser, and choose the single folder new samples are saved to (default `<music folder>/Baccan Studio/Samples`, always listed). **Save as sample** in an audio clip's menu (also MCP `clip_save_sample`, CLI `clip save-sample TRACK CLIP [NAME]`) writes what the clip plays (trim, rate, gain, fades, no track effects) as a float WAV without overwriting.

### Changed

- **Mixer strips:** wider, with names and labels cut to fit (full text in the tooltip) and the same sections at the same height, so pan knobs and faders line up. The input shows **Mono / Stereo** as a button, with one level bar for mono and two for stereo; a stereo pair taken from two devices says so.
- **Recording a mono input** stores a one-channel WAV (it still plays on both channels).
- **`ai_separate_stems`** is labelled `method: "band_split"`: it splits an Audio Clip into three frequency bands (it never separated instruments), and now writes the WAV files next to the project's recordings (`.../Stems`) instead of a hidden folder in the config directory. `AiDspWorkerPool` keeps only its model-free helpers; its old in-process queue (no progress, no cancel) was replaced by the job manager.
- **Default layout:** now the maintainer's own arrangement: the Loudness panel sits under the Browser in the left column, the Timeline is wider than the Piano Roll and the bottom row is a little shorter. Existing `imgui.ini` layouts are untouched; *View → Reset layout* applies the new one.
- **Mixer:** the Master strip is now the first on the left and stays pinned while the other strips scroll horizontally (it used to be the last on the right).

### Fixed

- **Stereo clips drew only the left channel:** a take recorded on the right input looked empty. Stereo clips now show both channels.
- **Timeline menus:** after an action such as *Split* or *Duplicate*, the rest of the open menu read freed memory.
- **Timeline:** right-clicking a clip opens the clip menu again (*Edit pitch...*, *Save as sample*, split, merge, delete); the track menu replaced it as soon as it opened.
- **Baccan Scope's XY view was mirrored:** a signal only on the left pointed to the upper right, under the *R* label. It now points to the upper left.
- **Analyzer editors in small windows:** the controls wrap instead of being cut off, and a slider's value is no longer covered by its handle. One mouse gesture in an editor is one undo step.
- **Undo of a drum machine parameter did nothing audible:** the first change of a parameter that the project had never stored (any parameter of the drum machine and of other built-in devices without stored defaults) was removed from the project by undo, but the device kept the new value. It now goes back to the default.
- **Drum machine sample slot was unsafe:** the unused per-pad sample setter could free audio while the audio thread was reading it. It was replaced by a hand-over that never allocates, frees or locks on the audio thread.
- **Stuck notes in CLAP / VST3 / Windows (Wine) instruments when you stop or pause:** Stop, Pause, a loop wrap and Panic send "all notes off", but neither plugin host expanded it: it reached the plugin as a single note-off for one key (middle C), so every other held note kept ringing, which showed with pads and sustained sounds such as Nexus. The hosts now remember the notes they started (per key and channel) and release each of them (and send the MIDI all-notes-off controller to CLAP plugins).
- **Choosing a microphone is readable now:** the input pickers group sources by what they are (microphones and audio interfaces, other applications, computer output, cameras, helpers), show device names with Left / Right / Mono channels instead of raw port names, hide the loopback and helper noise unless you tick *Show everything*, and have a search box. The direct ALSA lists show each sound card once (plus the system defaults) instead of every ALSA plugin. In the Mixer, a track's input button picks the microphone directly (a channel or a stereo pair): Baccan maps it to a free engine input and connects it.
- **Space bar while recording** now stops the recording and puts the take on the timeline (it only paused the transport and left the capture running).
- **Duplicate plugins in the lists:** every first-party device appeared two or three times (legacy `builtin.*` aliases and the scanned `.clap` builds of the same devices). The Device Rack, the Browser and the MCP catalog now list each once; old projects still load by their old ids.
- **AppImage:** the first real build (Ubuntu 24.04 container) found that SDL3 was not bundled (the script now points linuxdeploy at the library CMake builds) and that the bundled GLib/GIO broke the host's `gvfs` modules (GLib/GIO are no longer bundled). The result starts and renders with Vulkan on the host.
- **Flatpak manifest:** removed the redundant SDL3 module (empty checksum; the CMake project fetches SDL3 itself). Still not built: `flatpak-builder` is not available here.
- **CI:** the lint jobs no longer fetch the private plugin submodules; the build jobs need the `SUBMODULES_TOKEN` secret until the plugin repositories are public.

- **Vulkan on desktops with two GPUs:** automatic selection now prefers the discrete GPU on machines without a battery (it was the integrated one, which crashed the driver when the monitors are on the other GPU), and a Vulkan start that crashed inside the driver is remembered (`vulkan-init.lock` in the config folder): the next *auto* start uses OpenGL until Vulkan is chosen explicitly.
- **CI workflows** now check out the plugin submodules (build jobs only) (`.gitmodules` uses https URLs); the whole CI (docs lint, link check, packaging lint, gcc 13 and clang 18 builds with 219 tests) was reproduced locally in an Ubuntu 24.04 container, which also caught a clang-only warning in a test.

### Tested

- VST3 sidechain (auxiliary input bus) and reported latency are now covered by a real VST3 binary (a test effect built from the same dummy plugin), not just by the CLAP one.

## [0.4.0-alpha.6] - 2026-11-23

### Added (M25 — musical structure)

- **MIDI learn:** right-click a plugin knob, mixer fader, pan knob or send level, choose *MIDI learn* and move a hardware control; it is bound (saved in the project, undoable) and moves the parameter from then on, instead of reaching the instrument. *Forget MIDI mapping* unbinds. MCP `midi_learn_set` / `midi_learn_start` / `midi_learn_remove` / `midi_inject_cc`, resource `baccan://midi/mappings`, CLI `midi-learn`. Absolute controllers only (no relative encoders, no pick-up).
- **CC and pitch-bend lanes in MIDI clips:** the Piano Roll's bottom lane switches between note velocity, pitch bend, mod wheel, volume, pan, expression, sustain or any CC; draw and edit curves with the mouse. The curves play to every instrument (the built-in synth uses mod wheel, sustain and bend; CLAP / VST3 plugins get MIDI), are restored to rest when playback stops, survive split / trim / merge, and travel in MIDI files (dense controller streams are thinned on import). MCP `midi_set_controller`, CLI `controller`. Aftertouch is not included.
- **Automation editor and recording:** *Target…* in the automation lane header lists every automatable parameter (volume, pan, **send levels**, every instrument and effect knob) instead of cycling through three; remove lanes from the same menu. The *Auto* button in the transport bar records fader, pan, send and plugin-knob moves while playing (*Write* until Stop, *Touch* while you hold a control), as one undo step, with the lane suspended while it is being written. MCP `automation_record_mode`; `automation_set_lane` accepts `send_gain`; tools such as `mixer_set_strip` and `plugin_set_param` are recorded too.
- **MIDI file import / export:** *File ▸ Import MIDI File…* / *Export MIDI File…* for Standard MIDI Files (format 0 and 1): notes, tempo changes and time signatures; MCP `midi_import` / `midi_export`, CLI `midi-import` / `midi-export`. The reader never reads past the data (fuzzed). Controllers, pitch bend and glide are not part of it yet (stage 4 adds controllers and bend).
- **Tempo map and time-signature changes:** a tempo strip at the top of the Timeline ruler (double-click to add, drag, right-click for value / ramp / time signature), the engine, the metronome, recording and export all follow it; linear tempo ramps; bars follow signature changes (3/4, 6/8, 7/8, …). Audio clips play at their natural speed across tempo changes (split / trim / merge keep working across a change). Files without changes are unchanged. MCP `tempo_set_point` / `tempo_delete_point` / `tempo_move_point` / `signature_set` / `signature_delete`, CLI `tempo`. See D-017.

### Changed

- A beat is a quarter note and a bar is `numerator * 4 / denominator` beats (the ruler used to count `numerator` beats whatever the denominator); no stored project is affected. The transport bar's BPM field edits the tempo at beat 0.

## [0.4.0-alpha.5] - 2026-11-23

### Added (M24 — mixing depth)

- **Loudness and spectrum:** a *Loudness* panel (tab next to the Mixer) with momentary, short-term and gated integrated LUFS (ITU-R BS.1770-4 / EBU R 128), loudness range, sample and true peak (4x oversampled), a history graph and a 64-band spectrum of the Master output. The audio thread only copies blocks into a wait-free ring. Checked against EBU Tech 3341 / 3342 style signals and the published K-weighting coefficients. MCP resource `baccan://master/loudness`, tool `loudness_reset`.

- **Freeze, bounce and stems:** *Freeze track* (track menu) renders the track after its instrument and effects and plays the audio instead, bypassing them to save CPU; clips and devices are locked until *Unfreeze track*; a frozen mix is identical to the live one. *Bounce to new audio track* renders into an editable clip on a new track and mutes the original. *File ▸ Export Stems…* writes one aligned file per Source / Group / Aux track plus the master mix. MCP `track_freeze` / `track_unfreeze` / `track_bounce` / `export_stems`, CLI `track freeze|unfreeze|bounce`, `export-stems`.

- **Plugin delay compensation:** plugins report their latency (CLAP latency extension, VST3 `getLatencySamples`; re-read when the plugin announces a change) and the engine delays every shorter parallel path (tracks, Groups, sends, Aux returns) so everything stays in time. The Master strip shows the resulting *PDC* delay (`engine.pdc_latency_samples` in `baccan://project/summary`); exports are aligned to the timeline. Not compensated: sidechain keys and live input monitoring.

- **Sidechain:** an effect insert can be keyed from another Source track (*Key:* in the Device Rack header; MCP `plugin_set_sidechain`, CLI `sidechain`). The Baccan Bus Compressor listens to the key; CLAP plugins with a second non-main input port and VST3 plugins with an auxiliary input bus receive it too (VST3 not verified with a real plugin). The key is the track's signal before its fader; Source tracks are processed in dependency waves (still parallel inside a wave, bit-identical); keying loops are rejected. Not available for out-of-process (sandboxed) hosting or extensions yet.

- **Group (bus) tracks and output routing:** *+ Group* in the Timeline; every Source or Group strip can send its output to the Master or to a Group (*Out:* on the mixer strip, *Output ▸* and *Group into new bus* in the track menu). Groups have inserts, fader, pan, mute/solo and sends of their own, can nest, and run in dependency order; muting a Group silences everything routed through it, soloing one plays all its tracks. Deleting a Group reroutes its tracks in the same undo step. MCP `track_create kind=group`, `track_set_output`, `track_group`, CLI `track output` / `track group`. See D-016.

## [0.4.0-alpha.4] - 2026-11-23

### Added (M23 — expressive editing)

- **Glide notes:** slant a note in the Piano Roll (*Glide* button / `Ctrl+G`, drag the left or right half; double-click flattens) and its pitch slides in a straight line, without recording pitch-bend events or automation. Each note is tuned on its own, so chords stay in tune. Played by the built-in synth and CLAP instruments with note-expression tuning; saved in the project, kept by split / trim / merge, identical in export. MCP `midi_set_glide`, CLI `glide`.
- **Reset / Type value:** right-click any knob, mixer fader, pan, send, BPM or clip gain/fade slider for *Reset to default* and *Type value…* ("1.2 kHz", "-6 dB", "30% L", enum names); plugins parse the text themselves (VST3 / CLAP), built-in devices through an inverse search of their display. Each is its own undo step.
- **Merge clips:** `Ctrl+J` and *Merge all clips* in the track menu. MIDI clips become one (a note cut by a split is healed); audio clips that continue each other are rejoined seamlessly. MCP `clip_merge` / `track_merge_clips`, CLI `clip merge|merge-all`.

### Changed

- The `baccan.synth` CLAP plugin now also receives pitch bend, mod wheel and sustain from the host (it ignored them before).

### Known limits

- Glide is not played by VST3 plugins yet, and CLAP plugins need note-expression tuning support. Merging audio clips from different sources is refused (no bounce yet).

## [0.4.0-alpha.3] - 2026-11-22

Note: the tags `v0.4.0-alpha.1` and `v0.4.0-alpha.2` reference an older `baccan-drums` submodule commit and do not build from a clean clone (the fix is in this release): use `v0.4.0-alpha.3` or later.

### Added

- **VST3 controllers:** pitch bend, mod wheel, sustain and the other MIDI controllers reach VST3 plugins (including Windows plugins through yabridge, e.g. reFX Nexus) through `IMidiMapping`; untrusted mappings (ids that are not parameters, shared ids) are ignored.

### Changed

- VST3 parameters flagged hidden are no longer listed (they stay valid MIDI mapping targets).

## [0.4.0-alpha.2] - 2026-11-20

### Added (M22 — everyday editing)

- **Clip editing:** split (`Ctrl+B`, clip menu), copy / cut / paste / duplicate (`Ctrl+C/X/V/D`), rename, trim from the left edge, audio clip **gain and fades** (handles on the clip, sliders in its menu; applied identically in playback and export). Right-click on a clip now opens a menu instead of deleting it. MIDI notes crossing a split are cut on the left and continue in the right clip.
- **Tracks:** move up / down, duplicate (instrument, effects with state, clips, automation, sends), colour. The leftover "+ Audio Clip" demo-tone button is gone.
- **Piano Roll:** *Quantize* (button, `Ctrl+U`; `Shift`+click = half way) on the selected notes or all notes.
- **MIDI performance input:** pitch bend (±2 semitones), mod wheel (vibrato) and sustain pedal in the built-in synth; CLAP plugins receive them as MIDI events (VST3 notes only, documented).
- **MIDI recording:** arm an Instrument track and press Rec: the played notes become a MIDI clip (count-in and punch aware, one undo step).
- **User presets for every plugin** (built-in and third-party; plugin state included) in the Presets… menu, shared between projects (`~/.local/share/baccan-studio/presets`).
- **MCP / CLI for all of it:** `clip_split`, `clip_duplicate`, `clip_paste`, `clip_rename`, `clip_trim_start`, `clip_set_audio_params`, `midi_quantize`, `track_move`, `track_duplicate`, `track_set_color`, `plugin_list_presets`, `plugin_save_preset`, `plugin_delete_preset`; `baccan_ctl.py clip|track|quantize|preset`.

### Fixed

- Plugin state capture used a fixed 64 KB buffer, so a larger state (sample-based synths) would have been dropped when saving; the buffer is now 16 MiB, reused per thread. Not reproduced with reFX Nexus, whose state is only ~1.7 KB.
- `create_midi_clip` with explicit note ids no longer lets later notes reuse them.

## [0.4.0-alpha.1] - 2026-11-20

### Added (M21 — containers & codecs)

- **`.baccan` is now a self-contained container** (D-014): a ZIP archive with `project.json` and the audio of every clip (original bytes, streamed, zip64-capable), so one file holds the whole project. Text projects (`.baccan.json` and the M20 text `.baccan`) still open; the variant is detected from the first bytes. Opening extracts the audio into a content-addressed cache (`~/.cache/baccan-studio/assets`, garbage-collected after 30 days); recordings of container projects go to a per-project working directory and are embedded at save time; autosave stays light (text form).
- **FFmpeg audio layer:** import of AAC / M4A, ALAC, Opus, WMA, AIFF, WavPack, APE, AC-3 and the audio track of MP4 / MKV / WebM files (the format is probed from the content), used by the Browser, drag and drop, FLP import and MCP; **export** to FLAC, Ogg Vorbis, Opus, MP3 and AAC (bit-rate slider, sample-rate limits handled by resampling, formats greyed out when the encoder is missing) next to WAV 16 / 24 / 32-bit float. `--export-wav=FILE` picks the format from the extension. `-DBACCAN_WITH_FFMPEG=OFF` builds without FFmpeg.
- `File → Export Audio…` replaces *Export WAV…*; `AudioEngine::render_to_wav` takes an `AudioExportFormat`.

## [0.3.0] - 2026-11-20

First publishable release: milestones M14–M20 (loop and markers, performance, FLP import, multi-source recording, direct ALSA, native Wayland, project workflow, packaging). Known limits: the CI has not run yet, the Flatpak manifest is untested, and the native file dialogs of Save As / Export were not driven automatically.

### Added (M20 — release readiness)

- **Project workflow:** File → New (empty song with one instrument track), New Demo Song, Open…, Open Recent, Save, Save As… with native file dialogs; the window title shows the project name and `*` for unsaved changes; New / Open / Quit ask *Save / Don't save / Cancel*; `baccan-studio song.baccan.json` opens a project.
- **Crash recovery:** autosave every 2 minutes while the project has unsaved changes (not while playing or recording); the next start offers *Recover / Discard / Ask later*. Settings → Interface → Autosave.
- **Export WAV dialog:** whole project or loop region, 44.1 / 48 / 88.2 / 96 kHz, 16-bit, 24-bit or 32-bit float (`AudioEngine::render_to_wav`).
- **Help menu:** User Guide (F1), Keyboard Shortcuts, About.
- **Documentation:** [docs/USER_GUIDE.md](docs/USER_GUIDE.md) and [docs/PACKAGING.md](docs/PACKAGING.md).
- **Packaging:** `cmake --install` rules, `.desktop` file, icon, MIME type `application/x-baccan-project`, AppStream metadata; `packaging/appimage/build-appimage.sh` (AppImage built and smoke-tested); experimental Flatpak manifest (never built); tag-triggered release workflow and packaging lint in CI (not run yet).
- **Optional yabridge installer** (`packaging/yabridge/install_yabridge.sh`): builds a pinned yabridge commit from source with backup/restore and no `sudo`, needed with Wine ≥ 9.22 until a release after 5.1.1 (decision D-011).

### Changed

- **Own project file type `.baccan`** (decision D-013): projects are saved as `*.baccan` (still readable JSON text, now with `"format": "baccan-project"`). `.bsp` was rejected because it is the extension of Quake/Half-Life maps. Old `*.baccan.json` projects open as before; *Save* on one opens *Save As…* with the new name and leaves the old file untouched. The demo project is now `assets/demo/first_playable_demo.baccan`; the MIME type covers both globs.
- Plugin editor windows of a device that is retired (project change, track removal, plugin swap) are closed instead of keeping a dangling pointer; the window title is also written as `_NET_WM_NAME` on X11 so project names such as "città" update correctly.
- The window reports the application ID `io.github.Baccan_Audio.BaccanStudio` (Wayland `app_id`).
- Version string has no `-` suffix when `BACCAN_VERSION_SUFFIX` is empty (final releases).

## [0.3.0-alpha.8] - 2026-11-20

### Added

- **Native Wayland (M19):** `video_driver = wayland` verified with the Vulkan and OpenGL renderers. Panels that cannot be detached as OS windows (ImGui SDL3 backend has no viewports on Wayland) become floating windows inside the main window (*Float*). Plugin editors are hosted in X11 windows created on XWayland, so CLAP/VST3 and yabridge/Wine editors keep working; without XWayland they refuse to open instead of receiving a bogus parent id. See [docs/UI_WINDOWING.md](docs/UI_WINDOWING.md).

### Documentation

- Wine 10 + yabridge 5.1.1 mouse offset on XWayland (reFX Nexus): cause, fix (yabridge master containing PR #462) and build recipe in [docs/PLUGIN_HOSTING.md](docs/PLUGIN_HOSTING.md); decision D-011. Optional yabridge installer step added to M20.

## [0.3.0-alpha.7] - 2026-11-19

### Added

- **Direct ALSA backend (M18):** PCM playback and capture (`libasound`, float/S32/S16, up to 8 capture channels) plus ALSA sequencer MIDI input (`src/audio/alsa_backend.*`). Used automatically when no JACK/PipeWire server answers, or selectable in Settings → Audio (`auto` / `jack` / `alsa`) with device, rate, period size and period count controls.

## [0.3.0-alpha.6] - 2026-11-19

### Added

- **Multi-source recording (M17):** 8 mono engine inputs (`in_1..in_8`, mapped in Settings → Audio); per-track input (mono / stereo pair), record arm, input monitoring and input meter in the Mixer; record every armed Audio track simultaneously; engine count-in (**Count**) and punch in/out on the loop region (**Punch**); takes saved as WAV in `<project> Recordings/`. MCP `track_arm`, `track_set_input`, `transport_record`; CLI `baccan_ctl.py arm|input|record`. See [docs/RECORDING.md](docs/RECORDING.md).

### Fixed

- Recording: capture queue enlarged (~5.5 s of slack) and dropped frames are counted and reported (transport bar, MCP `transport_record`) instead of being lost silently.
- Flaky tests: the live-audio test now waits for audible output (PipeWire quanta can be 64 frames); MCP HTTP tests bind ephemeral ports (`start_http_server(0)`).

## [0.3.0-alpha.5] - 2026-11-19

### Added

- **FL Studio import, part 2 (M16):** automation clips → Automation Lanes (channel / insert volume and pan); FL tempo-stretched audio clips keep their timing (`playback_rate` from the item window, WSOLA time-stretch or varispeed); Sampler notes transposed per key; playlist track names and disabled tracks.
- **MP3 / FLAC / Ogg Vorbis** samples everywhere (projects, Browser, Timeline drop, MCP `clip_create_audio`, FLP import) via dr_mp3 / dr_flac / stb_vorbis.
- **Audio clip playback rate:** `playback_rate` + `preserve_pitch` on audio clips (time-stretch rendered once and cached, or varispeed in the engine); MCP `clip_create_audio` accepts both.

## [0.3.0-alpha.4] - 2026-11-19

### Changed

- **Performance (M15):** VST3 / yabridge plugins are instantiated and activated on loader threads in the GUI (slot shows *Loading...*; loading Nexus no longer freezes the UI: 1230 ms → 4 ms); `has_gui` taken from the scan cache; `Vst3Host::activate()` idempotent; thread-safe `PluginEventLoop`. **Power saving when idle** (Settings → Interface, default on): 60/30/10 fps caps when playing / idle / in the background, woken instantly by input and MCP requests.

## [0.3.0-alpha.3] - 2026-11-19

### Added

- **Loop region & markers (M14):** the Timeline ruler now has a marker lane, an editable loop strip and the time strip. Markers: add (double-click / `Ctrl+M`), drag, rename, recolour, delete, jump (click / `Ctrl+←/→`), "loop to next marker". Loop: drag to create / resize / move, double-click or `Ctrl+L` toggle, loop selected clips / whole song / bar; *Loop* button in the transport bar. Markers are undoable (`CommandBus::add_marker / update_marker / delete_marker`) and saved in `.baccan.json`. MCP `transport_set_loop`, `marker_add|update|delete` (markers in `baccan://project/summary`); CLI `baccan_ctl.py loop`, `markers`. FL Studio import maps playlist markers.

### Fixed

- **VST3 `Linux::IRunLoop` IID** was wrong, so plugins (and yabridge) could not obtain the host run loop from `IPlugFrame`. yabridge fell back to "naive GUI function execution", leaving bridged Windows plugin editors (e.g. reFX Nexus) black and unresponsive. The IID now matches the Steinberg SDK and a regression test pins the Linux GUI interface IDs.

## [0.3.0-alpha.2] - 2026-11-19

### Added

- **Vulkan renderer (M13)** with automatic OpenGL fallback ([D-010](docs/DECISIONS.md#d-010--vulkan-renderer-with-opengl-fallback-m13)): `ui::Renderer` abstraction, Vulkan device/swapchain via SDL3 + ImGui Vulkan backend with multi-viewport, integrated-GPU-first device selection (Settings → Interface → Vulkan GPU), VSync via present mode, swapchain readback for `--screenshot`. Setting `renderer` (`auto`/`vulkan`/`opengl`), `--renderer=`, `$BACCAN_RENDERER`. The menu bar and startup log show the active renderer and GPU.

## [0.3.0-alpha.1] - 2026-11-19

M12 — Settings & Preferences, FL Studio import, MCP HTTP transport, VST3 / yabridge hosting fixes.

### Added

- **Settings window (M12)** — Edit → Settings… (`Ctrl+,`, `--settings[=SECTION]`), see [docs/SETTINGS.md](docs/SETTINGS.md):
  - **Audio:** backend status (JACK / PipeWire / simulated), requested buffer size & sample rate (`PIPEWIRE_LATENCY` / `PIPEWIRE_RATE`, `jack_set_buffer_size` on plain JACK), output/input port selection, xruns/CPU, *Apply & restart engine*; detection of a lost JACK server (`jack_on_shutdown`).
  - **MIDI:** per-device input selection or "connect all", hot-plug reconnection.
  - **Plugins:** custom CLAP/VST3 folders, background rescan with progress/cancel, crashed/failed list; **Windows plugins in Wine prefixes** (Wine, Bottles, Lutris, PlayOnLinux) with yabridge status and one-click *Add to yabridge & sync*.
  - **MCP / AI:** enable/disable (SPEC AI-4), socket path, **local HTTP transport** (Streamable HTTP `POST /mcp` + legacy SSE `GET /sse`, loopback-only with Host/Origin checks, SPEC AI-2).
  - **Interface:** video driver, VSync, UI scale; **Library:** Browser and FLP sample folders.
  - MCP resource `baccan://settings`, tool `settings_set` (merge-patch / dotted path); CLI `baccan_ctl.py settings [get|set]`.

- **Timeline:** right-click context menu on track headers / empty lane space (Rename, Mute, Solo, Record Arm, **Delete Track**, all undoable).
- **Timeline:** continuous playhead scrubbing — click & drag on the ruler, on the playhead line/handle, or on empty lane space (Shift snaps to grid, auto-scroll at the edges).
- **Timeline:** clip multi-selection (Ctrl+Click toggle, Shift+Click add, Ctrl/Shift+drag box selection, Ctrl+A, Esc, Del) with group move and group delete.
- **Piano Roll:** note multi-selection (Ctrl+Click, Shift+Click, Ctrl/Shift+drag box selection) with group move/resize/velocity edit, plus shortcuts Ctrl+A, Esc, Del, Ctrl+C/X/V (paste at playhead), Ctrl+D (duplicate), Up/Down (transpose, Shift = octave), Left/Right (nudge by snap step).
- `CommandBus` batch APIs `add_midi_notes`, `update_midi_notes`, `delete_midi_notes`, `move_clips`, `delete_clips` so every multi-selection edit is a single undo step.
- **FL Studio import** (`.flp`, FL 12 → 26): **File → Import FL Studio Project**, `--import-flp` / `--flp-samples`, MCP `project_import_flp`, `baccan_ctl.py import-flp`. Converts tempo, channels (mapped to `baccan.synth` presets / `baccan.drums`), patterns, playlist, audio clips (WAV), Sampler one-shots, mixer levels and effects, with a conversion report and remembered sample folders. See [docs/FLP_IMPORT.md](docs/FLP_IMPORT.md).
- **MCP:** new tools `clip_create_audio` (WAV import with `source_offset_beats`), `clip_delete`, `track_rename`, `track_remove`.
- **Audio clips:** `source_offset_beats` (start position inside the source file), persisted in `.baccan.json`, honoured by playback and the Timeline waveform.

### Fixed

- **VST3 hosting:** crash when unloading/scanning bridged Windows plugins (e.g. reFX Nexus via yabridge) — `Vst3Host` destroyed the host context / component handler before terminating the plugin (use-after-free). Teardown now follows the VST3 order; the in-component controller reference is released; the host context implements `IHostApplication`; separate controllers are connected through `IConnectionPoint` and receive the component state.
- **VST3 hosting:** crash in the audio thread as soon as a bridged instrument (reFX Nexus via yabridge) processed audio — the host always passed one stereo input + one stereo output bus. The real bus layout is now queried (`getBusCount` / `getBusInfo`), every bus gets preallocated buffers, only main buses are activated, and the main output is copied to the track (mono → both sides).
- **VST3 performance:** the Device Rack froze the UI and starved the audio thread (repeating buffer) with bridged plugins — every UI frame `has_gui()` created and destroyed a full plugin editor and all parameters were re-formatted through `getParamStringByValue()` (an IPC round-trip to Wine per parameter). The GUI probe is now done once and formatted values are cached until they change (Nexus: ~240 fps, 0 xruns).
- **MCP:** `baccan://project/summary` now includes an `engine` object (backend, sample rate, buffer, CPU load, xruns).
- **VST3 ABI:** `Event` was 56 bytes instead of 48 (union alignment) and `ProcessContext` 104 instead of 112 (`FrameRate` is 8 bytes) — plugins reading note events could overwrite memory. Layouts fixed and guarded by `static_assert`s; the process context now flags tempo / time signature as valid.
- **Plugin scan:** out-of-process scan drains the worker pipe while waiting (Wine helpers inheriting it could block the read) and allows 45 s for yabridge plugins (cold Wine start), 8 s otherwise.
- **Settings → Plugins:** Wine prefixes named `~/.wine-*` / `~/.wine_*` and prefixes referenced by yabridge's `plugin_dirs` are detected.

- **MCP:** crash when driving the GUI over the Unix socket — socket requests mutated `ProjectModel` from the service thread while the UI thread was reading it. Requests are now executed on the UI thread (`McpServer::pump_main_thread_requests()`).
- **MCP:** a second instance (or its shutdown) could delete the socket file of a running instance, leaving it unreachable. Live sockets are no longer stolen and `stop()` unlinks only its own socket.
- **Mixer:** crash when moving a fader / pan / send with many tracks — the edit re-synced the `AudioGraph`, replacing the strips vector while `MixerView::draw()` was iterating it. The mixer now iterates a per-frame snapshot of strip pointers.
- **Timeline:** audio clip waveform is now drawn at the correct time scale (tempo-aware) instead of being stretched over the clip.

## [0.2.0-alpha] - 2026-11-19

First **v0.2.0-alpha** milestone release consolidating **M5.5 → M11** under the **Baccan Audio** (`@Baccan-Audio`) organization:

- **First-Party Plugin Suite (Git submodules + standalone CLAP 1.2.2 bundles, 100 % AI/MCP & CLI controllable):**
  - `baccan-synth` (27-param dual-oscillator multi-wave unison polysynth, 8 presets)
  - `baccan-fx` (5-effect suite: Reverb Pro, Delay Pro, Stereo Chorus, 3-Band EQ & Drive, Bus Compressor & Limiter)
  - `baccan-drums` (16-pad GM MIDI drum machine & WAV sampler, 20 params, 4 factory kits)
- **Production DAW Workflow:** Real-time Automation Lanes (M6), Integrated Browser Panel with zero-alloc WAV audition & drag-and-drop (M7), and Live Stereo Audio Recording from PipeWire/JACK with Arm/Rec & undoable WAV commit (M8).
- **Engine Resilience & Parallelism:** Crash-isolated out-of-process `SandboxedPluginHost` (`baccan-plugin-worker`) and lock-free multi-core Stage 1 `RtThreadPool` in `AudioGraph` (M10).
- **AI Layer 2 & Smart Mixing:** Per-strip LUFS / True Peak / 3-band spectral telemetry (`baccan://mixer/analysis`), `AiDspWorkerPool` (Audio-to-MIDI, 3-Stem Separation, Smart Auto-Mix), full MCP & `tools/baccan_ctl.py` CLI integration (M11).

## [0.2.0-alpha.6] - 2026-11-19

### Added

- **M11 — AI Layer 2 & Smart Mixing (`AiDspWorkerPool` + Spectral/LUFS Telemetry):**
  - Lock-free per-strip loudness (momentary LUFS, True Peak dB) and 3-band spectral energy (`< 250 Hz`, `250–4000 Hz`, `> 4000 Hz`) analyzer in `ChannelStrip` (`AtomicStripAnalyzer`, 0 RT allocations), exposed via MCP resource `baccan://mixer/analysis`.
  - `AiDspWorkerPool` (`src/ai/ai_dsp_worker_pool.*`): background asynchronous job queue (`submit_job`, `job_status`, `wait_for_job`) plus pure-C++ DSP engines for **Audio-to-MIDI** (YIN pitch + RMS onset detection), **3-Stem Separation** (Bass, Mid/Harmonic, High/Percussive with clean reconstruction), and **Smart Auto-Mix** (LUFS balancing + spectral `baccan.eq3` shaping).
  - MCP tools `ai_audio_to_midi`, `ai_separate_stems`, and `ai_auto_mix` (all mutations routed through `CommandBus` with full Undo/Redo) and matching CLI commands (`analyze`, `audio-to-midi`, `separate-stems`, `auto-mix`) in `tools/baccan_ctl.py`.
  - Automated Catch2 test suite in `tests/ai/test_ai_layer2_m11.cpp` verifying 0-allocation RT spectral metering, pitched Audio-to-MIDI transcription, 3-stem WAV separation, and undoable Auto-Mix.

## [0.2.0-alpha.5] - 2026-11-19

### Added

- **M10 — Out-of-Process Plugin Sandboxing & Multi-core Stage 1:**
  - `SandboxedPluginHost` (`src/plugins/sandbox_host.*`): crash-isolated `AudioDevice` wrapper spawning `baccan-plugin-worker` over `SandboxShmChannel` + `SandboxControlSocket` (`LOAD_CLAP`, `LOAD_VST3`, `SET_PARAM`, `PING`, `SHUTDOWN`), automatically dry-bypassing with 0 RT allocations if a hosted plugin crashes or times out.
  - Lock-free `RtThreadPool` (`src/audio/rt_thread_pool.*`) with even/odd atomic generation fencing (TSan/ASan/UBSan clean, 0 RT allocations) wired into `AudioGraph::process_rt()` Stage 1 (`AudioGraph::set_multicore_enabled(bool, worker_count)`), producing bit-identical output to single-threaded execution.
  - Automated crash-isolation and multi-core bit-identity tests in `tests/plugins/test_plugins_m4.cpp` and `tests/audio/test_audio_graph.cpp` (47/47 Catch2 tests passing across GCC Debug/Release and Clang 21).

## [0.2.0-alpha.4] - 2026-11-19

### Added

- **M9 — `baccan-drums` First-Party 16-Pad Drum Machine & Sampler (`Baccan-Audio/baccan-drums` submodule + `baccan-drums.clap`):**
  - 16-pad polyphonic drum synthesizer and optional per-pad WAV sampler (`baccan.drums`) mapped to GM MIDI notes 36–51 (Kick, Rimshot, Analog Snare, Hand Clap, Electric Snare, Low/Mid/High Toms, Closed/Pedal/Open Hi-Hat with closed-hat choke, Crash, Ride, Cowbell, Conga, Shaker) with 0 RT heap allocations.
  - 20 self-describing parameters across 5 groups (`KICK`, `SNARE & CLAP`, `HATS & CYMBALS`, `TOMS & PERC`, `MASTER`) and 4 factory kits (*Classic 808 Analog*, *Punchy 909 Club*, *Lo-Fi Dusty Kit*, *Industrial Crunch*).
  - Standalone CLAP 1.2.2 bundle `baccan-drums.clap` built from the `Baccan-Audio/baccan-drums` Git submodule (`plugins/baccan-drums`).
  - 100 % AI/MCP & CLI inspectability and control (`baccan://plugins/catalog`, `plugin_load_preset`, `plugin_set_param` by slug e.g. `"kick_pitch"`, `tools/baccan_ctl.py`) and BrowserPanel preset integration (45/45 Catch2 tests passing across GCC and Clang 21).

## [0.2.0-alpha.3] - 2026-11-19

### Added

- **M8 — Live Audio Recording (PipeWire/JACK Inputs + Arm/Rec):**
  - Stereo JACK input ports (`in_L`, `in_R`) in `AudioEngine` auto-connected to physical PipeWire/JACK capture ports, feeding a lock-free `SpscQueue<StereoFrame, 65536>` capture ring buffer with 0 RT allocations.
  - Background capture collector thread (`begin_recording_capture`, `stop_recording_capture`) assembling recorded takes into `AudioClipBuffer` and exporting 16-bit PCM stereo WAV files to `~/.config/baccan-studio/recordings/`.
  - Undoable `TrackModel::armed` flag (`CommandBus::set_track_armed`, `.baccan.json` persistence), red **Arm (`R`)** button on Audio tracks in `TimelineView`, live `"REC..."` clip overlay with peak meter, and global **Rec** / **Stop** take commit in `TransportBar`.
  - Automated RT capture & undoable WAV clip test in `tests/audio/test_audio_engine_rt.cpp` (44/44 Catch2 tests passing across GCC Debug/Release and Clang 21).

## [0.2.0-alpha.2] - 2026-11-19

### Added

- **M7 — Integrated Browser Panel & Real-Time Sample Audition:**
  - Lock-free real-time sample audition voice in `AudioEngine` (`start_audition`, `stop_audition`, `is_auditioning`, `mix_audition_rt`) with linear-interpolation resampling and off-RT `Graveyard` buffer retirement (0 RT heap allocations).
  - Dockable and detachable `BrowserPanel` (`src/ui/panels/browser_panel.*`) docked in the left sidebar by default with instant text search, *Refresh*, *Stop* audition button, and 3 tabs: **Samples** (recursive WAV discovery, click to audition, double-click/drag to Timeline), **Plugins** (first-party + scanned CLAP/VST3, double-click/drag to load), and **Presets** (all first-party factory presets, double-click to apply atomically via `CommandBus::set_device_params_batch`).
  - Drag & drop target on `TimelineView` accepting `"BACCAN_WAV_PATH"` (creates an undoable Audio Clip at the snapped beat) and `"BACCAN_PLUGIN_ID"` (loads Instrument/FX onto the target track via `CommandBus`).
  - Automated RT safety test in `tests/audio/test_audio_engine_rt.cpp` (43/43 Catch2 tests passing across GCC Debug/Release and Clang 21).

## [0.2.0-alpha.1] - 2026-11-18

### Added

- **M6 — Automation Lanes:**
  - `AutomationTargetKind`, `AutomationPoint`, `AutomationLane`, and `evaluate_automation_lane()` in `ProjectModel` (`src/core/project_model.*`) with lossless `.baccan.json` serialization/deserialization for all Source and Aux tracks (`src/core/project_io.cpp`).
  - Undoable `CommandBus` automation API (`create_automation_lane`, `remove_automation_lane`, `set_automation_lane_enabled`, `add_automation_point`, `move_automation_point` with drag coalescing, `delete_automation_point`, and atomic `set_automation_lane_points`).
  - Real-time, zero-allocation automation curve evaluation in `AudioGraph::schedule_segment_rt()` via pre-compiled `ScheduledAutomationLane` entries inside immutable `GraphPlan`s, modulating Track Volume, Pan, and any Instrument/FX plugin parameter during both live playback and offline WAV export.
  - Interactive Automation Lanes on `TimelineView` (`src/ui/panels/timeline_view.*`): per-track `A` expand/collapse toggle next to `M`/`S`, target switcher (`Volume`, `Pan`, Instrument/FX params), `On`/`Off` lane bypass, piecewise-linear curve rendering, click to add point, drag to move, and right-click to delete.
  - MCP & CLI automation control: `automation_lanes` exposed in `baccan://tracks/{track_id}`, new MCP tools `automation_set_lane` (with parameter slug/name resolution) and `automation_clear_lane`, plus `set-automation` / `clear-automation` subcommands in `tools/baccan_ctl.py`.
  - Unit & integration tests in `tests/audio/test_automation_m6.cpp` (42/42 Catch2 tests passing across GCC Debug/Release and Clang 21).

## [0.1.5-alpha] - 2026-11-18

### Added

- **M5.5 — First-Party Multi-Wave Synth (`baccan-synth`), FX Suite (`baccan-fx`) & Mandatory AI/MCP + CLI Control:**
  - **Baccan Multi-Wave Synth** (`plugins/baccan-synth`, `baccan.synth` / `builtin.basic_synth` & standalone `baccan-synth.clap`): upgraded 27-parameter 16-voice polyphonic synthesizer featuring Dual PolyBLEP Oscillators (Osc 1 + Osc 2 with independent waveform, octave, fine detune, mix, and Pulse-Width Modulation), 1–7 voice stereo Unison / SuperSaw stack with detune and stereo pan spread, `-1 oct` Sub Oscillator, White Noise generator, Multi-Mode Stereo Cytomic SVF Filter (Low-Pass, High-Pass, Band-Pass, Notch) with pre-filter saturation Drive, LFO (modulating Filter Cutoff and Pitch/PWM), Portamento Glide, and 8 factory presets (*Init Classic Saw*, *Wide SuperSaw Lead*, *Warm Analog Pad*, *Reese Sub Bass*, *Pluck Arp*, *80s Synth Brass*, *PWM Hollow Strings*, *Crystal Bell Keys*).
  - **Baccan FX Suite** (`plugins/baccan-fx`, built-in & standalone multi-plugin `baccan-fx.clap`):
    - **Baccan Reverb Pro** (`baccan.reverb` / `builtin.reverb`): 7 parameters (Room Size, Damping, Width, Mix, Pre-Delay up to 250 ms, Low-Cut, High-Cut) + 5 factory presets.
    - **Baccan Delay Pro** (`baccan.delay` / `builtin.delay`): 7 parameters (Time, Feedback, High-Cut, Mix, Low-Cut, Ping-Pong cross-feedback, Tape Wow/Flutter Modulation) + 5 factory presets.
    - **Baccan Stereo Chorus** (`baccan.chorus`): quadrature LFO stereo modulated chorus & ensemble widener (6 parameters + 4 factory presets).
    - **Baccan 3-Band EQ & Drive** (`baccan.eq3`): Low Shelf (100 Hz), parametric Mid Bell (150–6000 Hz), High Shelf (6000 Hz), soft-clip Drive, and Output Trim (7 parameters + 4 factory presets).
    - **Baccan Bus Compressor & Limiter** (`baccan.compressor`): feed-forward stereo-linked dynamics processor with Threshold, Ratio, Attack, Release, Soft Knee, Makeup Gain, and Parallel Mix (7 parameters + 4 factory presets).
  - **Mandatory First-Party AI / MCP & CLI Control Standard** (codified as Invariant #7 in `AGENTS.md`):
    - New MCP resource `baccan://plugins/catalog` returning complete parameter schemas (`id`, `name`, `slug`, `group`, `unit`, `default_normalized`, `default_display`) and `presets` lists for all first-party and scanned plugins.
    - Enhanced `plugin_set_param` supporting parameter lookup by human name or snake_case `slug` (e.g. `"unison_voices"`, `"cutoff"`, `"Stereo Width"`) and targeting by `instance_id` or `track_id` + `slot_role`/`slot_index`.
    - New MCP tools `plugin_set_params_batch` and `plugin_load_preset` backed by `CommandBus::set_device_params_batch` for single-step atomic Undo/Redo.
    - New CLI utility `tools/baccan_ctl.py` (`catalog`, `status`, `params`, `load-plugin`, `set-param`, `set-batch`, `load-preset`, `undo`, `redo`).
    - Factory Preset combo selector and grouped parameter section headers (`OSC 1`, `OSC 2`, `UNISON & SUB`, `FILTER`, `AMP ENV`, `MOD & GLIDE`, `MASTER`) in `DevicePanel`.

## [0.1.0-alpha] - 2026-11-18

### Added

- **Baccan Studio v0.1.0-alpha complete milestone rollup (M0–M5):**
  - All M1–M5 acceptance gates satisfied across GCC 15 (`Debug` & `Release`) and Clang 21 (`-Wall -Wextra -Werror`, `clang-tidy-21` clean, `markdownlint-cli2` clean, 36/36 Catch2 unit & integration tests passing).
  - Known issues tracked in GitHub: `#12` (GitHub Actions workflow ready; hosted runner minutes exhausted on account) and `#59` (multi-monitor physical drag re-check when a second display is connected).

## [0.1.0-alpha.5] - 2026-11-18

### Added

- **M5 — MCP server (AI Layer 1) & Extension SDK:**
  - Embedded JSON-RPC 2.0 **Model Context Protocol (MCP) server** (`src/ai/mcp_server.*`) running on a dedicated background Unix domain socket thread (`~/.config/baccan-studio/mcp.sock` or `--mcp-socket=PATH`) as well as headless stdio mode (`--mcp-stdio`).
  - Read-only MCP **Resources**: `baccan://project/summary`, `baccan://tracks/{track_id}`, `baccan://plugins/{instance_id}/parameters`, and `baccan://mixer/routing` (including real-time Peak/RMS meter snapshots in dBFS).
  - Mutating MCP **Tools** routing 100 % through `CommandBus` with automatic Undo/Redo: `transport_set_state`, `track_create`, `clip_create_midi`, `plugin_load`, `plugin_set_param`, `mixer_set_strip`, `send_set_routing`, `command_undo`, and `command_redo`.
  - Stable C ABI **Extension SDK** header (`include/baccan_sdk/baccan_extension_api.h`, `BACCAN_EXT_API_VERSION 1`) exposing `register_action`, `register_custom_panel`, and `dispatch_json_command`.
  - `ExtensionManager` (`src/extensions/extension_manager.*`) loading `.so` extensions from `~/.config/baccan-studio/extensions/` and `--extensions-dir=DIR`, hosting their custom panels inside `PanelHost` and exposing their actions in the *Extensions* menu.
  - Example extension `hello_baccan_ext.so` (`extensions/examples/hello_baccan_ext/hello_baccan_ext.cpp`) registering the *Hello Baccan Extension* dockable/detachable panel and an undoable track-creation action.
  - End-to-end Python MCP test client `tools/test_mcp_client.py` validating AI composition (Instrument Track + Aux Reverb + Send + 2-bar chord progression + playback + 9-step Undo/Redo).

## [0.1.0-alpha.4] - 2026-11-18

### Added

- **M4 — CLAP & VST3 plugin hosting, yabridge & X11 GUI:**
  - `baccan-plugin-worker` executable (`worker/plugin_worker_main.cpp`) supporting out-of-process crash-safe plugin probing (`--scan <binary_or_bundle>`) and shared-memory + Unix domain socket worker sessions (`--shm <name> --socket <path>`).
  - `PluginScanner` (`src/plugins/plugin_scanner.*`): out-of-process discovery across standard Linux CLAP/VST3 directories (`~/.clap`, `/usr/lib/clap`, `/usr/local/lib/clap`, `$CLAP_PATH`, `~/.vst3`, `/usr/lib/vst3`, `/usr/local/lib/vst3`, `$VST3_PATH`), automatic `yabridge` wrapper detection, crash quarantine (`ScanStatus::Crashed`), JSON scan cache (`plugins_cache.json`), and unified device factory.
  - `ClapHost` (`src/plugins/clap_host.*`): CLAP 1.2.2 instrument and audio-effect host implementing `AudioDevice` with zero-allocation real-time audio/MIDI/parameter processing, `CLAP_EXT_PARAMS`, `CLAP_EXT_STATE` binary stream save/load, `CLAP_EXT_GUI` (`CLAP_WINDOW_API_X11`), `CLAP_EXT_TIMER_SUPPORT`, and `CLAP_EXT_POSIX_FD_SUPPORT`.
  - `Vst3Host` (`src/plugins/vst3_host.*`, `src/plugins/vst3_abi.hpp`): Linux x86_64 VST3 COM ABI host for native `.vst3` bundles and `yabridge` wrappers (`IComponent`, `IAudioProcessor`, `IEditController`, `IBStream` state persistence, `IPlugView` with `X11EmbedWindowID`, `IPlugFrame`, and `Steinberg::Linux::IRunLoop`).
  - `PluginEventLoop` (`src/plugins/plugin_event_loop.*`): main-thread non-blocking POSIX file-descriptor `poll()` and repeating timer dispatcher integrated into `AppShell::draw_frame()`.
  - `PluginWindowManager` (`src/ui/panels/plugin_window.*`): detachable resizable SDL3 OS windows handing off native X11 Window IDs to hosted CLAP and VST3 plugin editors.
  - Base64 plugin state persistence (`src/core/base64.*`, `AudioGraph::capture_plugin_states`) storing and restoring opaque CLAP/VST3 state streams (`state_b64`) inside `.baccan.json` project files (SPEC `PS-4`).
  - `SandboxShmChannel` & `SandboxControlSocket` (`src/plugins/sandbox_ipc.*`): POSIX shared-memory (`shm_open` + `mmap`) audio/MIDI block transport with automatic dry bypass on worker timeout and Unix domain socket control protocol.
  - Unified plugin browser, *Scan Plugins* button, and *Open GUI / Close GUI* button in `DevicePanel`, plus root `run.sh` launcher, real-time **Metronome** (`Click` toggle in Transport Bar), and **Mute (`M`) / Solo (`S`)** buttons directly on Timeline track headers.

## [0.1.0-alpha.3] - 2026-11-18

### Added

- **M3 — Timeline, MIDI/Audio clips, detachable Piano Roll → First Playable:**
  - `ProjectModel`: canonical in-memory representation of tracks (Instrument, Audio, Aux), channel strips, devices/parameters, sends, MIDI clips (`MidiNote`), RAM-preloaded audio clips (`AudioClipBuffer`), transport and master bus.
  - `CommandBus`: central dispatcher for all `ProjectModel` mutations with full Undo/Redo stacks (`Ctrl+Z` / `Ctrl+Y`), continuous drag coalescing and thread-safe async command queue (SPEC `CB-1..CB-3`).
  - `.baccan.json` persistence (`project_io.*`) with mandatory `format_version`, lossless save/load round-trip and relative external WAV resolution (SPEC `PS-1..PS-4`).
  - RIFF/WAVE decoder (`load_wav_file`: 8/16/24/32-bit PCM & 32-bit IEEE float) and 16-bit PCM stereo WAV exporter (`write_wav_file`).
  - Offline project render / bounce to WAV (`AudioEngine::render_offline_to_wav`, CLI `--export-wav=FILE` and *File → Export WAV...*, SPEC `PS-6`, D-008).
  - Real-time sample-accurate MIDI clip and RAM audio clip playback scheduled inside immutable `GraphPlan`s with loop-boundary note-off handling and zero RT allocations.
  - `TimelineView`: track creation (`+ Inst`, `+ Audio`, `+ Aux`) synced 1:1 with the Mixer, time grid with GPU zoom and configurable snap, shaded loop region, MIDI & Audio clip rendering (note bars & waveform preview), drag move/resize, right-click delete and double-click to open the Piano Roll.
  - Dockable and detachable **Piano Roll** panel (`PianoRollView`): pitch/time grid with left-hand audition keyboard, note insertion, move, resize, delete, bottom velocity lane editing and live transport playhead.
  - **First Playable** demo song project and rendered WAV committed in `assets/demo/first_playable_demo.baccan.json` and `assets/demo/first_playable_demo.wav`.

## [0.1.0-alpha.2] - 2026-11-18

### Added

- **M2 — PipeWire/JACK audio engine, 1:1 + Aux routing & Baccan Basic Synth:**
  - `SpscQueue<T, Capacity>` wait-free, lock-free single-producer / single-consumer ring buffer with cache-line isolation and concurrency unit tests.
  - `baccan_audio` library compiled with `-fno-exceptions -fno-rtti` (SPEC `ST-3`).
  - `AudioEngine` on `libjack` (connected to PipeWire via `pipewire-jack`, with automatic `RPATH` discovery and deterministic fallback clock for headless environments), stereo output ports and JACK MIDI input port (`midi_in`).
  - Fixed-size, trivially-copyable `EngineCommand` packet and UI → Audio SPSC command queue.
  - Audio → UI telemetry (`EngineTelemetry`, `AtomicMeter` stereo Peak/RMS with hold decay, CPU load, xrun counter, oscilloscope SPSC ring buffer).
  - `Graveyard` SPSC queue and background maintenance thread for off-RT destruction of retired execution plans, tracks and devices.
  - 3-stage `AudioGraph` (Stage 1: Sources → Stage 2: Aux Returns with Pre/Post-Fader Sends → Stage 3: Master Bus), iterative Kahn topological cycle rejection (SPEC `RO-2`, `RO-3`), and atomic immutable `GraphPlan` swap.
  - Atomic `Transport` (play/stop/rec, BPM clamping, sample/beat conversion, loop wrapping, allocation-free `bar.beat.tick` formatting).
  - CLAP-inspired internal device interface (`AudioDevice`, `ProcessContext`, `NoteEvent`, `ParamInfo`, `OnePoleSmoother`).
  - **Baccan Basic Synth** (`builtin.basic_synth`): 16-voice polyphonic subtractive synthesizer with oldest-note voice stealing, band-limited PolyBLEP oscillator (Sine, Saw, Square, Triangle), Cytomic trapezoidal state-variable low-pass filter with envelope modulation, and ADSR envelope.
  - Built-in effects: **Baccan Stereo Delay** (`builtin.delay`) and **Baccan Algorithmic Reverb** (`builtin.reverb`, Freeverb topology), defaulting to 100 % wet on Aux Tracks (SPEC §7.2).
  - `ChannelStrip`: instrument slot, serial FX insert slots, Pre/Post-Fader Aux Sends, smoothed fader gain and equal-power pan, mute/solo, atomic stereo Peak/RMS meters.
  - Dockable and detachable **Device Rack** panel (`DevicePanel`) with rotary parameter knobs, live formatted parameter readouts, device loader and interactive piano strip.
  - 1:1 **MixerView** and **TimelineView** integration showing Source Tracks, Aux Returns and Master Bus with live GPU Peak/RMS meters and moving transport playhead.
  - Computer-keyboard (QWERTY) and JACK MIDI live playing of the selected Instrument Track.
  - Real-time allocation safety verification (`ScopedRtAudioGuard` and global `operator new`/`delete` hooks asserting 0 allocations on the RT thread).

## [0.1.0-alpha.1] - 2026-11-18

### Added

- Private GitHub repository.
- README with project vision and the etymology of *Baccàn*.
- `SPEC.md`: canonical technical specification v0.1 (English, structured from the original Italian draft).
- ROADMAP to v0.1.0-alpha (milestones M0–M5, First Playable gate after M3).
- CONTRIBUTING, AGENTS.md and technical documentation in `docs/`.
- Original specification archived in `docs/reference/`.
- GPL-3.0 license.
- GitHub Actions CI workflow (docs lint + CMake build once sources exist).
- GitHub milestones and issues mirroring the roadmap.
- `.clang-format`, `.clang-tidy` and `CMakePresets.json` (`debug`, `release`, `asan`, `rtsan`).
- Decisions D-002 (OpenGL first, Vulkan later) and D-003 (Catch2 v3) accepted.
- **M1 — application shell:**
  - CMake build with `baccan_core`, `baccan_ui` and `baccan-studio` targets; `-Wall -Wextra -Werror` on project targets only; pinned dependencies (SDL3, Dear ImGui docking, nlohmann/json, Catch2) preferring system packages; conda prefixes ignored.
  - `AppShell`: SDL3 + OpenGL 4.6 (3.3 fallback) + Dear ImGui with docking and multi-viewport.
  - X11/XWayland forced on Wayland sessions by default, configurable via settings or `BACCAN_VIDEO_DRIVER`; automatic fallback if X11 is unavailable.
  - Dark high-contrast theme with brass accent, system font loading, DPI scaling.
  - Default layout with Transport Bar, Timeline View (GPU grid/ruler, Ctrl+wheel zoom, scroll) and Mixer View (Master strip with pan knob, fader, stereo meters).
  - "Detached (Independent Window)" toggle per panel (button + View menu): panels become independent OS windows (`NoAutoMerge`), geometry and last dock node persisted in `settings.json`; layout persisted in `imgui.ini`; *View → Reset layout*.
  - CLI flags `--frames`, `--screenshot`, `--config-dir`, `--reset-layout`, `--version`.
  - Unit tests for settings serialization and video-driver policy.

### Fixed

- Robustness when the platform reports no or zero-sized monitors (ImGui assertion).
- A panel persisted as detached was re-docked on the first run because building the default layout reset panel states.
- Third-party dependencies are now `SYSTEM` includes and excluded from clang-tidy; project sources are clang-tidy clean.

[Unreleased]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha...HEAD
[0.1.0-alpha]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.5...v0.1.0-alpha
[0.1.0-alpha.5]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.4...v0.1.0-alpha.5
[0.1.0-alpha.4]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.3...v0.1.0-alpha.4
[0.1.0-alpha.3]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.2...v0.1.0-alpha.3
[0.1.0-alpha.2]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.1...v0.1.0-alpha.2
[0.1.0-alpha.1]: https://github.com/daino-selvatico/baccan-studio/releases/tag/v0.1.0-alpha.1

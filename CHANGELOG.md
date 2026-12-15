# Changelog

All notable changes to this project are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project adheres to [Semantic Versioning](https://semver.org/).

## [Unreleased]

### Added

- **Headless use and ARM64.** [docs/HEADLESS.md](docs/HEADLESS.md): make, save and render a song with no
  window and no sound card (`--mcp-stdio`, `tools/baccan_ctl.py --headless`), and build on aarch64
  (Raspberry Pi 5) in a Debian trixie container (`packaging/docker/Dockerfile.build`). Example and ctest
  `tools/headless_song.py` (drums, bass and lead rendered to WAV and checked). `baccan_ctl.py` finds an
  installed `baccan-studio` (`$BACCAN_BINARY`, `PATH`), keeps a headless session's stderr with `--log FILE`
  and says when that session ended instead of "Empty response".

- **Baccan Tune: missing notes and audio without a note.** Note detection per clip (**Detection**
  in the Pitch Editor): Strict, Normal (unchanged) or Sensitive, and Advanced settings, analysed in
  the background and applied in one undo step, keeping the edits that still match (Baccan asks before
  losing any); saved with the project. Audible audio with no note shows as a hatched *no pitch*
  block that can be selected, moved, split and changed in level, never re-pitched, or converted to a
  note. New **Boundary** tool (move a note's start or end without moving audio) and **Add** tool
  (drag to add a note). MCP `tune_analyze` `sensitivity` / `detection`, `tune_unpitched`,
  `tune_edit_unpitched`, `tune_add_note`, `tune_set_boundary`; CLI `tune analyze --sensitivity`,
  `tune unpitched`, `tune edit-unpitched`, `tune add-note`, `tune boundary`.

- **Baccan Vocoder** (`baccan.vocoder`): a classic channel vocoder (8 to 32 bands, formant shift,
  consonants, stereo spread, dry voice). The voice comes from the sidechain or the track; the
  carrier from its own 8-voice synth played by the track's notes (MIDI clips, a live keyboard), from
  the track (e.g. its instrument) or from the sidechain. Ten factory presets; also in the
  `baccan-fx.clap` bundle (with a note input). Effects can now receive their track's notes
  (`AudioDevice::accepts_notes`). Tests: `tests/audio/test_vocoder_dsp.cpp`.
- **Baccan Tune → Vocoder...**: *Send notes to vocoder* turns the corrected notes of a clip into a
  MIDI clip on a new track with a Baccan Vocoder keyed from the voice, so the vocoder sings the
  corrected melody with that voice, no keyboard needed; sending again updates the same track. One
  undo step. MCP `tune_send_to_vocoder`, CLI `tune vocoder`.
- **Baccan Live Tune** (`baccan.livetune`): real-time pitch correction for live singing. Key and scale
  (nine scales), retune speed down to instant (the robot effect), humanize for held notes, amount,
  transpose, four voice ranges, mix. Pitch-synchronous resynthesis keeps the formants; latency
  (about 20 ms on the *Mid* range) is reported for delay compensation. Six presets; also in the
  `baccan-fx.clap` bundle. Tests: `tests/audio/test_livetune_dsp.cpp`.
- **Teleprompter** for singing and recording vocals (View → Teleprompter,
  [docs/LYRICS.md](docs/LYRICS.md)): paste the song's lyrics and each line becomes a block in a new
  Lyrics lane of the Timeline, placed like subtitles in a video editor (drag, resize, retype) or by
  tapping `Enter` along with the song. The panel shows the line being sung in big type with a
  progress bar, the next line and a count-in. Saved in the project; MCP `lyrics_*` tools, CLI
  `lyrics`.
- **Help → Search commands** (`Ctrl+Shift+P`, or type in the Help menu): find any command by name, by
  what it does or by shortcut, see where it lives and its shortcut, and run it; commands that live
  in a panel bring that panel forward and say where to click. Every panel and extension action can
  be found too.
- **Help → Command Reference** and [docs/COMMANDS.md](docs/COMMANDS.md), generated from the new
  command catalogue; **Help → Keyboard Shortcuts** now lists every shortcut, by where it works.
- The user guide has pictures of the interface (`docs/images/`, retaken by
  `tools/take_screenshots.py`) and a section on finding commands.
- MCP tool `help_search_commands` and `baccan_ctl.py commands`: the same search for an AI assistant
  and the command line.
- **Video panel** for scoring to picture (View → Video, [docs/VIDEO.md](docs/VIDEO.md)): plays a
  video file (MP4/H.264; MOV, MKV, WebM too) in sync with the Timeline playhead. Set where it starts
  on the Timeline and how far into the file playback starts, dim it, and import its sound onto a new
  audio track lined up with the picture. Saved in the project; MCP `video_set`, `video_clear`,
  `video_import_sound`, CLI `video`. Building it needs `libswscale` (optional: without it the panel
  says video is not supported).
- **Baccan Visualizer** (`baccan.visualizer`), the classic music visualizer as an effect that leaves
  the sound untouched: Bars, Mirror, Radial and Wave styles, six palettes, four backgrounds (one a
  star field), a beat pulse that follows the kick, glow, and a 16:9 live preview in its editor.
- **File → Export Video…**: the song as an MP4 (H.264 + AAC) with the visualizer's picture, rendered
  offline frame by frame (720p, 1080p, 4K, square or vertical; 24 / 30 / 60 fps), with progress and
  Cancel in the activity indicator. MCP tool and CLI: `export_video`. Needs FFmpeg with libswscale, like the Video panel.

### Changed

- Baccan Tune's analysis cache is keyed on every analysis setting (some were missing), so cached notes made with other settings are not reused.

- The website calls 0.1.0 an early release, as the README does, instead of alpha.
- New screenshots of the current interface in the README and on the website (and its social card),
  taken from the Scrapyard Orbit demo song by `tools/take_screenshots.py`, offscreen and silent.
  `BACCAN_PIANO_ROLL=<track>:<clip>` opens a clip in the Piano Roll for such scripted runs.

### Fixed

- VST3 bundles load the binary for the CPU Baccan runs on (`Contents/aarch64-linux` on ARM64), no longer
  always `Contents/x86_64-linux`.
- ARM64 renders match x86_64 ones: the build no longer lets the compiler fuse multiply-adds
  (`-ffp-contract=off`), which put the Baccan Limiter's ceiling one float step too high on aarch64.

## [0.1.0] - 2026-12-09

The first public release. Baccan Studio is young: it is used to make music, but expect rough edges
and file-format changes between versions, and keep backups of projects you care about.

### Write

- Timeline with MIDI and audio clips: split, merge, trim, fades, markers, a loop region and render in place.
- Piano Roll with velocity, glide notes, quantize and controller lanes (pitch bend, aftertouch, mod wheel, any CC).
- Tempo map with ramps and time-signature changes; audio clips can follow the project tempo.
- MIDI file import and export.
- Audio Editor with pitch editing (Baccan Tune) and harmony voices.
- **Baciccia**, a preset player for sound packs and SFZ libraries that always shows who made each sound,
  with an optional setup helper for free (CC0) libraries and *Get sounds* in the browser.
- **Baccan Sampler**: slicing, multisample zones, envelopes, filter, modulation and credits for every sample.
- First-party plugins, each with its own editor and full parameter control:
  multi-wave synth, drum machine with per-pad samples, EQ, compressor, reverb, delay, chorus,
  Baccan Limiter, and four analyzers (spectrum and spectrogram, oscilloscope, vectorscope, meters).
- Automation drawn or recorded from a knob, and MIDI learn for hardware controllers.

### Mix

- Group buses, Aux returns, pre/post-fader sends, solo and mute that follow the routing.
- Sidechain on any effect with a key input, and automatic plugin delay compensation.
- Loudness meter (LUFS, loudness range, true peak) and a Master spectrum.
- Freeze, bounce to a new track and stem export. Every effect can be switched off and on from the lists.

### Plugins

- CLAP and VST3 hosting, scanned in a separate process; sandboxed plugins.
- Windows plugins through Wine and yabridge.
- A preset library and the installed instruments of third-party plugins in the browser.

### Record, import, export

- Multi-input recording with count-in, punch and input monitoring; PipeWire/JACK and ALSA.
- Import of FL Studio `.flp` projects and most audio formats.
- Export to WAV, FLAC, Ogg, Opus, MP3 and AAC, rendered offline at full speed.
- One-file `.baccan` projects, autosave, crash recovery and unlimited undo.

### Interface

- GPU-accelerated interface (Vulkan, OpenGL fallback, native Wayland) with two themes
  (Graphite and Daylight), detachable windows and saved window layouts.
- The window keeps responding during long work and says what it is doing.

### Drivable by AI

- An embedded MCP server: an AI assistant can do everything a person can do in the application,
  and every change is undoable. The same control is available from a terminal with `tools/baccan_ctl.py`.
- A stable C ABI for third-party extensions.

### Packaging

- AppImage for x86_64 Linux, and an experimental Flatpak manifest.

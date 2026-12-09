# Publication audit and clean setup

> Commit hashes and internal version numbers in this document refer to the development history before
> the first public release (0.1.0); that history is not part of this repository.

This pass follows the [first audit](AUDIT.md), [second audit](AUDIT_2.md) and [MCP audit](AUDIT_MCP.md).
It covers the publication path and selected open findings on Studio `000dafc` and the three first-party
plugin repositories. It is not a full re-review of each audio and UI module or a security certification.

## Fixed in this pass

| Area | Finding and change |
|---|---|
| MCP HTTP | Loopback is not an authentication boundary. The optional listener now requires a bearer token from the process environment. Both MCP transports over HTTP require it; the Unix socket and stdio are unchanged. The listener also bounds header size, client count and time to complete a request. |
| Dependency integrity | CMake verifies the SHA-256 of every fetched archive. AppImage builds use versioned downloads for linuxdeploy and the AppImage runtime and verify both digests even when using cached copies. |
| Release permissions | GitHub Actions are pinned to commits. Only the release publication job gets `contents: write`; the build job passes its AppImage through a workflow artifact. |
| Native install | SDL3 built from source used to be available in the build tree but not in the CMake install. It is now installed and found via an executable-relative search path. |
| CLAP ports | The host now supplies buffers for every declared audio port and channel, with bounded, preallocated scratch. The stereo strip still reads only the main output; extra outputs are discarded and unused inputs are silent. The multi-port fixture verifies routing and zero RT allocations. |
| Plugin/editor retirement | Native editors close synchronously before a device or strip is retired. RT readers use atomic slot pointers; initial state is restored before publication. Retired external plugins return through a separate owner-thread queue, even if that queue is temporarily full. |
| Project media | Received containers resolve audio only through the archive; legacy text projects may resolve only inside their own folder, including after symlink resolution. Private autosave recovery still loads local takes. |
| Asset cache | SHA-256 keys cover the stored entry bytes and decoding fields. The ZIP reader keeps the same open file for hashing and extraction, and uses unique temporary files for publication. |
| SFZ parser | Reuses the next header boundary rather than searching the entire remaining line for each opcode. Clamps key offsets and checks controller indices before integer conversion. Resolves `sample=` targets canonically inside the library root so symlinks cannot escape, and normalizes sound metadata to UTF-8. |
| Sampler & EQ DSP | Guards non-finite MIDI expressions and interpolator fractions, flushes one-pole and sampler SVF denormals, waits to swap programs if the retirement ring is full, and lets `baccan-fx.clap` link in sanitizer builds. |
| UI & service lifetime | Fixed a `PlayerView` use-after-free caught by ASan when parameter gestures replace `ProjectModel::tracks`. Audio edits carry a project generation so stale edits are discarded on reload; clip selection and gain undo coalescing stay bound to the edited clip; pending Sampler file-dialog results clear on project switch; wake callbacks and background workers stop before `SDL_Quit()`; recording capture orders `capture_from_master_` with `capture_active_`. |
| Cleanup | ALSA port lists deduplicate cards via `simplify_alsa_list`; the Dear ImGui demo is excluded from Release builds; `baccan-plugin-worker --version` reports the current version; plugin host and dummy plugin URLs point to `Baccan-Audio`. |
| Repository hygiene | Removed the obsolete one-off force-push script. All three plugin repositories now include the GPLv3 text matching their existing README licence notices. |

## What was verified locally

- GitHub reports all four repositories private. Anonymous HTTPS access failed for all four.
  An authenticated clone using SSH for the root and submodules retrieved all three GitHub-published
  plugin commits recorded by the baseline. The new licence commits are local and must be pushed
  before pushing the updated Studio submodule pointers.
- A second clone used the local repositories as remotes to exercise the audit changes with no prior
  build tree. System development packages were already installed on the test host. The GCC 15.2
  Release build passed with `-Werror`; all 837 CTest cases passed with isolated user directories
  and silent audio, including the MCP song test. After the CLAP and retirement follow-ups, 838/838
  passed. With Xvfb and Vulkan, the CLAP test plugin's native editor opened and disappeared on track
  removal, and the app remained responsive.
- After the final safety and cleanup pass (including the `PlayerView` UAF fix, SFZ canonical containment,
  non-UTF-8 normalization, sampler NaN/denormal guards, audio-edit/dialog lifetime guards, and ALSA
  list deduplication), both GCC 15.2 Release (`-Werror`) and AddressSanitizer + UBSan + LeakSanitizer
  passed **843/843** CTest cases (including `baccan-fx.clap`).
- A separate build disabled system SDL3 discovery, downloaded SDL3 3.4.2, staged a native install and
  built an AppImage. Both the staged executable and the extracted AppImage drew frames on a fresh
  profile using SDL offscreen and Vulkan. No FUSE or real audio device was used.
- A generated WAV and SFZ placed in a fresh `$XDG_DATA_HOME/baccan-studio/packs` were discovered and
  loaded through the installed application's Unix socket and CLI. This did not test a public pack
  download or listening on actual hardware.
- Gitleaks 8.30.0 and additional filename, path and blob-size checks covered local Git refs in all
  four repos. No secret match, tracked build directory, proprietary plugin binary or Baciccia sample
  library was found. The 1.7 MB WAV is a First Playable demo. Both demo projects were checked for
  personal absolute paths. This was not an audit of GitHub issues, release attachments or Actions
  artifacts. Git commit metadata contains a non-`noreply` author/committer address; obtain the
  maintainer's approval before exposing history.

## What is not verified yet

Sanitizers and automated tests no longer report errors, but they do not cover the following.
Do not call the code release-ready until the maintainer has checked them by hand:

- **Listening on real audio hardware.** Every test used silent or null backends (PipeWire, PulseAudio,
  JACK and ALSA routed to nothing). No playback, recording, latency or xrun behaviour was heard or
  measured on a real interface.
- **Third-party plugins.** Only the bundled test CLAP/VST3 plugins and the first-party Baccan plugins
  were loaded. Commercial or community CLAP and VST3 plugins, and Windows plugins through yabridge,
  were not exercised after these changes.
- **Interactive use with mouse and keyboard.** UI paths were checked under offscreen/Xvfb rendering and
  through tests; the `PlayerView` drag fix was found by ASan, not by a person dragging the controls.
- **Real-time instrumentation.** RealtimeSanitizer covers the tune tests only; most RT callbacks
  rely on the allocation guard in tests rather than explicit `rtsan` instrumentation.
- **Public download paths.** Baciccia installs were tested from pinned upstream URLs and local ZIPs
  with the CLI, not from a published Baccan release or pack host. The in-app and MCP installer was
  tested with local fixture archives, an interrupted fake download, and the built and the installed
  (`cmake --install`) program refusing a wrong archive against the real manifest. One real download
  went through the built program (headless, over MCP): Rubner Double Bass (265 MB) installed in
  14 s, was listed with its two instruments, loaded (210 zones) and rendered three notes that were not
  silent. Nothing was run from inside the AppImage, and the *Get sounds* window was not used by a person.

## Before making the repositories public

1. Triage any remaining low-priority code-duplication notes from [AUDIT.md](AUDIT.md). Complete the manual checks listed under *What is not verified yet*.
2. Expand [Baciccia's opt-in setup](PLAYER.md#add-sounds-on-a-fresh-install) to the remaining
   libraries (M32). The setup is available from the CLI, Baciccia's *Get sounds...* window and MCP. Rubner Double Bass, Osiris Piano, Black and Blue
   Basses, Virtuosity Drums and VSCO 2 CE install from pinned upstream ZIPs with credits and
   SHA-256. The Black and Green Guitars ZIP still differs from the pinned Git blobs, including WAV
   files, and the multi-gigabyte VCSL upstream archive timed out during verification; both need
   separately hosted verified archives ([SOUND_PACKS.md](SOUND_PACKS.md)).
3. Last, publish as 0.1.0 following the [publication plan](PUBLICATION_PLAN.md): renumber, back up,
   rebuild the histories with a `noreply` author in new repositories (the current ones become private
   archives), push the plugins before Studio, verify an anonymous recursive clone and green CI, then
   tag `v0.1.0`. The audit itself changed no history, tags, remote visibility or releases.

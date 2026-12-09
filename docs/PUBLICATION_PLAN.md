# Publication plan — first public release, 0.1.0

This plan covers how Baccan Studio and its three plugin repositories (`baccan-synth`, `baccan-fx`,
`baccan-drums`) become public. It complements the [publication audit](PUBLICATION_AUDIT.md), which
records what was checked in the code.

**Nothing in this plan has been run yet.** The history rewrite and the new tags are the **last step**,
taken right before publishing and only on the maintainer's explicit go-ahead. Until then, work continues on
the current repositories and history as usual.

## Decisions

Decided by the maintainer:

- The first public version is **0.1.0**. Earlier internal numbering (`0.1.0-alpha` to `0.4.0-alpha.6`,
  `v0.3.0`) is not carried into the public repositories.
- The Git history is rewritten for clarity, and the old tags are deleted and replaced, as the final step
  before publication.
- The new history is **a few commits, one per group of milestones** (see *Milestone commits* below).
- The version is **`0.1.0` with no suffix**; the README and release notes present it as an early release.
- `baccan-synth`, `baccan-fx` and `baccan-drums` also start at **`0.1.0`** and are released together with Studio.
- **Issues start clean.** The 59 issues and 14 milestones stay in the private archive. Before
  publication, the open issues are reviewed, and only the ones still relevant are recreated in the new
  Studio repository, with plain descriptions instead of references to old SHAs or `#NN` numbers.
  GitHub milestones are not recreated; `ROADMAP.md` stays the plan.
- **Tags: only `v0.1.0`** in each of the four repositories, on the renumbered release commit. No
  milestone tags; the old tags and the 14 internal pre-releases stay in the archive.

No decision is open.

## Why new repositories rather than a visibility change

Making the current private repositories public would also publish their issues and milestones, the 14
internal pre-releases with their AppImages, the Actions logs, and every commit reachable by SHA
(force-pushed commits stay reachable on GitHub until GitHub collects them). Those commits carry an
author address that is not a `noreply` address.

So the current repositories are **renamed to `*-archive` and kept private**. They double as the
backup, issues included. **New repositories with the original names** receive only the new history.

## Step 1 — Prerequisites (before anything below)

- [ ] Manual checks from the audit's *What is not verified yet* are done: listening on real hardware,
  third-party CLAP/VST3/yabridge plugins, the UI by mouse (including *Get sounds*), and the AppImage
  on a clean system.
- [ ] `pre-publication-audit` is merged into `main`, and each plugin's `pre-publication-license` into
  its `main`.
- [ ] `git branch --no-merged main` is empty in all four repositories, or each leftover is confirmed to
  be in `main` under another SHA. Today `claude/ai-tool-fixes` shows one commit whose change landed as
  `4523079`, and `release/0.3.0` is an old release branch.
- [ ] The renumbering commit (step 2) is in `main`, and Release + ASan builds and tests are green.

## Step 2 — Renumber to 0.1.0 (an ordinary commit, before the rewrite)

The rewrite must not change any content. Renumbering is therefore done first, as a normal reviewed
and tested commit in each repository:

- `CMakeLists.txt`: `VERSION 0.4.0` → `0.1.0`, and the `BACCAN_VERSION_SUFFIX` default from `alpha` to empty. The three plugins' `project(... VERSION ...)` (`0.1.5`, `0.1.5`, `0.3.0`) → `0.1.0`, plus any version their CLAP/VST3 descriptors or READMEs state.
- `packaging/io.github.Baccan_Audio.BaccanStudio.metainfo.xml`: one `<release version="0.1.0">`.
- `packaging/appimage/build-appimage.sh`: fallback version `0.1.0`. Add a check in `release.yml` that
  the pushed tag equals `v<CMake version>[-suffix]`, because the AppImage version comes from CMake and
  not from the tag.
- `CHANGELOG.md`: merge everything into a single `[0.1.0]` section of highlights, and drop the
  "one pre-release per milestone" policy.
- `ROADMAP.md`: title, *Release goal*, the pre-release tag column and the `vX.Y.Z-alpha.N` headings.
  Milestones keep their names, without internal tags.
- Version mentions in `README.md`, `docs/` (`DECISIONS.md`, `PROGRESS.md`, `UI_STUDY.md` among
  others) and `site/`. Commit SHAs and `#NN` issue references in docs will not resolve in the new
  repositories, so rewrite them as plain descriptions.
- `AGENTS.md`: the rule "close the matching GitHub issue" now refers to the issues recreated in the new
  repository; old issue numbers are not cited.
- **Do not touch `BACCAN_EXT_API_VERSION`**: it is the extension ABI version, not the app version
  (invariant 5). `.baccan` projects use their own `format_version`. No code compares application or
  plugin versions, so projects and presets saved by internal builds keep loading.

## Step 3 — Back up

For each of the four repositories: a `git clone --mirror` and a `git bundle create --all`, kept outside
the working tree. Verify each with `git bundle verify` and by cloning the bundle. The renamed private
archives on GitHub are the second copy.

## Milestone commits

Each new commit takes the **tree of an existing commit as it is**: a snapshot, not a replay of the
changes in between. Only the last commit is the renumbered 0.1.0 release. The earlier ones show the
project's growth and keep the internal version numbers of their time inside their files. Commit
messages name the milestones and never internal versions or tags.

The source points below were checked on 2026-12-04. None of these trees contains the personal email
address or `/home/` paths. The only file over 1 MB is the 1.7 MB First Playable demo WAV. The removed
generative-AI code (M27, M28; D-027) is in none of them: the history goes from M24 straight to the
state after its removal.

| # | Milestones | Source commit (Studio) | Commit title |
|---|---|---|---|
| 1 | M0–M3 | `26c17d5` | Foundations: engine, project model, timeline and piano roll (First Playable) |
| 2 | M4–M5 | `56adb42` | CLAP/VST3 hosting, yabridge, MCP server and extension SDK |
| 3 | M5.5–M8 | `a52e078` | First-party synth and effects, automation, browser, recording |
| 4 | M9–M11 | `80effac` | Drum machine, sandboxed plugins, mix analysis |
| 5 | M12–M15 | `4f0f9dc` | Settings, Vulkan renderer, loop and markers, performance |
| 6 | M16–M19 | `1e1e9f2` | FL Studio import, multi-source recording, ALSA, native Wayland |
| 7 | M20–M21 | `e3376f6` | Project workflow, packaging, `.baccan` containers and codecs |
| 8 | M22–M24 | `4c9d12f` | Everyday and expressive editing, mixing depth |
| 9 | M25–M32 (first part) | `3351342` | Audio editor, pitch editing, analyzers, Sampler, Baciccia, full MCP control |
| 10 | — | `fda87e1` | Preset library, third-party instruments, activity indicator |
| 11 | Interface redesign | `adc93eb` | Redesigned interface, effect power buttons, window layouts |
| 12 | — | `000dafc` | Baccan Limiter |
| 13 | Audit | `pre-publication-audit` merged | Pre-publication audit and *Get sounds* |
| 14 | Release | renumbering commit | Baccan Studio 0.1.0 (tag `v0.1.0`) |

Not used: `3571a55` (M5.5 on its own) points at plugin commits that do not exist in the plugin
repositories, so M5.5 joins commit 3. Re-check the list against the final `main` before building.
The obsolete `tools/publish_baccan_org_submodules.sh` (no secrets, a force-push helper) is in snapshots
3–12. Optionally drop it from those trees.

**Plugins**: one commit per distinct plugin state that a Studio snapshot points at, plus the
renumbered release. Their early states have the licence in the README but not yet the GPLv3 text.

| Plugin | Source commits, in order |
|---|---|
| `baccan-synth` | `182d484`, `885e4ba`, `cd2f612`, renumbered `main` |
| `baccan-fx` | `17e8cfc`, `afb0770`, `f6efac6`, `b8560c9`, `b0f0e86`, renumbered `main` |
| `baccan-drums` | `100d454`, `caecb4b`, `d74b2e5`, renumbered `main` |

## Step 4 — Build the new histories (in a fresh folder, never in the working checkouts)

1. **Plugins first.** For each source commit in order, create a commit with the same tree
   (`git commit-tree <tree> -p <previous>`), keeping the source's author date. The author and committer
   are `Daino Selvatico` with the GitHub `noreply` address (`<id>+<login>@users.noreply.github.com`).
   Record an old→new map of plugin commits.
2. **Studio.** For each snapshot, take its tree, replace the three `plugins/*` gitlinks with the mapped
   new plugin commits, and commit it on the previous snapshot. Snapshots 1 and 2 have no plugin
   gitlinks. `.gitmodules` already names the `Baccan-Audio` URLs.
3. Write commit messages as short descriptions of what each step added, not as process notes.

## Step 5 — Check the new histories before any push

- Each new plugin commit has the same tree as its source commit (`git rev-parse <commit>^{tree}`).
- Each Studio snapshot differs from its source only in the three gitlinks, plus the optional removed
  script. Every gitlink names a commit in the new plugin histories.
- `git checkout` of every snapshot with `git submodule update` works. Only the last commit has to build
  and pass the tests.
- Every author and committer is the `noreply` address (`git log --format='%ae %ce'`).
- `gitleaks detect` on each new repository. Grep the trees for the personal address and for
  `/home/` paths.
- A clean build and the full test suite from a fresh clone of the new local repositories, with
  submodules resolved from the new plugin repositories.

## Step 6 — GitHub

1. Turn on *Keep my email address private* and *Block command line pushes that expose my email* on
   the GitHub account. Set `user.email` to the `noreply` address in each new clone.
2. Rename the four repositories to `baccan-studio-archive`, `baccan-synth-archive` and so on, and keep
   them private.
3. Create four new **private** repositories with the original names, then set the description, topics,
   branch protection and Pages for `pages.yml`.
4. Push `main` only, without tags: the plugins first, then Studio.
5. Make the plugins public, then Studio.
6. Check an anonymous `git clone --recurse-submodules` from a machine or container without credentials.
7. Wait for CI to pass on `main`. **Only then** push `v0.1.0`, plugins first. `release.yml` runs on `v*`
   tags and builds the AppImage, so the tag never goes ahead of green CI.
8. Publish the release with notes from the `[0.1.0]` CHANGELOG section, and publish the site at the same
   time.
9. Remove the `SUBMODULES_TOKEN` secret and its comments in `release.yml`, and **revoke the token
   itself** on GitHub.

## Step 7 — After publication

- **Retire the old checkouts.** Their `origin` now points at the new public repositories. A
  `git push --tags` or a pushed branch from one of them would publish the old history. This applies to
  the main checkout, every `.claude/worktrees` checkout and any clone under `/tmp`. Move them aside and
  work only from fresh clones of the new repositories. Carry any unfinished work across with
  `cherry-pick`, under the new author.
- Update the notes that mention old commit SHAs.
- Recreate the reviewed open issues in the new Studio repository (the list is prepared before
  publication, from the archive).

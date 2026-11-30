# Sound packs: sources, size, SFZ support and distribution

Working notes of 2026-11-25 for the preset player and the packs. Decided by the maintainer: extra
sounds are **separate downloads**, not part of the application; sources are **CC0 only for now**; the
original authors are **always credited** (see [SOUND_SOURCES.md](SOUND_SOURCES.md)). Everything under
*Proposal* is open.

## Source libraries fetched

In `~/Musica/Baccan Studio/Libraries/` on the maintainer's machine (not in git), at pinned commits.
Every file was compared with the git blob hash of its commit: all match. Each folder has a
`SOURCE.json`, and `CREDITS.json` lists the authors.

| Library | Commit | Authors | Size | FLAC estimate | SFZ programs |
|---|---|---|---|---|---|
| VSCO 2 CE (`SFZ` branch) | `6dd651d` | Versilian Studios (Sam Gossner), Ivy Audio (Simon Dalzell) | 3.2 GB | 1.0 GB | 75 |
| VCSL (`sfz` branch) | `dfcf4a4` | Versilian Studios and contributors | 6.2 GB | 2.1 GB | 183 |
| Black and Green Guitars | `b3b3249` | Karoryfer Lecolds, Brian Wood | 0.58 GB | 0.30 GB | 11 |
| Black and Blue Basses | `6e7d674` | Karoryfer Samples, Drogomir Smolken | 1.1 GB | 0.52 GB | 11 |
| Virtuosity Drums | `9f04cf9` | Versilian Studios, Karoryfer Lecolds, Samuel A. Gossner, Drogomir Smolken, Austin McMahon, Simon Autenrieth | 1.5 GB | 1.1 GB | 8 |
| Rubner Double Bass | `c2985eb` | D. Smolken | 0.29 GB | 0.08 GB (to 24 bit) | 3 |
| Osiris Piano | `18c6afc` | Versilian Studios, Karoryfer Samples, Jeff Learman | 0.49 GB | already FLAC | 2 |
| Adventure Kid Waveforms (original set) | `8de90bf` | Kristoffer Ekstrand | 6 MB audio | keep WAV | none |
| kajahdus impulse responses | `9dae394` | lehtoroni | 6 MB | 3 MB | none |

Total about 13 GB as fetched, **about 5.6 GB as FLAC**. The FLAC figures come from compressing up to
150 files per library, chosen at random. FLAC is lossless for the integer files; the double bass is
32-bit float and would be converted to 24 bit. Single-cycle waveforms grow when compressed one by one,
and are small enough to ship with the application.

### Pitfalls found

- **Archive downloads can corrupt audio.** *Black and Green Guitars* has `* text eol=crlf` in its
  `.gitattributes`, so GitHub's source archive rewrites line endings **inside the WAV files**. The copy
  here was fetched again with conversion off and verified. A pack downloader must always check hashes.
- The osiris, VCSL and drum libraries keep fragments (`modules/`, `mappings/`) next to programs; only
  top-level programs are instruments.
- Four VCSL *Psaltery* programs reference samples that are not in the commit.
- Some readmes keep older "royalty-free, copyright" wording next to a CC0 `LICENSE` file; Karoryfer's
  [free samples page](https://shop.karoryfer.com/pages/free-samples) says its free libraries are CC0.
- Paths use Windows backslashes in places.
- Some bass release samples end with a partial frame: the `flac` tool refuses them, FFmpeg converts them
  with a warning. A pack builder should use FFmpeg, and Baccan's loader should be tried on them.
- The Browser lists only the first 256 audio files it finds, so these libraries cannot be browsed there
  as a whole; add one instrument folder at a time.
- WAV formats met: 16, 24 bit and 32-bit float, mono and stereo, 44.1 and 48 kHz. Loop points in the
  `smpl` chunk exist in the waveforms (all files) and in some VCSL and drum files, rarely elsewhere:
  sustaining instruments need a loop finder.

## SFZ subset for the importer

Survey of the 293 top-level programs (includes and `#define` expanded; opcode numbers folded to `N`).
A program counts as covered when it uses no opcode outside the set; others would still load, with less
expression.

| Opcode set | Programs covered |
|---|---|
| **Core:** `sample`, `default_path`, key and velocity ranges, `pitch_keycenter`, `volume`, `pan`, `tune`, `transpose`, `offset`, `end`, `loop_*`, `ampeg_attack/hold/decay/sustain/release/dynamic`, `amp_veltrack`, `seq_length/position`, `lorand/hirand`, `group`, `off_by`, `off_mode`, `trigger`, `rt_decay`, labels | 216 (74 %) |
| **Core + second set:** keyswitches `sw_*`, `polyphony`, `note_polyphony`, bend range, filter and filter envelope, pitch envelope, `amp_velcurve_N`, `loccN/hiccN`, `set_ccN`, `label_ccN` | 254 (87 %) |

- With both sets: VSCO 2 CE 75 / 75, VCSL 176 / 183, double bass 3 / 3.
- The Karoryfer guitars and basses, Virtuosity Drums and Osiris Piano depend on ARIA features (curves,
  numbered LFOs, controller modulation of envelopes, volume, pan and pitch): **none is fully covered**.
  Making Baccan presets from their samples by hand (or a converter per library) is likely cheaper than
  a complete SFZ engine.

## Proposal: pack format

A pack is one archive that unpacks into a folder:

- `pack.json`: id, name, version, minimum application version, licence, **authors, source URL and
  commit** (shown as credits in the instrument), authors' requests, and every file with size and
  SHA-256.
- `instruments/*.json`: zones and parameters in the sampler's own format (SFZ import produces these).
- `samples/*.flac`, plus the original licence text.

Split by instrument family (strings, brass, winds, keys, mallets, percussion, guitars, basses, drums),
so that users download what they need and every file stays well below hosting limits.

## Proposal: distribution

The application reads a **catalogue** (`index.json`: packs with URL, size, hash, version, credits) and
downloads into a user folder with resume and hash check. Mirrors are just further URLs.

| Host | Limits read at the provider on 2026-11-25 | Verdict |
|---|---|---|
| [GitHub Releases](https://docs.github.com/en/repositories/releasing-projects-on-github/about-releases) of a separate repository | Each file under 2 GiB, up to 1000 files per release, no limit on total size or bandwidth | **Recommended to start.** Needs a public repository |
| [Cloudflare R2](https://developers.cloudflare.com/r2/pricing/) | 10 GB-month free, no egress charge, then paid storage | Good second step; needs an account and a payment method for growth |
| [Hugging Face](https://huggingface.co/docs/hub/storage-limits) | Public storage is "best effort" | Meant for machine learning; not a good fit |
| Internet Archive | Not checked | Possible mirror |

Creating the repository, uploading packs and making anything public happen only with the maintainer.
Pack audio never enters a git history.

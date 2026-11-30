# Free sound sources for Baccan instruments

Research of 2026-11-25 for the sampler, the preset player and the sound packs. The starter libraries
were fetched the same day (not into git); measured sizes and their state are in
[SOUND_PACKS.md](SOUND_PACKS.md). Sizes below are estimates from repository listings. Licences can change: before a source goes
into a pack, read its licence again and record URL, commit or version, licence text and date in the
pack manifest. CC0 grants no trademark rights and does not guarantee where an uploader's audio came
from.

Requirement: samples may be edited, made into instruments, redistributed inside packs (also sold by
third parties) and used in commercial music, without conditions. That means **CC0 or public domain**,
not share-alike ("copyleft") licences.

## Rules (maintainer, 2026-11-25)

- **CC0 only for now.** CC BY sources may be reconsidered later (a piano is the likely case).
- **Always credit the original authors** in Baccan's plugins and packs, with a link to the source, also
  when the licence does not require it, and respect authors' requests (VSCO asks not to sell its
  samples directly).
- A source goes into a pack only after its licence statement has been read again at the source.
- Piano: wanted. Try the CC0 ones first (VCSL, VSCO 2 CE upright, Karoryfer *Osiris Piano*) and judge
  them by ear before considering Salamander.

## CC0 (first choice)

"Checked" = the licence statement was read a second time at the source on 2026-11-25; the others rest
on one reading of the source or on GitHub's licence detection.

| Source | Content | Size | Checked | Notes |
|---|---|---|---|---|
| [VSCO 2 CE](https://github.com/sgossner/VSCO-2-CE) | Strings, brass, woodwinds, upright piano, organ, percussion; WAV, SFZ branch | 3.2 GB | yes | `LICENSE` is CC0; `Readme.txt` also *asks* not to sell the samples directly and to credit Versilian Studios / Ivy Audio |
| [VCSL](https://github.com/sgossner/VCSL) | Pianos, keys, mallets, percussion, harps, saxes, recorders; WAV | 6.2 GB | yes | README: no royalties, no credit. No bowed strings, guitar or orchestral brass |
| [Karoryfer free libraries](https://shop.karoryfer.com/pages/free-samples) ([repositories](https://github.com/sfzinstruments)) | Guitars, basses, drums; SFZ with WAV / FLAC | 0.1 to 1.5 GB each | yes | All free libraries CC0 except *Marie Ork*; some old readmes keep older wording |
| [Adventure Kid waveforms](https://github.com/KristofferKarlAxelEkstrand/AKWF-FREE) | Single-cycle waveforms | 6 MB (original set) | yes | Origin of some sampled categories not documented |
| [FreePats](https://freepats.zenvoid.org/licenses.html) | Pianos, e-pianos, organs, guitars, winds, synths | per bank | no | Licence is per bank, mixed; some banks sample branded instruments |
| [Sonic Pi samples](https://github.com/sonic-pi-net/sonic-pi/blob/dev/etc/samples/README.md) | Drums, electronic one-shots, loops | 35 MB | no | Leave out `loop_amen*` (commercial recording origin) |
| [kajahdus](https://github.com/lehtoroni/kajahdus) | 9 reverb impulse responses | 6 MB | yes (GitHub detection) | Balloon pops, uneven quality |
| [Canyon Soundings](https://www.kvraudio.com/product/canyon-soundings-by-cthonophonic) | Outdoor impulse responses | 170 MB | no (second reading failed) | Outdoor only |
| [Freesound](https://freesound.org/help/faq/), CC0 files only | Anything | per file | no | Curate by hand: the API terms forbid scraping and redistributing content |

Also usable, but a permission statement rather than a licence:
[University of Iowa Musical Instrument Samples](https://theremin.music.uiowa.edu/MIS.html) says they
may be used "for any projects, without restrictions" (checked); redistribution is not named.

## Attribution required (CC BY, keep separate)

[Salamander Grand Piano](https://github.com/sfzinstruments/SalamanderGrandPiano) (CC BY 3.0),
[jRhodes3d](https://github.com/sfzinstruments/jlearman.jRhodes3d),
[Greg Sullivan electric pianos](https://github.com/sfzinstruments/GregSullivan.E-Pianos),
DrumGizmo kits and
[Adventure Kid impulse responses](https://www.adventurekid.se/akrt/free-reverb-impulse-responses/).
The credit duty may reach users' own releases.

## Not usable

| Source | Reason (from the research) |
|---|---|
| Philharmonia samples | Not to be offered as samples or as a sampler instrument |
| 99Sounds, Pianobook | No redistribution of the audio |
| Sonniss GDC bundles | No redistribution as a library or sample pack |
| BBC Sound Effects | Non-commercial (secondary sources only) |
| Voxengo impulses, EchoThief | No selling, or no grant found |
| Sonatina orchestra, share-alike or GPL banks and Hydrogen kits | Share-alike conditions or unknown origin |
| Repositories without a licence | No grant |

## Starter set

VSCO 2 CE, VCSL, three Karoryfer libraries (*Black and Green Guitars*, *Black and Blue Basses*,
*Virtuosity Drums*), the original Adventure Kid waveforms and the two CC0 impulse response sets: about
**12.8 GB**. Reverb is the weak area; impulse responses generated by Baccan itself would avoid the
problem.

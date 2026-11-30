# Sound catalogue

Written by `tools/sound_catalog.py`; do not edit by hand. The catalogue itself is
`assets/sound-catalog/catalog.json` ([PLAYER.md](PLAYER.md#the-sound-catalogue)).

**245 instruments** from 7 libraries; 48 programs left out.

| Category | Instruments | Presets of the category |
|---|---|---|
| Piano | 8 | Felt, Ballad, Dreamy, Lo-Fi |
| Keys & Organs | 23 | Mellow, Overdriven, Rotary Wobble, Short Stab |
| Drums | 8 | Dry, Vintage, Crushed, Muffled |
| Percussion | 58 | Close, Ringing Out, Crunch, Dull |
| Bass | 9 | Round, Fuzz, Tight Mono, Sub Glide |
| Guitar | 7 | Clean Mellow, Overdrive, Palm Muted, Ambient |
| Plucked | 12 | Gentle, Crisp, Hazy, Choked |
| Strings | 26 | Legato Pad, Expressive, Dark Ensemble, Short Bite |
| Brass | 13 | Fanfare, Far Away, Slow Swell, Growl |
| Woodwind | 47 | Breathy, Solo Line, Shadow, Airy Tail |
| Mallets & Bells | 25 | Soft Mallet, Let It Ring, Damped, Shimmer |
| Effects | 9 | Far Off, Mangled, Slow Fade |

## Verification

Each instrument is loaded as the player loads it, and each of its presets (and its own settings)
plays four spread keys and then the four together at velocity 110, rendered offline.
A preset fails above -0.3 dBFS (clipping) or below -40 dBFS peak /
-60 dB RMS (silent). **Nothing here says how an instrument sounds**; nobody has judged
them by ear. Denser playing than the test can still exceed 0 dBFS.

- Renders: 1216; failed: 0.
- Peaks with each instrument's own settings: -11.6 to -7.1 dBFS, median -8.0.

## Programs left out

| Library | Program | Reason |
|---|---|---|
| VSCO 2 CE | `CelloEns-KS.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VSCO 2 CE | `Clarinet-KS.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VSCO 2 CE | `Contrabass-KS.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VSCO 2 CE | `Flute-KS.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VSCO 2 CE | `SViolin-KS.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VSCO 2 CE | `Tuba-KS.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VSCO 2 CE | `ViolaEns-KS.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VSCO 2 CE | `ViolinEns-KS.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Edge-blown Aerophones/Baroque Alto Recorder - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Edge-blown Aerophones/Baroque Bass Recorder - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Edge-blown Aerophones/Baroque Soprano Recorder - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Edge-blown Aerophones/Baroque Tenor Recorder - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Edge-blown Aerophones/Ocarina, Small - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Edge-blown Aerophones/Ocarina, Typical - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Edge-blown Aerophones/Pipe Organ - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Edge-blown Aerophones/Renaissance Organ - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Free Aerophones/Harmonica-Hohner-Special20-C - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Free Aerophones/Harmonica-Hohner-Special20-F - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Free Aerophones/Harmonica-Hohner-Super64 - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Reed Aerophones/Saxello - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Aerophones/Reed Aerophones/Tenor Saxophone - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Chordophones/Zithers/Dan Tranh - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Chordophones/Zithers/Grand Piano, Kawai - Legacy.sfz` | older version of Kawai Grand Piano |
| VCSL | `Chordophones/Zithers/Harpsichord, English - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Chordophones/Zithers/Harpsichord, Flemish - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Chordophones/Zithers/Psaltery, Bowed and Plucked - Keyswitch.sfz` | none of its samples are in the library |
| VCSL | `Chordophones/Zithers/Psaltery, Bowed and Plucked - LongBow.sfz` | none of its samples are in the library |
| VCSL | `Chordophones/Zithers/Psaltery, Bowed and Plucked - Pluck.sfz` | none of its samples are in the library |
| VCSL | `Chordophones/Zithers/Psaltery, Bowed and Plucked - Spiccato.sfz` | none of its samples are in the library |
| VCSL | `Electrophones/TX81Z - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Idiophones/Friction Idiophones/Wine Glasses - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Idiophones/Struck Idiophones/Balafon - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Idiophones/Struck Idiophones/Bell Tree - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Idiophones/Struck Idiophones/Bell Tree - Legacy.sfz` | older version; Bell Tree Individual and Stroke are listed |
| VCSL | `Idiophones/Struck Idiophones/Guiro - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Idiophones/Struck Idiophones/Guiro - Legacy.sfz` | older version of Guiro |
| VCSL | `Idiophones/Struck Idiophones/Shaker - Legacy.sfz` | older version; the large and small shakers are listed |
| VCSL | `Idiophones/Struck Idiophones/Vibraphone - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Idiophones/Struck Idiophones/Xylophone - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Membranophones/Struck Membranophones/Legacy Snares - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Membranophones/Struck Membranophones/Timpani 1 - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| VCSL | `Membranophones/Struck Membranophones/Timpani 2 - Keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| Black and Green Guitars | `Programs/01-green_keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| Black and Green Guitars | `Programs/02-black_keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| Black and Green Guitars | `Programs/03-combo_keyswitch.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| Black and Blue Basses | `Programs/01-darkblack_keysw.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| Black and Blue Basses | `Programs/02-darkblack_keysw_warm.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |
| Rubner Double Bass | `d_smolken_rubner_bass_switched.sfz` | keyswitch program: one articulation of it would load, and the articulations are listed on their own |

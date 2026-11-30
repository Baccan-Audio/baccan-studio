# Baccan Voice and Baccan Equalizer

Two first-party effects of `plugins/baccan-fx`, each with its own editor (Device Rack → *Open
editor*). Both are built into the application and are also in `baccan-fx.clap` (without the editors,
which the host draws, see D-018). Every change made in an editor is undoable; one drag is one undo
step. All parameters and presets are reachable from MCP and `tools/baccan_ctl.py`.

## Baccan Voice (`baccan.voice`)

A voice chain with two **dynamic** cleaners:

```text
high-pass -> de-plosive -> gate -> compressor -> tone EQ -> de-esser -> output
```

The de-esser comes last, so it also tames the sibilance that compression and "presence" boosts
bring up.

### The two cleaners

- **De-esser** (S, Z, SH). It measures which share of the signal's energy lies above the sibilance
  frequency, so it behaves the same on quiet and loud recordings, and turns that part down only
  while it exceeds *Threshold*, by at most *Range*.
  - *Frequency*: about 6–8 kHz for "S" and "Z"; lower it to 3.5–4.5 kHz for a heavy "SH".
  - *Mode*: **Shelf** (everything above), **Bell** (around the frequency), **Wideband** (the whole
    voice, for the classic broadcast sound).
- **De-plosive** (P, B, air hitting the microphone). It reacts only to a *sudden* burst in which the
  low end dominates the rest of the voice, and then lowers two shelves below *Frequency* by up to
  *Range*. A held low note does not trigger it. *Sensitivity* moves both conditions.
- **Listen** plays only what one cleaner removes (*Sibilance* or *Plosives*): raise the threshold or
  the sensitivity until you hear consonants and pops, not the voice. Output gain does not apply to
  it. Switch it *Off* before exporting (presets always switch it off).

Neither cleaner changes a single sample while it is not acting.

### The other stages

High-pass (24 dB/octave, 20–400 Hz) · Gate (threshold, range, release; starts closed, opens in
about 1 ms) · Compressor (threshold, ratio up to 12:1, attack, release, make-up; 6 dB soft knee) ·
Tone: *Mud* (bell at 300 Hz), *Presence* (bell, 1.5–8 kHz), *Air* (shelf at 11 kHz) · Output gain.
Each stage has its own switch; the default state is high-pass, de-plosive, de-esser and a flat tone
EQ.

### Editor

- The curve over the spectrum (grey-blue: input, teal: output): the white line is the high-pass and
  tone EQ, the amber line what happens **now** (the cleaners dip it while they act), the dashed lines
  how far each cleaner may go.
- Round handles: **HP** (high-pass), **P** (de-plosive: sideways frequency, up / down range), **S**
  (de-esser, the same), **M** mud, **Pr** presence, **A** air. Drag them; double-click switches that
  stage on or off.
- Meters: gain reduction of de-esser, de-plosive, gate and compressor (the line holds the largest
  value of the last second); below the curve, the last 4 seconds.
- Columns: one per stage, with its switch and sliders (right-click or double-click resets a slider).

### Factory presets

*Default Cleanup* · *Spoken - Podcast* · *Spoken - Broadcast Radio* · *Spoken - Gentle Cleanup* ·
*Spoken - Noisy Room* · *Sung - Lead Vocal* · *Sung - Soft and Airy* · *Sung - Powerful Belt* ·
*Tool - De-esser Only* · *Tool - De-plosive Only*. Gate and compressor thresholds depend on the
recording level: adjust them after loading a preset.

### Latency

The audio path looks ahead **5 ms** so that the first cycle of a pop is caught (without it the pop
is reduced by about 7 dB instead of 22 dB). The latency is reported to the host: playback, export,
freeze and bounce stay aligned. While **monitoring** a microphone through the insert, those 5 ms
are added to what you hear.

### Measured (synthetic voice, default settings)

| What | Result |
|------|--------|
| "S" (5–9 kHz noise), level in 4–10 kHz | −9.2 dB (range 12 dB); the same at −40 dBFS (−9.1 dB) |
| "SH" (2.8–6.5 kHz) | −7.0 dB at 6 kHz; −9.2 dB with the frequency at 3.8 kHz |
| Voiced "Z": 5–9 kHz / below 2 kHz | −9.5 dB / +0.02 dB (shelf); −8.2 / −0.10 dB (bell) |
| Vowels | bit exact; right after a sibilant the difference is −42 dB (release) |
| Bright vowel with breath 20 dB below it | unchanged (0.000 dB) |
| Pop alone, 20–120 Hz / peak | −22.3 dB / −14.9 dB |
| Pop on top of a vowel, 20–120 Hz / peak / above 400 Hz | −14.2 dB / −6.4 dB / +0.03 dB |
| Held voices at 70–130 Hz, held 100 Hz tone | not touched |
| Offline export | vowel identical to the unprocessed export (−186 dB), same reductions |
| Offline export, equalizer high shelf −12 dB from 2 kHz | 5–9 kHz −11.9 dB, 60–400 Hz 0.00 dB |

The numbers are printed by the tests (`baccan_tests "[voice]"`) and are similar at 44.1, 48 and
96 kHz. **They come from synthetic material; nobody has judged the result by ear yet.**

### Limits

- The de-esser cannot tell a sibilant from another bright noise (a cymbal bleeding into the
  microphone, a rustle): it is meant for voice tracks.
- A pop buried under loud low content is reduced less than a lone one.
- Gate, compressor and tone are deliberately simple (no side-chain, no multiband).

## Baccan Equalizer (`baccan.eq3`)

The former *Baccan 3-Band EQ & Drive*, with the same identifier. Parameters 0–6 and the code that
processes them are unchanged: old projects, presets and automation sound **exactly** as before
(checked sample by sample). Six **parametric bands** were added after them, off by default:

```text
high-pass -> low / mid / high (original) -> bands 1..6 -> drive -> output
```

Each band: *On*, *Type* (Bell, Low Shelf, High Shelf, Low Cut and High Cut at 12 dB/octave, the
*Steep* cuts at 24 dB/octave, Notch), *Frequency* (20 Hz–20 kHz), *Gain* (±24 dB, bells and
shelves), *Q* (0.1–18). A band switched on, off or to another type fades over 8 ms.

### Editor

- The amber curve is the response of the whole equalizer (without *Drive* and *Output*), computed
  from the coefficients the audio uses; behind it the live spectrum (*Analyzer*: Off / In / Out /
  Both; −84 to 0 dBFS, tilted by 4.5 dB/octave). *Range* sets the gain axis (±6, 12, 18, 30 dB).
- **Round nodes 1–6:** drag for frequency and gain (`Shift` for fine steps), mouse **wheel** for Q,
  **double-click** on empty space adds a band there (a low or high cut at the far ends),
  double-click on a node switches it off, **right-click** chooses the type or resets it, `Delete`
  switches the selected band off (when the editor window has the focus). Dimmed nodes are bands that are off: drag one to switch it on.
- **Diamonds** (the original section): *HP* moves sideways, *M* in both directions, *L* and *H* up
  and down only (their shape is fixed, with no Q).
- Below the curve: the band buttons and the controls of the selected one, *Drive* and *Output*.

### Factory presets

The four originals (*Flat Reference*, *Warm Bass & Air*, *Synth Lead Presence*, *Lo-Fi Telephone
Filter*), then *Voice - Clarity*, *Voice - Rumble and Mud*, *Voice - Tame Sibilance* (a static cut:
for a dynamic one use Baccan Voice), *Mains Hum 50 Hz*, *De-Harsh*, *Master - Gentle Smile*. A user
preset saved with the old version switches the new bands off.

## MCP and command line

```bash
python3 tools/baccan_ctl.py load-plugin --track 1 --slot 0 baccan.voice
python3 tools/baccan_ctl.py load-preset --track 1 --slot 0 "Spoken - Podcast"
python3 tools/baccan_ctl.py set-param --track 1 --slot 0 de_ess_threshold 0.5
python3 tools/baccan_ctl.py set-batch --track 1 --slot 1 band_3_on=1 band_3_gain=0.4
python3 tools/baccan_ctl.py open-editor --track 1 --slot 0
python3 tools/baccan_ctl.py params 5          # 5 = the instance id that `status` shows
```

`load-plugin` refuses a slot that already holds an effect; add `--replace` to swap it.

Parameter names (`baccan://plugins/catalog`) are unique within each effect; values are normalized
0..1 and every response carries the formatted value.

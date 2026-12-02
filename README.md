# Naave

A two-layer MIDI pipe organ on an Arduino UNO R4 Minima. Every key press
sounds **two voices with separate envelopes** — a pipe organ that speaks
immediately, and a dark pad that swells in underneath over several seconds.

Additive synthesis, 8-note polyphony, audio straight out of the 12-bit DAC on
**A0**. Output is deliberately **dry mono** — no onboard reverb. The organ is
the source; space is your pedalboard's job.

Listens on **MIDI channel 3**.

## Hardware

| | |
|---|---|
| Board | Arduino UNO R4 Minima (Renesas RA4M1) |
| Audio out | **A0** (12-bit DAC) → RC filter → amp or powered speaker |
| MIDI in | **D0 / RX** (`Serial1`, 31250 baud) via a 6N138 optocoupler |
| Sample rate | 22.05 kHz, hardware timer ISR |
| Polyphony | 8 voices |

Audio out is a 0–3.3 V DAC pin, not line level. The minimum usable output
stage is a series 1 kΩ with a 100 nF to ground (rolls off the DAC steps),
then a 10 µF into your amp to block the 1.65 V DC offset.

```
A0 ──[1k]──┬──)(──> amp
           │  10µF
         100nF
           │
          GND
```

### MIDI input

Standard opto-isolated DIN-5 front end into `Serial1`. **Do not** wire a MIDI
jack straight to D0 — the optocoupler is what keeps the two devices'
grounds apart.

No DIN socket handy? Set `MIDI_FROM_USB 1` and run a serial-MIDI bridge
(Hairless MIDI, `ttymidi`) on the computer at 115200 baud.

## Build & upload

```sh
arduino-cli compile -b arduino:renesas_uno:minima .
arduino-cli upload  -b arduino:renesas_uno:minima -p /dev/cu.usbmodemXXXX .
```

On boot it plays an A-minor chord over a low A pedal, held long enough for the
pad swell to reach full — so one listen tells you both layers and the audio
path are alive, before you go hunting for MIDI problems. Set
`STARTUP_TEST_CHORD 0` once you're tired of it.

## MIDI implementation

**Notes only.** No volume, expression, sustain or pitch bend — output level is
fixed at `MASTER_GAIN`. Front-panel pots and switches will take over those
jobs; see [Planned controls](#planned-controls).

**Velocity is ignored on purpose.** A pipe organ has no touch dynamics — a key
is either open or shut.

| Message | Behaviour |
|---|---|
| Note On / Note Off | Velocity ignored; Note On with velocity 0 is a Note Off |
| CC120 / CC123 | All sound / all notes off — panic for a stuck note |
| Everything else | Parsed to keep the byte stream in sync, then discarded |

CC120/123 is the one controller kept: yank a MIDI cable mid-chord and you get
a drone until power-cycle, which gets old fast on the bench.

## Planned controls

**A0 is the DAC output**, so the analog inputs free for a front panel are
**A1–A5** (five pots), plus any digital pin for toggles. Nothing is wired yet.

Natural first assignments, in rough order of how much they change the sound:

| Input | Target | Why |
|---|---|---|
| Pot | `MASTER_GAIN` | Level, and how hard the limiter is driven |
| Pot | `PAD_ATTACK_SEC` | Swell speed. The big one |
| Pot | `PAD_LEVEL` | Blend: pure organ ↔ organ buried in pad |
| Pot | `RELEASE_SHIFT` | Dry room ↔ long cathedral tail |
| Pot | `CELESTE_CENTS` | Still ↔ heavy beating |
| Toggles | `ORGAN_AMP[]` entries | Real drawstops: each switch adds or mutes a rank |

Read pots in `loop()`, not the ISR, and smooth them — a raw `analogRead()`
jitters by a count or two, which on `CELESTE_CENTS` is audible as wobble.
Recompute the wavetables only when a stop toggle actually changes, never per
loop: `buildTables()` runs ~2300 `sinf()` calls and will stall the audio.

## The sound

Two layers per note, each its own wavetable and its own envelope:

| | Organ (on top) | Pad (underneath) |
|---|---|---|
| Attack | 0.12 s — a pipe chiffing | **3 s** — the swell |
| Release constant | 0.75 s | 1.5 s |
| Registration | full, 16′ through 1′ mixture | dark, mostly 16′ + 8′ |
| Level | 1.0 | 0.8 |

The two ranks are detuned `CELESTE_CENTS` apart, so as the pad rises it beats
slowly against the organ instead of sitting exactly on top of it. That drift
is most of why it sounds like air moving rather than two oscillators.

### Registration

`ORGAN_AMP` is a full church stop list; `PAD_AMP` deliberately has no mixture
— the pad should be felt, not heard.

| Stop | Harmonic | Organ | Pad |
|------|---------:|------:|----:|
| 16′ | 1 | 0.75 | 1.00 |
| 8′ | 2 | 1.00 | 0.70 |
| 5 1⁄3′ | 3 | 0.12 | 0.05 |
| 4′ | 4 | 0.60 | 0.18 |
| 2 2⁄3′ | 6 | 0.22 | 0.04 |
| 2′ | 8 | 0.35 | 0.05 |
| 1 3⁄5′ | 10 | 0.08 | — |
| 1 1⁄3′ | 12 | 0.12 | — |
| 1′ | 16 | 0.15 | — |

Six wavetables get built at boot: two registrations × three harmonic limits
(16, 8, 4). Each note picks the brightest limit that stays under Nyquist,
which is the anti-aliasing.

There is no reverb, chorus or EQ in the path. The DAC gets the voice sum, a
fixed gain, and a soft clip — nothing else.

### Why it costs almost nothing

Each voice already ran two phase accumulators for the detuned celeste ranks.
The pad reuses the second one, so a voice still does exactly **two table
lookups per sample** — the layer is one extra envelope counter, not a second
oscillator bank.

## Tuning knobs

All at the top of `Naave.ino`:

| Constant | Default | What it does |
|---|---|---|
| `MIDI_CHANNEL` | `3` | `0` = omni, `1`–`16` = one channel |
| `MIDI_FROM_USB` | `0` | `1` = take MIDI off USB serial instead of D0 |
| `STARTUP_TEST_CHORD` | `1` | Boot chord |
| `ATTACK_SEC` | `0.12` | Organ attack. Wind rising in the pipe |
| `RELEASE_SHIFT` | `14` | Organ release constant; `15` doubles it |
| `PAD_ATTACK_SEC` | `3.0` | **The swell.** 2–5 s is the useful range |
| `PAD_RELEASE_SHIFT` | `15` | Pad release constant. `16` is lusher but voice-hungry |
| `PAD_LEVEL` | `0.8` | Pad level against the organ. `0` disables the layer |
| `CELESTE_CENTS` | `4.0` | Rank detune. `0` = dead still, `>8` = seasick |
| `MASTER_GAIN` | `99` | Output level, /512. Lower for clean chord headroom |
| `ORGAN_AMP` | — | Organ stops. Zero the last three for a darker, filmic tone |
| `PAD_AMP` | — | Pad stops. Keep it fundamental-heavy |

## Notes and limits

- **The pad is what limits polyphony.** A voice is only freed once *both* its
  envelopes die, so it stays allocated roughly 12 s after key-up. On slow
  chords — what this patch is for — 8 voices is plenty. Play fast and it will
  steal, taking the quietest releasing voice (judged on organ + pad together)
  so it degrades gracefully instead of clicking. Shorten
  `PAD_RELEASE_SHIFT` if you want the voices back sooner.
- Repeating a note that is still sounding keeps both envelopes where they
  are, so a legato repeat does not restart the swell from silence.
- RAM sits at 26% and flash at 18%, so there's plenty of room for more
  voices or longer wavetables if you want them.
- Notes above roughly MIDI 105 are above the DAC's usable band and will
  alias. They're also above a real organ's top pipe.

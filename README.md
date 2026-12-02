# Naave

A cathedral pipe organ that fits on an Arduino UNO R4 Minima. Additive
synthesis, 8-voice polyphony, audio straight out of the 12-bit DAC on **A0**.

Output is deliberately **dry mono** — no onboard reverb. The organ is the
source; space is your pedalboard's job.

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

On boot it plays a 2.5 s A-minor chord over a low A pedal, so you know the
audio path works before you go hunting for MIDI problems. Set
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
| Pot | `ATTACK_SEC` | Fast chiff ↔ slow Zimmer swell. The big one |
| Pot | `RELEASE_SHIFT` | Dry room ↔ long cathedral tail |
| Pot | `CELESTE_CENTS` | Still ↔ heavy beating |
| Toggles | `H_AMP[]` entries | Real drawstops: each switch adds or mutes a rank |

Read pots in `loop()`, not the ISR, and smooth them — a raw `analogRead()`
jitters by a count or two, which on `CELESTE_CENTS` is audible as wobble.
Recompute the wavetables only when a stop toggle actually changes, never per
loop: `buildTables()` runs ~2300 `sinf()` calls and will stall the audio.

## The sound

Nine drawbars summed into a wavetable, two ranks per note detuned 4 cents
apart for celeste beating:

| Stop | Harmonic | Level |
|------|---------:|------:|
| 16′ | 1 | 0.75 |
| 8′ | 2 | 1.00 |
| 5 1⁄3′ | 3 | 0.12 |
| 4′ | 4 | 0.60 |
| 2 2⁄3′ | 6 | 0.22 |
| 2′ | 8 | 0.35 |
| 1 3⁄5′ | 10 | 0.08 |
| 1 1⁄3′ | 12 | 0.12 |
| 1′ | 16 | 0.15 |

Three wavetables are built at 16, 8 and 4 harmonics; each note picks the
brightest one that stays under Nyquist, which is the anti-aliasing.

There is no reverb, chorus or EQ in the signal path. The DAC gets the voice
sum, a volume scale, and a soft clip — nothing else. Put the organ into your
stereo chain and let the pedals do the room.

## Tuning knobs

All at the top of `Naave.ino`:

| Constant | Default | What it does |
|---|---|---|
| `MIDI_CHANNEL` | `3` | `0` = omni, `1`–`16` = one channel |
| `MIDI_FROM_USB` | `0` | `1` = take MIDI off USB serial instead of D0 |
| `STARTUP_TEST_CHORD` | `1` | Boot chord |
| `ATTACK_SEC` | `0.12` | Wind rising in the pipe |
| `RELEASE_SHIFT` | `14` | Release time constant; `15` doubles it |
| `CELESTE_CENTS` | `4.0` | Rank detune. `0` = dead still, `>8` = seasick |
| `MASTER_GAIN` | `99` | Output level, /512. Lower for clean chord headroom |
| `H_AMP` | — | Your stop registration. This is the fun one |

## Notes and limits

- Release has a ~0.75 s time constant, so a voice stays allocated for
  several seconds after key-up. Fast legato playing on 8 voices will steal
  — it takes the quietest releasing voice first, so it degrades gracefully
  rather than clicking.
- RAM sits at 21% and flash at 18%, so there's plenty of room for more
  voices or longer wavetables if you want them.
- Notes above roughly MIDI 105 are above the DAC's usable band and will
  alias. They're also above a real organ's top pipe.

# Naave 2

Sawtooth string ensemble. Same hardware as [Naave](../README.md), which is a
finished instrument and is not touched by anything here.

**24 detuned sawtooth oscillators**, split either way by the `D8` toggle:
8 voices × 3, or 4 voices × 6.

| Pin | | |
|---|---|---|
| `A0` | audio out | 12-bit DAC, 32.768 kHz |
| `A1` | **Attack** | 2 ms ↔ 3 s |
| `A2` | **Release** | 30 ms ↔ 4 s time constant — the fade after note off |
| `A3` | **Brightness** | 180 Hz ↔ 12 kHz, 2-pole lowpass over the whole ensemble |
| `A4` | **Detune** | unison ↔ ±22 cents. The ensemble character |
| `A5` | Master volume | |
| `D8` | **Ensemble** | up = 8 voices × 3 osc · down = 4 voices × 6 osc |
| `D13` | LED | lit while any key is down |
| `D0`/`RX` | MIDI in | 31250 baud |
| `D1`/`TX` | MIDI thru | `Thru::Full` — all 16 channels pass |

Acts on **channel 3** only, passes everything, so it daisy-chains.

## Why not Mozzi

Mozzi 2.0.4 runs on this board and targets the same A0 DAC at 12 bits, which
made it look ideal. It isn't, for one reason: **`Oscil` is hardcoded to
`int8_t` tables and doesn't interpolate**, and all 60 of its band-limited saw
tables ship at 8-bit. Naave's oscillator is 16-bit *and* interpolated, which is
audibly better on a sustained pad — quantization grit is most obvious exactly
where a string patch lives, in long quiet tails.

The tables were the only reason to take the dependency, so they're generated
here instead. **MIDI Library 5.0.2 is still worth having** — `Thru::Full` is
the daisy-chain requirement, and its parser is better tested than a hand-rolled
one.

## The oscillator

Band-limited sawtooth mipmaps built at boot, in `sawtables.h`.

A sawtooth is `sum(sin(n·x)/n)`, so accumulating harmonics in order and
snapshotting at each boundary yields **every level from one pass**. The inner
term reads a sine table rather than calling `sinf()`, turning ~100k
transcendental calls into ~100k array reads — milliseconds, not a minute.

Eight levels from 200 harmonics down to 3; each note picks the richest that
stays under Nyquist. 200 is the cap because a 512-point table can't hold more
than 256 harmonics without aliasing inside itself.

```sh
g++ -O2 -o /tmp/saw_test test/saw_test.cpp && /tmp/saw_test
```

That runs the real generator — not a copy — and asserts each level falls as
1/n, has its top harmonic present and the next one absent, carries no DC, and
that no note from MIDI 21–108 aliases.

## The budget, measured

At 32.768 kHz there are **1464 cycles per sample**. Measured on hardware with
the Cortex-M4 cycle counter:

| | cycles | |
|---|---|---|
| Fixed — filter, soft clip, DAC write, ISR entry | 358 | 24% |
| 24 oscillators + 8 envelopes | 796 | 54% |
| **Total** | **1154** | **78%** |

That's **~33 cycles per oscillator**. Leaving `loop()` enough to service MIDI
and the pots puts the ceiling near **30 oscillators**, so 24 is close to the
roof rather than the floor.

Which is why `D8` trades rather than adds. 8×3 and 4×6 are both 24
oscillators — the same budget spent differently. Thin plays chords; fat is
twice the thickness per note and four notes to play it with.

Switching releases everything rather than muting, and fills every increment
for the new count before publishing it, so the ISR never reads six
oscillators while three still hold stale increments.

## Still open

- **Detune on `A4`** was my choice, not yours.
- The filter has **no resonance** — cheaper, and closer to how real string
  machines filtered.
- More thickness now needs either a lower sample rate (costs top end, which
  is the part you liked) or a faster inner loop.

## Build

```sh
arduino-cli compile -b arduino:renesas_uno:minima Naave2
arduino-cli upload  -b arduino:renesas_uno:minima -p <port> Naave2
```

Uploading replaces Naave on the board. Reflash the parent sketch to get the
organ back.

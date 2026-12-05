# Naave 2

Sawtooth string ensemble. Same hardware as [Naave](../README.md), which is a
finished instrument and is not touched by anything here.

Two instruments on one switch. `D8` **closed/active** is the saw synth —
6 voices × 4 detuned oscillators, each slowly drifting out of tune on its own
cycle. `D8` **open** is a pipe organ — 8 voices, single rank, Naave's stop
list with no pad underneath.

| Pin | | |
|---|---|---|
| `A0` | audio out | 12-bit DAC, 32.768 kHz |
| `A1` | **Attack** | 2 ms ↔ 3 s |
| `A2` | **Release** | 30 ms ↔ 4 s time constant — the fade after note off |
| `A3` | **Brightness** | 180 Hz ↔ 12 kHz, 2-pole lowpass over the whole ensemble |
| `A4` | **Detune** | unison ↔ ±22 cents. **Synth only** — the organ has nothing to detune against |
| `A5` | Master volume | |
| `D8` | **Voice** | closed = saw synth (6 × 4 osc) · open = organ (8 voices, 1 rank) |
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
the Cortex-M4 cycle counter, after optimising the oscillator loop:

| | |
|---|---:|
| Fixed — filter, soft clip, DAC write, ISR entry | 358 |
| Per oscillator | ~23 |
| Per voice envelope | ~29 |

| Mode | | cycles | |
|---|---|---:|---:|
| Saw synth | 6 voices × 4 osc = 24 | 1088 | **74%** |
| Organ | 8 voices × 1 osc = 8 | ~775 | **~53%** |

### Headroom is the point

The optimisation took the oscillator from ~30 cycles to ~23 — about 20% —
and that margin is **deliberately banked, not spent**. 30 oscillators would
fit at ~97%, and it would be a bad trade: `loop()` services MIDI *and* the
pots, so starving it doesn't degrade gracefully, it stops responding
entirely. That was the silent-MIDI failure earlier in this build.

So the ceiling is ~30 oscillators and we run 24.

### What the optimisation did

- **A guard entry** at `table[TBL]` holding a copy of `table[0]`, so the
  interpolator reads `t[i+1]` without masking `i+1` back into range. One
  instruction off every oscillator of every sample.
- **Unrolled** the oscillator bank into fixed 4- and 6-wide paths, trading
  one branch per voice for the whole loop's overhead.
- **Every phase advanced before any lookup**, so the loads issue back to
  back instead of each waiting on its own add.

## The organ side

Additive, the same stop list as Naave — 16′ · 8′ · 5⅓′ · 4′ · 2⅔′ · 2′ ·
1⅗′ · 1⅓′ · 1′ — and like Naave the table fundamental is the **16′ pitch**,
half the played note, so harmonic 2 is the key you pressed.

Single rank, no celeste: this is Naave with the pad taken out. Which is why
`A4` does nothing here — there's no second rank to beat against.

Three mipmap levels (16, 8, 4 harmonics) rather than the saw's eight, because
the registration tops out at the 16th harmonic.

One rank per voice is cheap enough to afford **8 voices** against the synth's
6, which suits an organ — you play more notes at once on one.

## Drift

Each oscillator slot wanders ±1.6 cents on its own slow cycle — rates of
0.071 to 0.197 Hz, deliberately unrelated so the pattern never repeats.
Static detune is most of what makes a stacked saw sound synthetic; a real
ensemble is never quite in tune with itself.

It costs **nothing** in the ISR. The increments are recomputed in `loop()`
every 15 ms, which is far finer than a 0.07 Hz wander needs.

## Still open

- **Detune on `A4`** was my choice, not yours.
- The filter has **no resonance** — cheaper, and closer to how real string
  machines filtered.
- More than 24 oscillators needs either a lower sample rate (costs the bright
  top end) or a faster inner loop — ~30 cycles per oscillator has room in it,
  but it's real work for an uncertain gain.

## Build

```sh
arduino-cli compile -b arduino:renesas_uno:minima Naave2
arduino-cli upload  -b arduino:renesas_uno:minima -p <port> Naave2
```

Uploading replaces Naave on the board. Reflash the parent sketch to get the
organ back.

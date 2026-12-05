# Naave

A MIDI sound module for the **Arduino UNO R4 Minima**. One sketch, no shield,
no DAC board: audio comes out of the R4's own 12-bit DAC on `A0` at 32.768 kHz,
MIDI comes in on `D0`, five pots and one switch do the front panel.

Two instruments share the switch:

- **Saw synth** — 6 voices × 4 detuned sawtooth oscillators, each oscillator
  slowly drifting out of tune on its own cycle. A string-machine pad.
- **Pipe organ** — 8 voices, single rank, full stop list
  16′ · 8′ · 5⅓′ · 4′ · 2⅔′ · 2′ · 1⅗′ · 1⅓′ · 1′.

It listens on **MIDI channel 3** and passes every byte straight through, so it
daisy-chains in the middle of a chain. Velocity is ignored on purpose — organ
manners.

## Front panel

```
                     ┌──────────────────────────────┐
   MIDI in  ──6N138──│ D0/RX                        │
   MIDI thru <───────│ D1/TX                    A0  │──> audio out
                     │                              │
   voice switch ─────│ D8                       A1  │<── ATTACK
   key LED  <────────│ D13                      A2  │<── RELEASE
                     │      UNO R4 Minima       A3  │<── BRIGHTNESS
                     │                          A4  │<── DETUNE
                     │                          A5  │<── VOLUME
                     └──────────────────────────────┘
```

| Pin | | |
|---|---|---|
| `A0` | audio out | 12-bit DAC, 32.768 kHz, dry mono |
| `A1` | **Attack** | 2 ms ↔ 3 s |
| `A2` | **Release** | 30 ms ↔ 4 s time constant — the fade after note off |
| `A3` | **Brightness** | 180 Hz ↔ 12 kHz, 2-pole lowpass over the whole mix |
| `A4` | **Detune** | unison ↔ ±22 cents. **Synth only** — the organ has one rank, nothing to detune against |
| `A5` | **Master volume** | |
| `D8` | **Voice** | closed = saw synth · open = organ |
| `D13` | LED | lit while any key is down |
| `D0` / `RX` | MIDI in | 31250 baud, via a 6N138 optocoupler |
| `D1` / `TX` | MIDI thru | every byte echoed, all 16 channels |

Pots are 10 kΩ linear between **5 V** and GND, wiper to the pin. The sketch
leaves the ADC on its default reference, which on the Minima is AVCC — 5 V —
so a 5 V pot uses the full sweep. Both envelope ranges are exponential, so the
knobs feel even rather than crowded at one end.

```
                      10 kΩ linear
      5V ────────────[=============]──────────── GND
                            │ wiper
                            └──────────> A1 … A5
```

MIDI implementation: Note On/Off, plus **CC120** / **CC123** for panic if a
note ever sticks while you're testing.

### MIDI in circuit

The standard optocoupled front end. The opto is what keeps the two devices
electrically apart, which is the whole point of MIDI's current loop:

```
   DIN 5 ──[220 Ω]──> 6N138 pin 2    opto LED anode
   DIN 4 ────────────> 6N138 pin 3    cathode
                       1N4148 reverse-parallel across pins 2–3
   6N138 pin 8 ─── 5V
   6N138 pin 5 ─── GND
   6N138 pin 6 ──> D0 / RX, with a 4.7 kΩ pull-up to 5V
   6N138 pin 7 ─── unconnected
   DIN 2 ───────── shield, grounded at one end only
```

### MIDI out circuit

`D1` can't drive a DIN socket on its own. Two resistors is the whole thing:

```
D1 ──[220Ω]──> DIN pin 5
5V ──[220Ω]──> DIN pin 4
GND ─────────> DIN pin 2
```

A hardware thru — a second buffer off the optocoupler output — has no latency
and survives a hung sketch. The soft thru here costs a few hundred
microseconds, which no synth will notice.

## Build and flash

Needs [arduino-cli](https://arduino.github.io/arduino-cli/), the
`arduino:renesas_uno` core, and the **MIDI Library** (5.0.2):

```sh
arduino-cli core install arduino:renesas_uno
arduino-cli lib install "MIDI Library"
```

Then, from the repo root:

```sh
arduino-cli compile -b arduino:renesas_uno:minima .
arduino-cli upload  -b arduino:renesas_uno:minima -p /dev/cu.usbmodem1101 .
```

Find your port with `arduino-cli board list`. On boot it plays a two-second
A-minor chord so you know the DAC and timer came up before you plug anything
in; set `STARTUP_TEST_CHORD 0` at the top of the sketch to silence it.

## Tests

Two host tests, no framework, no board needed. They compile the *real* shared
headers rather than copies:

```sh
g++ -O2 -o /tmp/env_test test/env_test.cpp && /tmp/env_test
g++ -O2 -o /tmp/saw_test test/saw_test.cpp && /tmp/saw_test
```

`env_test` proves the envelope can neither stall short of zero nor wrap past
it into a stuck note at full volume. `saw_test` runs the wavetable generator
and asserts each mipmap level falls as 1/n, has its top harmonic present and
the next absent, carries no DC, and that no note from MIDI 21–108 aliases.

## How it works

### The signal path

Two clocks. `loop()` runs as fast as it runs and does everything that can
afford to wait; the ISR runs 32 768 times a second and does nothing that
can't. They share plain 32-bit words, which are atomic on this core, so there
are no locks anywhere:

```
   MIDI in (D0) ──┬──────────────────────> MIDI thru (D1)   byte for byte
                  │
                  └> parse ──> note on / off ──> voice allocator ─┐
                                                                  │
   A1 A2 ──> attack · release ────────────────────────────────────┤
   A4    ──> detune ──┐                                           │
   drift ─────────────┴──> oscillator increments, every 15 ms ─────┤
   D8    ──> voice mode ──────────────────────────────────────────┤
   A3 A5 ──> cutoff · volume ─────────────────────────────────────┤
                                                                  │
  ╔════════════════ audio ISR · 32 768 × per second ════════════════╗
  ║                                                                 ║
  ║   per voice   envelope: attack ramp, exponential release        ║
  ║   per osc     phase += inc ──> 16-bit interpolated lookup       ║
  ║                                                                 ║
  ║               6 voices × 4 detuned saws   ·   synth             ║
  ║               8 voices × 1 organ rank     ·   organ             ║
  ║                                                                 ║
  ║                        sum all voices                           ║
  ║                              │                                  ║
  ║       2-pole lowpass (A3) ──> master volume (A5) ──> soft clip  ║
  ║                              │                                  ║
  ║                     12-bit DAC ──> A0 out                       ║
  ║                                                                 ║
  ╚═════════════════════════════════════════════════════════════════╝
```

### The oscillator

Band-limited sawtooth mipmaps, built at boot in `sawtables.h`. A sawtooth is
`sum(sin(n·x)/n)`, so accumulating harmonics in order and snapshotting at each
boundary yields **every level from a single pass**. The inner term reads a sine
table instead of calling `sinf()`, which turns ~100k transcendental calls into
~100k array reads — milliseconds, not a minute.

Eight levels, 200 harmonics down to 3; each note picks the richest that stays
under Nyquist. 200 is the ceiling because a 512-point table can't hold more
than 256 harmonics without aliasing inside itself. The organ needs only three
levels (16, 8, 4) because its registration tops out at the 16th harmonic.

Which level a note plays from, across the 88 keys:

```
       A0           E2     C#3    A#3    G4     E5     C#6     C7       C8
       │             │      │      │      │      │      │       │        │
 saw   ├─────200─────┼─120──┼─72───┼─44───┼─26───┼─15───┼───8───┼───3────┤
 organ ├──────────────────────────16────────────────────────────┼───8────┤
       harmonics in the table: the richest set that still fits under
       Nyquist at that pitch
```

Lookup is 16-bit and linearly interpolated. That's the one thing Mozzi
couldn't do here — its `Oscil` is hardcoded to `int8_t` tables and doesn't
interpolate, and all 60 of its band-limited saw tables ship at 8 bits.
Quantization grit is most audible exactly where a string patch lives, in long
quiet tails. The tables were the only reason to take the dependency, so
they're generated here instead.

### The budget, measured

At 32.768 kHz there are **1464 cycles per sample**. Measured on hardware with
the Cortex-M4 cycle counter:

| | cycles |
|---|---:|
| Fixed — filter, soft clip, DAC write, ISR entry | 358 |
| Per oscillator | ~23 |
| Per voice envelope | ~29 |

```
 1464 cycles available per sample

                      0         25        50        75     100%
                      ├─────────┼─────────┼─────────┼─────────┤
 organ    8 osc   ~775  █████████████████████░░░░░░░░░░░░░░░░░░░ 53%
 synth   24 osc   1088  ██████████████████████████████░░░░░░░░░░ 74%
 ceiling 30 osc  ~1430  ███████████████████████████████████████░ 97%   <- not shipped
```

The ceiling is near 30 oscillators and we run 24. The margin is **banked, not
spent**: `loop()` services MIDI *and* the pots, so starving it doesn't degrade
gracefully, it stops responding entirely. More thickness has to come from
fewer notes, not more CPU.

### Detune and drift

```
   A4 at full travel, the four oscillators of one played note:

     -22 ¢          -7 ¢     note     +7 ¢             +22 ¢
     ●················●········│········●················●
     0.071          0.113             0.157            0.197  Hz

   and each of the four wanders ±1.6 ¢ on its own slow cycle, at the
   rate under it -- deliberately unrelated, so they never line up
```

Static detune is most of what makes a stacked saw sound synthetic; a real
ensemble is never quite in tune with itself. The wander costs nothing in the
audio ISR — the increments are recomputed in `loop()` every 15 ms, far finer
than a 0.07 Hz cycle needs.

### The organ registration

One table, nine stops summed into it. The table fundamental is the **16′
pitch** — half the played note — so the key you press comes out as harmonic 2,
with a sub-octave under it and the rest of the stop list above:

```
 stop  harm.
 16′   1   ████████████
 8′    2   ████████████████   <── the key you pressed
 5⅓′   3   █▌
 4′    4   █████████▌
 2⅔′   6   ███▌
 2′    8   █████▌
 1⅗′  10   █
 1⅓′  12   █▌
 1′   16   ██
```

Single rank, no celeste: this is the first Naave with the pad taken out. Which
is why `A4` does nothing in organ mode — there's no second rank to beat
against.

### Trims

`ORGAN_TRIM` was set **by ear**, not by calculation. The RMS figure came out
25% hot, because a single coherent rank peaks harder than four detuned saws
whose peaks rarely line up. Near the top of `A5` a few notes will touch the
soft clipper, which on a saw pad reads as warmth; back it off for clean.

## Layout

```
Naave.ino            the instrument
sawtables.h          wavetable generator, shared with test/saw_test.cpp
env.h                envelope decay maths, shared with test/env_test.cpp
test/                host tests
tools/dactest/       minimal sketch to prove the DAC alone
old/naave-v1/        the first Naave, frozen
```

`old/naave-v1` is the original two-layer pipe organ — organ plus a slow
detuned pad swelling underneath, at 22.05 kHz. It's a finished instrument and
nothing here touches it. It still builds on its own
(`arduino-cli compile -b arduino:renesas_uno:minima old/naave-v1`); the file is
named for its folder because Arduino requires the two to match. Flashing
either sketch replaces the other on the board.

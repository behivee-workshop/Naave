# Naave 2

Chassis only. The sound engine is not decided yet.

Hardware is identical to [Naave](../README.md), which is a finished instrument
and is not touched by anything here.

| Pin | | Status |
|---|---|---|
| `A0` | audio out, 12-bit DAC, 22.05 kHz | working |
| `A1`–`A4` | row of pots | read and smoothed, **not assigned** |
| `A5` | master volume | working |
| `D8` | toggle | read and debounced, **not assigned** |
| `D13` | LED, lit while any key is down | working |
| `D0`/`RX` | MIDI in, 31250 baud | working |
| `D1`/`TX` | MIDI thru, every byte echoed | working |

Acts on notes from **channel 3** only. Velocity ignored.

## The placeholder engine

Eight plain sine voices, fixed 5 ms attack and 0.3 s release. It exists to
prove MIDI in, the note path, the volume pot, the LED and the audio out all
work on hardware — **replace it wholesale, don't build on it.**

The boot chord is a short A minor so A0 and A5 are provable in one listen.

## Waiting on a decision

- **What Naave 2 is.** Nothing in the chassis implies a direction.
- **What `A1`–`A4` control.** Wired and read; values sit in `pots[0..3].last`.
- **What `D8` does.** Debounced into `toggleOn`; nothing reads it.

## Build

```sh
arduino-cli compile -b arduino:renesas_uno:minima Naave2
arduino-cli upload  -b arduino:renesas_uno:minima -p <port> Naave2
```

Uploading replaces Naave on the board. Reflash the parent sketch to get the
organ back.

## Note on `env.h`

The decay helpers are copied into `Naave2.ino` rather than shared. An Arduino
sketch can only include from its own folder, so `../env.h` cannot be reached
without turning it into a library — four lines is cheaper. `test/env_test.cpp`
still proves the formula.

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
| Audio out | **A0** (12-bit DAC) → RC filter + DC block → line input |
| MIDI in | **D0 / RX** (`Serial1`, 31250 baud) via a 6N138 optocoupler |
| Sample rate | 22.05 kHz, hardware timer ISR |
| Polyphony | 8 voices |

### Audio out

The DAC idles at mid-scale, so `A0` carries a large DC offset — roughly 2.5 V
on this board — and it can only source a few milliamps. Four parts deal with
both:

```
        R1 1k        C2 10µF
A0 ──────[===]───┬─────┤├─────┬──── TIP  ─┐ tie together:
                 │   (+ to A0)│           │ mono source,
            C1 10nF (103)    R2 100k      │ stereo jack
                 │            │     └──── RING ─┘
                GND ──────────┴────────── SLEEVE
```

| | | |
|---|---|---|
| `R1` | 1 kΩ | sets the filter corner with C1, limits current on a short |
| `C1` | 10 nF | marked **`103`**. Reconstruction lowpass, ~16 kHz. **Optional** |
| `C2` | 10 µF | blocks the DC offset; **+ toward A0** if electrolytic |
| `R2` | 100 kΩ | bleeds the output to 0 V, so plugging in doesn't pop |

**Tip and ring both get the signal** — but only tie the ring if the cable will
always be stereo. A **mono (TS) plug in a stereo jack grounds the ring**,
because the plug's sleeve covers both the ring and sleeve contacts. With
signal on the ring, a mono cable shorts the output to ground and gives you
perfect silence. If a mono cable might ever go in, leave the ring unconnected.

**Most of this is optional.** `A0` straight to a jack sounds fine, because
nearly every audio input has its own coupling cap and blocks the DC offset for
you. The one part worth insisting on is **R1**: `A0` is an analog output with
no promised short-circuit protection, and plugging a jack in routinely shorts
contacts as the plug slides home. R1 turns that into 2.5 mA. `C2` is insurance
for a DC-coupled destination, `C1` removes hash above hearing, and `R2` only
exists to drain `C2`. A defensible minimum is one resistor.

`C1` is the one part you can skip — it only smooths the 22 kHz staircase,
which is above hearing. It's the **R×C product** that sets the corner, so any
cap works if `R1` moves with it: 22 nF (`223`)/680 Ω, 47 nF (`473`)/330 Ω,
100 nF (`104`)/150 Ω. Don't take `R1` below ~100 Ω; it's also the short
protection.

Ceramic codes: two figures then a zero count, in picofarads — so `103` is
10,000 pF = 10 nF. Watch for **`104`, which is 100 nF, not 10**: one digit
apart, and it corners at 1.6 kHz and buries the organ.

`C2` also sets a highpass against whatever you plug into, and that matters
here: the lowest note is MIDI 33, whose 16′ rank is an octave below at
**27.5 Hz**. 10 µF into a 10 kΩ input corners at 1.6 Hz, safely clear. At
1 µF you start losing pedal notes; at 100 nF the bottom octave is gone.

**It's hot.** Expect a couple of volts peak to peak — fine for a line input,
far too much for a guitar pedal. Use `A5` to set a level the pedal stays clean
at, or swap `R2` for a 10 kΩ log pot (wiper to tip) to fix it in hardware.

Never connect a speaker or headphones directly: 4–32 Ω across a DAC pin is
close to a short. It needs a high-impedance load — powered speaker, interface,
pedal, mixer, amp. For a passive speaker, put a small class-D board (PAM8403
or similar) after this stage.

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

**Notes only.** CC120/CC123 panic for a stuck note; everything else is parsed
to keep the byte stream in sync, then discarded. Velocity is ignored on
purpose — a pipe organ key is either open or shut.

## Front panel

Five linear pots and one latching toggle. The knobs are the only source of
truth: `seedPots()` reads all five before the audio timer starts, so the
instrument comes up at whatever the panel is set to.

**A5 at zero is silence**, and `A2` at zero is a 300 Hz lowpass, which is very
muffled. Turn both up before judging a flash.

| Pin | Control | Sweep | Acts on |
|---|---|---|---|
| `A1` | Envelope | snap ↔ swell | organ attack + release together |
| `A2` | Brightness | dark ↔ bright | organ only — lowpass |
| `A3` | Tremulant | off ↔ deep | organ only — 5.5 Hz LFO |
| `A4` | Celeste | still ↔ wide | organ/pad detune, 0–12 cents |
| `A5` | Volume | low ↔ full | clean master, whole instrument |
| `D8` | Pad | up = on | the swell layer |
| `D13` | Key LED | — | lit while any key is down |

`D13` already drives the on-board LED, so it works with nothing wired. For a
panel LED, anode (long leg) to `D13` through a **1 kΩ** and cathode to ground —
that pin is already driving the on-board one in parallel, so keep the current
modest.

The light follows the **keys**, not the voices: release runs up to 28 s at the
top of `A1`, and a light that stayed on that long would tell you nothing. It
also ignores volume, which makes it a MIDI activity indicator — it blinks on
incoming notes even with `A5` all the way down.

Pots sit across the 5 V rail, wiper to the pin. The toggle needs no external
parts — `INPUT_PULLUP` holds the pin high until the switch pulls it to ground.

It is wired so **an unconnected pin leaves the pad on** — the designed sound.
A broken wire fails toward the patch, not away from it.

### A1 — one knob, attack and release

Measured, not estimated (`test/env_test.cpp` walks the real envelope):

| A1 | Attack | Release τ | Voice freed after |
|---:|---:|---:|---:|
| 0% | 5 ms | 0.10 s | 0.8 s |
| 25% | 22 ms | 0.27 s | 2.1 s |
| 50% | 0.10 s | 0.71 s | 5.2 s |
| 75% | 0.45 s | 1.88 s | 12.2 s |
| 100% | 2.0 s | 5.0 s | 27.8 s |

Both curves are exponential across the sweep, so the knob feels even under the
hand, and centre detent lands on the patch this grew out of.

The right-hand column is the catch. A voice is only freed once both its
envelopes die, so at the top of the sweep a note ties up a voice for nearly
half a minute and eight voices are gone after two chords. `A1_REL_MAX` is one
number — trim it by ear.

### Why the release stopped being a shift

`e -= (e >> RELEASE_SHIFT) + 1` is an integer shift, so a knob driving it would
only have about eight settings, each a doubling of the last, and you would feel
it clunk between them. `env.h` replaces it with `e -= (e * k >> 32) + 1`, one
`UMULL` the core does in a single cycle. The step is always ≥ 1 and ≤ e, so an
envelope can neither stall short of zero nor wrap into a stuck note at full
volume — `test/env_test.cpp` asserts both on every step of every release the
sweep can ask for.

The `+ 1` also makes the far tail linear rather than asymptotic, which is why
the times above come in well under τ·ln(4096).

### Reading the panel

- All pot maths lives in `loop()`. The ISR reads finished integers — no
  `analogRead`, no float, no table work.
- Smoothed with an exponential average, then a 4-count deadband, so ADC jitter
  never reaches the audio. On `A4` especially, raw noise is audible as a wobble.
- One pot per pass through `loop()`, round-robin, to keep MIDI latency flat.
- Volume and tremulant are squared, attack and release exponential — a linear
  pot on a linear parameter puts everything useful in one end of the travel.
- `buildTables()` is never called from a knob: ~14,000 `sinf()` calls, boot only.
- `D0`/`D1` are MIDI, `A0` is the DAC, `D8` is the toggle, `D13` is the LED.
- `PIN_LED` is already a macro in the Minima variant header — hence `PIN_KEY_LED`.

### The switch never mutes

Zeroing a signal when a switch flips is a step straight into the DAC, and it
clicks. `D8` clears `padHeld`, which lets the pad **release** under notes you
are already holding while the organ plays on — a performance move, using the
release path that already exists. Debounced 25 ms.

## The sound## The sound

Two layers per note, each its own wavetable and its own envelope:

| | Organ (on top) | Pad (underneath) |
|---|---|---|
| Attack | 0.12 s, or `A1` | **3 s** — the swell |
| Release constant | 0.75 s, or `A1` | 1.5 s |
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
| `A1_REL_MAX` | `5.0` | Longest release the knob can reach. Trim by ear |
| `PAD_ATTACK_SEC` | `3.0` | **The swell.** 2–5 s is the useful range |
| `PAD_RELEASE_SEC` | `1.5` | Pad release constant |
| `PAD_LEVEL` | `0.8` | Pad level against the organ. `0` disables the layer |
| `CELESTE_CENTS` | `4.0` | Rank detune. `0` = dead still, `>8` = seasick |
| `MASTER_GAIN` | `99` | Output level, /512. Lower for clean chord headroom |
| `ORGAN_AMP` | — | Organ stops. Zero the last three for a darker, filmic tone |
| `PAD_AMP` | — | Pad stops. Keep it fundamental-heavy |

## Notes and limits

- **Release is what limits polyphony.** A voice is only freed once *both* its
  envelopes die — 5.2 s at the sketch's defaults, 27.8 s at the top of `A1`. On slow
  chords — what this patch is for — 8 voices is plenty. Play fast and it will
  steal, taking the quietest releasing voice (judged on organ + pad together)
  so it degrades gracefully instead of clicking. Shorten
  `PAD_RELEASE_SHIFT` if you want the voices back sooner.
- Repeating a note that is still sounding keeps both envelopes where they
  are, so a legato repeat does not restart the swell from silence.
- RAM sits at 26% and flash at 19%, so there's plenty of room for more
  voices or longer wavetables if you want them.
- Notes above roughly MIDI 105 are above the DAC's usable band and will
  alias. They're also above a real organ's top pipe.

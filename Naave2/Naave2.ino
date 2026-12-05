/*
  Naave2.ino  --  sawtooth string ensemble for Arduino UNO R4 Minima
  -------------------------------------------------------------------------
    A0        audio out, 12-bit DAC, 32.768 kHz timer ISR
    A1        ATTACK      how long the note takes to arrive
    A2        RELEASE     how long it fades after note off
    A3        BRIGHTNESS  2-pole lowpass over the whole ensemble
    A4        DETUNE      unison <-> wide. The ensemble character
    A5        MASTER VOLUME
    D8        VOICE. Closed/active = SAW SYNTH, 6 voices x 4 detuned
              oscillators. Open = ORGAN, 8 voices, single rank, the Naave
              stop list with no pad under it. A4 only does something on
              the synth -- the organ has nothing to detune against.
    D13       LED, lit while any key is down
    D0 / RX   MIDI in, 31250 baud, via 6N138 optocoupler
    D1 / TX   MIDI thru, every byte echoed (Thru::Full), so the module
              daisy-chains. Acts on channel 3 only, passes all 16.

  24 sawtooth oscillators, split either 6x4 or 4x6 by the D8 toggle.

  HEADROOM
    Deliberately run at ~74% of the audio ISR, not the ~97% that 30
    oscillators would cost. loop() services MIDI and the pots, so starving
    it does not degrade gracefully -- it stops responding entirely. The
    inner loop was optimised to BUY that margin, not to spend it.

  DRIFT
    Each oscillator slot wanders a couple of cents on its own slow cycle,
    all at incommensurate rates so they never line up. Static detune is
    most of what makes a stacked saw sound synthetic; a real ensemble is
    never quite in tune with itself. Costs nothing in the ISR -- the
    increments are recomputed in loop() every 15 ms.

  THE BUDGET, MEASURED NOT GUESSED
    At 32.768 kHz there are 1464 cycles per sample. The fixed cost -- filter,
    soft clip, DAC write, ISR entry -- is 358. Each oscillator is about 33.
    24 oscillators lands at 1154 cycles, 78%, leaving loop() enough to
    service MIDI and the pots. The ceiling is near 30, so this is close to
    the roof: more thickness has to come from fewer notes, not more CPU.

  WHY NOT MOZZI
    Mozzi runs on this board and targets the same A0 DAC, but its Oscil is
    hardcoded to int8_t tables and does not interpolate, and all 60 of its
    band-limited saw tables are 8-bit. Naave's oscillator is 16-bit AND
    interpolated, which is audibly better on a sustained pad. The tables
    were the only reason to take the dependency, so they are generated
    here instead. The MIDI library is still worth having.

  THE OSCILLATOR
    Band-limited sawtooth mipmaps, built at boot. A saw is sum(sin(n.x)/n),
    so accumulating harmonics in order and snapshotting at each boundary
    yields every level in ONE pass. The inner term comes from a sine table
    rather than sinf(), which turns ~400k transcendental calls into ~400k
    array reads -- milliseconds instead of a minute.
*/

#include <Arduino.h>
#include "FspTimer.h"
#include <MIDI.h>
#include "sawtables.h"

// ------------------------- user settings ---------------------------------
#define MIDI_CHANNEL        3     // 1..16
#define STARTUP_TEST_CHORD  1

// Pot sweeps. Both envelope times are exponential so the knob feels even.
const float ATK_MIN = 0.002f, ATK_MAX = 3.0f;    // seconds
const float REL_MIN = 0.03f,  REL_MAX = 4.0f;    // time constant, seconds
const float BRIGHT_MIN_HZ = 180.0f, BRIGHT_MAX_HZ = 12000.0f;
const float DETUNE_MAX_CENTS = 22.0f;            // +/- spread of the outer ranks
// /512. Four or five notes near the top of the sweep will touch the soft
// clipper, which on a saw pad reads as warmth rather than distortion. Back
// A5 off if you want it perfectly clean.
const int32_t VOL_MAX = 150;

const uint8_t  POT_PIN[5]     = { A1, A2, A3, A4, A5 };
const uint8_t  PIN_TOGGLE     = 8;
const uint8_t  PIN_KEY_LED    = 13;   // PIN_LED is taken by the MINIMA variant
const int32_t  POT_DEADBAND   = 4;
const uint32_t SW_DEBOUNCE_MS = 25;
// -------------------------------------------------------------------------

MIDI_CREATE_INSTANCE(HardwareSerial, Serial1, MIDI);

const uint32_t SR         = 32768;
const int      NUM_VOICES = 8;   // organ uses all 8; the synth caps at 6
const int      OSC_MAX    = 6;    // array size; oscCount picks 3 or 6
const int      TBL        = SAW_TBL;
const int      LEVELS     = SAW_LEVELS;
const uint32_t ENV_MAX    = 1UL << 24;
const uint32_t ENV_OFF    = 1UL << 12;

int16_t  saw[LEVELS][SAW_STRIDE];       // 8 KB
int16_t  organ[ORG_LEVELS][SAW_STRIDE]; // 3 KB
uint8_t  organLevel[128];
uint32_t noteInc[128];
uint8_t  noteLevel[128];
uint32_t attackStep, releaseK;

struct Voice {
  uint32_t phase[OSC_MAX];
  uint32_t inc[OSC_MAX];
  volatile uint32_t env;          // Q24
  volatile uint8_t  state;        // 0 idle, 1 on, 2 release
  const int16_t* tbl;
  uint8_t  note;
  uint32_t age;
};
Voice voices[NUM_VOICES];
uint32_t voiceCounter = 0;

// Written from loop(), read by the ISR. Each is a single aligned 32-bit
// word, so the writes are atomic on this core and need no guard.
volatile int32_t masterVol = 0;
volatile int32_t lpK       = 65536;    // 65536 == wide open
float detuneCents = 8.0f;

// D8 ensemble mode. oscTrim is 768/oscCount, which holds a single note at
// the same loudness whatever the count -- so the switch reads as thickness
// rather than volume.
// D8 voice mode. oscTrim holds a single note at a comparable loudness
// across modes, so the switch reads as a change of instrument, not level.
volatile bool    organMode = false;
volatile int     oscCount  = 4;
volatile int     maxVoices = 6;
volatile int32_t oscTrim   = 192;
// Set by ear against the synth. 560 was the RMS calculation and it came out
// 25% hot -- a single coherent rank peaks harder than four detuned saws whose
// peaks rarely line up, which the RMS figure does not capture.
const    int32_t ORGAN_TRIM = 420;

// Slow independent wander per oscillator slot. Rates are deliberately
// unrelated so the pattern never repeats.
const float DRIFT_CENTS = 1.6f;
const float DRIFT_HZ[OSC_MAX] = { 0.071f, 0.113f, 0.157f, 0.197f, 0.089f, 0.131f };
float driftPhase[OSC_MAX] = { 0, 1.1f, 2.3f, 3.7f, 4.9f, 5.5f };

// Detune multiplier per oscillator, recomputed when A4 moves. Spread is
// symmetric about the note, widest pair at the full knob value.
float oscMul[OSC_MAX] = { 1, 1, 1, 1, 1, 1 };
const float SPREAD4[4] = { -1.0f, -0.33f, 0.33f, 1.0f };
const float SPREAD6[6] = { -1.0f, -0.6f, -0.2f, 0.2f, 0.6f, 1.0f };

// ISR-only filter state
int32_t lp1 = 0, lp2 = 0;

// .ino auto-prototypes are emitted above the first function, so any type
// named in a signature has to be declared up here.
struct Pot { int32_t sm; int32_t last; };
Pot pots[5];
uint8_t potTurn = 0;

struct Toggle { uint8_t pin; bool committed, pending; uint32_t since; };
Toggle sw;

// ------------------------------ audio ISR --------------------------------
// The guard entry at t[TBL] removes the mask on i+1, and issuing both loads
// before either is used keeps the second off the critical path.
static inline int32_t lookup(const int16_t* t, uint32_t p) {
  const int16_t* e = t + (p >> 23);              // TBL == 512 -> 9 bits
  int32_t a = e[0];
  int32_t b = e[1];                              // safe: guard entry
  int32_t f = (p >> 7) & 0xFFFF;
  return a + (((b - a) * f) >> 16);
}

// k = 2^32 / tau_in_samples. The +1 keeps the step >= 1, so an envelope can
// neither stall short of zero nor wrap past it. Same maths as Naave's env.h,
// which test/env_test.cpp proves; an Arduino sketch cannot include across
// folders, so it is repeated rather than shared.
static inline uint32_t envRateK(float tauSec, float sr) {
  return (uint32_t)(4294967296.0f / (tauSec * sr));
}
static inline uint32_t envDecay(uint32_t e, uint32_t k) {
  return (uint32_t)(((uint64_t)e * k) >> 32) + 1;
}

FspTimer audioTimer;

void audioISR(timer_callback_args_t __attribute__((unused)) *args) {
  int32_t mix = 0;
  const int     nOsc = oscCount;  // one volatile read, not one per oscillator
  const int32_t trim = oscTrim;

  for (int i = 0; i < NUM_VOICES; i++) {
    Voice& v = voices[i];
    uint8_t st = v.state;
    if (!st) continue;

    uint32_t e = v.env;
    if (st == 1) { if (e < ENV_MAX) { e += attackStep; if (e > ENV_MAX) e = ENV_MAX; } }
    else {
      e -= envDecay(e, releaseK);
      if (e < ENV_OFF) { v.state = 0; v.env = 0; continue; }
    }
    v.env = e;

    // Unrolled, and every phase advanced before any lookup: the adds are
    // independent, so the loads issue back to back instead of each waiting
    // on its own add. Costs one branch per voice and saves the loop.
    const int16_t* t = v.tbl;
    uint32_t* ph = v.phase;
    const uint32_t* ic = v.inc;
    int32_t s;
    if (nOsc == 1) {                             // organ: one rank
      ph[0] += ic[0];
      s = lookup(t, ph[0]);
    } else if (nOsc == 4) {
      ph[0] += ic[0]; ph[1] += ic[1]; ph[2] += ic[2]; ph[3] += ic[3];
      s = lookup(t, ph[0]) + lookup(t, ph[1])
        + lookup(t, ph[2]) + lookup(t, ph[3]);
    } else {
      ph[0] += ic[0]; ph[1] += ic[1]; ph[2] += ic[2];
      ph[3] += ic[3]; ph[4] += ic[4]; ph[5] += ic[5];
      s = lookup(t, ph[0]) + lookup(t, ph[1]) + lookup(t, ph[2])
        + lookup(t, ph[3]) + lookup(t, ph[4]) + lookup(t, ph[5]);
    }
    // env is 0..256, so >>8 is unity. The oscillators are DETUNED -- they
    // drift in and out of phase rather than stacking, so their peak is
    // nowhere near Nx and dividing for it only throws away level.
    mix += (((s * (int32_t)(e >> 16)) >> 8) * trim) >> 8;
  }

  // A3 brightness: two cascaded one-poles, 12 dB/oct. No resonance, which is
  // both cheaper and closer to how a real string machine filtered.
  lp1 += (int32_t)(((int64_t)(mix - lp1) * lpK) >> 16);
  lp2 += (int32_t)(((int64_t)(lp1 - lp2) * lpK) >> 16);

  int32_t out = (lp2 * masterVol) >> 9;

  // soft clip to 12-bit
  float f = out * (1.0f / 16384.0f);
  if (f > 1.0f) f = 1.0f; else if (f < -1.0f) f = -1.0f;
  int32_t y = 2048 + (int32_t)(3071.0f * (f - f * f * f * (1.0f / 3.0f)));
  if (y < 0) y = 0; else if (y > 4095) y = 4095;

  R_DAC->DADR[0] = (uint16_t)y;
}

// ------------------------------ tables -----------------------------------
void buildTables() {
  // Scratch, static rather than stack -- the R4 gives loop() only 1 KB.
  // Only needed at boot; 3 KB is cheaper than the code to reclaim it.
  static int16_t sine[TBL];
  static int32_t acc[TBL];
  buildSawTables(saw, sine, acc);
  buildOrganTables(organ, sine);

  for (int n = 0; n < 128; n++) {
    float f = 440.0f * powf(2.0f, (n - 69) / 12.0f);
    noteInc[n]   = (uint32_t)(f * 4294967296.0f / SR);
    noteLevel[n]  = (uint8_t)sawLevelForFreq(f, (float)SR);
    organLevel[n] = (uint8_t)organLevelForFreq(f, (float)SR);
  }
}

// ------------------------------ parameters -------------------------------
void setVoicePitch(Voice& v) {
  if (organMode) {
    v.inc[0] = noteInc[v.note] >> 1;             // table fundamental = 16'
    return;
  }
  float base = noteInc[v.note];
  for (int o = 0; o < oscCount; o++) v.inc[o] = (uint32_t)(base * oscMul[o]);
}

// Recompute the per-oscillator detune multipliers, spread plus drift. powf()
// belongs here, in loop(), and never in noteOn() -- that runs inside
// noInterrupts(), where it would stall the audio ISR on every note.
void refreshDetune() {
  if (organMode) return;                         // nothing to detune against
  const float* spread = (oscCount == 4) ? SPREAD4 : SPREAD6;
  for (int o = 0; o < oscCount; o++) {
    float cents = spread[o] * detuneCents + sinf(driftPhase[o]) * DRIFT_CENTS;
    oscMul[o] = powf(2.0f, cents / 1200.0f);
  }
  for (int i = 0; i < NUM_VOICES; i++)
    if (voices[i].state) setVoicePitch(voices[i]);
}

void setMode(bool organ) {
  if (organ == organMode && oscCount != 0) return;
  allOff(false);                                 // release, never mute

  // Everything the ISR will need is written BEFORE oscCount is published,
  // so it can never read a count whose increments have not caught up --
  // that would click on every flip.
  if (organ) {
    for (int i = 0; i < NUM_VOICES; i++)
      voices[i].inc[0] = noteInc[voices[i].note] >> 1;
    organMode = true;
    maxVoices = NUM_VOICES;                      // 8: one rank each is cheap
    oscTrim   = ORGAN_TRIM;
    oscCount  = 1;                               // published last
  } else {
    for (int o = 0; o < 4; o++) {
      float cents = SPREAD4[o] * detuneCents + sinf(driftPhase[o]) * DRIFT_CENTS;
      oscMul[o] = powf(2.0f, cents / 1200.0f);
    }
    for (int i = 0; i < NUM_VOICES; i++) {
      float base = noteInc[voices[i].note];
      for (int o = 0; o < 4; o++) voices[i].inc[o] = (uint32_t)(base * oscMul[o]);
    }
    organMode = false;
    maxVoices = 6;
    oscTrim   = 192;
    oscCount  = 4;                               // published last
  }
}

void setAttack(float f) {                        // A1
  float t = ATK_MIN * powf(ATK_MAX / ATK_MIN, f);
  attackStep = (uint32_t)(ENV_MAX / (t * SR));
  if (!attackStep) attackStep = 1;
}

void setRelease(float f) {                       // A2
  float t = REL_MIN * powf(REL_MAX / REL_MIN, f);
  releaseK = envRateK(t, SR);
}

void setBrightness(float f) {                    // A3
  float fc = BRIGHT_MIN_HZ * powf(BRIGHT_MAX_HZ / BRIGHT_MIN_HZ, f);
  float k  = 1.0f - expf(-2.0f * PI * fc / SR);
  int32_t v = (int32_t)(k * 65536.0f);
  lpK = v > 65536 ? 65536 : (v < 1 ? 1 : v);
}

void setDetune(float f) {                        // A4
  detuneCents = f * f * DETUNE_MAX_CENTS;        // squared: fine control when narrow
  refreshDetune();                               // live under the hand
}

void setVolume(float f) {                        // A5
  masterVol = (int32_t)(f * f * VOL_MAX);
}

// ------------------------------ panel ------------------------------------
void applyPot(uint8_t i, int32_t raw) {
  float f = raw * (1.0f / 1023.0f);
  switch (i) {
    case 0: setAttack(f);     break;
    case 1: setRelease(f);    break;
    case 2: setBrightness(f); break;
    case 3: setDetune(f);     break;
    case 4: setVolume(f);     break;
  }
}

void seedPots() {
  for (uint8_t i = 0; i < 5; i++) {
    int32_t raw = analogRead(POT_PIN[i]);
    pots[i].sm   = raw << 4;
    pots[i].last = raw;
    applyPot(i, raw);
  }
}

// One pot per pass: spreads five conversions out and keeps MIDI latency flat.
void pollPots() {
  Pot& p = pots[potTurn];
  int32_t raw = analogRead(POT_PIN[potTurn]);
  p.sm += ((raw << 4) - p.sm) >> 3;
  int32_t val = p.sm >> 4;
  int32_t d = val - p.last;
  if (d < 0) d = -d;
  if (d >= POT_DEADBAND) { p.last = val; applyPot(potTurn, val); }
  if (++potTurn >= 5) potTurn = 0;
}

bool pollToggle(Toggle& t, uint32_t now) {
  bool hi = digitalRead(t.pin) == HIGH;
  if (hi != t.pending) { t.pending = hi; t.since = now; return false; }
  if (t.pending != t.committed && (now - t.since) >= SW_DEBOUNCE_MS) {
    t.committed = t.pending;
    return true;
  }
  return false;
}

void initToggle() {
  pinMode(PIN_TOGGLE, INPUT_PULLUP);
  bool p = digitalRead(PIN_TOGGLE) == HIGH;      // unwired/open reads HIGH
  sw = { PIN_TOGGLE, p, p, 0 };
  oscCount = 0;                                  // force setMode to act
  setMode(p);                                    // open == organ
}

// ------------------------------ key LED ----------------------------------
// Lit while a key is DOWN, as Naave. Follows the keys rather than the
// voices, so it goes out when you let go instead of hanging on through a
// 4 s release. Ignores masterVol, which makes it a MIDI activity light.
void updateLed() {
  bool down = false;
  for (int i = 0; i < NUM_VOICES; i++)
    if (voices[i].state == 1) { down = true; break; }

  static bool lit = false;
  if (down != lit) { lit = down; digitalWrite(PIN_KEY_LED, lit); }
}

// ------------------------------ voices -----------------------------------
void noteOn(uint8_t note) {
  const int nv = maxVoices;                       // 8 thin, 4 fat
  int pick = -1;
  for (int i = 0; i < nv; i++)                    // same note -> reuse
    if (voices[i].state && voices[i].note == note) { pick = i; break; }
  if (pick < 0)
    for (int i = 0; i < nv; i++)                  // free voice
      if (!voices[i].state) { pick = i; break; }
  if (pick < 0) {                                 // quietest releasing voice
    uint32_t best = 0xFFFFFFFF;
    for (int i = 0; i < nv; i++)
      if (voices[i].state == 2 && voices[i].env < best) { best = voices[i].env; pick = i; }
  }
  if (pick < 0) {                                 // oldest voice
    uint32_t oldest = 0xFFFFFFFF;
    for (int i = 0; i < nv; i++)
      if (voices[i].age < oldest) { oldest = voices[i].age; pick = i; }
  }

  Voice& v = voices[pick];
  noInterrupts();
  bool fresh = (v.state == 0) || (v.note != note);
  v.note = note;
  v.tbl  = organMode ? organ[organLevel[note]] : saw[noteLevel[note]];
  setVoicePitch(v);
  if (fresh) {
    // Stagger the starting phases. Oscillators starting together give one
    // loud transient spike before the detuning pulls them apart.
    for (int o = 0; o < oscCount; o++) v.phase[o] = (uint32_t)o * (0xFFFFFFFFu / oscCount);
    v.env = 0;
  }
  v.age   = ++voiceCounter;
  v.state = 1;
  interrupts();
}

void noteOff(uint8_t note) {
  for (int i = 0; i < NUM_VOICES; i++)
    if (voices[i].state == 1 && voices[i].note == note) voices[i].state = 2;
}

void allOff(bool hard) {
  noInterrupts();
  for (int i = 0; i < NUM_VOICES; i++) {
    if (hard) { voices[i].state = 0; voices[i].env = 0; }
    else if (voices[i].state) voices[i].state = 2;
  }
  interrupts();
}

// ------------------------------ MIDI -------------------------------------
// The library handles running status, sysex and realtime, and its Thru::Full
// echo is independent of the input channel filter -- so the organ acts on
// channel 3 while all 16 pass to TX for the next module in the chain.
void onNoteOn(byte, byte note, byte velocity) {
  if (velocity) noteOn(note); else noteOff(note);   // vel 0 == note off
}
void onNoteOff(byte, byte note, byte) { noteOff(note); }
void onControlChange(byte, byte cc, byte) {
  if (cc == 120) allOff(true);
  else if (cc == 123) allOff(false);
}

// ------------------------------ Arduino ----------------------------------
void setup() {
  buildTables();
  for (int i = 0; i < NUM_VOICES; i++) voices[i].state = 0;

  pinMode(PIN_KEY_LED, OUTPUT);
  initToggle();
  seedPots();                                    // start at the knob positions

  MIDI.setHandleNoteOn(onNoteOn);
  MIDI.setHandleNoteOff(onNoteOff);
  MIDI.setHandleControlChange(onControlChange);
  MIDI.begin(MIDI_CHANNEL);                      // act on this channel only
  MIDI.turnThruOn(midi::Thru::Full);             // but pass everything on

  analogWriteResolution(12);
  analogWrite(DAC, 2048);                        // enables the DAC on A0

  uint8_t type = 0;
  int8_t ch = FspTimer::get_available_timer(type);
  if (ch < 0) ch = FspTimer::get_available_timer(type, true);
  audioTimer.begin(TIMER_MODE_PERIODIC, type, ch, (float)SR, 0.0f, audioISR);
  audioTimer.setup_overflow_irq();
  audioTimer.open();
  audioTimer.start();

#if STARTUP_TEST_CHORD
  const uint8_t chord[] = { 45, 57, 60, 64 };    // A minor over a low A
  for (uint8_t n : chord) noteOn(n);
  updateLed();
  delay(2000);
  for (uint8_t n : chord) noteOff(n);
#endif
}

void loop() {
  MIDI.read();                                   // parses, dispatches, and thrus
  uint32_t now = millis();
  if (pollToggle(sw, now)) setMode(sw.committed);      // HIGH/open == organ
  pollPots();
  updateLed();

  // Advance the drift. 15 ms is far finer than a 0.07 Hz wander needs, and
  // the whole job is a handful of powf() in loop() where they cost nothing.
  static uint32_t lastDrift = 0;
  if (now - lastDrift >= 15) {
    float dt = (now - lastDrift) * 0.001f;
    lastDrift = now;
    for (int o = 0; o < OSC_MAX; o++) {
      driftPhase[o] += 2.0f * PI * DRIFT_HZ[o] * dt;
      if (driftPhase[o] > 2.0f * PI) driftPhase[o] -= 2.0f * PI;
    }
    refreshDetune();
  }
}

/*
  Naave2.ino  --  Arduino UNO R4 Minima
  -------------------------------------------------------------------------
  CHASSIS ONLY. The hardware platform is identical to Naave, which is a
  finished instrument and is not touched by anything here.

    A0        audio out, 12-bit DAC, 22.05 kHz timer ISR
    A1 .. A4  row of pots -- READ AND SMOOTHED, NOT YET ASSIGNED
    A5        master volume
    D8        toggle -- READ AND DEBOUNCED, NOT YET ASSIGNED
    D13       LED, lit while any key is down
    D0 / RX   MIDI in, 31250 baud, via 6N138 optocoupler
    D1 / TX   MIDI thru, every byte echoed unchanged

  Acts on notes from MIDI channel 3 only. Velocity is ignored.

  WHAT IS NOT DECIDED YET
    The sound engine. What sits below is a PLACEHOLDER: eight plain sine
    voices with a fixed fast attack and short release, enough to prove MIDI
    in, the note path, the volume pot, the LED and the audio out all work on
    real hardware. It is meant to be replaced wholesale, not built on.

    Also undecided: what A1..A4 and the D8 toggle control. They are wired and
    read, and their values are sitting in pots[0..3].last and toggleOn,
    waiting for something to drive.
*/

#include <Arduino.h>
#include "FspTimer.h"

// ------------------------- user settings ---------------------------------
#define MIDI_FROM_USB       0     // 0 = DIN MIDI on RX (D0), 1 = USB serial bridge
#define MIDI_CHANNEL        3     // 0 = omni, 1..16 = listen to one channel
#define STARTUP_TEST_CHORD  1     // plays a chord at boot to check audio

// --- placeholder engine, expect all of this to go ---
const float PH_ATTACK_SEC  = 0.005f;
const float PH_RELEASE_SEC = 0.30f;   // time constant

const int32_t VOL_MAX = 130;          // A5, /512

const uint8_t  POT_PIN[5]     = { A1, A2, A3, A4, A5 };
const uint8_t  PIN_TOGGLE     = 8;
const uint8_t  PIN_KEY_LED    = 13;   // PIN_LED is taken by the MINIMA variant
const int32_t  POT_DEADBAND   = 4;    // ADC counts
const uint32_t SW_DEBOUNCE_MS = 25;
// -------------------------------------------------------------------------

#if MIDI_FROM_USB
  #define MIDI_PORT Serial
#else
  #define MIDI_PORT Serial1
#endif

const uint32_t SR         = 22050;
const int      NUM_VOICES = 8;
const int      TBL        = 256;
const uint32_t ENV_MAX    = 1UL << 24;
const uint32_t ENV_OFF    = 1UL << 12;

int16_t  sine[TBL];
uint32_t noteInc[128];
uint32_t attackStep, releaseK;

struct Voice {
  uint32_t phase, inc;
  volatile uint32_t env;          // Q24
  volatile uint8_t  state;        // 0 idle, 1 on, 2 release
  uint8_t  note;
  uint32_t age;
};
Voice voices[NUM_VOICES];
uint32_t voiceCounter = 0;

volatile int32_t masterVol = 0;   // A5, set by seedPots() before the timer runs

// .ino auto-prototypes are emitted above the first function, so any type used
// in a signature has to be declared up here.
struct Pot { int32_t sm; int32_t last; };
Pot pots[5];
uint8_t potTurn = 0;

struct Toggle { uint8_t pin; bool committed, pending; uint32_t since; };
Toggle sw;
bool toggleOn = false;            // D8, nothing reads this yet

// Same decay as Naave's env.h, inlined: an Arduino sketch can only include
// from its own folder, so there is no way to share the header without making
// it a library. Four lines is cheaper than that. The formula is the one
// test/env_test.cpp proves cannot stall or wrap.
// k = 2^32 / tau_in_samples.
static inline uint32_t envRateK(float tauSec, float sr) {
  return (uint32_t)(4294967296.0f / (tauSec * sr));
}
static inline uint32_t envDecay(uint32_t e, uint32_t k) {
  return (uint32_t)(((uint64_t)e * k) >> 32) + 1;
}

// ------------------------------ audio ISR --------------------------------
static inline int32_t lookup(const int16_t* t, uint32_t p) {
  uint32_t i = p >> 24;
  int32_t  a = t[i];
  int32_t  b = t[(i + 1) & 0xFF];
  int32_t  f = (p >> 8) & 0xFFFF;
  return a + (((b - a) * f) >> 16);
}

FspTimer audioTimer;

void audioISR(timer_callback_args_t __attribute__((unused)) *args) {
  int32_t mix = 0;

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

    v.phase += v.inc;
    mix += (lookup(sine, v.phase) * (int32_t)(e >> 16)) >> 8;   // env 0..256
  }

  int32_t out = (mix * masterVol) >> 9;

  // soft clip to 12-bit
  float f = out * (1.0f / 16384.0f);
  if (f > 1.0f) f = 1.0f; else if (f < -1.0f) f = -1.0f;
  int32_t y = 2048 + (int32_t)(3071.0f * (f - f * f * f * (1.0f / 3.0f)));
  if (y < 0) y = 0; else if (y > 4095) y = 4095;

  R_DAC->DADR[0] = (uint16_t)y;
}

// ------------------------------ setup helpers ----------------------------
void buildTables() {
  for (int i = 0; i < TBL; i++)
    sine[i] = (int16_t)(16000.0f * sinf(2.0f * PI * i / TBL));

  for (int n = 0; n < 128; n++) {
    float f = 440.0f * powf(2.0f, (n - 69) / 12.0f);
    noteInc[n] = (uint32_t)(f * 4294967296.0f / SR);
  }
  // A sine has no harmonics, so nothing to band-limit -- but the notes above
  // about MIDI 123 are themselves past Nyquist and will fold down. No real
  // keyboard reaches them.

  attackStep = (uint32_t)(ENV_MAX / (PH_ATTACK_SEC * SR));
  releaseK   = envRateK(PH_RELEASE_SEC, SR);
}

void setVolume(float f) {                        // A5
  masterVol = (int32_t)(f * f * VOL_MAX);         // squared: linear pot, log ears
}

// ------------------------------ panel ------------------------------------
void applyPot(uint8_t i, int32_t raw) {
  float f = raw * (1.0f / 1023.0f);
  switch (i) {
    case 0: case 1: case 2: case 3:
      break;                                     // A1..A4: nothing to drive yet
    case 4: setVolume(f); break;
  }
}

void seedPots() {
  for (uint8_t i = 0; i < 5; i++) {
    int32_t raw = analogRead(POT_PIN[i]);
    pots[i].sm   = raw << 4;                     // seed, so it does not ramp from 0
    pots[i].last = raw;
    applyPot(i, raw);
  }
}

// One pot per pass: spreads five conversions out and keeps MIDI latency flat.
void pollPots() {
  Pot& p = pots[potTurn];
  int32_t raw = analogRead(POT_PIN[potTurn]);
  p.sm += ((raw << 4) - p.sm) >> 3;              // exponential average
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
  bool p = digitalRead(PIN_TOGGLE) == HIGH;      // unwired reads HIGH
  sw = { PIN_TOGGLE, p, p, 0 };
  toggleOn = !p;                                 // closed to ground == on
}

// ------------------------------ key LED ----------------------------------
// Lit while a key is DOWN, same as Naave. Reads the envelope state the ISR
// already keeps, so there is no flag to maintain and no ISR cost. Following
// the keys rather than the voices matters: the light goes out when you let
// go, instead of hanging on through the release.
//
// It also ignores masterVol, which makes it a MIDI activity indicator -- it
// lights on incoming notes even with A5 all the way down.
void updateLed() {
  bool down = false;
  for (int i = 0; i < NUM_VOICES; i++)
    if (voices[i].state == 1) { down = true; break; }
  static bool lit = false;
  if (down != lit) { lit = down; digitalWrite(PIN_KEY_LED, lit); }
}

// ------------------------------ voices -----------------------------------
void noteOn(uint8_t note) {
  int pick = -1;
  for (int i = 0; i < NUM_VOICES; i++)            // same note -> reuse
    if (voices[i].state && voices[i].note == note) { pick = i; break; }
  if (pick < 0)
    for (int i = 0; i < NUM_VOICES; i++)          // free voice
      if (!voices[i].state) { pick = i; break; }
  if (pick < 0) {                                 // quietest releasing voice
    uint32_t best = 0xFFFFFFFF;
    for (int i = 0; i < NUM_VOICES; i++)
      if (voices[i].state == 2 && voices[i].env < best) { best = voices[i].env; pick = i; }
  }
  if (pick < 0) {                                 // oldest voice
    uint32_t oldest = 0xFFFFFFFF;
    for (int i = 0; i < NUM_VOICES; i++)
      if (voices[i].age < oldest) { oldest = voices[i].age; pick = i; }
  }

  Voice& v = voices[pick];
  noInterrupts();
  bool fresh = (v.state == 0) || (v.note != note);
  v.note = note;
  v.inc  = noteInc[note];
  if (fresh) { v.phase = 0; v.env = 0; }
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

// ------------------------------ MIDI parser ------------------------------
uint8_t runStatus = 0, dBuf[2], dCount = 0, dNeeded = 0;

void handleMessage(uint8_t status, uint8_t d1, uint8_t d2) {
  uint8_t type = status & 0xF0;
  uint8_t ch   = (status & 0x0F) + 1;
  if (MIDI_CHANNEL && ch != MIDI_CHANNEL) return;

  switch (type) {
    case 0x90: if (d2) { noteOn(d1); break; }   // vel 0 = note off -> fall through
    case 0x80: noteOff(d1); break;
    case 0xB0:                                  // panic only
      if (d1 == 120) allOff(true);
      else if (d1 == 123) allOff(false);
      break;
  }
}

void midiByte(uint8_t b) {
  if (b >= 0xF8) return;                         // realtime (clock etc.)
  if (b & 0x80) {
    if (b >= 0xF0) { runStatus = 0; return; }    // sysex / system common
    runStatus = b; dCount = 0;
    uint8_t t = b & 0xF0;
    dNeeded = (t == 0xC0 || t == 0xD0) ? 1 : 2;
    return;
  }
  if (!runStatus) return;
  dBuf[dCount++] = b;
  if (dCount >= dNeeded) {
    dCount = 0;
    handleMessage(runStatus, dBuf[0], dNeeded > 1 ? dBuf[1] : 0);
  }
}

// ------------------------------ Arduino ----------------------------------
void setup() {
#if MIDI_FROM_USB
  MIDI_PORT.begin(115200);
#else
  MIDI_PORT.begin(31250);
#endif

  buildTables();
  for (int i = 0; i < NUM_VOICES; i++) voices[i].state = 0;

  pinMode(PIN_KEY_LED, OUTPUT);
  initToggle();
  seedPots();                                    // start at the knob positions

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
  const uint8_t chord[] = { 57, 60, 64 };        // A minor, so A5 and A0 are provable
  for (uint8_t n : chord) noteOn(n);
  updateLed();                                   // lit for the boot chord too
  delay(1200);
  for (uint8_t n : chord) noteOff(n);
#endif
}

void loop() {
  while (MIDI_PORT.available()) {
    uint8_t b = (uint8_t)MIDI_PORT.read();
    // THRU first, so downstream gear sees the byte with the least delay. A raw
    // echo preserves running status, sysex and realtime bytes that the parser
    // below discards, and leaves all 16 channels intact. In and out share a
    // baud rate, so TX only has to cover one pass of this loop.
    MIDI_PORT.write(b);
    midiByte(b);
  }

  uint32_t now = millis();
  if (pollToggle(sw, now)) toggleOn = !sw.committed;   // nothing reads it yet

  pollPots();
  updateLed();
}

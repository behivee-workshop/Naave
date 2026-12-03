/*
  Naave.ino  --  two-layer MIDI pipe organ for Arduino UNO R4 Minima
  -------------------------------------------------------------------------
  - Audio out : A0 (12-bit DAC), 22.05 kHz, 8-voice polyphony
  - Sound     : two layers per note, each with its own envelope --
                  ORGAN: full stop list 16'..1', fast pipe attack
                  PAD  : dark 16'+8' swell, multi-second rise underneath
                The two ranks are detuned, so the pad beats slowly against
                the organ as it comes up. Pad off == plain organ, no beating.
                No reverb -- dry mono out, meant to feed external pedals.
  - MIDI in   : DIN MIDI on D0/RX (Serial1, 31250 baud) via 6N138 optocoupler
                or USB serial (set MIDI_FROM_USB 1 and use a serial-MIDI
                bridge such as Hairless MIDI on the computer)

  MIDI implementation (organ style: velocity is ignored on purpose)
    Note On/Off                       notes are all it listens to
    CC120 / CC123 All sound/notes off panic, for stuck notes while testing

  FRONT PANEL -- see PANEL_WIRED below
    A1  ENVELOPE    attack + release together, snap .. swell
    A2  BRIGHTNESS  lowpass on the organ layer, dark .. bright
    A3  TREMULANT   amplitude LFO on the organ layer, off .. deep
    A4  CELESTE     organ/pad detune, still .. wide (silent with pad off)
    A5  VOLUME      clean master for the whole instrument
    D2  PAD         toggle: swell layer on/off     (open = HIGH = on)
    D3  DRIVE       toggle: push the soft clipper  (open = HIGH = off)

  Both toggles are wired so an unconnected pin gives the designed sound:
  pad on, drive off. Listens on MIDI channel 3 (MIDI_CHANNEL, 0 = omni).
*/

#include <Arduino.h>
#include "FspTimer.h"
#include "env.h"

// ------------------------- user settings ---------------------------------
#define MIDI_FROM_USB       0     // 0 = DIN MIDI on RX (D0), 1 = USB serial bridge
#define MIDI_CHANNEL        3     // 0 = omni, 1..16 = listen to one channel
#define STARTUP_TEST_CHORD  1     // plays a chord at boot to check audio

// 0 until the pots are physically on A1..A5. A floating analog pin reads
// drifting noise, which would wander the sound on its own; with this at 0 the
// pots are never read and the DEF_* values below are the whole patch. The two
// toggles are safe either way -- INPUT_PULLUP makes an unwired pin read HIGH.
#define PANEL_WIRED         0

// --- where the sketch sits with no panel attached ---
const float DEF_ATTACK_SEC   = 0.12f;
const float DEF_RELEASE_SEC  = 0.75f;   // time constant
const float DEF_CELESTE_CENTS= 4.0f;
const int32_t DEF_VOLUME      = 99;     // /512

// --- A1 sweep: attack and release move together, both exponential ---
const float A1_ATK_MIN = 0.005f, A1_ATK_MAX = 2.0f;   // seconds
const float A1_REL_MIN = 0.10f,  A1_REL_MAX = 5.0f;   // time constant, seconds
// ponytail: A1_REL_MAX 5 s means a voice is held ~41 s before it frees, so the
// top of the sweep starves 8-voice polyphony. Trim this one number by ear.

// --- A2 sweep: one-pole lowpass on the organ bus ---
const float A2_FC_MIN = 300.0f, A2_FC_MAX = 20000.0f; // Hz; max is past Nyquist == open

// --- A3: tremulant ---
const float   TREM_HZ        = 5.5f;
const int32_t TREM_MAX_DEPTH = 45000;   // /65536, so ~69% at full travel

// --- A4: detune at full travel ---
const float CELESTE_MAX_CENTS = 12.0f;

// --- A5: master ---
const int32_t VOL_MAX = 130;            // /512

// --- D3: drive ---
const float DRIVE_PREGAIN = 3.2f;       // extra signal pushed into the clipper
const float DRIVE_MAKEUP  = 0.55f;      // pulled back after, so it is tone not level

// --- pad layer, code constants (the panel only switches it on and off) ---
const float PAD_ATTACK_SEC  = 3.0f;    // the swell
const float PAD_RELEASE_SEC = 1.5f;    // time constant, outlives the organ tail
const float PAD_LEVEL       = 0.8f;    // relative to the organ layer

// Stop levels (harmonic numbers relative to the 16' sub-octave)
//                           16'   8'   5 1/3'  4'   2 2/3'  2'   1 3/5' 1 1/3'  1'
const uint8_t H_NUM[]     = { 1,    2,    3,     4,    6,     8,    10,    12,    16 };
const float   ORGAN_AMP[] = { 0.75, 1.00, 0.12,  0.60, 0.22,  0.35, 0.08,  0.12,  0.15 };
// Pad is fundamental-heavy with no mixture: it should be felt, not heard.
const float   PAD_AMP[]   = { 1.00, 0.70, 0.05,  0.18, 0.04,  0.05, 0.00,  0.00,  0.00 };
const int     NUM_H       = sizeof(H_NUM);

const uint8_t  POT_PIN[5]   = { A1, A2, A3, A4, A5 };
const uint8_t  PIN_SW_PAD   = 2;
const uint8_t  PIN_SW_DRIVE = 3;
const int32_t  POT_DEADBAND = 4;        // ADC counts; below this, ignore movement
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

int16_t  tables[2][3][TBL];       // [layer][anti-alias limit]: 16 / 8 / 4 harmonics
uint32_t noteInc1[128], noteInc2[128];   // the two detuned ranks, precomputed
uint8_t  noteTbl[128];
uint32_t attackStep, padAttackStep;
uint32_t padReleaseK;

struct Voice {
  uint32_t phase1, phase2;        // 1 = organ rank, 2 = pad rank (detuned)
  uint32_t inc1, inc2;
  volatile uint32_t envA, envB;   // Q24: organ, pad
  volatile uint8_t  state;        // 0 idle, 1 on, 2 release
  volatile bool     padHeld;      // pad layer sustains only while this is set
  const int16_t* tblA;
  const int16_t* tblB;
  uint8_t  note;
  uint32_t age;
};
Voice voices[NUM_VOICES];
uint32_t voiceCounter = 0;

// --- live parameters, written from loop(), read by the ISR ---------------
// Each is a single aligned 32-bit word, so the writes are atomic on this core
// and need no interrupt guard.
volatile uint32_t releaseK  = 0;
volatile int32_t  lpK       = 65536;    // 65536 == filter wide open
volatile int32_t  tremDepth = 0;
volatile int32_t  masterVol = DEF_VOLUME;
volatile float    clipIn    = 1.0f / 16384.0f;
volatile float    clipOut   = 3071.0f;
float clipInTarget = 1.0f / 16384.0f, clipOutTarget = 3071.0f;

bool padOn = true;

struct Pot { int32_t sm; int32_t last; };
Pot pots[5];
uint8_t potTurn = 0;

struct Toggle { uint8_t pin; bool committed, pending; uint32_t since; };
Toggle swPad, swDrive;

// ISR-only state
int32_t  lpState  = 0;
uint32_t lfoPhase = 0;
const uint32_t LFO_INC = (uint32_t)(TREM_HZ * 4294967296.0f / SR);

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
  int32_t mixA = 0, mixB = 0;

  for (int i = 0; i < NUM_VOICES; i++) {
    Voice& v = voices[i];
    uint8_t st = v.state;
    if (!st) continue;

    uint32_t a = v.envA, b = v.envB;

    // organ layer follows the key
    if (st == 1) { if (a < ENV_MAX) { a += attackStep; if (a > ENV_MAX) a = ENV_MAX; } }
    else if (a)  { a -= envDecay(a, releaseK); if (a < ENV_OFF) a = 0; }

    // pad layer follows the key AND the panel switch
    if (st == 1 && v.padHeld) { if (b < ENV_MAX) { b += padAttackStep; if (b > ENV_MAX) b = ENV_MAX; } }
    else if (b) { b -= envDecay(b, padReleaseK); if (b < ENV_OFF) b = 0; }

    if (st == 2 && !a && !b) { v.state = 0; v.envA = v.envB = 0; continue; }
    v.envA = a; v.envB = b;

    v.phase1 += v.inc1;
    v.phase2 += v.inc2;
    if (a) mixA += (lookup(v.tblA, v.phase1) * (int32_t)(a >> 16)) >> 8;  // env 0..256
    if (b) mixB += (lookup(v.tblB, v.phase2) * (int32_t)(b >> 16)) >> 8;
  }

  // --- A3 tremulant: organ layer only ---
  lfoPhase += LFO_INC;
  int32_t tri = (int32_t)(lfoPhase >> 15);              // 0..131071
  if (tri > 65535) tri = 131071 - tri;                  // fold to a triangle
  int32_t trem = 65536 - (int32_t)(((int64_t)tremDepth * tri) >> 16);
  mixA = (int32_t)(((int64_t)mixA * trem) >> 16);

  // --- A2 brightness: organ layer only ---
  lpState += (int32_t)(((int64_t)(mixA - lpState) * lpK) >> 16);

  // --- A5 master, then the clipper (D3 sets how hard it is driven) ---
  int32_t out = ((lpState + mixB) * masterVol) >> 9;

  float f = out * clipIn;
  if (f > 1.0f) f = 1.0f; else if (f < -1.0f) f = -1.0f;
  int32_t y = 2048 + (int32_t)(clipOut * (f - f * f * f * (1.0f / 3.0f)));
  if (y < 0) y = 0; else if (y > 4095) y = 4095;

  R_DAC->DADR[0] = (uint16_t)y;
}

// ------------------------------ setup helpers ----------------------------
void buildTables() {
  const int    maxN[3]  = { 16, 8, 4 };         // harmonics allowed per table
  const float* amp[2]   = { ORGAN_AMP, PAD_AMP };
  const float  scale[2] = { 16000.0f, 16000.0f * PAD_LEVEL };

  for (int r = 0; r < 2; r++)
    for (int t = 0; t < 3; t++) {
      float tmp[TBL];
      float peak = 0;
      for (int i = 0; i < TBL; i++) {
        float ph = 2.0f * PI * i / TBL;
        float s = 0;
        for (int h = 0; h < NUM_H; h++)
          if (H_NUM[h] <= maxN[t]) s += amp[r][h] * sinf(ph * H_NUM[h]);
        tmp[i] = s;
        if (fabsf(s) > peak) peak = fabsf(s);
      }
      if (peak < 1e-6f) peak = 1.0f;             // an all-zero registration
      for (int i = 0; i < TBL; i++)
        tables[r][t][i] = (int16_t)(tmp[i] / peak * scale[r]);
    }

  for (int n = 0; n < 128; n++) {
    float f    = 440.0f * powf(2.0f, (n - 69) / 12.0f);
    float fsub = f * 0.5f;                       // table fundamental = 16' pitch
    noteInc1[n] = (uint32_t)(fsub * 4294967296.0f / SR);
    float nyq  = SR * 0.45f;
    if      (fsub * 16 < nyq) noteTbl[n] = 0;
    else if (fsub * 8  < nyq) noteTbl[n] = 1;
    else                      noteTbl[n] = 2;
  }

  padAttackStep = (uint32_t)(ENV_MAX / (PAD_ATTACK_SEC * SR));
  padReleaseK   = envRateK(PAD_RELEASE_SEC, SR);
}

// ------------------------------ parameters -------------------------------
void setEnvelope(float f) {                      // A1
  float atk = A1_ATK_MIN * powf(A1_ATK_MAX / A1_ATK_MIN, f);
  float rel = A1_REL_MIN * powf(A1_REL_MAX / A1_REL_MIN, f);
  attackStep = (uint32_t)(ENV_MAX / (atk * SR));
  releaseK   = envRateK(rel, SR);
}

void setBrightness(float f) {                    // A2
  float fc = A2_FC_MIN * powf(A2_FC_MAX / A2_FC_MIN, f);
  float k  = 1.0f - expf(-2.0f * PI * fc / SR);
  int32_t v = (int32_t)(k * 65536.0f);
  lpK = v > 65536 ? 65536 : (v < 1 ? 1 : v);
}

void setTremulant(float f) {                     // A3
  tremDepth = (int32_t)(f * f * TREM_MAX_DEPTH);  // squared: gentle at the bottom
}

void setCelesteCents(float cents) {              // A4
  float mul = powf(2.0f, cents / 1200.0f);
  for (int n = 0; n < 128; n++) noteInc2[n] = (uint32_t)(noteInc1[n] * mul);
  // Move what is already sounding, so the knob is live under the hand.
  // Aligned 32-bit writes, atomic on this core -- no interrupt guard.
  for (int i = 0; i < NUM_VOICES; i++)
    if (voices[i].state) voices[i].inc2 = noteInc2[voices[i].note];
}

void setVolume(float f) {                        // A5
  masterVol = (int32_t)(f * f * VOL_MAX);         // squared: linear pot, log ears
}

void setPad(bool on) {                           // D2
  padOn = on;
  // Clearing padHeld lets the pad RELEASE under notes already held, instead of
  // muting it -- a hard cut of a loud pad is a step into the DAC, i.e. a click.
  if (!on) for (int i = 0; i < NUM_VOICES; i++) voices[i].padHeld = false;
}

void setDrive(bool on) {                         // D3
  clipInTarget  = (on ? DRIVE_PREGAIN : 1.0f) / 16384.0f;
  clipOutTarget = 3071.0f * (on ? DRIVE_MAKEUP : 1.0f);
}

void applyDefaults() {
  attackStep = (uint32_t)(ENV_MAX / (DEF_ATTACK_SEC * SR));
  releaseK   = envRateK(DEF_RELEASE_SEC, SR);
  lpK        = 65536;                            // wide open
  tremDepth  = 0;
  masterVol  = DEF_VOLUME;
  setCelesteCents(DEF_CELESTE_CENTS);
  setDrive(false);
  clipIn = clipInTarget; clipOut = clipOutTarget;
}

// ------------------------------ panel ------------------------------------
void applyPot(uint8_t i, int32_t raw) {
  float f = raw * (1.0f / 1023.0f);
  switch (i) {
    case 0: setEnvelope(f);   break;
    case 1: setBrightness(f); break;
    case 2: setTremulant(f);  break;
    case 3: setCelesteCents(f * CELESTE_MAX_CENTS); break;
    case 4: setVolume(f);     break;
  }
}

void seedPots() {
  for (uint8_t i = 0; i < 5; i++) {
    int32_t raw = analogRead(POT_PIN[i]);
    pots[i].sm = raw << 4;                       // seed, so it does not ramp from 0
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

void initToggles() {
  pinMode(PIN_SW_PAD, INPUT_PULLUP);
  pinMode(PIN_SW_DRIVE, INPUT_PULLUP);
  bool p = digitalRead(PIN_SW_PAD) == HIGH;      // HIGH (open) = pad on
  bool d = digitalRead(PIN_SW_DRIVE) == HIGH;    // HIGH (open) = drive off
  swPad   = { PIN_SW_PAD,   p, p, 0 };
  swDrive = { PIN_SW_DRIVE, d, d, 0 };
  setPad(p);
  setDrive(!d);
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
      // envA+envB: the pad outlives the organ, so judging on envA alone
      // would steal the voice carrying the loudest remaining swell
      if (voices[i].state == 2) {
        uint32_t loud = voices[i].envA + voices[i].envB;
        if (loud < best) { best = loud; pick = i; }
      }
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
  v.tblA = tables[0][noteTbl[note]];
  v.tblB = tables[1][noteTbl[note]];
  v.inc1 = noteInc1[note];
  v.inc2 = noteInc2[note];
  // Not fresh == repeating a note that is still sounding: leave both
  // envelopes where they are so a legato repeat doesn't restart the swell.
  if (fresh) { v.phase1 = 0; v.phase2 = 0x40000000; v.envA = 0; v.envB = 0; }
  v.padHeld = padOn;
  v.age = ++voiceCounter;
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
    if (hard) { voices[i].state = 0; voices[i].envA = voices[i].envB = 0; }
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
  for (int i = 0; i < NUM_VOICES; i++) {
    voices[i].state = 0;
    voices[i].tblA  = tables[0][0];
    voices[i].tblB  = tables[1][0];
  }

  applyDefaults();
  initToggles();
#if PANEL_WIRED
  seedPots();                                    // start at the knob positions
#endif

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
  const uint8_t chord[] = { 33, 45, 57, 60, 64 };   // low A pedal + A minor
  for (uint8_t n : chord) noteOn(n);
  delay((unsigned long)(PAD_ATTACK_SEC * 1000) + 2000);  // hear the swell peak
  for (uint8_t n : chord) noteOff(n);
#endif
}

void loop() {
  while (MIDI_PORT.available()) midiByte((uint8_t)MIDI_PORT.read());

  uint32_t now = millis();

  if (pollToggle(swPad, now))   setPad(swPad.committed);       // HIGH = on
  if (pollToggle(swDrive, now)) setDrive(!swDrive.committed);  // HIGH = off

#if PANEL_WIRED
  pollPots();
#endif

  // Ease the clipper between clean and driven. Stepping it in one sample is a
  // discontinuity on the output; ~8 ms of glide is inaudible and click-free.
  static uint32_t lastGlide = 0;
  if (now != lastGlide) {
    lastGlide = now;
    clipIn  += (clipInTarget  - clipIn)  * 0.12f;
    clipOut += (clipOutTarget - clipOut) * 0.12f;
  }
}

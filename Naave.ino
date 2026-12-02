/*
  ZimmerOrgan_R4.ino  --  "Cathedral" MIDI pipe organ for Arduino UNO R4 Minima
  -------------------------------------------------------------------------
  - Audio out : A0 (12-bit DAC), 22.05 kHz, 8-voice polyphony
  - Sound     : two layers per note, each with its own envelope --
                  ORGAN: full stop list 16'..1', fast pipe attack
                  PAD  : dark 16'+8' swell, multi-second rise underneath
                The two ranks are detuned CELESTE_CENTS apart, so the pad
                beats slowly against the organ as it comes up. No reverb --
                dry mono out, meant to feed external stereo pedals
  - MIDI in   : DIN MIDI on D0/RX (Serial1, 31250 baud) via 6N138 optocoupler
                or USB serial (set MIDI_FROM_USB 1 and use a serial-MIDI bridge
                such as Hairless MIDI on the computer)

  MIDI implementation (organ style: velocity is ignored on purpose)
    Note On/Off                       notes are all it listens to
    CC120 / CC123 All sound/notes off panic, for stuck notes while testing

  No volume, expression, sustain or bend: level is fixed at MASTER_GAIN.
  Front-panel pots go on A1..A5 later (A0 is the DAC output).

  Listens on MIDI channel 3 only (change MIDI_CHANNEL below; 0 = all channels)
*/

#include <Arduino.h>
#include "FspTimer.h"

// ------------------------- user settings ---------------------------------
#define MIDI_FROM_USB       0     // 0 = DIN MIDI on RX (D0), 1 = USB serial bridge
#define MIDI_CHANNEL        3     // 0 = omni, 1..16 = listen to one channel
#define STARTUP_TEST_CHORD  1     // plays a short chord at boot to check audio

// --- organ layer (on top): a pipe speaking ---
const float ATTACK_SEC        = 0.12f;  // organ "breath" in
const int   RELEASE_SHIFT     = 14;     // time constant: 14 ~ 0.75 s, 15 ~ 1.5 s

// --- pad layer (underneath): the swell ---
const float PAD_ATTACK_SEC    = 3.0f;   // the whole point. 2..5 s is the range
// 15 ~ 1.5 s constant, so the swell outlives the organ tail by a good margin
// but still frees its voice in ~12 s. 16 doubles both: lusher, but 8 voices
// run dry fast and every new note then steals one.
const int   PAD_RELEASE_SHIFT = 15;
const float PAD_LEVEL         = 0.8f;   // relative to the organ layer

const float CELESTE_CENTS = 4.0f;   // organ/pad detune -> slow beating

// Fixed output level, /512. 99 == the old CC7=100 with the swell pedal wide
// open. Big chords clip the soft limiter here; drop toward 48 for clean
// 8-voice headroom, raise for more grit. This is the future A1 pot.
const int32_t MASTER_GAIN = 99;

// Stop levels (harmonic numbers relative to the 16' sub-octave)
//                           16'   8'   5 1/3'  4'   2 2/3'  2'   1 3/5' 1 1/3'  1'
const uint8_t H_NUM[]     = { 1,    2,    3,     4,    6,     8,    10,    12,    16 };
const float   ORGAN_AMP[] = { 0.75, 1.00, 0.12,  0.60, 0.22,  0.35, 0.08,  0.12,  0.15 };
// Pad is fundamental-heavy with no mixture: it should be felt, not heard.
const float   PAD_AMP[]   = { 1.00, 0.70, 0.05,  0.18, 0.04,  0.05, 0.00,  0.00,  0.00 };
const int     NUM_H       = sizeof(H_NUM);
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

struct Voice {
  uint32_t phase1, phase2;        // 1 = organ rank, 2 = pad rank (detuned)
  uint32_t inc1, inc2;
  volatile uint32_t envA, envB;   // Q24: organ, pad
  volatile uint8_t  state;        // 0 idle, 1 on, 2 release
  const int16_t* tblA;
  const int16_t* tblB;
  uint8_t  note;
  uint32_t age;
};
Voice voices[NUM_VOICES];
uint32_t voiceCounter = 0;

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

    uint32_t a = v.envA, b = v.envB;
    if (st == 1) {
      if (a < ENV_MAX) { a += attackStep;    if (a > ENV_MAX) a = ENV_MAX; }
      if (b < ENV_MAX) { b += padAttackStep; if (b > ENV_MAX) b = ENV_MAX; }
    } else {
      // (x >> SHIFT) + 1 <= x for every x >= 1, so neither can wrap below 0
      if (a) { a -= (a >> RELEASE_SHIFT)     + 1; if (a < ENV_OFF) a = 0; }
      if (b) { b -= (b >> PAD_RELEASE_SHIFT) + 1; if (b < ENV_OFF) b = 0; }
      if (!a && !b) { v.state = 0; v.envA = v.envB = 0; continue; }
    }
    v.envA = a; v.envB = b;

    v.phase1 += v.inc1;
    v.phase2 += v.inc2;
    mix += (lookup(v.tblA, v.phase1) * (int32_t)(a >> 16)) >> 8;    // env 0..256
    mix += (lookup(v.tblB, v.phase2) * (int32_t)(b >> 16)) >> 8;
  }

  int32_t out = (mix * MASTER_GAIN) >> 9;

  // soft clip to 12-bit
  float f = out * (1.0f / 16384.0f);
  if (f > 1.0f) f = 1.0f; else if (f < -1.0f) f = -1.0f;
  int32_t y = 2048 + (int32_t)(3071.0f * (f - f * f * f * (1.0f / 3.0f)));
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

  const float celesteMul = powf(2.0f, CELESTE_CENTS / 1200.0f);

  for (int n = 0; n < 128; n++) {
    float f    = 440.0f * powf(2.0f, (n - 69) / 12.0f);
    float fsub = f * 0.5f;                       // table fundamental = 16' pitch
    noteInc1[n] = (uint32_t)(fsub * 4294967296.0f / SR);
    noteInc2[n] = (uint32_t)(fsub * celesteMul * 4294967296.0f / SR);
    float nyq  = SR * 0.45f;
    if      (fsub * 16 < nyq) noteTbl[n] = 0;
    else if (fsub * 8  < nyq) noteTbl[n] = 1;
    else                      noteTbl[n] = 2;
  }

  attackStep    = (uint32_t)(ENV_MAX / (ATTACK_SEC * SR));
  padAttackStep = (uint32_t)(ENV_MAX / (PAD_ATTACK_SEC * SR));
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
}

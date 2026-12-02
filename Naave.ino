/*
  ZimmerOrgan_R4.ino  --  "Cathedral" MIDI pipe organ for Arduino UNO R4 Minima
  -------------------------------------------------------------------------
  - Audio out : A0 (12-bit DAC), 22.05 kHz, 8-voice polyphony
  - Sound     : additive pipe-organ stops 16' + 8' + 5 1/3' + 4' + 2 2/3' + 2'
                + mixture, two slightly detuned ranks per note (celeste
                beating), slow swell attack, long release, built-in reverb
  - MIDI in   : DIN MIDI on D0/RX (Serial1, 31250 baud) via 6N138 optocoupler
                or USB serial (set MIDI_FROM_USB 1 and use a serial-MIDI bridge
                such as Hairless MIDI on the computer)

  MIDI implementation (organ style: velocity is ignored on purpose)
    Note On/Off, Pitch Bend (+/-2 semitones)
    CC1  Mod wheel  -> reverb amount
    CC7  Volume
    CC11 Expression (swell pedal)
    CC64 Sustain
    CC91 Reverb amount
    CC120/123 All sound/notes off

  Listens on MIDI channel 3 only (change MIDI_CHANNEL below; 0 = all channels)
*/

#include <Arduino.h>
#include "FspTimer.h"

// ------------------------- user settings ---------------------------------
#define MIDI_FROM_USB       0     // 0 = DIN MIDI on RX (D0), 1 = USB serial bridge
#define MIDI_CHANNEL        3     // 0 = omni, 1..16 = listen to one channel
#define STARTUP_TEST_CHORD  1     // plays a short chord at boot to check audio

const float ATTACK_SEC    = 0.12f;  // organ "breath" in
const int   RELEASE_SHIFT = 14;     // time constant: 14 ~ 0.75 s, 15 ~ 1.5 s (audible tail ~8x that)
const float CELESTE_CENTS = 4.0f;   // detune of 2nd rank -> slow beating
const float BEND_RANGE    = 2.0f;   // semitones

// Stop levels (harmonic numbers relative to the 16' sub-octave)
//                        16'   8'   5 1/3'  4'   2 2/3'  2'   1 3/5' 1 1/3'  1'
const uint8_t  H_NUM[] = { 1,    2,    3,     4,    6,     8,    10,    12,    16 };
const float    H_AMP[] = { 0.75, 1.00, 0.12,  0.60, 0.22,  0.35, 0.08,  0.12,  0.15 };
const int      NUM_H   = sizeof(H_NUM);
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

int16_t  tables[3][TBL];          // full / reduced / bright-limited (anti-alias)
uint32_t noteInc[128];
uint8_t  noteTbl[128];
uint32_t attackStep;
float    celesteMul;              // 2^(cents/1200), precomputed: powf is far too slow per note/bend

struct Voice {
  uint32_t phase1, phase2;
  uint32_t inc1, inc2;
  volatile uint32_t env;          // Q24
  volatile uint8_t  state;        // 0 idle, 1 on, 2 release
  const int16_t* tbl;
  uint8_t  note;
  bool     held, sustained;
  uint32_t age;
};
Voice voices[NUM_VOICES];
uint32_t voiceCounter = 0;

volatile int32_t masterVol  = 100;   // CC7
volatile int32_t expression = 127;   // CC11
volatile int32_t reverbMix  = 70;    // CC91 / CC1
bool  sustainOn = false;
float bendFactor = 1.0f;

// ------------------------------ reverb -----------------------------------
struct Comb {
  int16_t* buf; uint16_t len, idx; int32_t filt;
};
struct Allpass {
  int16_t* buf; uint16_t len, idx;
};
static int16_t cb1[1999], cb2[2377], cb3[2713], ab1[347], ab2[211];
Comb    combs[3] = { {cb1, 1999, 0, 0}, {cb2, 2377, 0, 0}, {cb3, 2713, 0, 0} };
Allpass aps[2]   = { {ab1, 347, 0}, {ab2, 211, 0} };
const int32_t COMB_FB   = 218;   // /256  -> ~0.85, long cathedral tail
const int32_t COMB_DAMP = 80;    // /256  lower = darker tail

static inline int16_t clip16(int32_t x) {
  return x > 32767 ? 32767 : (x < -32768 ? -32768 : (int16_t)x);
}

static inline int32_t combTick(Comb& c, int32_t in) {
  int32_t y = c.buf[c.idx];
  c.filt += ((y - c.filt) * COMB_DAMP) >> 8;
  c.buf[c.idx] = clip16(in + ((c.filt * COMB_FB) >> 8));
  if (++c.idx >= c.len) c.idx = 0;
  return y;
}

static inline int32_t apTick(Allpass& a, int32_t in) {
  int32_t b = a.buf[a.idx];
  a.buf[a.idx] = clip16(in + (b >> 1));
  if (++a.idx >= a.len) a.idx = 0;
  return b - in;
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
    if (st == 1) {
      if (e < ENV_MAX) { e += attackStep; if (e > ENV_MAX) e = ENV_MAX; }
    } else {
      e -= (e >> RELEASE_SHIFT) + 1;
      if (e < ENV_OFF || e > ENV_MAX) { v.state = 0; v.env = 0; continue; }
    }
    v.env = e;

    v.phase1 += v.inc1;
    v.phase2 += v.inc2;
    int32_t s = lookup(v.tbl, v.phase1) + lookup(v.tbl, v.phase2);  // +/-32k
    mix += (s * (int32_t)(e >> 16)) >> 8;                           // env 0..256
  }

  // volume * expression (both 0..127)
  int32_t dry = (mix * ((masterVol * expression) >> 7)) >> 9;

  // reverb
  int32_t rin = dry >> 2;
  int32_t wet = combTick(combs[0], rin) + combTick(combs[1], rin) + combTick(combs[2], rin);
  wet = apTick(aps[0], wet >> 1);
  wet = apTick(aps[1], wet);

  int32_t out = dry + ((wet * reverbMix) >> 7);

  // soft clip to 12-bit
  float f = out * (1.0f / 16384.0f);
  if (f > 1.0f) f = 1.0f; else if (f < -1.0f) f = -1.0f;
  int32_t y = 2048 + (int32_t)(3071.0f * (f - f * f * f * (1.0f / 3.0f)));
  if (y < 0) y = 0; else if (y > 4095) y = 4095;

  R_DAC->DADR[0] = (uint16_t)y;
}

// ------------------------------ setup helpers ----------------------------
void buildTables() {
  const int maxN[3] = { 16, 8, 4 };             // harmonics allowed per table

  for (int t = 0; t < 3; t++) {
    float tmp[TBL];
    float peak = 0;
    for (int i = 0; i < TBL; i++) {
      float ph = 2.0f * PI * i / TBL;
      float s = 0;
      for (int h = 0; h < NUM_H; h++)
        if (H_NUM[h] <= maxN[t]) s += H_AMP[h] * sinf(ph * H_NUM[h]);
      tmp[i] = s;
      if (fabsf(s) > peak) peak = fabsf(s);
    }
    for (int i = 0; i < TBL; i++) tables[t][i] = (int16_t)(tmp[i] / peak * 16000.0f);
  }

  for (int n = 0; n < 128; n++) {
    float f    = 440.0f * powf(2.0f, (n - 69) / 12.0f);
    float fsub = f * 0.5f;                       // table fundamental = 16' pitch
    noteInc[n] = (uint32_t)(fsub * 4294967296.0f / SR);
    float nyq  = SR * 0.45f;
    if      (fsub * 16 < nyq) noteTbl[n] = 0;
    else if (fsub * 8  < nyq) noteTbl[n] = 1;
    else                      noteTbl[n] = 2;
  }

  attackStep = (uint32_t)(ENV_MAX / (ATTACK_SEC * SR));
  celesteMul = powf(2.0f, CELESTE_CENTS / 1200.0f);
}

void setVoicePitch(Voice& v) {
  float base = noteInc[v.note] * bendFactor;
  v.inc1 = (uint32_t)base;
  v.inc2 = (uint32_t)(base * celesteMul);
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
  v.tbl  = tables[noteTbl[note]];
  setVoicePitch(v);
  if (fresh) { v.phase1 = 0; v.phase2 = 0x40000000; v.env = 0; }
  v.held = true; v.sustained = false;
  v.age = ++voiceCounter;
  v.state = 1;
  interrupts();
}

void noteOff(uint8_t note) {
  for (int i = 0; i < NUM_VOICES; i++) {
    Voice& v = voices[i];
    if (v.state == 1 && v.note == note && v.held) {
      v.held = false;
      if (sustainOn) v.sustained = true;
      else v.state = 2;
    }
  }
}

void releaseSustained() {
  for (int i = 0; i < NUM_VOICES; i++)
    if (voices[i].sustained && !voices[i].held) { voices[i].sustained = false; voices[i].state = 2; }
}

void allOff(bool hard) {
  noInterrupts();
  for (int i = 0; i < NUM_VOICES; i++) {
    voices[i].held = voices[i].sustained = false;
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
    case 0xB0:
      switch (d1) {
        case 1:  case 91: reverbMix = d2; break;
        case 7:  masterVol  = d2; break;
        case 11: expression = d2; break;
        case 64: sustainOn = d2 >= 64; if (!sustainOn) releaseSustained(); break;
        case 120: allOff(true);  break;
        case 123: allOff(false); break;
      }
      break;
    case 0xE0: {
      int bend = ((int)d2 << 7 | d1) - 8192;
      bendFactor = powf(2.0f, (bend / 8192.0f) * BEND_RANGE / 12.0f);
      // inc1/inc2 are aligned 32-bit -> atomic writes; no noInterrupts(), which
      // would otherwise stall the audio ISR on every bend message
      for (int i = 0; i < NUM_VOICES; i++) if (voices[i].state) setVoicePitch(voices[i]);
      break;
    }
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
  for (int i = 0; i < NUM_VOICES; i++) { voices[i].state = 0; voices[i].tbl = tables[0]; }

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
  delay(2500);
  for (uint8_t n : chord) noteOff(n);
#endif
}

void loop() {
  while (MIDI_PORT.available()) midiByte((uint8_t)MIDI_PORT.read());
}

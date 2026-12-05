#pragma once
#include <stdint.h>
#include <math.h>

/*
  Band-limited sawtooth mipmaps.

  A sawtooth is sum(sin(n.x)/n), so accumulating harmonics in order and
  snapshotting at each boundary yields EVERY level from one pass. The inner
  term reads a sine table rather than calling sinf(), which turns ~100k
  transcendental calls into ~100k array reads.

  Shared by Naave2.ino and test/saw_test.cpp. It lives beside the sketch
  because an Arduino sketch can only include from its own folder.
*/

static const int      SAW_TBL    = 512;
static const int      SAW_LEVELS = 8;

// One guard entry past the end, holding a copy of [0]. It lets the
// interpolator read t[i+1] without masking i+1 back into range -- one
// instruction saved on every oscillator of every sample.
static const int      SAW_STRIDE = SAW_TBL + 1;

// Harmonic count per level, richest first. Capped at 200 because a 512-point
// table cannot hold more than 256 harmonics without aliasing inside itself.
static const uint16_t SAW_LEVEL_H[SAW_LEVELS] = { 200, 120, 72, 44, 26, 15, 8, 3 };

// scratchSine and scratchAcc must each hold SAW_TBL entries. The caller owns
// them so they can be reused or discarded; they are only needed at boot.
static inline void buildSawTables(int16_t table[SAW_LEVELS][SAW_STRIDE],
                                  int16_t* scratchSine, int32_t* scratchAcc) {
  for (int i = 0; i < SAW_TBL; i++)
    scratchSine[i] = (int16_t)(16384.0f * sinf(2.0f * (float)M_PI * i / SAW_TBL));
  for (int i = 0; i < SAW_TBL; i++) scratchAcc[i] = 0;

  int level = SAW_LEVELS - 1;                    // sparsest is reached first
  for (uint16_t h = 1; h <= SAW_LEVEL_H[0]; h++) {
    for (int i = 0; i < SAW_TBL; i++)
      scratchAcc[i] += scratchSine[(h * i) & (SAW_TBL - 1)] / (int32_t)h;

    while (level >= 0 && h == SAW_LEVEL_H[level]) {
      int32_t peak = 1;
      for (int i = 0; i < SAW_TBL; i++) {
        int32_t m = scratchAcc[i] < 0 ? -scratchAcc[i] : scratchAcc[i];
        if (m > peak) peak = m;
      }
      for (int i = 0; i < SAW_TBL; i++)
        table[level][i] = (int16_t)((scratchAcc[i] * 15000) / peak);
      table[level][SAW_TBL] = table[level][0];   // the guard entry
      level--;
    }
  }
}

/*
  ORGAN tables. Additive, the same stop list Naave uses, and like Naave the
  table fundamental is the 16' pitch -- half the played note -- so harmonic 2
  is the note you pressed. Single rank, no celeste: this is Naave with the
  pad taken out.
*/
static const int      ORG_LEVELS = 3;
static const uint8_t  ORG_MAX_H[ORG_LEVELS] = { 16, 8, 4 };   // richest first

//                                  16'   8'   5 1/3' 4'   2 2/3' 2'  1 3/5' 1 1/3' 1'
static const uint8_t  ORG_H[9]   = { 1,    2,    3,    4,    6,    8,   10,    12,   16 };
static const float    ORG_AMP[9] = { 0.75f,1.00f,0.12f,0.60f,0.22f,0.35f,0.08f,0.12f,0.15f };

static inline void buildOrganTables(int16_t table[ORG_LEVELS][SAW_STRIDE],
                                    const int16_t* scratchSine) {
  for (int l = 0; l < ORG_LEVELS; l++) {
    float tmp[SAW_TBL];
    float peak = 1e-6f;
    for (int i = 0; i < SAW_TBL; i++) {
      float v = 0;
      for (int h = 0; h < 9; h++)
        if (ORG_H[h] <= ORG_MAX_H[l])
          v += ORG_AMP[h] * scratchSine[(ORG_H[h] * i) & (SAW_TBL - 1)];
      tmp[i] = v;
      float m = v < 0 ? -v : v;
      if (m > peak) peak = m;
    }
    for (int i = 0; i < SAW_TBL; i++)
      table[l][i] = (int16_t)(tmp[i] / peak * 15000.0f);
    table[l][SAW_TBL] = table[l][0];             // the guard entry
  }
}

// The table fundamental is f/2, so the top harmonic sits at ORG_MAX_H * f/2.
static inline int organLevelForFreq(float f, float sr) {
  for (int l = 0; l < ORG_LEVELS; l++)
    if (ORG_MAX_H[l] * f * 0.5f < sr * 0.5f) return l;
  return ORG_LEVELS - 1;
}

// Richest level whose harmonics still fit under Nyquist at this pitch.
// Falls back to the sparsest for pitches past any keyboard.
static inline int sawLevelForFreq(float f, float sr) {
  for (int l = 0; l < SAW_LEVELS; l++)
    if (f * SAW_LEVEL_H[l] < sr * 0.5f) return l;
  return SAW_LEVELS - 1;
}

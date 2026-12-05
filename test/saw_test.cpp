// g++ -O2 -o /tmp/saw_test test/saw_test.cpp && /tmp/saw_test
//
// Exercises the real generator from Naave2/sawtables.h -- not a copy -- so a
// mistake in the sketch's tables fails here.
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include "../Naave2/sawtables.h"

static const float SR = 32768.0f;

static int16_t table[SAW_LEVELS][SAW_STRIDE];
static int16_t sine[SAW_TBL];
static int32_t acc[SAW_TBL];

// Magnitude of harmonic k, straight from the definition. Slow and obviously
// correct, which is what a test wants.
static double harmonic(const int16_t* t, int k) {
  double re = 0, im = 0;
  for (int i = 0; i < SAW_TBL; i++) {
    double a = 2.0 * M_PI * k * i / SAW_TBL;
    re += t[i] * cos(a);
    im += t[i] * sin(a);
  }
  return sqrt(re * re + im * im) * 2.0 / SAW_TBL;
}

int main(void) {
  buildSawTables(table, sine, acc);

  for (int l = 0; l < SAW_LEVELS; l++) {
    int H = SAW_LEVEL_H[l];
    int32_t peak = 0; long dc = 0;
    for (int i = 0; i < SAW_TBL; i++) {
      int32_t m = table[l][i] < 0 ? -table[l][i] : table[l][i];
      if (m > peak) peak = m;
      dc += table[l][i];
    }
    double atH   = harmonic(table[l], H);
    double above = harmonic(table[l], H + 1);
    double h1    = harmonic(table[l], 1);
    double h2    = harmonic(table[l], 2);

    printf("  level %d  H=%3d  peak %5d  h1 %7.1f  h1/h2 %.2f  at H %6.2f  above H %6.3f\n",
           l, H, peak, h1, h1 / h2, atH, above);

    // The guard entry the interpolator relies on to skip its mask.
    assert(table[l][SAW_TBL] == table[l][0] && "guard entry missing or stale");
    // Filled and normalised.
    assert(peak > 14000 && peak <= 15100 && "level unfilled or badly scaled");
    // Built from sines: no DC. A large offset means a summation bug.
    assert(labs(dc / SAW_TBL) < 200 && "table has a DC offset");
    // It is a SAWTOOTH: harmonics fall as 1/n, so h1 is about twice h2.
    assert(h1 / h2 > 1.8 && h1 / h2 < 2.2 && "harmonics do not fall as 1/n");
    // It is BAND-LIMITED to H: the last harmonic is present, the next is not.
    assert(atH > 1.0 && "top harmonic missing -- level was cut short");
    assert(above < 0.5 && "content above the band limit -- will alias");
  }

  // ---- organ tables ----
  static int16_t org[ORG_LEVELS][SAW_STRIDE];
  buildOrganTables(org, sine);
  for (int l = 0; l < ORG_LEVELS; l++) {
    int32_t peak = 0;
    for (int i = 0; i < SAW_TBL; i++) {
      int32_t m = org[l][i] < 0 ? -org[l][i] : org[l][i];
      if (m > peak) peak = m;
    }
    int top = ORG_MAX_H[l];
    double atTop = harmonic(org[l], top);
    double above = harmonic(org[l], top + 1);
    double h2    = harmonic(org[l], 2);          // the 8', loudest stop
    printf("  organ %d  maxH %2d  peak %5d  8' %7.1f  at top %7.2f  above %6.3f\n",
           l, top, peak, h2, atTop, above);
    assert(peak > 14000 && peak <= 15100 && "organ level unfilled or badly scaled");
    assert(org[l][SAW_TBL] == org[l][0] && "organ guard entry missing");
    // The 8' is the loudest stop in the registration, so harmonic 2 leads.
    assert(h2 > harmonic(org[l], 1) && "8' should be louder than the 16'");
    // Band-limited to its stop list: nothing above the top harmonic.
    assert(above < 0.5 && "organ content above its band limit");
  }
  for (int n = 21; n <= 108; n++) {
    float f = 440.0f * powf(2.0f, (n - 69) / 12.0f);
    int l = organLevelForFreq(f, SR);
    assert(ORG_MAX_H[l] * f * 0.5f < SR * 0.5f && "organ aliases at this pitch");
  }
  printf("  organ tables: band-limited, 8' leads, no aliasing MIDI 21..108\n");

  // The point of the mipmaps: no note on a keyboard may alias.
  for (int n = 21; n <= 108; n++) {
    float f = 440.0f * powf(2.0f, (n - 69) / 12.0f);
    int lv = sawLevelForFreq(f, SR);
    assert(lv >= 0 && lv < SAW_LEVELS);
    assert(f * SAW_LEVEL_H[lv] < SR * 0.5f && "highest harmonic above Nyquist");
    // And it must be the RICHEST that fits, not merely a safe one.
    if (lv > 0) assert(f * SAW_LEVEL_H[lv - 1] >= SR * 0.5f && "duller than necessary");
  }
  printf("  MIDI 21..108: no aliasing, and the richest table that fits at every pitch\n");
  printf("  saw tables: OK\n");
  return 0;
}

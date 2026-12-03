// g++ -O2 -o /tmp/env_test test/env_test.cpp && /tmp/env_test
#include <assert.h>
#include <stdio.h>
#include "../env.h"

static const uint32_t ENV_MAX = 1u << 24;
static const uint32_t ENV_OFF = 1u << 12;
static const float    SR      = 22050.0f;

// Decay a full envelope to the cutoff. Asserts the two invariants that matter
// on every single step, and returns how many samples it took.
static long runDecay(float tauSec) {
  uint32_t k = envRateK(tauSec, SR);
  assert(k > 0 && "rate rounded to zero: envelope would never decay");
  uint32_t e = ENV_MAX;
  long n = 0;
  while (e >= ENV_OFF) {
    uint32_t d = envDecay(e, k);
    assert(d >= 1 && "stalled: envelope stops decaying, note sticks");
    assert(d <= e && "wrapped: envelope underflows to full volume");
    e -= d;
    assert(++n < 60L * (long)SR && "took over a minute: effectively stuck");
  }
  return n;
}

int main(void) {
  // Every release the A1 sweep can ask for, plus the pad's fixed value.
  const float taus[] = { 0.10f, 0.75f, 1.50f, 5.00f };
  const char* names[] = { "A1 min", "default", "pad", "A1 max" };
  double secs[4];

  for (int i = 0; i < 4; i++) {
    long n = runDecay(taus[i]);
    secs[i] = n / (double)SR;
    printf("  tau %4.2f s  (%-7s)  voice freed after %6.2f s\n", taus[i], names[i], secs[i]);
  }

  // Longer time constant must mean a longer tail, or the knob is backwards.
  for (int i = 1; i < 4; i++)
    assert(secs[i] > secs[i - 1] && "decay time not monotonic in tau");

  // The fast end has to actually be fast enough to play staccato on.
  assert(secs[0] < 1.0 && "shortest release is not short");

  // A single attack step must advance, or notes never reach full volume.
  for (float atk = 0.005f; atk <= 2.0f; atk *= 2.0f) {
    uint32_t step = (uint32_t)(ENV_MAX / (atk * SR));
    assert(step > 0 && "attack step rounded to zero");
  }

  printf("  envelope: no stall, no wrap, monotonic. OK\n");
  return 0;
}

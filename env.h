#pragma once
#include <stdint.h>

// Exponential envelope decay, shared by the sketch and test/env_test.cpp.

// k for a given time constant. k = 2^32 / tau_in_samples.
static inline uint32_t envRateK(float tauSec, float sr) {
  return (uint32_t)(4294967296.0f / (tauSec * sr));
}

// One decay step: the amount to subtract from a Q24 envelope.
// The result is always >= 1, so an envelope can never stall short of zero,
// and always <= e for e >= 1, so it can never wrap past zero into a stuck
// note at full volume. The +1 also makes the far tail linear rather than
// asymptotic, which is why long releases finish sooner than tau*ln(range).
static inline uint32_t envDecay(uint32_t e, uint32_t k) {
  return (uint32_t)(((uint64_t)e * k) >> 32) + 1;
}

/*
  dactest.ino -- is the audio path alive?

  Nothing but a loud 440 Hz sine on A0. No MIDI, no timer interrupt, no
  panel, no envelopes. If this is silent, the fault is between the DAC pin
  and the speaker -- wiring, coupling cap, amp -- not in Naave.ino.

  arduino-cli compile -b arduino:renesas_uno:minima tools/dactest
  arduino-cli upload  -b arduino:renesas_uno:minima -p <port> tools/dactest
*/
#include <Arduino.h>

void setup() {
  analogWriteResolution(12);
  analogWrite(DAC, 2048);          // enables the DAC on A0
}

void loop() {
  // Busy-looped on purpose: no timer, so there is one less thing to blame.
  static float ph = 0.0f;
  ph += 2.0f * PI * 440.0f / 22050.0f;
  if (ph > 2.0f * PI) ph -= 2.0f * PI;
  R_DAC->DADR[0] = (uint16_t)(2048 + 1900.0f * sinf(ph));
  delayMicroseconds(45);           // ~22 kHz
}

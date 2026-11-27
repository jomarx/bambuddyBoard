#pragma once
#include <Arduino.h>

// The RGB LED on the back of the board (GPIO 22 red, 16 green, 17 blue, low = on), driven
// by PWM as a status light (Settings::led): an amber pulse while any plate waits to be
// cleared, a dim blue pulse while Bambuddy can't be reached, dark otherwise; a clear's
// result flashes over that (green done, red failed).

// main.cpp fills it every loop.
struct LedInput {
  bool awaiting = false;  // some printer awaits a plate clear
  bool offline = false;   // no Wi-Fi, or Bambuddy not answering
  bool dimmed = false;    // the screen is dimmed for idle
};

void ledBegin();
void ledTick(const LedInput &in);
void ledFlash(uint8_t r, uint8_t g, uint8_t b, uint16_t ms);

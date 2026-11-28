#pragma once
#include <Arduino.h>

// The RGB LED on the back of the board (GPIO 22 red, 16 green, 17 blue, low = on), driven
// by PWM as a notification light (Settings::led):
// - a printer notification (HMS error, warning): red blinks, one per printer, before the amber
//   ones in the same cycle, for as long as the printer reports it (a red burst when one appears);
// - plates waiting: amber blinks at full brightness, one per waiting printer, then a pause
//   (two printers waiting: blink-blink ... blink-blink);
// - a printer starts waiting: a fast amber burst first (ledBlink from main.cpp);
// - a clear's result: three green blinks (cleared) or three slow red ones (failed);
// - Bambuddy can't be reached: a dim blue pulse (ledlvl, a third of it while dimmed);
// - otherwise dark.
// Blinks ignore ledlvl and the screen dim, so they can be seen across a room; led "off"
// turns everything off.

// main.cpp fills it every loop.
struct LedInput {
  uint8_t awaiting = 0;   // printers awaiting a plate clear
  uint8_t hms = 0;        // printers showing a notification (HMS, not info level)
  bool offline = false;   // no Wi-Fi, or Bambuddy not answering
  bool dimmed = false;    // the screen is dimmed for idle
};

void ledBegin();
void ledTick(const LedInput &in);
// For the settings page's test buttons: for ms, show as if `awaiting` printers waited and/or
// Bambuddy were offline, on top of the real state.
void ledTest(uint8_t awaiting, bool offline, uint32_t ms, uint8_t hms = 0);
// A blink pattern drawn over everything else: times x (onMs lit, offMs dark).
void ledBlink(uint8_t r, uint8_t g, uint8_t b, uint8_t times, uint16_t onMs, uint16_t offMs);

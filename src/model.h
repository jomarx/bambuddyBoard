#pragma once
#include <Arduino.h>

#define FW_VERSION "0.1.0"

// The back RGB LED: printer status (amber pulse while a plate waits, flashes on results) or dark.
enum class LedMode : uint8_t { Off = 0, Status = 1 };
#define LED_MODES 2

// Saved in NVS (settings.cpp); a cfg message over USB can change every field.
struct Settings {
  uint8_t brightness = 200;
  uint8_t rot = 0;          // display rotation, 0 portrait, 1 landscape, 2/3 flipped
  uint16_t dim = 120;       // seconds idle before dimming, 0 = never
  uint16_t off = 600;       // seconds idle before the screen turns off, 0 = never (not while an alert is up)
  LedMode led = LedMode::Status;
  uint8_t ledLevel = 60;    // LED brightness, 0-255

  bool operator==(const Settings &o) const {
    return brightness == o.brightness && rot == o.rot && dim == o.dim && off == o.off && led == o.led &&
           ledLevel == o.ledLevel;
  }
  bool operator!=(const Settings &o) const { return !(*this == o); }
};

extern Settings g_settings;

// ---------- printers (the UI's copy; bambuddy.cpp keeps its own) ----------

#define MAX_PRINTERS 8
// A status older than this is "no status": the tile shows it and a tap sends nothing.
#define STATUS_FRESH_MS (30UL * 1000UL)

struct Printer {
  int16_t id = 0;            // Bambuddy's printer id
  char name[20] = "";
  bool have = false;         // at least one status arrived
  uint32_t atMs = 0;         // millis() of the last good status
  char state[12] = "";       // Bambuddy's state: RUNNING, PREPARE, PAUSE, FINISH, FAILED, IDLE, ...
  bool connected = false;    // Bambuddy is talking to the printer
  bool awaiting = false;     // awaiting_plate_clear: the only state a tap acts on
  int8_t progress = -1;      // %, -1 unknown
  int16_t remaining = -1;    // minutes, -1 unknown
  uint8_t hmsCount = 0;      // the printer's notifications (HMS errors) right now
  uint8_t hmsSeverity = 0;   // the most severe: 1 fatal, 2 serious, 3 common, 4 info; 0 none
  char hms[80] = "";         // its text
  bool clearing = false;     // a clear was asked for and its result has not come back
  bool alert = false;        // latched when it starts awaiting; only a tap on its tile ends it
                             // (a clear from the board that went through, or a dismiss)

  bool fresh() const { return have && millis() - atMs < STATUS_FRESH_MS; }
};

extern Printer g_printers[MAX_PRINTERS];
// The settings page's "Printer notice" test: until this millis(), the first printer's tile shows a
// made-up notification (main.cpp applyStatus). 0 = off.
extern uint32_t g_hmsDemoUntil;
extern uint8_t g_printerCount;

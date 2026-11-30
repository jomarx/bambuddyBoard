#pragma once
#include <Arduino.h>

#define FW_VERSION "0.2.0"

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

// The filament slots the board keeps: the first AMS's four trays, then the external spool.
#define TRAY_SLOTS 5
#define TRAY_EXT 4

struct Tray {
  bool loaded = false;       // a filament type is reported for this slot
  bool hasColor = false;     // the colour is known (not transparent / missing)
  uint16_t color = 0;        // RGB565
  char type[16] = "";        // the sub-brand ("PETG HF") or else the type ("PLA")
};

// The details a printer's screen shows (copied whole from each status).
struct PrinterInfo {
  char job[48] = "";             // subtask_name, or current_print
  int16_t layer = -1, layers = -1;
  int16_t nozzle = -1000, nozzleTarget = -1000, bed = -1000, bedTarget = -1000;   // whole C; -1000 unknown
  uint8_t amsCount = 0;          // AMS units reported (only the first one's trays are kept)
  Tray trays[TRAY_SLOTS];        // 0-3 the first AMS (A1-A4), TRAY_EXT the external spool
  int8_t trayNow = -1;           // the slot feeding the nozzle, -1 none or another AMS
  uint8_t jobSlots = 0;          // bit per slot the current job uses (ams_mapping)
};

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
  PrinterInfo info;          // job, temperatures, filament (the Detail screen)
  uint8_t hmsCount = 0;      // the printer's notifications (HMS errors) right now
  uint8_t hmsSeverity = 0;   // the most severe: 1 fatal, 2 serious, 3 common, 4 info; 0 none
  char hms[80] = "";         // its text
  uint32_t hmsIgnored = 0;   // hmsKey() of the notification ignored on the board, 0 none; a
                             // different one (text or severity) shows again
  uint32_t hmsLastKey = 0;   // hmsKey() of the last one seen, kept while it is away
  uint32_t hmsGoneMs = 0;    // millis() | 1 when the printer stopped reporting any, 0 while one is
                             // there; away HMS_FORGET_MS or more, it counts as new when it returns
  bool clearing = false;     // a clear was asked for and its result has not come back
  bool alert = false;        // latched when it starts awaiting; a tap on its tile ends it (a clear
                             // from the board that went through, or a dismiss), or ALERT_DROP_MS
                             // of fresh statuses that all say cleared (cleared elsewhere)
  uint32_t clearedSinceMs = 0;   // millis() | 1 of the first such status in a row, 0 none

  bool fresh() const { return have && millis() - atMs < STATUS_FRESH_MS; }
  // Which notification this is (FNV-1a of the text, with the severity); never 0. Not the count:
  // an info-level one coming and going doesn't make the main one new.
  uint32_t hmsKey() const {
    uint32_t h = 2166136261u ^ ((uint32_t)hmsSeverity << 8);
    for (const char *c = hms; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    return h | 1;
  }
  // A notification the tile, the LED and the page show: there is one and it isn't ignored.
  bool hmsShown() const { return hmsCount && hmsKey() != hmsIgnored; }
};

extern Printer g_printers[MAX_PRINTERS];
// The settings page's "Printer notice" test: until this millis(), the first printer's tile shows a
// made-up notification (main.cpp applyStatus). 0 = off.
extern uint32_t g_hmsDemoUntil;
// Ignore (or show again) a printer's notification, only if slot still holds the printer with this
// Bambuddy id and the notification with this key. On the board only: Bambuddy and the printer keep
// it. main.cpp; false if either changed.
bool hmsSetIgnored(int slot, int16_t id, uint32_t key, bool ignore);
// A notification that stops being reported for this long is forgotten, ignored or not: when it
// comes back it shows (and flashes) again. Shorter gaps, a missed poll or two, change nothing.
static const uint32_t HMS_FORGET_MS = 60000;
// A latched alert whose plate was cleared elsewhere (Bambuddy's page, the printer, another device)
// ends by itself once every status for this long says it isn't awaiting. A gap in the statuses
// (no fresh status) starts the wait over.
static const uint32_t ALERT_DROP_MS = 60000;
extern uint8_t g_printerCount;

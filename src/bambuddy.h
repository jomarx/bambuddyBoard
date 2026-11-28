#pragma once
#include <Arduino.h>
#include "model.h"

// The Bambuddy client. All HTTP runs in one FreeRTOS task on core 0; the UI (loop() on
// core 1) never touches the network or the client's state. They talk over two queues:
//
//   UI -> task: bbRequestClear(slot)    an intent: "clear the plate of the printer in slot N"
//   task -> UI: bbPoll(result)          complete records: the printer list, one printer's
//                                       status, a clear's outcome, the link state
//
// The task alone owns the POST rate limits (5 s per printer, at most 8 POSTs a minute;
// Bambuddy allows 10) and decides whether a clear is sent: only when its own latest
// status, fetched again right before if it's over 3 s old, says the plate awaits a clear.
//
// Endpoints (base http://host:port, X-API-Key only when a key is set):
//   GET  /api/v1/printers/                 (trailing slash required) -> id, name
//   GET  /api/v1/printers/{id}/status      -> state, connected, awaiting_plate_clear,
//                                             progress, remaining_time (minutes),
//                                             hms_errors (the printer's notifications), the job,
//                                             layers, temperatures, ams[0].tray[] and vt_tray[0]
//                                             (filament per slot), tray_now, ams_mapping
//   POST /api/v1/printers/{id}/clear-plate
//   GET  /api/v1/queue/?status=pending,printing    (every 20 s; bbQueueCopy) -> the queued jobs

enum class BbKind : uint8_t { List, Status, Clear, Link, Queue };


struct BbResult {
  BbKind kind;
  int8_t slot = -1;          // Status / Clear: index into the list
  int16_t http = 0;          // HTTP status, a negative HTTPClient error, or 0 = refused on the board
  bool ok = false;
  // Status
  char state[12] = "";
  bool connected = false, awaiting = false;
  int8_t progress = -1;
  int16_t remaining = -1;
  // The printer's own notifications (HMS): how many, and the most severe one
  uint8_t hmsCount = 0;
  uint8_t hmsSeverity = 0;   // Bambu's levels: 1 fatal, 2 serious, 3 common, 4 info; 0 none
  char hms[80] = "";         // its description, or "HMS <code>" when Bambuddy has none
  PrinterInfo info;
  // Clear: what the banner says ("CLEARED", "HTTP 429", "nothing to clear", ...)
  char msg[28] = "";
  // List
  uint8_t count = 0;
  int16_t ids[8] = {0};
  char names[8][20] = {};
};

// ---------- the print queue (read only: the board never changes it) ----------

#define MAX_QUEUE 16

struct QueueJob {
  int16_t printerId = -1;    // -1: not assigned yet (any printer of the target model)
  char printer[20] = "";     // the printer's name, or "any <model>"
  char name[48] = "";        // the file, without .gcode.3mf
  bool printing = false;     // else pending
  bool manual = false;       // waits for a manual start
  bool scheduled = false;    // has a start time
  int16_t position = 0;
  int32_t seconds = -1;      // the sliced print time, -1 unknown
  bool hasColor = false;
  uint16_t color = 0;        // the filament colour, RGB565
};

struct QueueSnap {
  bool ok = false;           // the last answer was good
  bool have = false;         // at least one good answer since boot
  uint16_t total = 0;        // jobs in Bambuddy's answer (more than MAX_QUEUE are left out)
  uint8_t count = 0;
  QueueJob jobs[MAX_QUEUE];  // printing first, then pending by position
};

// Copies the latest queue answer; a BbKind::Queue result says a new one arrived.
void bbQueueCopy(QueueSnap &out);

void bbBegin();                    // starts the task (call after Wi-Fi setup)
void bbPause(bool paused);           // setup mode: no requests while the radio is the AP
bool bbRequestClear(int slot);       // false if the intent queue is full
bool bbPoll(BbResult &out);          // one result, false when none is waiting
bool bbReachable();                  // the last request got an HTTP answer
int bbLastHttp();                    // its status (or HTTPClient error)

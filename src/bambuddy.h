#pragma once
#include <Arduino.h>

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
//                                             progress, remaining_time (minutes)
//   POST /api/v1/printers/{id}/clear-plate

enum class BbKind : uint8_t { List, Status, Clear, Link };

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
  // Clear: what the banner says ("CLEARED", "HTTP 429", "nothing to clear", ...)
  char msg[28] = "";
  // List
  uint8_t count = 0;
  int16_t ids[8] = {0};
  char names[8][20] = {};
};

void bbBegin();                      // starts the task (call after Wi-Fi setup)
void bbPause(bool paused);           // setup mode: no requests while the radio is the AP
bool bbRequestClear(int slot);       // false if the intent queue is full
bool bbPoll(BbResult &out);          // one result, false when none is waiting
bool bbReachable();                  // the last request got an HTTP answer
int bbLastHttp();                    // its status (or HTTPClient error)

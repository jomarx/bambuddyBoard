#pragma once
#include <Arduino.h>
#include "model.h"

enum class View : uint8_t {
  Printers = 0,   // a tile per printer; a tile awaiting a plate clear clears it on a tap
  Queue = 1,      // Bambuddy's print queue: printing, then pending (read only)
  Network = 2,    // Wi-Fi, board IP, Bambuddy, memory
  PageCount = 3,  // number of pageable screens
  Detail,         // one printer: job, temperatures, filament per slot (g_ui.detail); over Printers
  Setup,          // the setup network is open (portal.cpp)
};

// The result of a tap, shown in place of the nav bar for a few seconds.
enum class BannerKind : uint8_t { Ok, Error, Refused };

// Screen state that main.cpp owns and the renderer only reads.
struct UiState {
  uint8_t queueFirst = 0;     // the Queue page's first row (a tap on the list moves it on)
  bool banner = false;
  BannerKind bannerKind = BannerKind::Refused;
  char bannerText[104] = "";
  int8_t detail = 0;          // the printer slot the Detail screen shows
};
extern UiState g_ui;

void uiBegin();
void uiSetBrightness(uint8_t level);
// 0 = portrait 240x320, 1 = landscape 320x240, 2 = portrait flipped, 3 = landscape
// flipped. The next uiRender repaints the whole screen.
void uiSetRotation(uint8_t rot);
void uiRender(View v);

// What a tap at screen (x, y) on view v lands on.
enum class Hit : uint8_t {
  None,
  Prev, Next,     // the nav bar
  Printer,        // a printer tile, index in HitResult
  QueueList,      // the queue's list: shows the next rows
  Banner,         // the result banner (tap dismisses it)
  Back,           // Detail: anywhere but its buttons, back to the tiles
  DetailIgnore,   // Detail: the notification's Ignore / Show again button
  SetupCancel,    // Cancel on the setup screen
};

struct HitResult {
  Hit kind = Hit::None;
  int index = -1;
};
HitResult uiHitTest(View v, int x, int y);
// Rows the Queue page fits on one screen (for paging through a long queue).
int uiQueueRows();

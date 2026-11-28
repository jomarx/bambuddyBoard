// bambuddyBoard: a touch panel that shows the printers on a Bambuddy server and clears a
// printer's plate when its tile is tapped. Talks to Bambuddy itself over Wi-Fi
// (bambuddy.cpp); the USB serial port is only for setup and watching (protocol.h).

#include <Arduino.h>
#include "model.h"
#include "protocol.h"
#include "ui.h"
#include "input.h"
#include "settings.h"
#include "led.h"
#include "net.h"
#include "portal.h"
#include "bambuddy.h"
#include "webui.h"

Settings g_settings;
Printer g_printers[MAX_PRINTERS];
uint8_t g_printerCount = 0;
UiState g_ui;
QueueSnap g_queue;
uint32_t g_hmsDemoUntil = 0;

static View page = View::Printers;   // the pageable screen underneath the setup overlay
static View shown = View::Printers;  // what is on the glass right now: page, Detail or Setup
static int16_t detailId = 0;         // Bambuddy's id of the printer on the Detail screen
static bool dirty = true;
static uint32_t bannerUntilMs = 0;

static const uint32_t BANNER_MS = 4000;

static void show(View v) {
  if (v != shown) { shown = v; dirty = true; }
}

// ---------- brightness / idle dim ----------

static uint32_t lastActivityMs = 0;
static bool dimmed = false;    // dimmed or off: the next touch only wakes the screen
static uint8_t screenLevel = 0;   // 0 full, 1 dimmed, 2 off

static void setScreenLevel(uint8_t lvl) {
  if (lvl == screenLevel) return;
  // Dimming leaves one printer's details for the tiles, so a plate waiting anywhere shows.
  if (lvl != 0 && screenLevel == 0 && shown == View::Detail) show(View::Printers);
  screenLevel = lvl;
  dimmed = lvl != 0;
  uiSetBrightness(lvl == 0 ? g_settings.brightness : lvl == 1 ? max<uint8_t>(g_settings.brightness / 5, 4) : 0);
}

static void wake() {
  lastActivityMs = millis();
  setScreenLevel(0);
}

static bool anyAlert() {
  for (int i = 0; i < g_printerCount; i++)
    if (g_printers[i].alert) return true;
  return false;
}

// Idle: dim after `dim` s, off after `off` s. A plate waiting to be cleared keeps the screen
// at least dimmed, so its amber tile can still be seen.
static void tickDim() {
  if (shown == View::Setup) return;
  const uint32_t idle = millis() - lastActivityMs;
  const Settings &s = g_settings;
  uint8_t lvl = 0;
  if (s.dim && idle > s.dim * 1000UL) lvl = 1;
  if (s.off && idle > s.off * 1000UL) lvl = anyAlert() ? 1 : 2;
  setScreenLevel(lvl);
}

static void cycleBrightness() {
  static const uint8_t steps[] = {40, 120, 200, 255};
  int i = 0;
  while (i < 4 && steps[i] <= g_settings.brightness) i++;
  g_settings.brightness = steps[i % 4];
  uiSetBrightness(g_settings.brightness);
  settingsSave();
}

// ---------- results from the Bambuddy task ----------

static const char *const HMS_DEMO_TEXT = "TEST: nozzle temperature abnormal, the heater may be faulty";

static void banner(BannerKind k, const char *name, const char *msg) {
  g_ui.banner = true;
  g_ui.bannerKind = k;
  snprintf(g_ui.bannerText, sizeof g_ui.bannerText, "%s: %s", name, msg);
  bannerUntilMs = millis() + BANNER_MS;
  dirty = true;
}

static void applyList(const BbResult &r) {
  // Keep what we know about printers that are still there, matched by id.
  Printer next[MAX_PRINTERS];
  for (int i = 0; i < r.count; i++) {
    for (int j = 0; j < g_printerCount; j++)
      if (g_printers[j].id == r.ids[i]) next[i] = g_printers[j];
    next[i].id = r.ids[i];
    strlcpy(next[i].name, r.names[i], sizeof next[i].name);
  }
  for (int i = 0; i < MAX_PRINTERS; i++) g_printers[i] = next[i];
  g_printerCount = r.count;
  // The Detail screen follows its printer to its new slot, or goes back to the tiles.
  if (shown == View::Detail) {
    int at = -1;
    for (int i = 0; i < g_printerCount; i++)
      if (g_printers[i].id == detailId) at = i;
    if (at < 0) show(View::Printers);
    else g_ui.detail = at;
  }
  dirty = true;
}

static void applyStatus(const BbResult &r) {
  if (r.slot < 0 || r.slot >= g_printerCount) return;
  if (!r.ok) {
    if (page == View::Network) dirty = true;   // the last reply line
    return;                                    // the old status ages out by itself
  }
  Printer &p = g_printers[r.slot];
  const bool wasFresh = p.fresh();
  const bool wasAwaiting = wasFresh && p.awaiting;
  p.have = true;
  p.atMs = millis();
  strlcpy(p.state, r.state, sizeof p.state);
  p.connected = r.connected;
  p.awaiting = r.awaiting;
  p.progress = r.progress;
  p.remaining = r.remaining;
  p.info = r.info;
  // The printer's notification; the settings page's test puts a made-up one on the first printer.
  uint8_t count = r.hmsCount, sev = r.hmsSeverity;
  const char *text = r.hms;
  if (r.slot == 0 && g_hmsDemoUntil) {
    if ((int32_t)(g_hmsDemoUntil - millis()) > 0) {
      count = 1;
      sev = 2;
      text = HMS_DEMO_TEXT;
    } else {
      g_hmsDemoUntil = 0;
    }
  }
  p.hmsCount = count;
  p.hmsSeverity = sev;
  strlcpy(p.hms, text, sizeof p.hms);
  if (!count) {
    if (!p.hmsGoneMs) p.hmsGoneMs = millis() | 1;
  } else {
    // A new one (other text or severity, or back after HMS_FORGET_MS away) lights the screen and
    // flashes the LED red; one that was away that long is no longer ignored. A missed poll or an
    // info-level one coming and going changes nothing.
    const uint32_t key = p.hmsKey();
    const bool forgotten = p.hmsGoneMs && millis() - p.hmsGoneMs >= HMS_FORGET_MS;
    if (forgotten) p.hmsIgnored = 0;
    const bool isNew = key != p.hmsLastKey || forgotten;
    p.hmsLastKey = key;
    p.hmsGoneMs = 0;
    if (isNew && sev <= 3 && p.hmsShown()) {
      wake();
      ledBlink(255, 0, 0, 8, 90, 90);
    }
  }
  // Cleared elsewhere: the latched alert ends after ALERT_DROP_MS of statuses that all say so.
  if (p.alert && !p.awaiting && !p.clearing) {
    if (!p.clearedSinceMs || !wasFresh) p.clearedSinceMs = millis() | 1;
    else if (millis() - p.clearedSinceMs >= ALERT_DROP_MS) {
      p.alert = false;
      p.clearedSinceMs = 0;
    }
  } else {
    p.clearedSinceMs = 0;
  }
  if (p.awaiting && !wasAwaiting && !p.alert) {
    p.alert = true;                          // the LED blinks until the tile is tapped
    wake();                                  // a plate to clear lights the screen
    ledBlink(255, 110, 0, 10, 70, 70);       // and the LED bursts before its steady blinks
  }
  dirty = true;
}

static void applyClear(const BbResult &r) {
  const bool known = r.slot >= 0 && r.slot < g_printerCount;
  const char *name = known ? g_printers[r.slot].name : "?";
  if (known) g_printers[r.slot].clearing = false;
  if (known && r.ok) g_printers[r.slot].alert = false;   // a failed clear keeps it blinking
  protocolSendClear(known ? g_printers[r.slot].id : -1, r.http, r.ok, r.msg);
  if (r.ok) {
    banner(BannerKind::Ok, name, r.msg);
    ledBlink(0, 255, 60, 3, 150, 150);
  } else if (r.http) {
    banner(BannerKind::Error, name, r.msg);   // Bambuddy said no, or the request failed
    ledBlink(255, 0, 0, 3, 400, 250);
  } else {
    banner(BannerKind::Refused, name, r.msg); // refused on the board: nothing was sent
  }
}

static void pollBambuddy() {
  BbResult r;
  while (bbPoll(r)) {
    switch (r.kind) {
      case BbKind::List:
        if (r.ok) applyList(r);
        else dirty = true;
        break;
      case BbKind::Status: applyStatus(r); break;
      case BbKind::Clear: applyClear(r); break;
      case BbKind::Link: dirty = true; break;
      case BbKind::Queue:
        bbQueueCopy(g_queue);
        if (g_ui.queueFirst >= g_queue.count) g_ui.queueFirst = 0;   // the queue got shorter
        if (shown == View::Queue || shown == View::Network) dirty = true;
        break;
    }
  }
}

// ---------- input ----------

static void goToPage(View v) {
  page = v;
  show(page);
}

static void openDetail(int i) {
  g_ui.detail = i;
  detailId = g_printers[i].id;
  show(View::Detail);
  dirty = true;
}

static void stepPage(int dir) {
  if (shown == View::Detail) {   // the next printer's details
    const int n = g_printerCount;
    if (n) openDetail(((g_ui.detail + dir) % n + n) % n);
    return;
  }
  const int n = (int)View::PageCount;
  goToPage((View)((((int)page + dir) % n + n) % n));
}

// The board's own gate: only a tile whose printer is awaiting a clear, on a fresh status,
// sends anything. The Bambuddy task checks again before it POSTs. Any other tile opens that
// printer's details (a latched alert is dismissed first).
static void tapPrinter(int i) {
  Printer &p = g_printers[i];
  if (p.clearing) return;
  // A latched alert on a tile with nothing to clear now (cleared from Bambuddy's page, or no
  // fresh status): the tap dismisses it and stops the LED. Nothing is sent.
  if (p.alert && !(p.fresh() && p.awaiting)) {
    p.alert = false;
    banner(BannerKind::Refused, p.name, p.fresh() ? "cleared elsewhere" : "dismissed, no status");
    return;
  }
  if (!p.fresh() || !p.awaiting) { openDetail(i); return; }
  if (!bbRequestClear(i)) { banner(BannerKind::Refused, p.name, "busy, try again"); return; }
  p.clearing = true;
  dirty = true;
}

bool hmsSetIgnored(int slot, int16_t id, uint32_t key, bool ignore) {
  if (slot < 0 || slot >= g_printerCount) return false;
  Printer &p = g_printers[slot];
  if (p.id != id || !p.hmsCount || p.hmsKey() != key) return false;
  p.hmsIgnored = ignore ? key : 0;
  dirty = true;
  return true;
}

static void handleTap(int x, int y) {
  HitResult h = uiHitTest(shown, x, y);
  switch (h.kind) {
    case Hit::Prev: stepPage(-1); break;
    case Hit::Next: stepPage(1); break;
    case Hit::Banner:   // anywhere but its button: just closes it
      g_ui.banner = false;
      dirty = true;
      break;
    case Hit::Back: show(page); break;
    case Hit::DetailIgnore: {   // what the button says now: ignore it, or show it again
      const int i = g_ui.detail;
      if (i < 0 || i >= g_printerCount) break;
      const Printer &p = g_printers[i];
      const bool ignore = p.hmsShown();
      if (hmsSetIgnored(i, p.id, p.hmsKey(), ignore))
        banner(BannerKind::Refused, p.name, ignore ? "notice ignored until it changes" : "notice shown again");
      break;
    }
    case Hit::Printer: tapPrinter(h.index); break;
    case Hit::QueueList: {   // the next screenful, back to the top after the last
      const int rows = uiQueueRows();
      const int next = g_ui.queueFirst + rows;
      g_ui.queueFirst = next < g_queue.count ? next : 0;
      dirty = true;
      break;
    }
    default: break;
  }
}

static void openSetup() {
  bbPause(true);
  webuiStop();   // the setup page takes port 80
  portalStart();
  wake();
  show(View::Setup);
  protocolSendNet();
}

static void closeSetup() {
  portalStop();
  bbPause(false);
  webuiStart();
  if (shown == View::Setup) show(page);
  protocolSendNet();
}

static void handleInput(const InputEvent &ev) {
  if (ev.kind == InputKind::None) return;
  // BOOT held 5 s: setup, from any screen, dimmed or not. Nothing is erased; Cancel closes it.
  if (ev.kind == InputKind::ButtonHold) {
    openSetup();
    return;
  }
  const bool wasDim = dimmed;
  wake();
  if (wasDim) return;  // the first touch only wakes the screen, so it can't clear a plate

  if (shown == View::Setup) {
    if ((ev.kind == InputKind::Tap && uiHitTest(View::Setup, ev.x, ev.y).kind == Hit::SetupCancel) ||
        ev.kind == InputKind::ButtonShort)
      closeSetup();
    return;
  }
  if (ev.kind == InputKind::Tap) handleTap(ev.x, ev.y);
  else if (ev.kind == InputKind::ButtonShort) {
    if (shown == View::Detail) show(page);   // BOOT: back from a printer's details
    else stepPage(1);
  }
  else if (ev.kind == InputKind::LongPress || ev.kind == InputKind::ButtonLong) cycleBrightness();
}

// ---------- main ----------

void setup() {
  // The RGB LED starts dark (led.cpp); the speaker amplifier isn't used, so keep it off
  // (its enable is active low).
  ledBegin();
  pinMode(4, OUTPUT);
  digitalWrite(4, HIGH);

  protocolBegin();
  settingsLoad();
  uiBegin();
  inputBegin();
  lastActivityMs = millis();
  uiRender(shown);
  dirty = false;
  protocolSendHello();
  protocolSendSettings();
  // Wi-Fi last: the screen's 76.8 KB band buffer is already allocated (uiBegin), before the
  // Wi-Fi stack breaks up the heap.
  netBegin();
  bbBegin();
  webuiStart();
  // Nothing stored: open setup right away so the board can be set up from a phone.
  if (!netSettings().configured()) openSetup();
}

// Things on screen that change with time alone: a status going stale, the link state,
// phones joining the setup network.
static uint32_t timeSignature() {
  uint32_t sig = 0;
  for (int i = 0; i < g_printerCount; i++) sig = sig * 2 + g_printers[i].fresh();
  sig = sig * 4 + (bbReachable() ? 3 : !strcmp(netWifiState(), "connected") ? 2 : 1);
  if (shown == View::Setup) sig = sig * 8 + min(portalClients(), 7);
  if (shown == View::Network) sig = sig * 64 + (uint32_t)(millis() / 5000) % 64;   // memory, signal
  return sig;
}

static void applySettings(const Settings &before) {
  const Settings &s = g_settings;
  if (s.rot != before.rot) uiSetRotation(s.rot);
  if (s.dim != before.dim || s.off != before.off || s.brightness != before.brightness) {
    screenLevel = 255;   // apply the new brightness even if the level stays the same
    wake();
  }
  settingsSave();
  protocolSendSettings();
}

void loop() {
  Requests req;
  protocolPoll(req);
  webuiLoop(req);
  portalLoop();
  if (req.setup == 1) openSetup();
  else if (req.setup == 0) closeSetup();
  if (req.config) {
    applySettings(req.before);
    dirty = true;
  }

  pollBambuddy();
  handleInput(inputPoll());
  tickDim();
  if (g_ui.banner && (int32_t)(millis() - bannerUntilMs) >= 0) {
    g_ui.banner = false;
    dirty = true;
  }

  // The page's test notice ends on time even if the first printer's status stops coming; its next
  // status puts back any real notification.
  if (g_hmsDemoUntil && (int32_t)(g_hmsDemoUntil - millis()) <= 0) {
    g_hmsDemoUntil = 0;
    Printer &p = g_printers[0];
    if (g_printerCount && !strcmp(p.hms, HMS_DEMO_TEXT)) {
      p.hmsCount = 0;
      p.hmsSeverity = 0;
      p.hms[0] = 0;
      dirty = true;
    }
  }

  LedInput led;
  for (int i = 0; i < g_printerCount; i++)
  {
    if (g_printers[i].alert) led.awaiting++;
    if (g_printers[i].fresh() && g_printers[i].hmsShown() && g_printers[i].hmsSeverity <= 3) led.hms++;
  }
  led.offline = netSettings().configured() && !bbReachable();
  led.dimmed = dimmed;
  ledTick(led);

  static uint32_t lastSig = 0;
  const uint32_t sig = timeSignature();
  if (sig != lastSig) { lastSig = sig; dirty = true; }

  if (dirty) {
    dirty = false;
    uiRender(shown);
  }
  delay(10);
}

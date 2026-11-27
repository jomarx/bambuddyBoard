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

Settings g_settings;
Printer g_printers[MAX_PRINTERS];
uint8_t g_printerCount = 0;
UiState g_ui;

static View page = View::Printers;   // the pageable screen underneath the setup overlay
static View shown = View::Printers;  // what is on the glass right now
static bool dirty = true;
static uint32_t bannerUntilMs = 0;

static const uint32_t BANNER_MS = 4000;

static void show(View v) {
  if (v != shown) { shown = v; dirty = true; }
}

// ---------- brightness / idle dim ----------

static uint32_t lastActivityMs = 0;
static bool dimmed = false;

static void wake() {
  lastActivityMs = millis();
  if (dimmed) {
    dimmed = false;
    uiSetBrightness(g_settings.brightness);
  }
}

static void tickDim() {
  if (shown == View::Setup || g_settings.dim == 0) return;
  if (!dimmed && millis() - lastActivityMs > g_settings.dim * 1000UL) {
    dimmed = true;
    uiSetBrightness(max<uint8_t>(g_settings.brightness / 5, 4));
  }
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
  dirty = true;
}

static void applyStatus(const BbResult &r) {
  if (r.slot < 0 || r.slot >= g_printerCount) return;
  if (!r.ok) {
    if (page == View::Network) dirty = true;   // the last reply line
    return;                                    // the old status ages out by itself
  }
  Printer &p = g_printers[r.slot];
  const bool wasAwaiting = p.fresh() && p.awaiting;
  p.have = true;
  p.atMs = millis();
  strlcpy(p.state, r.state, sizeof p.state);
  p.connected = r.connected;
  p.awaiting = r.awaiting;
  p.progress = r.progress;
  p.remaining = r.remaining;
  if (p.awaiting && !wasAwaiting) wake();   // a plate to clear lights the screen
  dirty = true;
}

static void applyClear(const BbResult &r) {
  const bool known = r.slot >= 0 && r.slot < g_printerCount;
  const char *name = known ? g_printers[r.slot].name : "?";
  if (known) g_printers[r.slot].clearing = false;
  protocolSendClear(known ? g_printers[r.slot].id : -1, r.http, r.ok, r.msg);
  if (r.ok) {
    banner(BannerKind::Ok, name, r.msg);
    ledFlash(0, 255, 60, 700);
  } else if (r.http) {
    banner(BannerKind::Error, name, r.msg);   // Bambuddy said no, or the request failed
    ledFlash(255, 0, 0, 700);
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
    }
  }
}

// ---------- input ----------

static void goToPage(View v) {
  page = v;
  show(page);
}

static void stepPage(int dir) {
  const int n = (int)View::PageCount;
  goToPage((View)((((int)page + dir) % n + n) % n));
}

// The board's own gate: only a tile whose printer is awaiting a clear, on a fresh status,
// sends anything. The Bambuddy task checks again before it POSTs.
static void tapPrinter(int i) {
  Printer &p = g_printers[i];
  if (p.clearing) return;
  if (!p.fresh()) { banner(BannerKind::Refused, p.name, "no status, not sent"); return; }
  if (!p.awaiting) { banner(BannerKind::Refused, p.name, "nothing to clear"); return; }
  if (!bbRequestClear(i)) { banner(BannerKind::Refused, p.name, "busy, try again"); return; }
  p.clearing = true;
  dirty = true;
}

static void handleTap(int x, int y) {
  HitResult h = uiHitTest(page, x, y);
  switch (h.kind) {
    case Hit::Prev: stepPage(-1); break;
    case Hit::Next: stepPage(1); break;
    case Hit::Banner:
      g_ui.banner = false;
      dirty = true;
      break;
    case Hit::Printer: tapPrinter(h.index); break;
    default: break;
  }
}

static void openSetup() {
  bbPause(true);
  portalStart();
  wake();
  show(View::Setup);
  protocolSendNet();
}

static void closeSetup() {
  portalStop();
  bbPause(false);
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
  else if (ev.kind == InputKind::ButtonShort) stepPage(1);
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
  if (s.dim != before.dim || s.brightness != before.brightness) {
    dimmed = false;
    lastActivityMs = millis();
    uiSetBrightness(s.brightness);
  }
  settingsSave();
  protocolSendSettings();
}

void loop() {
  Requests req;
  protocolPoll(req);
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

  LedInput led;
  for (int i = 0; i < g_printerCount; i++)
    if (g_printers[i].fresh() && g_printers[i].awaiting) led.awaiting = true;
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

#include "ui.h"
#include "net.h"
#include "portal.h"
#include "bambuddy.h"
#include <TFT_eSPI.h>

TFT_eSPI tft;
extern QueueSnap g_queue;   // main.cpp's copy of the last queue answer

// The full frame (240x320x16bit = 150 KB) does not fit in one allocation on a
// plain ESP32, so each frame is drawn twice into a half-height sprite (75 KB):
// once for the top half, once for the bottom half. That keeps redraws
// flicker-free without PSRAM. Portrait uses a 240x160 band, landscape 320x120;
// both are the same number of bytes, so switching reuses the same heap block.
static TFT_eSprite spr(&tft);
static int W = 240, H = 320, BAND = 160;
static bool land = false;   // rotation 1 or 3

static constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
static const uint16_t C_BG = rgb(20, 20, 19);
static const uint16_t C_TRACK = rgb(44, 44, 42);
static const uint16_t C_TEXT = rgb(241, 239, 232);
static const uint16_t C_MUTED = rgb(180, 178, 169);
static const uint16_t C_DIM = rgb(136, 135, 128);
static const uint16_t C_GREEN = rgb(93, 202, 165);
static const uint16_t C_BAMBU = rgb(0, 174, 66);
static const uint16_t C_AMBER = rgb(239, 159, 39);
static const uint16_t C_RED = rgb(226, 75, 74);
static const uint16_t C_ERR_BG = rgb(110, 30, 28);
static const uint16_t C_OK_BG = rgb(4, 92, 50);

// Thin wrapper that shifts every y by the current band offset.
struct G {
  int y0 = 0;
  void fill(uint16_t c) { spr.fillSprite(c); }
  void rect(int x, int y, int w, int h, uint16_t c) { spr.fillRect(x, y - y0, w, h, c); }
  void rrect(int x, int y, int w, int h, int r, uint16_t c) { spr.fillRoundRect(x, y - y0, w, h, r, c); }
  void rframe(int x, int y, int w, int h, int r, uint16_t c) { spr.drawRoundRect(x, y - y0, w, h, r, c); }
  void circle(int x, int y, int r, uint16_t c) { spr.fillCircle(x, y - y0, r, c); }
  void ring(int x, int y, int r, uint16_t c) { spr.drawCircle(x, y - y0, r, c); }
  void hline(int x, int y, int w, uint16_t c) { spr.drawFastHLine(x, y - y0, w, c); }
  void tri(int x0, int y0_, int x1, int y1, int x2, int y2, uint16_t c) {
    spr.fillTriangle(x0, y0_ - y0, x1, y1 - y0, x2, y2 - y0, c);
  }
  // datum: TL_DATUM, TC_DATUM, TR_DATUM, ML_DATUM, MC_DATUM, ...
  int text(const char *s, int x, int y, int font, uint16_t fg, uint16_t bg, uint8_t datum = TL_DATUM) {
    spr.setTextColor(fg, bg);
    spr.setTextDatum(datum);
    return spr.drawString(s, x, y - y0, font);
  }
  int width(const char *s, int font) { return spr.textWidth(s, font); }
};
static G g;

// ---------- shared pieces ----------

// Shortens s in place until it fits room pixels in this font, ending it with "..".
static void fitText(char *s, size_t n, int font, int room) {
  if (g.width(s, font) <= room) return;
  const int dots = g.width("..", font);
  for (int len = strlen(s); len > 0 && g.width(s, font) + dots > room;) s[--len] = 0;
  strlcat(s, "..", n);
}

static void fmtMinutes(char *out, size_t n, int mins) {
  if (mins < 0) { out[0] = 0; return; }
  if (mins >= 60) snprintf(out, n, "%dh %02dm", mins / 60, mins % 60);
  else snprintf(out, n, "%dm", mins);
}

// The link state, for the header: dot colour and a word or two.
static void linkState(uint16_t &dot, const char *&label) {
  if (!netSettings().configured()) { dot = C_DIM; label = "not set up"; return; }
  if (strcmp(netWifiState(), "connected")) { dot = C_RED; label = "no Wi-Fi"; return; }
  if (!bbReachable()) { dot = C_AMBER; label = "no Bambuddy"; return; }
  dot = C_GREEN;
  label = "Bambuddy";
}

// The title on the left (shortened to fit), then `accent` after it in a brighter colour
// (never shortened), and the link state on the right.
static void header(const char *left, const char *accent = nullptr, uint16_t accentColor = C_TEXT) {
  uint16_t dot;
  const char *state;
  linkState(dot, state);
  const int w = g.width(state, 2);
  g.text(state, W - 12, 6, 2, C_TEXT, C_BG, TR_DATUM);
  g.circle(W - 12 - w - 8, 13, 3, dot);
  const int aw = accent ? g.width(accent, 2) + 5 : 0;
  char l[48];
  strlcpy(l, left, sizeof l);
  fitText(l, sizeof l, 2, W - 12 - w - 8 - 3 - 8 - 12 - aw);
  const int lw = g.text(l, 12, 6, 2, C_MUTED, C_BG);
  if (accent) g.text(accent, 12 + lw + 5, 6, 2, accentColor, C_BG);
}

// ---------- nav bar: [<]  page dots  [>] ----------
//
// Along the bottom of every pageable screen. Content must stay above navTop(). A tap's
// result banner takes its place for a few seconds.

static const int NAV_H = 28, NAV_BW = 44;
static int navTop() { return H - NAV_H - 2; }       // 290 portrait, 210 landscape
static int navPrevX() { return 8; }
static int navNextX() { return W - 8 - NAV_BW; }

// Text longer than one line goes on two: the banner then grows upward over the content.
// A button ("Ignore it") adds a line under the text; the rest of the banner just closes it.
static bool bannerTwoLines() { return g_ui.banner && g.width(g_ui.bannerText, 2) > W - 32; }
static int bannerExtra() { return g_ui.banner ? (bannerTwoLines() ? 18 : 0) + (g_ui.bannerHint[0] ? 18 : 0) : 0; }
static int bannerTop() { return navTop() - bannerExtra(); }
// The button, on the banner's last line: x, width (y is navTop() + 3, height NAV_H - 6).
static int bannerBtnW() { return g.width(g_ui.bannerHint, 2) + 32; }
static int bannerBtnX() { return W / 2 - bannerBtnW() / 2; }

static void navBar(int active) {
  const int y = navTop(), cy = y + NAV_H / 2;
  if (g_ui.banner) {
    const uint16_t bg = g_ui.bannerKind == BannerKind::Ok ? C_OK_BG
                      : g_ui.bannerKind == BannerKind::Error ? C_ERR_BG : C_TRACK;
    char t[sizeof g_ui.bannerText + 3];
    strlcpy(t, g_ui.bannerText, sizeof t);
    const int top = bannerTop();
    g.rrect(8, top, W - 16, NAV_H + bannerExtra(), 6, bg);
    if (g_ui.bannerHint[0]) {   // the last line: the button
      g.rrect(bannerBtnX(), y + 3, bannerBtnW(), NAV_H - 6, 5, C_TEXT);
      g.text(g_ui.bannerHint, W / 2, cy + 1, 2, C_BG, C_TEXT, MC_DATUM);
    }
    if (!bannerTwoLines()) {
      g.text(t, W / 2, g_ui.bannerHint[0] ? top + 13 : cy + 1, 2, C_TEXT, bg, MC_DATUM);
      return;
    }
    // Break at the last space that keeps line one inside; the rest is shortened to fit.
    int cut = -1;
    for (int i = 0; t[i]; i++) {
      if (t[i] != ' ') continue;
      t[i] = 0;
      const bool fits = g.width(t, 2) <= W - 32;
      t[i] = ' ';
      if (!fits) break;
      cut = i;
    }
    char second[sizeof t];
    if (cut < 0) {   // one long word: shorten it
      fitText(t, sizeof t, 2, W - 32);
      second[0] = 0;
    } else {
      strlcpy(second, t + cut + 1, sizeof second);
      t[cut] = 0;
      fitText(second, sizeof second, 2, W - 32);
    }
    g.text(t, W / 2, top + 13, 2, C_TEXT, bg, MC_DATUM);
    g.text(second, W / 2, top + 31, 2, C_TEXT, bg, MC_DATUM);
    return;
  }
  int x = navPrevX();
  g.rrect(x, y, NAV_BW, NAV_H, 6, C_TRACK);
  g.tri(x + 27, cy - 7, x + 27, cy + 7, x + 16, cy, C_TEXT);           // <
  x = navNextX();
  g.rrect(x, y, NAV_BW, NAV_H, 6, C_TRACK);
  g.tri(x + 17, cy - 7, x + 17, cy + 7, x + 28, cy, C_TEXT);           // >
  const int n = (int)View::PageCount, sp = 14, dx = W / 2 - (n - 1) * sp / 2;
  for (int i = 0; i < n; i++) {
    if (i == active) g.circle(dx + i * sp, cy, 3, C_TEXT);
    else g.circle(dx + i * sp, cy, 2, C_DIM);
  }
}

static Hit navHit(int x, int y) {
  if (g_ui.banner && g_ui.bannerHint[0] && y >= navTop() - 4 &&
      x >= bannerBtnX() - 12 && x < bannerBtnX() + bannerBtnW() + 12)
    return Hit::BannerAction;   // some slack around the button, like the nav buttons
  if (g_ui.banner && y >= bannerTop() - 4) return Hit::Banner;
  if (y < navTop() - 4) return Hit::None;          // a little slack above the buttons
  if (g_ui.banner) return Hit::Banner;
  if (x < navPrevX() + NAV_BW + 12) return Hit::Prev;
  if (x >= navNextX() - 12) return Hit::Next;
  return Hit::None;
}

static void bar(int x, int y, int w, int h, int pct, uint16_t c, uint16_t track) {
  g.rrect(x, y, w, h, h / 2, track);
  int fw = constrain(pct, 0, 100) * w / 100;
  if (fw > 0) g.rrect(x, y, max(fw, h), h, h / 2, c);
}

// ---------- printers ----------

static const int GRID_TOP = 30, GAP = 6;

static void gridShape(int n, int &cols, int &rows) {
  if (land) cols = n <= 1 ? 1 : n <= 4 ? 2 : n <= 6 ? 3 : 4;
  else cols = n <= 3 ? 1 : 2;
  rows = max(1, (n + cols - 1) / cols);
}

// Tiles end GAP above the nav bar, and the nav bar's tap slack starts 4 px above it, so
// a tap on a tile's bottom edge never counts as the nav bar or the other way round.
static void tileRect(int i, int &x, int &y, int &w, int &h) {
  int cols, rows;
  gridShape(g_printerCount, cols, rows);
  const int bottom = navTop() - GAP;
  w = (W - 24 - (cols - 1) * GAP) / cols;
  h = min((bottom - GRID_TOP - (rows - 1) * GAP) / rows, 110);
  x = 12 + (i % cols) * (w + GAP);
  y = GRID_TOP + (i / cols) * (h + GAP);
}

// Bambuddy's state as a word for the tile.
static const char *stateWord(const Printer &p, uint16_t &c) {
  c = C_MUTED;
  if (!p.connected) { c = C_RED; return "offline"; }
  const char *s = p.state;
  if (!strcmp(s, "RUNNING")) { c = C_TEXT; return "printing"; }
  if (!strcmp(s, "PREPARE")) { c = C_TEXT; return "preparing"; }
  if (!strcmp(s, "SLICING")) { c = C_TEXT; return "slicing"; }
  if (!strcmp(s, "PAUSE")) { c = C_AMBER; return "paused"; }
  if (!strcmp(s, "FINISH")) { c = C_GREEN; return "finished"; }
  if (!strcmp(s, "FAILED")) { c = C_RED; return "failed"; }
  if (!strcmp(s, "IDLE")) return "idle";
  return s[0] ? s : "?";
}

static bool busy(const Printer &p) {
  return !strcmp(p.state, "RUNNING") || !strcmp(p.state, "PREPARE") || !strcmp(p.state, "PAUSE");
}

static void drawTile(int i) {
  const Printer &p = g_printers[i];
  int x, y, w, h;
  tileRect(i, x, y, w, h);
  const bool fresh = p.fresh();
  const bool clearMe = fresh && p.awaiting;
  const uint16_t bg = clearMe ? (p.clearing ? C_DIM : C_AMBER) : C_TRACK;
  const uint16_t fg = clearMe ? C_BG : C_TEXT;
  g.rrect(x, y, w, h, 6, bg);
  if (p.alert && !clearMe) {   // latched alert, nothing to clear any more: an amber tile to dismiss
    g.rrect(x, y, w, h, 6, C_AMBER);
    char nm[sizeof p.name + 3];
    strlcpy(nm, p.name, sizeof nm);
    fitText(nm, sizeof nm, 2, w - 12);
    g.text(nm, x + 6, y + 4, 2, C_BG, C_AMBER);
    const bool room = h >= 74;
    g.text(fresh ? "cleared" : "no status", x + w / 2, y + (room ? h / 2 + 2 : h / 2 + 8), room ? 4 : 2, C_BG, C_AMBER, MC_DATUM);
    if (room) g.text("tap to dismiss", x + w / 2, y + h - 14, 2, C_BG, C_AMBER, MC_DATUM);
    return;
  }

  char name[sizeof p.name + 3];
  strlcpy(name, p.name, sizeof name);
  fitText(name, sizeof name, 2, w - 12);
  g.text(name, x + 6, y + 4, 2, clearMe ? C_BG : C_MUTED, bg);

  const int cx = x + w / 2;
  if (!fresh) {
    g.text(p.have ? "no status" : "...", cx, y + h / 2 + 6, 2, C_DIM, bg, MC_DATUM);
    return;
  }
  if (clearMe) {
    // A notification on a printer waiting for a clear: a frame only (a tap still clears; the
    // notice can be read once the plate is cleared, or on the settings page). Dark on amber
    // when it isn't red.
    if (p.hmsShown()) {
      const uint16_t fc = p.hmsSeverity <= 2 ? C_RED : C_BG;
      g.rframe(x, y, w, h, 6, fc);
      g.rframe(x + 1, y + 1, w - 2, h - 2, 5, fc);
      g.rframe(x + 2, y + 2, w - 4, h - 4, 4, fc);
    }
    const char *big = p.clearing ? "clearing" : g.width("Clear plate", 4) <= w - 10 ? "Clear plate" : "CLEAR";
    const bool room = h >= 74;
    g.text(big, cx, y + (room ? h / 2 + 2 : h / 2 + 8), 4, fg, bg, MC_DATUM);
    if (room && !p.clearing) g.text("tap to clear", cx, y + h - 14, 2, fg, bg, MC_DATUM);
    return;
  }
  // The printer's notification: a frame in its colour and its text along the bottom, in
  // place of the time left under the percent (tap the tile for all of it).
  const bool hms = p.hmsShown();   // an ignored one leaves the tile as it would be without it
  const uint16_t hc = p.hmsSeverity <= 2 ? C_RED : p.hmsSeverity == 3 ? C_AMBER : C_MUTED;
  if (hms) {
    g.rframe(x, y, w, h, 6, hc);
    g.rframe(x + 1, y + 1, w - 2, h - 2, 5, hc);
    char t[sizeof p.hms + 3];
    strlcpy(t, p.hms, sizeof t);
    fitText(t, sizeof t, 2, w - 12);
    g.text(t, x + 6, y + h - 27, 2, hc, bg);
  }
  uint16_t c;
  const char *word = stateWord(p, c);
  if (busy(p) && p.connected && p.progress >= 0) {
    char pct[8], left[12];
    snprintf(pct, sizeof pct, "%d%%", p.progress);
    fmtMinutes(left, sizeof left, p.remaining);
    const int ty = y + 22;
    if (hms && h < 74) {   // no room for both: the notification and the bar
      bar(x + 6, y + h - 9, w - 12, 4, p.progress, hc, C_BG);
      return;
    }
    g.text(pct, x + 6, ty, 4, C_TEXT, bg);
    // The time left beside the percent when it fits, under it otherwise (tall tiles).
    const int pw = g.width(pct, 4);
    if (left[0] && pw + 10 + g.width(left, 2) <= w - 12) g.text(left, x + w - 6, ty + 8, 2, C_MUTED, bg, TR_DATUM);
    else if (left[0] && h >= 74 && !hms) g.text(left, x + 6, ty + 28, 2, C_MUTED, bg);
    bar(x + 6, y + h - 9, w - 12, 4, p.progress, !strcmp(p.state, "PAUSE") ? C_AMBER : C_BAMBU, C_BG);
  } else {
    const int wy = hms ? y + 20 + (h - 44) / 2 : y + h / 2 + 6;   // above the notification line
    if (!hms || h >= 60) g.text(word, cx, wy, h >= 74 && g.width(word, 4) <= w - 10 ? 4 : 2, c, bg, MC_DATUM);
  }
}

// The printer that will finish first: printing or preparing (not paused), on a fresh status
// with a time left. nullptr when none.
static const Printer *nextToFinish() {
  const Printer *best = nullptr;
  for (int i = 0; i < g_printerCount; i++) {
    const Printer &p = g_printers[i];
    if (!p.fresh() || !p.connected || p.remaining < 0) continue;
    if (strcmp(p.state, "RUNNING") && strcmp(p.state, "PREPARE")) continue;
    if (!best || p.remaining < best->remaining) best = &p;
  }
  return best;
}

static void drawPrinters() {
  g.fill(C_BG);
  const Printer *next = nextToFinish();
  if (next) {
    char left[40], t[16];
    snprintf(left, sizeof left, "Next done: %s", next->name);
    if (next->remaining == 0) strlcpy(t, "now", sizeof t);
    else {
      char m[12];
      fmtMinutes(m, sizeof m, next->remaining);
      snprintf(t, sizeof t, "in %s", m);
    }
    header(left, t, C_BAMBU);
  } else {
    header("Printers");
  }
  const NetSettings &n = netSettings();
  if (!n.configured()) {
    g.text("Not set up", W / 2, H / 2 - 50, 4, C_TEXT, C_BG, TC_DATUM);
    g.text("Hold BOOT 5 s to set up", W / 2, H / 2 - 10, 2, C_MUTED, C_BG, TC_DATUM);
    g.text("from a phone.", W / 2, H / 2 + 8, 2, C_MUTED, C_BG, TC_DATUM);
  } else if (g_printerCount == 0) {
    const bool wifi = !strcmp(netWifiState(), "connected");
    g.text(wifi ? "Finding Bambuddy" : "Joining Wi-Fi", W / 2, H / 2 - 50, 4, C_TEXT, C_BG, TC_DATUM);
    char v[80];
    if (wifi) snprintf(v, sizeof v, "%s:%u", n.host, n.port);
    else strlcpy(v, n.ssid, sizeof v);
    fitText(v, sizeof v, 2, W - 24);
    g.text(v, W / 2, H / 2 - 10, 2, C_MUTED, C_BG, TC_DATUM);
    if (wifi && bbLastHttp()) {
      snprintf(v, sizeof v, bbLastHttp() > 0 ? "last answer HTTP %d" : "no answer (%d)", bbLastHttp());
      g.text(v, W / 2, H / 2 + 8, 2, C_DIM, C_BG, TC_DATUM);
    }
  } else {
    for (int i = 0; i < g_printerCount; i++) drawTile(i);
  }
  navBar((int)View::Printers);
}

// ---------- queue ----------
//
// Two lines a job: the colour of its filament and the file; under it the printer and where
// the job is (printing with progress, or waiting and why). Printing first, then pending in
// Bambuddy's order. A tap on the list shows the next screenful.

static const int ROW_H = 34;

int uiQueueRows() { return max(1, (navTop() - GAP - GRID_TOP) / ROW_H); }

static const Printer *printerById(int id) {
  for (int i = 0; i < g_printerCount; i++)
    if (g_printers[i].id == id) return &g_printers[i];
  return nullptr;
}

static void fmtSeconds(char *out, size_t n, int32_t s) {
  if (s < 0) { out[0] = 0; return; }
  fmtMinutes(out, n, (s + 59) / 60);
}

static void drawJob(const QueueJob &j, int y) {
  // The filament colour; a ring around it so black still shows on the dark background.
  if (j.hasColor) {
    g.circle(18, y + 10, 5, j.color);
    g.ring(18, y + 10, 6, C_DIM);
  } else {
    g.ring(18, y + 10, 5, C_DIM);
  }
  char name[sizeof j.name + 3];
  strlcpy(name, j.name, sizeof name);
  fitText(name, sizeof name, 2, W - 30 - 12);
  g.text(name, 30, y + 2, 2, C_TEXT, C_BG);

  // Line two: where it stands on the right, the printer in what room is left.
  char right[32] = "";
  uint16_t rc = C_MUTED;
  const Printer *p = j.printerId >= 0 ? printerById(j.printerId) : nullptr;
  int pct = -1;
  if (j.printing) {
    rc = C_BAMBU;
    if (p && p->fresh() && busy(*p) && p->progress >= 0) {
      char left[12];
      fmtMinutes(left, sizeof left, p->remaining);
      pct = p->progress;
      if (!strcmp(p->state, "PAUSE")) { rc = C_AMBER; snprintf(right, sizeof right, "paused %d%%", pct); }
      else if (left[0]) snprintf(right, sizeof right, "%d%%  %s left", pct, left);
      else snprintf(right, sizeof right, "%d%%", pct);
    } else {
      strlcpy(right, "printing", sizeof right);
    }
  } else if (p && p->fresh() && p->awaiting) {
    rc = C_AMBER;
    strlcpy(right, "plate to clear", sizeof right);
  } else if (j.manual) {
    strlcpy(right, "manual start", sizeof right);
  } else if (j.scheduled) {
    strlcpy(right, "scheduled", sizeof right);
  } else {
    char t[12];
    fmtSeconds(t, sizeof t, j.seconds);
    if (t[0]) snprintf(right, sizeof right, "waiting, %s", t);
    else strlcpy(right, "waiting", sizeof right);
  }
  const int rw = g.width(right, 2);
  g.text(right, W - 12, y + 17, 2, rc, C_BG, TR_DATUM);
  char pr[sizeof j.printer + 3];
  strlcpy(pr, j.printer, sizeof pr);
  fitText(pr, sizeof pr, 2, W - 30 - 12 - rw - 10);
  g.text(pr, 30, y + 17, 2, C_MUTED, C_BG);
  if (pct >= 0) bar(30, y + ROW_H - 2, W - 30 - 12, 2, pct, rc, C_TRACK);
}

static void drawQueue() {
  g.fill(C_BG);
  const QueueSnap &q = g_queue;
  int printing = 0;
  for (int i = 0; i < q.count; i++) printing += q.jobs[i].printing;
  const int rows = uiQueueRows();
  char h[48];
  if (!q.have) strlcpy(h, "Queue", sizeof h);
  else if (q.total > rows)
    snprintf(h, sizeof h, "Queue %d-%d of %d%s", g_ui.queueFirst + 1, min<int>(g_ui.queueFirst + rows, q.count),
             q.total, q.ok ? "" : ", old");
  else snprintf(h, sizeof h, "Queue: %d printing, %d waiting%s", printing, q.total - printing, q.ok ? "" : ", old");
  header(h);

  if (!q.have) {
    g.text(bbReachable() ? "Loading the queue" : "No queue yet", W / 2, H / 2 - 40, 4, C_TEXT, C_BG, TC_DATUM);
    g.text(bbReachable() ? "asking Bambuddy..." : "Bambuddy not answering", W / 2, H / 2, 2, C_MUTED, C_BG, TC_DATUM);
  } else if (!q.count) {
    g.text("Queue is empty", W / 2, H / 2 - 40, 4, C_TEXT, C_BG, TC_DATUM);
    g.text("nothing printing or waiting", W / 2, H / 2, 2, C_MUTED, C_BG, TC_DATUM);
  } else {
    const int first = g_ui.queueFirst < q.count ? g_ui.queueFirst : 0;
    int y = GRID_TOP;
    for (int i = first; i < q.count && i < first + rows; i++, y += ROW_H) {
      if (i > first) g.hline(12, y - 2, W - 24, C_TRACK);
      drawJob(q.jobs[i], y);
    }
    // On the last screenful, jobs past what the board keeps.
    if (first + rows >= q.count && q.total > q.count && y + 16 <= navTop() - GAP) {
      char more[40];
      snprintf(more, sizeof more, "+%d more in Bambuddy", q.total - q.count);
      g.text(more, W / 2, y + 2, 2, C_DIM, C_BG, TC_DATUM);
    }
  }
  navBar((int)View::Queue);
}

// ---------- network ----------

// One "label ........ value" line; the value shortened to fit.
static void netRow(const char *label, const char *value, int y, uint16_t valueColor = C_TEXT) {
  g.text(label, 12, y, 2, C_MUTED, C_BG);
  char v[80];
  strlcpy(v, value, sizeof v);
  fitText(v, sizeof v, 2, W - 24 - g.width(label, 2) - 12);
  g.text(v, W - 12, y, 2, valueColor, C_BG, TR_DATUM);
}

static void drawNetwork() {
  g.fill(C_BG);
  header("Network");
  const NetSettings &n = netSettings();
  const int step = land ? 18 : 24;
  int y = land ? 30 : 38;
  char v[96];
  const bool on = !strcmp(netWifiState(), "connected");

  snprintf(v, sizeof v, "%s, %s", n.ssid[0] ? n.ssid : "not set up", netWifiState());
  netRow("Wi-Fi", v, y, on ? C_TEXT : C_AMBER);
  y += step;
  if (on) snprintf(v, sizeof v, "%d dBm", netRssi());
  else strlcpy(v, "-", sizeof v);
  netRow("Signal", v, y);
  y += step;
  if (on) snprintf(v, sizeof v, "%s (%s)", netLocalIp().c_str(), n.ip ? "fixed" : "DHCP");
  else strlcpy(v, n.ip ? "fixed" : "DHCP", sizeof v);
  netRow("Board IP", v, y);
  y += step;
  snprintf(v, sizeof v, "%s:%u", n.host, n.port);
  netRow("Bambuddy", n.host[0] ? v : "-", y);
  y += step;
  const int code = bbLastHttp();
  if (!code) strlcpy(v, "-", sizeof v);
  else if (code > 0) snprintf(v, sizeof v, "HTTP %d", code);
  else snprintf(v, sizeof v, "no answer (%d)", code);
  netRow("Last reply", v, y, code == 200 ? C_TEXT : C_AMBER);
  y += step;
  netRow("API key", n.key[0] ? "set" : "none", y);
  y += step;
  netRow("Firmware", FW_VERSION, y);
  y += step;
  snprintf(v, sizeof v, "%u KB, largest %u KB", (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(ESP.getMaxAllocHeap() / 1024));
  netRow("Free memory", v, y);
  if (!land) g.text("Hold BOOT 5 s for setup", W / 2, navTop() - 24, 2, C_DIM, C_BG, TC_DATUM);
  navBar((int)View::Network);
}

// ---------- setup overlay ----------

static const int BTN_H = 36;
static int btnY() { return H - 50; }  // 270 portrait, 190 landscape

static void drawSetup() {
  g.fill(C_BG);
  header("Setup");
  const int phones = portalClients();
  const char *status = phones ? "Phone connected: open the page" : "Waiting for a phone to join";
  if (land) {
    g.text("Join", 12, 40, 2, C_MUTED, C_BG);
    g.text(portalSsid(), 104, 34, 4, C_TEXT, C_BG);
    g.text("Password", 12, 76, 2, C_MUTED, C_BG);
    g.text(portalPass(), 104, 70, 4, C_AMBER, C_BG);
    g.text("Then open", 12, 112, 2, C_MUTED, C_BG);
    g.text("192.168.4.1", 104, 106, 4, C_TEXT, C_BG);
    g.text(status, 12, 150, 2, phones ? C_GREEN : C_DIM, C_BG);
  } else {
    g.text("On a phone, join this Wi-Fi:", W / 2, 40, 2, C_MUTED, C_BG, TC_DATUM);
    char ssid[32];
    strlcpy(ssid, portalSsid(), sizeof ssid);
    fitText(ssid, sizeof ssid, 4, W - 16);
    g.text(ssid, W / 2, 60, 4, C_TEXT, C_BG, TC_DATUM);
    g.text("password", W / 2, 96, 2, C_MUTED, C_BG, TC_DATUM);
    g.text(portalPass(), W / 2, 114, 4, C_AMBER, C_BG, TC_DATUM);
    g.text("then open", W / 2, 152, 2, C_MUTED, C_BG, TC_DATUM);
    g.text("192.168.4.1", W / 2, 170, 4, C_TEXT, C_BG, TC_DATUM);
    g.text(status, W / 2, 212, 2, phones ? C_GREEN : C_DIM, C_BG, TC_DATUM);
  }
  const int by = btnY();
  g.rframe(12, by, W - 24, BTN_H, 4, C_MUTED);
  g.text("Cancel", W / 2, by + BTN_H / 2, 2, C_TEXT, C_BG, MC_DATUM);
}

// ---------- public ----------

void uiBegin() {
  tft.init();
  // PWM on the backlight only after tft.init(): init sets TFT_BL as a plain output (pinMode +
  // digitalWrite), which takes the pin away from the PWM channel, so brightness, dim and
  // screen off would all do nothing.
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(TFT_BL, 5000, 8);
#else
  ledcSetup(0, 5000, 8);
  ledcAttachPin(TFT_BL, 0);
#endif
  uiSetBrightness(g_settings.brightness);

  uiSetRotation(g_settings.rot);  // also allocates the sprite

#ifdef BOOT_SELFTEST
  // Direct draws, no sprite: tells a panel-init problem apart from a sprite problem.
  tft.fillScreen(TFT_RED);   delay(1000);
  tft.fillScreen(TFT_GREEN); delay(1000);
  tft.fillScreen(TFT_BLUE);  delay(1000);
#endif
  tft.fillScreen(C_BG);
}

// Allocates the band sprite for the current W x BAND, replacing one of another shape.
// Both shapes are 76800 bytes at 16 bit, so the freed block fits the new one.
static void makeSprite() {
  if (spr.created()) {
    if (spr.width() == W && spr.height() == BAND) return;
    spr.deleteSprite();
  }
  size_t freeBefore = ESP.getFreeHeap(), largest = ESP.getMaxAllocHeap();
  spr.setColorDepth(16);
  void *buf = spr.createSprite(W, BAND);
  int depth = 16;
  if (!buf) {
    // Not enough heap: fall back to a smaller depth rather than a blank screen.
    spr.setColorDepth(8);
    buf = spr.createSprite(W, BAND);
    depth = buf ? 8 : 0;
  }
  Serial.printf("{\"type\":\"diag\",\"heap\":%u,\"largest\":%u,\"sprite_depth\":%d,\"w\":%d,\"h\":%d}\n",
                (unsigned)freeBefore, (unsigned)largest, depth, W, BAND);
}

void uiSetBrightness(uint8_t l) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(TFT_BL, l);
#else
  ledcWrite(0, l);
#endif
}

void uiSetRotation(uint8_t rot) {
  rot &= 3;
  tft.setRotation(rot);
  land = rot & 1;
  W = land ? 320 : 240;
  H = land ? 240 : 320;
  BAND = H / 2;
  makeSprite();
}

void uiRender(View v) {
  for (int band = 0; band < H; band += BAND) {
    g.y0 = band;
    switch (v) {
      case View::Setup: drawSetup(); break;
      case View::Network: drawNetwork(); break;
      case View::Queue: drawQueue(); break;
      default: drawPrinters(); break;
    }
    spr.pushSprite(0, band);
  }
}

HitResult uiHitTest(View v, int x, int y) {
  HitResult r;
  if (v == View::Setup) {
    if (y >= btnY() - 10 && y <= btnY() + BTN_H + 10) r.kind = Hit::SetupCancel;
    return r;
  }
  r.kind = navHit(x, y);
  if (r.kind != Hit::None) return r;
  if (v == View::Queue && y >= GRID_TOP && y < navTop() - GAP) {
    r.kind = Hit::QueueList;
    return r;
  }
  if (v == View::Printers) {
    for (int i = 0; i < g_printerCount; i++) {
      int tx, ty, tw, th;
      tileRect(i, tx, ty, tw, th);
      if (x >= tx && x < tx + tw && y >= ty && y < ty + th) {
        r.kind = Hit::Printer;
        r.index = i;
        break;
      }
    }
  }
  return r;
}

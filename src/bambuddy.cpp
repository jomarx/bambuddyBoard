#include "bambuddy.h"
#include "model.h"
#include "net.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

static const uint32_t STATUS_EVERY_MS = 1500;      // one printer per tick, round robin
static const uint32_t RELIST_EVERY_MS = 300000;    // pick up added or renamed printers
static const uint32_t COOLDOWN_MS = 5000;          // per printer, between clear POSTs
static const uint8_t POSTS_PER_MIN = 8;            // Bambuddy's own limit is 10
static const uint32_t FRESH_FOR_POST_MS = 3000;    // older than this: GET it again first

struct Intent {
  int8_t slot;
  int16_t id;   // the printer the UI meant; the list may have changed since
};

// Owned by the task alone.
struct Slot {
  int16_t id = 0;
  bool have = false;
  bool awaiting = false;
  uint32_t atMs = 0;
  uint32_t lastPostMs = 0;   // 0 = never
};
static Slot slots[MAX_PRINTERS];
static uint8_t count = 0;
static bool listed = false;
static uint32_t postTimes[POSTS_PER_MIN] = {0};   // ring of POST times (| 1, so 0 = unused)
static uint8_t postCursor = 0;

static QueueHandle_t intents = nullptr, results = nullptr;
static volatile bool paused = false;
static volatile bool reachable = false;
static volatile int lastHttp = 0;

bool bbReachable() { return reachable; }
int bbLastHttp() { return lastHttp; }
void bbPause(bool p) { paused = p; }

bool bbRequestClear(int slot) {
  if (!intents || slot < 0 || slot >= g_printerCount) return false;
  Intent in{(int8_t)slot, g_printers[slot].id};
  return xQueueSend(intents, &in, 0) == pdTRUE;
}

bool bbPoll(BbResult &out) { return results && xQueueReceive(results, &out, 0) == pdTRUE; }

static void post(const BbResult &r) {
  // The UI drains this every loop; if it ever backs up, drop rather than stall the task.
  xQueueSend(results, &r, pdMS_TO_TICKS(50));
}

// The board's fonts are ASCII only.
static void copyAscii(char *dst, size_t n, const char *src) {
  size_t i = 0;
  for (; src && src[i] && i < n - 1; i++) dst[i] = (src[i] >= 32 && src[i] < 127) ? src[i] : '?';
  dst[i] = 0;
}

static void note(int code) {
  lastHttp = code;
  reachable = code > 0;
}

static bool begin(HTTPClient &h, WiFiClient &c, const String &path) {
  const NetSettings &n = netSettings();
  h.useHTTP10(true);       // no chunked replies, so the JSON can be read straight off the stream
  h.setReuse(false);
  h.setConnectTimeout(3000);
  h.setTimeout(4000);
  if (!h.begin(c, n.host, n.port, path)) return false;
  if (n.key[0]) h.addHeader("X-API-Key", n.key);
  h.addHeader("Accept", "application/json");
  return true;
}

static void fetchList() {
  WiFiClient c;
  HTTPClient h;
  BbResult r;
  r.kind = BbKind::List;
  if (!begin(h, c, "/api/v1/printers/")) {
    r.http = -1;
    post(r);
    return;
  }
  r.http = h.GET();
  note(r.http);
  if (r.http == 200) {
    // Filtered to id and name: the list also carries each printer's access code, which
    // has no business on this board.
    JsonDocument filter;
    JsonObject e = filter.add<JsonObject>();
    e["id"] = true;
    e["name"] = true;
    JsonDocument doc;
    if (!deserializeJson(doc, h.getStream(), DeserializationOption::Filter(filter)) && doc.is<JsonArray>()) {
      for (JsonObject p : doc.as<JsonArray>()) {
        if (r.count >= MAX_PRINTERS) break;
        r.ids[r.count] = p["id"] | 0;
        copyAscii(r.names[r.count], sizeof r.names[0], p["name"] | "?");
        r.count++;
      }
      r.ok = true;
    }
  }
  h.end();
  if (r.ok) {
    // Keep each printer's cooldown across a re-list, matched by id.
    Slot fresh[MAX_PRINTERS];
    for (uint8_t i = 0; i < r.count; i++) {
      fresh[i].id = r.ids[i];
      for (uint8_t j = 0; j < count; j++)
        if (slots[j].id == r.ids[i]) fresh[i].lastPostMs = slots[j].lastPostMs;
    }
    memcpy(slots, fresh, sizeof slots);
    count = r.count;
    listed = true;
  }
  post(r);
}

// GETs one printer's status; true when a good one arrived.
static bool fetchStatus(uint8_t slot) {
  WiFiClient c;
  HTTPClient h;
  BbResult r;
  r.kind = BbKind::Status;
  r.slot = slot;
  if (!begin(h, c, String("/api/v1/printers/") + slots[slot].id + "/status")) {
    r.http = -1;
    post(r);
    return false;
  }
  r.http = h.GET();
  note(r.http);
  if (r.http == 200) {
    JsonDocument filter;
    filter["state"] = true;
    filter["connected"] = true;
    filter["awaiting_plate_clear"] = true;
    filter["progress"] = true;
    filter["remaining_time"] = true;
    JsonDocument doc;
    if (!deserializeJson(doc, h.getStream(), DeserializationOption::Filter(filter)) && doc.is<JsonObject>()) {
      copyAscii(r.state, sizeof r.state, doc["state"] | "");
      r.connected = doc["connected"] | false;
      r.awaiting = doc["awaiting_plate_clear"] | false;
      r.progress = doc["progress"].is<float>() ? (int8_t)constrain(doc["progress"].as<float>(), 0.0f, 100.0f) : -1;
      r.remaining = doc["remaining_time"].is<float>() ? (int16_t)doc["remaining_time"].as<float>() : -1;
      r.ok = true;
    }
  }
  h.end();
  if (r.ok) {
    slots[slot].have = true;
    slots[slot].awaiting = r.awaiting;
    slots[slot].atMs = millis();
  }
  post(r);
  return r.ok;
}

static bool budgetLeft() {
  const uint32_t oldest = postTimes[postCursor];
  return !oldest || millis() - oldest >= 60000;
}

static void refuse(int8_t slot, const char *msg) {
  BbResult r;
  r.kind = BbKind::Clear;
  r.slot = slot;
  copyAscii(r.msg, sizeof r.msg, msg);
  post(r);
}

static void clearPlate(const Intent &in) {
  if (in.slot < 0 || in.slot >= count || slots[in.slot].id != in.id) return refuse(in.slot, "list changed, try again");
  Slot &s = slots[in.slot];
  if (s.lastPostMs && millis() - s.lastPostMs < COOLDOWN_MS) return refuse(in.slot, "just sent, wait 5 s");
  if (!budgetLeft()) return refuse(in.slot, "too many, wait a minute");
  // Only on a status this fresh: a plate cleared from Bambuddy's page a moment ago must not
  // be "cleared" again from here.
  bool fresh = s.have && millis() - s.atMs <= FRESH_FOR_POST_MS;
  if (!fresh) fresh = fetchStatus(in.slot);
  if (!fresh) return refuse(in.slot, "no status");
  if (!s.awaiting) return refuse(in.slot, "nothing to clear");

  WiFiClient c;
  HTTPClient h;
  BbResult r;
  r.kind = BbKind::Clear;
  r.slot = in.slot;
  if (!begin(h, c, String("/api/v1/printers/") + s.id + "/clear-plate")) return refuse(in.slot, "no connection");
  h.addHeader("Content-Length", "0");
  r.http = h.POST((uint8_t *)nullptr, 0);
  note(r.http);
  postTimes[postCursor] = millis() | 1;
  postCursor = (postCursor + 1) % POSTS_PER_MIN;
  s.lastPostMs = millis() | 1;

  if (r.http <= 0) {
    copyAscii(r.msg, sizeof r.msg, HTTPClient::errorToString(r.http).c_str());
  } else {
    JsonDocument filter;
    filter["success"] = true;
    filter["message"] = true;
    filter["detail"] = true;
    JsonDocument doc;
    const bool parsed = !deserializeJson(doc, h.getStream(), DeserializationOption::Filter(filter));
    if (r.http >= 200 && r.http < 300) {
      if (parsed && doc["success"].is<bool>() && !doc["success"].as<bool>())
        copyAscii(r.msg, sizeof r.msg, doc["message"] | "refused");
      else {
        r.ok = true;
        strlcpy(r.msg, "CLEARED", sizeof r.msg);
      }
    } else if (r.http == 429) {
      strlcpy(r.msg, "HTTP 429 too many", sizeof r.msg);
    } else if (r.http == 401 || r.http == 403) {
      snprintf(r.msg, sizeof r.msg, "HTTP %d API key?", r.http);
    } else {
      const char *detail = parsed && doc["detail"].is<const char *>() ? doc["detail"].as<const char *>() : "";
      char m[64];
      snprintf(m, sizeof m, "HTTP %d %s", r.http, detail);
      copyAscii(r.msg, sizeof r.msg, m);
    }
  }
  h.end();
  post(r);
  fetchStatus(in.slot);   // the tile shows the new state right away
}

static void task(void *) {
  uint8_t rr = 0;
  uint32_t nextList = 0, nextStatus = 0, listedAt = 0;
  bool wasUp = false;
  for (;;) {
    const bool up = !paused && WiFi.status() == WL_CONNECTED;
    if (up != wasUp) {
      wasUp = up;
      BbResult r;
      r.kind = BbKind::Link;
      r.ok = up;
      post(r);
      if (!up) {
        listed = false;
        reachable = false;
      }
    }
    Intent in;
    if (!up) {
      while (xQueueReceive(intents, &in, 0) == pdTRUE) refuse(in.slot, paused ? "in setup" : "no Wi-Fi");
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    // A tap goes ahead of polling.
    if (xQueueReceive(intents, &in, 0) == pdTRUE) {
      clearPlate(in);
      continue;
    }
    const uint32_t now = millis();
    if ((!listed && (int32_t)(now - nextList) >= 0) || (listed && now - listedAt > RELIST_EVERY_MS)) {
      fetchList();
      nextList = millis() + 5000;   // retry a failed list in 5 s
      if (listed) {
        listedAt = millis();
        if (rr >= count) rr = 0;
      }
      continue;
    }
    if (listed && count && (int32_t)(now - nextStatus) >= 0) {
      fetchStatus(rr);
      rr = (rr + 1) % count;
      nextStatus = millis() + STATUS_EVERY_MS;
      continue;
    }
    if (xQueueReceive(intents, &in, pdMS_TO_TICKS(100)) == pdTRUE) clearPlate(in);
  }
}

void bbBegin() {
  if (intents) return;
  intents = xQueueCreate(4, sizeof(Intent));
  results = xQueueCreate(12, sizeof(BbResult));
  // Core 0, beside the Wi-Fi stack; loop() and the screen stay on core 1.
  xTaskCreatePinnedToCore(task, "bambuddy", 8192, nullptr, 1, nullptr, 0);
}

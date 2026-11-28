#include "bambuddy.h"
#include "model.h"
#include "net.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <algorithm>

static const uint32_t STATUS_EVERY_MS = 1500;      // one printer per tick, round robin
static const uint32_t RELIST_EVERY_MS = 300000;    // pick up added or renamed printers
static const uint32_t COOLDOWN_MS = 5000;          // per printer, between clear POSTs
static const uint8_t POSTS_PER_MIN = 8;            // Bambuddy's own limit is 10
static const uint32_t FRESH_FOR_POST_MS = 3000;    // older than this: GET it again first
static const uint32_t QUEUE_EVERY_MS = 20000;
static uint32_t nextQueue = 0;                     // a clear brings it forward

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

// "RRGGBBAA" (Bambu's tray colours, no #) -> RGB565; alpha 00 or anything malformed: unknown.
static bool trayColor(const char *s, uint16_t &out) {
  if (!s) return false;
  const size_t n = strlen(s);
  if (n != 6 && n != 8) return false;
  for (size_t i = 0; i < n; i++) if (!isxdigit((unsigned char)s[i])) return false;
  const uint32_t v = strtoul(s, nullptr, 16);
  if (n == 8 && (v & 0xFF) == 0) return false;
  const uint32_t rgb = n == 8 ? v >> 8 : v;
  const uint8_t r = rgb >> 16, g = rgb >> 8, b = rgb;
  out = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
  return true;
}

static void readTray(JsonObjectConst t, Tray &out) {
  const char *type = t["tray_type"] | "";
  const char *sub = t["tray_sub_brands"] | "";
  out.loaded = type[0] != 0;
  if (!out.loaded) return;
  copyAscii(out.type, sizeof out.type, sub[0] ? sub : type);
  out.hasColor = trayColor(t["tray_color"] | "", out.color);
}

// Bambu's tray numbers (tray_now, ams_mapping): AMS n tray t is n*4+t, 254 the external spool,
// 255 none. Our slot, or -1 for none or a tray of another AMS.
static int8_t traySlot(int v) {
  if (v == 254) return TRAY_EXT;
  if (v >= 0 && v < 4) return v;
  return -1;
}

static int16_t whole(JsonVariantConst v) { return v.is<float>() ? (int16_t)lroundf(v.as<float>()) : -1000; }

static void readInfo(JsonObjectConst d, PrinterInfo &o) {
  const char *job = d["subtask_name"] | "";
  copyAscii(o.job, sizeof o.job, job[0] ? job : (d["current_print"] | ""));
  o.layer = d["layer_num"].is<int>() ? d["layer_num"].as<int>() : -1;
  o.layers = d["total_layers"].is<int>() ? d["total_layers"].as<int>() : -1;
  JsonObjectConst t = d["temperatures"];
  o.nozzle = whole(t["nozzle"]);
  o.nozzleTarget = whole(t["nozzle_target"]);
  o.bed = whole(t["bed"]);
  o.bedTarget = whole(t["bed_target"]);
  JsonArrayConst ams = d["ams"];
  o.amsCount = min<size_t>(ams.size(), 255);
  if (o.amsCount) {
    int i = 0;
    for (JsonObjectConst tr : ams[0]["tray"].as<JsonArrayConst>()) {
      if (i >= 4) break;
      readTray(tr, o.trays[i++]);
    }
  }
  JsonArrayConst vt = d["vt_tray"];
  if (vt.size()) readTray(vt[0], o.trays[TRAY_EXT]);
  o.trayNow = d["tray_now"].is<int>() ? traySlot(d["tray_now"].as<int>()) : -1;
  o.jobSlots = 0;
  for (JsonVariantConst m : d["ams_mapping"].as<JsonArrayConst>()) {
    const int8_t s = m.is<int>() ? traySlot(m.as<int>()) : -1;
    if (s >= 0) o.jobSlots |= 1 << s;
  }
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
    filter["subtask_name"] = true;
    filter["current_print"] = true;
    filter["layer_num"] = true;
    filter["total_layers"] = true;
    filter["temperatures"]["nozzle"] = true;
    filter["temperatures"]["nozzle_target"] = true;
    filter["temperatures"]["bed"] = true;
    filter["temperatures"]["bed_target"] = true;
    filter["tray_now"] = true;
    filter["ams_mapping"] = true;
    JsonObject tf = filter["ams"].add<JsonObject>()["tray"].add<JsonObject>();
    for (JsonObject t : {tf, filter["vt_tray"].add<JsonObject>()}) {
      t["tray_type"] = true;
      t["tray_color"] = true;
      t["tray_sub_brands"] = true;
    }
    JsonObject hf = filter["hms_errors"].add<JsonObject>();   // applies to every element
    hf["severity"] = true;
    hf["description"] = true;
    hf["full_code"] = true;
    hf["code"] = true;
    JsonDocument doc;
    if (!deserializeJson(doc, h.getStream(), DeserializationOption::Filter(filter)) && doc.is<JsonObject>()) {
      copyAscii(r.state, sizeof r.state, doc["state"] | "");
      r.connected = doc["connected"] | false;
      r.awaiting = doc["awaiting_plate_clear"] | false;
      r.progress = doc["progress"].is<float>() ? (int8_t)constrain(doc["progress"].as<float>(), 0.0f, 100.0f) : -1;
      r.remaining = doc["remaining_time"].is<float>() ? (int16_t)doc["remaining_time"].as<float>() : -1;
      readInfo(doc.as<JsonObjectConst>(), r.info);
      // The most severe notification (lowest level number; unknown levels count as info).
      for (JsonObject e : doc["hms_errors"].as<JsonArray>()) {
        if (r.hmsCount < 255) r.hmsCount++;
        int sev = e["severity"] | 4;
        if (sev < 1 || sev > 4) sev = 4;
        if (r.hmsSeverity && sev >= r.hmsSeverity) continue;
        r.hmsSeverity = sev;
        const char *d = e["description"] | "";
        if (d[0]) copyAscii(r.hms, sizeof r.hms, d);
        else {
          char m[64];
          const char *code = e["full_code"] | "";
          if (code[0]) snprintf(m, sizeof m, "HMS %s", code);
          else if (e["code"].is<const char *>()) snprintf(m, sizeof m, "HMS %s", e["code"].as<const char *>());
          else if (e["code"].is<long long>()) snprintf(m, sizeof m, "HMS %lld", e["code"].as<long long>());
          else strlcpy(m, "HMS (no code)", sizeof m);
          copyAscii(r.hms, sizeof r.hms, m);
        }
      }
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

// ---------- the queue ----------

static QueueSnap queueShared;                         // what bbQueueCopy hands out
static portMUX_TYPE queueLock = portMUX_INITIALIZER_UNLOCKED;
static QueueSnap queueWork;                           // the task fills this one

void bbQueueCopy(QueueSnap &out) {
  portENTER_CRITICAL(&queueLock);
  out = queueShared;
  portEXIT_CRITICAL(&queueLock);
}

static uint16_t hexColor(const char *s, bool &ok) {
  ok = s && s[0] == '#' && strlen(s) >= 7;
  if (!ok) return 0;
  const uint32_t v = strtoul(s + 1, nullptr, 16) >> (strlen(s) >= 9 ? 8 : 0);   // #RRGGBB or #RRGGBBAA
  const uint8_t r = v >> 16, g = v >> 8, b = v;
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

// The file name without its slicer suffix.
static void jobName(char *dst, size_t n, const char *archive, const char *library) {
  copyAscii(dst, n, archive && archive[0] ? archive : library && library[0] ? library : "?");
  for (const char *suffix : {".gcode.3mf", ".3mf", ".gcode"}) {
    const size_t l = strlen(dst), sl = strlen(suffix);
    if (l > sl && !strcasecmp(dst + l - sl, suffix)) { dst[l - sl] = 0; break; }
  }
}

static void fetchQueue() {
  WiFiClient c;
  HTTPClient h;
  QueueSnap &q = queueWork;
  q.ok = false;
  q.total = 0;
  q.count = 0;
  int http = -1;
  if (begin(h, c, "/api/v1/queue/?status=pending,printing")) {
    http = h.GET();
    note(http);
    if (http == 200) {
      // About 2 KB a job, nearly all of it settings the board has no use for.
      JsonDocument filter;
      JsonObject e = filter.add<JsonObject>();
      for (const char *k : {"printer_id", "printer_name", "target_model", "status", "position", "archive_name",
                            "library_file_name", "print_time_seconds", "filament_color", "scheduled_time", "manual_start"})
        e[k] = true;
      JsonDocument doc;
      if (!deserializeJson(doc, h.getStream(), DeserializationOption::Filter(filter)) && doc.is<JsonArray>()) {
        // Printing first, then pending by position; the rest are counted but not kept.
        for (int pass = 0; pass < 2; pass++) {
          const size_t from = q.count;
          for (JsonObject j : doc.as<JsonArray>()) {
            const bool printing = !strcmp(j["status"] | "", "printing");
            if (pass == 0) q.total++;
            if (printing != (pass == 0)) continue;
            if (q.count >= MAX_QUEUE) continue;
            QueueJob &o = q.jobs[q.count++];
            o = QueueJob();
            o.printing = printing;
            o.printerId = j["printer_id"].is<int>() ? j["printer_id"].as<int>() : -1;
            if (o.printerId >= 0) copyAscii(o.printer, sizeof o.printer, j["printer_name"] | "?");
            else {
              char m[40];
              snprintf(m, sizeof m, "any %s", j["target_model"] | "printer");
              copyAscii(o.printer, sizeof o.printer, m);
            }
            jobName(o.name, sizeof o.name, j["archive_name"] | "", j["library_file_name"] | "");
            o.position = j["position"] | 0;
            o.seconds = j["print_time_seconds"].is<float>() ? (int32_t)j["print_time_seconds"].as<float>() : -1;
            o.manual = j["manual_start"] | false;
            o.scheduled = !j["scheduled_time"].isNull();
            o.color = hexColor(j["filament_color"] | "", o.hasColor);
          }
          if (pass == 1)   // pending in queue order
            std::sort(q.jobs + from, q.jobs + q.count,
                      [](const QueueJob &a, const QueueJob &b) { return a.position < b.position; });
        }
        q.ok = true;
      }
    }
    h.end();
  }
  portENTER_CRITICAL(&queueLock);
  if (q.ok) {
    q.have = true;
    queueShared = q;
  } else {
    queueShared.ok = false;   // keep the last good list, marked old
  }
  portEXIT_CRITICAL(&queueLock);
  BbResult r;
  r.kind = BbKind::Queue;
  r.ok = q.ok;
  r.http = http;
  post(r);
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
  if (r.ok) nextQueue = millis() + 4000;   // the next job moves from pending to printing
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
    if (listed && (int32_t)(now - nextQueue) >= 0) {
      fetchQueue();
      nextQueue = millis() + QUEUE_EVERY_MS;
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

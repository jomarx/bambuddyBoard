#include "protocol.h"
#include "net.h"
#include "portal.h"
#include "bambuddy.h"
#include <ArduinoJson.h>

static char lineBuf[1024];
static size_t lineLen = 0;
static bool overflow = false;

static const char *LED_NAMES[LED_MODES] = {"off", "status"};

void protocolBegin() {
  Serial.setRxBufferSize(2048);
  Serial.begin(115200);
}

void protocolSendHello() {
  Serial.printf("{\"type\":\"hello\",\"fw\":\"%s\",\"app\":\"bambuddyBoard\"}\n", FW_VERSION);
}

void protocolSendSettings() {
  const Settings &s = g_settings;
  Serial.printf("{\"type\":\"cfg\",\"brightness\":%u,\"rot\":%u,\"dim\":%u,\"off\":%u,\"led\":\"%s\",\"ledlvl\":%u}\n",
                s.brightness, s.rot, s.dim, s.off, LED_NAMES[(int)s.led], s.ledLevel);
}

static void sendErr(const char *msg) {
  JsonDocument d;
  d["type"] = "err";
  d["msg"] = msg;
  serializeJson(d, Serial);
  Serial.print('\n');
}

// The board's network state. The Wi-Fi password and the API key never leave the board.
void protocolSendNet() {
  const NetSettings &n = netSettings();
  JsonDocument d;
  d["type"] = "net";
  d["configured"] = n.configured();
  d["ssid"] = n.ssid;
  d["host"] = n.host;
  d["port"] = n.port;
  d["keySet"] = n.key[0] != 0;
  d["dhcp"] = n.ip == 0;
  if (n.ip) {
    d["fixedIp"] = IPAddress(n.ip).toString();
    d["gw"] = IPAddress(n.gw).toString();
    d["mask"] = IPAddress(n.mask).toString();
  }
  d["ip"] = netLocalIp();
  d["wifi"] = netWifiState();
  d["rssi"] = netRssi();
  d["bambuddy"] = bbReachable() ? "reachable" : "not reached";
  d["http"] = bbLastHttp();
  d["setup"] = portalActive();
  if (portalActive()) d["setupSsid"] = portalSsid();   // not its password: that stays on the screen
  d["heap"] = ESP.getFreeHeap();
  d["largest"] = ESP.getMaxAllocHeap();
  serializeJson(d, Serial);
  Serial.print('\n');
}

static void sendPrinters() {
  JsonDocument d;
  d["type"] = "printers";
  JsonArray list = d["list"].to<JsonArray>();
  for (int i = 0; i < g_printerCount; i++) {
    const Printer &p = g_printers[i];
    JsonObject o = list.add<JsonObject>();
    o["id"] = p.id;
    o["name"] = p.name;
    if (!p.have) continue;
    o["state"] = p.state;
    o["connected"] = p.connected;
    o["awaiting"] = p.awaiting;
    o["progress"] = p.progress;
    o["remaining"] = p.remaining;
    o["age"] = (millis() - p.atMs) / 1000;
  }
  serializeJson(d, Serial);
  Serial.print('\n');
}

void protocolSendClear(int id, int http, bool ok, const char *msg) {
  JsonDocument d;
  d["type"] = "event";
  d["name"] = "clear";
  d["id"] = id;
  d["http"] = http;
  d["ok"] = ok;
  d["msg"] = msg;
  serializeJson(d, Serial);
  Serial.print('\n');
}

static bool parseIp(JsonObjectConst d, const char *key, uint32_t &out) {
  const char *s = d[key] | "";
  if (!*s) { out = 0; return true; }
  IPAddress a;
  if (!a.fromString(s)) return false;
  out = (uint32_t)a;
  return true;
}

static void applyWifi(JsonObjectConst d) {
  NetSettings n = netSettings();   // missing pass / key keep the saved ones
  strlcpy(n.ssid, d["ssid"] | "", sizeof n.ssid);
  if (d["pass"].is<const char *>()) strlcpy(n.pass, d["pass"], sizeof n.pass);
  if (d["key"].is<const char *>()) strlcpy(n.key, d["key"], sizeof n.key);
  strlcpy(n.host, d["host"] | "", sizeof n.host);
  n.port = constrain(d["port"] | 8000, 0, 65535);
  if (!parseIp(d, "ip", n.ip) || !parseIp(d, "gw", n.gw) || !parseIp(d, "mask", n.mask) || !parseIp(d, "dns", n.dns)) {
    sendErr("wifi: ip, gw, mask and dns must be IPv4 addresses or empty");
    return;
  }
  if (!n.ip) n.gw = n.mask = n.dns = 0;
  if (const char *why = netCheck(n)) {
    char msg[112];
    snprintf(msg, sizeof msg, "wifi: %s", why);
    sendErr(msg);
    return;
  }
  bbPause(true);   // the task reads the settings; it stops before they change under it
  netSave(n);
  protocolSendNet();
  Serial.println("{\"type\":\"restarting\"}");
  portalRestartSoon();
}

void protocolApplyConfig(JsonObjectConst d, Requests &req) {
  if (!req.config) req.before = g_settings;
  req.config = true;
  Settings &s = g_settings;
  if (d["brightness"].is<int>()) s.brightness = constrain(d["brightness"].as<int>(), 4, 255);
  if (d["rot"].is<int>()) s.rot = d["rot"].as<int>() & 3;
  if (d["dim"].is<int>()) s.dim = constrain(d["dim"].as<int>(), 0, 3600);
  if (d["off"].is<int>()) s.off = constrain(d["off"].as<int>(), 0, 36000);
  if (d["ledlvl"].is<int>()) s.ledLevel = constrain(d["ledlvl"].as<int>(), 0, 255);
  if (d["led"].is<const char *>()) {
    for (int i = 0; i < LED_MODES; i++)
      if (!strcmp(d["led"], LED_NAMES[i])) s.led = (LedMode)i;
  }
}

static void handleLine(const char *line, Requests &req) {
  JsonDocument doc;
  if (deserializeJson(doc, line)) { sendErr("bad json"); return; }
  const char *type = doc["type"] | "";
  if (!strcmp(type, "hello")) { protocolSendHello(); protocolSendSettings(); return; }
  if (!strcmp(type, "ping")) { Serial.println("{\"type\":\"pong\"}"); return; }
  if (!strcmp(type, "cfg")) { protocolApplyConfig(doc.as<JsonObjectConst>(), req); return; }
  if (!strcmp(type, "wifi")) { applyWifi(doc.as<JsonObjectConst>()); return; }
  if (!strcmp(type, "net")) { protocolSendNet(); return; }
  if (!strcmp(type, "printers")) { sendPrinters(); return; }
  if (!strcmp(type, "setup")) { req.setup = (doc["open"] | true) ? 1 : 0; return; }
  sendErr("unknown type");
}

void protocolPoll(Requests &req) {
  while (Serial.available()) {
    const char c = Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      if (!overflow && lineLen) {
        lineBuf[lineLen] = 0;
        handleLine(lineBuf, req);
      } else if (overflow) {
        sendErr("line too long");
      }
      lineLen = 0;
      overflow = false;
      continue;
    }
    if (lineLen < sizeof lineBuf - 1) lineBuf[lineLen++] = c;
    else overflow = true;
  }
}

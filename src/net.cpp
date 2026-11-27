#include "net.h"
#include "portal.h"
#include <WiFi.h>
#include <Preferences.h>

static NetSettings cfg;
static bool running = false;

const NetSettings &netSettings() { return cfg; }

const char *netWifiState() {
  if (!running) return "off";
  return WiFi.status() == WL_CONNECTED ? "connected" : "connecting";
}

int netRssi() { return running && WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0; }

String netLocalIp() { return running && WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String(""); }

static void load() {
  Preferences p;
  p.begin("bbnet", true);
  if (p.getBytesLength("cfg") == sizeof(NetSettings)) p.getBytes("cfg", &cfg, sizeof cfg);
  p.end();
}

void netSave(const NetSettings &n) {
  cfg = n;
  Preferences p;
  p.begin("bbnet", false);
  p.putBytes("cfg", &cfg, sizeof cfg);
  p.end();
}

const char *netCheck(const NetSettings &n) {
  if (!n.ssid[0]) return "the Wi-Fi network name is missing";
  if (n.ip) {
    if (!n.gw || !n.mask) return "a fixed board IP needs the gateway and subnet mask too";
    if ((n.ip & n.mask) != (n.gw & n.mask)) return "the board IP is not in the gateway's subnet";
  }
  if (!n.host[0]) return "the Bambuddy address is missing";
  for (const char *p = n.host; *p; p++)
    if (*p <= ' ' || *p == '/' || *p == ':') return "the Bambuddy address must be a bare host or IP (no http://, no port)";
  if (!n.port) return "the Bambuddy port must be 1 to 65535";
  for (const char *p = n.key; *p; p++)
    if (*p < 33 || *p > 126) return "the API key has a space or a character that is not plain ASCII";
  return nullptr;
}

void netSuspend() {
  if (!running) return;
  WiFi.disconnect(true);
  running = false;
}

void netResume() {
  // The setup network owns the radio while it is open; portalStop() calls back here.
  if (portalActive() || running) return;
  if (!cfg.configured()) {
    if (WiFi.getMode() != WIFI_MODE_NULL) WiFi.mode(WIFI_OFF);
    return;
  }
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);   // a tap should reach Bambuddy without waiting for a sleep cycle
  if (cfg.ip) WiFi.config(IPAddress(cfg.ip), IPAddress(cfg.gw), IPAddress(cfg.mask), IPAddress(cfg.dns ? cfg.dns : cfg.gw));
  // A lost network comes back by itself; the board never restarts over it (that would also
  // reset the POST rate limits in bambuddy.cpp).
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfg.ssid, cfg.pass);
  running = true;
}

void netBegin() {
  load();
  netResume();
}

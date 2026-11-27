#pragma once
#include <Arduino.h>

// Wi-Fi: always a station on the stored network (DHCP, or a fixed address when ip is set).
// The Bambuddy client (bambuddy.cpp) uses it from its own task.

// Kept in their own NVS namespace, outside Settings, so the password and the API key are
// never part of the cfg echo or the net report.
struct NetSettings {
  char ssid[33] = "";
  char pass[65] = "";
  uint32_t ip = 0, gw = 0, mask = 0, dns = 0;   // 0 ip = DHCP
  char host[64] = "";                            // Bambuddy's address
  uint16_t port = 8000;
  char key[65] = "";                             // Bambuddy API key, empty = none

  bool configured() const { return ssid[0] && host[0]; }
};

void netBegin();                        // load the settings and join the network
void netSuspend();                      // drop the station (setup mode takes the radio)
void netResume();                       // join again after setup closed
void netSave(const NetSettings &n);     // store; the caller restarts the board to use them
// Why these settings can't be used, or nullptr when they can. Shared by the USB wifi message
// and the setup page, so both apply the same rules.
const char *netCheck(const NetSettings &n);
const NetSettings &netSettings();

const char *netWifiState();             // "off" | "connecting" | "connected"
int netRssi();                          // dBm, 0 when not connected
String netLocalIp();                    // "" when not connected

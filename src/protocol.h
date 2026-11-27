#pragma once
#include <Arduino.h>
#include "model.h"
#include <ArduinoJson.h>

// Newline-delimited JSON over USB serial (CH340), 115200 8N1. Only for setting the board up
// from a PC and for watching it; the board needs nothing on the PC to run.
//
// Host -> device
//   {"type":"hello"}                                   -> hello
//   {"type":"ping"}                                    -> {"type":"pong"}
//   {"type":"cfg","brightness":200,"rot":0,"dim":120,"off":600,"led":"status","ledlvl":60}
//       -> cfg. Every field optional; {"type":"cfg"} alone asks. rot: 0 portrait,
//       1 landscape, 2/3 flipped; dim: idle seconds before dimming (0 never); off: idle
//       seconds before the screen turns off (0 never; not while an alert is up);
//       led: "off" | "status".
//   {"type":"wifi","ssid":"...","pass":"...","host":"192.168.1.20","port":8000,"key":"...",
//    "ip":"","gw":"","mask":"","dns":""}
//       -> stores the Wi-Fi network, Bambuddy's address, the optional API key and the board's
//       address (ip empty or missing = DHCP), answers with net, then restarts the board.
//       pass / key missing keep the saved ones; "key":"" forgets the key.
//   {"type":"net"}                                     -> net
//   {"type":"printers"}                                -> printers
//   {"type":"setup","open":true|false}                 -> open or close setup on the board
//       (its own network + a page at 192.168.4.1, see portal.h); same as holding BOOT 5 s
//
// Device -> host
//   {"type":"hello","fw":"0.1.0","app":"bambuddyBoard"}         (on boot and on request)
//   {"type":"cfg",...}                                           (after hello and every cfg)
//   {"type":"net","configured":true,"ssid":"...","host":"...","port":8000,"keySet":true,
//    "dhcp":true,"ip":"...","wifi":"connected","rssi":-60,"bambuddy":"reachable",
//    "http":200,"setup":false,"heap":...,"largest":...}          (never the password or key)
//   {"type":"printers","list":[{"id":4,"name":"...","state":"RUNNING","awaiting":false,
//    "progress":32,"remaining":64,"age":3}]}                     age: seconds since its status
//   {"type":"event","name":"clear","id":4,"http":200,"ok":true,"msg":"CLEARED"}
//       (every tap on a tile, sent or refused on the board: http 0 = refused)
//   {"type":"err","msg":"..."}

struct Requests {
  bool config = false;    // a cfg message arrived
  Settings before;        // settings before the first cfg in this poll
  int setup = -1;         // 1 = open setup on the board, 0 = close it
};

void protocolBegin();
void protocolPoll(Requests &req);
// A cfg message's fields into g_settings (USB, or the settings page in webui.cpp); main.cpp
// applies the side effects and saves.
void protocolApplyConfig(JsonObjectConst d, Requests &req);
void protocolSendHello();
void protocolSendSettings();
void protocolSendNet();
void protocolSendClear(int id, int http, bool ok, const char *msg);

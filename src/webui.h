#pragma once
#include <Arduino.h>
#include "protocol.h"

// A settings page served by the board on the home network: http://<board ip>/ .
// Display and LED settings only (the same fields as the USB cfg message); Wi-Fi and
// Bambuddy stay in the setup network (portal.h), so no password ever goes through here.
//   GET  /              the page
//   GET  /api/state     {"cfg":{...},"fw":"...","ip":"...","printers":[...]}
//   POST /api/settings  JSON body with any cfg fields -> the new cfg
//   POST /api/test      {"led":"new"|"two"|"hms"|"cleared"|"failed"|"offline"}: plays that LED pattern
//   POST /api/hms       {"slot":0,"id":5,"key":123,"ignore":true}: ignore a printer's notification on the board (or show it again)
// Changes only by a JSON POST whose Host header is the board's own address, so another
// web page open in a browser on the network can't change settings behind the user's back.
// Stopped while setup is open (the setup page has port 80 then).

void webuiStart();
void webuiStop();
void webuiLoop(Requests &req);

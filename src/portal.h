#pragma once
#include <Arduino.h>

// Setup on the board itself, from a phone: the board opens its own network
// "bambuddyBoard-XXXX" (WPA2, a fresh 8-digit password shown on its screen), answers every
// DNS name with itself so a phone opens the page, and serves a form at 192.168.4.1 for the
// Wi-Fi network, Bambuddy's address and port, an optional API key and an optional fixed IP.
// Saving stores them and restarts the board. Nothing changes until then: Cancel on the
// screen just closes the setup network.

void portalStart();
void portalStop();
void portalLoop();
bool portalActive();
const char *portalSsid();
const char *portalPass();
int portalClients();        // phones joined to the setup network
// Settings were stored (here or over USB): the board restarts in a moment to use them.
void portalRestartSoon();
bool portalRestarting();

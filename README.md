# bambuddyBoard

A touch panel for a Bambuddy print farm, on the 2.8" ESP32-32E
display board (E32R28T: ST7789 240x320, XPT2046 touch). It shows a tile per printer and clears a
printer's plate when you tap its tile, so the next queued job can start. It talks to Bambuddy itself
over Wi-Fi; no PC is needed once it's set up.

Forked from claudeBoard (the Claude usage meter on the same board).

## What it shows

- **Printers**: up to 8 tiles. A printing tile shows its percent, the time left and a progress bar;
  others say idle, finished, failed, paused or offline. A tile whose printer is awaiting a plate clear
  turns amber and says "Clear plate". Only that tile does anything when tapped.
- **Network**: Wi-Fi, signal, the board's IP (DHCP or fixed), Bambuddy's address, the last HTTP reply,
  whether an API key is set, firmware, free memory.
- The back LED pulses amber while any plate waits, flashes green when a clear went through and red
  when it failed, and breathes dim blue while Bambuddy can't be reached.

A tap's result shows in a banner along the bottom for 4 seconds: `CLEARED`, the HTTP status Bambuddy
answered with, or why the board didn't send anything ("nothing to clear", "no status, not sent",
"just sent, wait 5 s", "too many, wait a minute").

## Safety rules

- Only a printer that Bambuddy says is awaiting a plate clear can be cleared, and only on a status at
  most 3 seconds old (the board fetches it again right before the POST if it's older). A status over
  30 s old makes the tile say "no status" and a tap sends nothing.
- At most one clear per printer every 5 s, and 8 a minute in all (Bambuddy allows 10).
- When the screen is dimmed, the first touch only wakes it.
- The printer list is read with a JSON filter: only id and name are kept. The list also carries each
  printer's access code, which never reaches the board's memory or screen.

## Setup

From a phone: hold BOOT for 5 seconds (or power up a board with nothing stored). The board opens a
Wi-Fi network `bambuddyBoard-XXXX` with an 8-digit password shown on the screen. Join it, open
192.168.4.1, and fill in the Wi-Fi network, Bambuddy's address and port (8000 by default), an API key if
Bambuddy has auth on, and optionally a fixed IP. Save restarts the board.

From a PC over USB (115200 baud, one JSON message per line; see `src/protocol.h`):

```
{"type":"wifi","ssid":"MyWifi","pass":"...","host":"192.168.1.20","port":8000}
{"type":"net"}
{"type":"printers"}
{"type":"cfg","rot":3,"brightness":120,"dim":120,"led":"status","ledlvl":60}
```

## Build

```
pio run                                        # e32r28t (touch)
pio run -e e32r28t -t upload --upload-port COM12
pio device monitor                             # 115200
node tools/fake_bambuddy.js 8000               # a fake Bambuddy with five printers, for testing
```

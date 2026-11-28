# bambuddyBoard

A touch panel for a Bambuddy print farm, on the 2.8" ESP32-32E
display board (E32R28T: ST7789 240x320, XPT2046 touch). It shows a tile per printer and clears a
printer's plate when you tap its tile, so the next queued job can start. It talks to Bambuddy itself
over Wi-Fi; no PC is needed once it's set up.

Forked from claudeBoard (the Claude usage meter on the same board).

## What it shows

- **Printers**: up to 8 tiles. A printing tile shows its percent, the time left and a progress bar;
  others say idle, finished, failed, paused or offline. A tile whose printer is awaiting a plate clear
  turns amber and says "Clear plate"; a tap on it clears the plate. A tap on any other tile opens that
  printer's details (below). The header names the
  printer that will finish first and its time left ("Next done: A1 MINI JOM in 12m"; paused printers
  don't count).
- **Printer notifications** (the HMS messages a printer shows on its own screen, as Bambuddy passes
  them on): the tile gets a frame, red for fatal/serious and amber for common, with the message along
  the bottom. The printer's details show the whole message (a tile waiting for a plate clear still
  clears on a tap). A new one wakes the screen and flashes the LED red. The LED then blinks red once
  per printer with a notification, then the amber plate blinks in the same cycle, for as long as the
  printer reports it. Clear it on the printer or in Bambuddy; the board only shows it. Info-level ones
  get a grey frame and no LED. A tile that is waiting for a plate clear keeps its "Clear plate" face
  and gets only the frame (dark if it isn't red); a tap still clears it, and the notice can be read
  after that or on the settings page.
- **Ignoring a notification**: tap its tile, then the details' "Ignore" button, or press Ignore
  next to it on the settings page. The tile and the
  LED then go back to normal for that printer. Bambuddy and the printer still have it; the board just
  stops showing it until it changes (other text or severity) or is gone for a minute and comes back.
  A missed poll or an info-level notice coming and going doesn't bring it back. The details show an
  ignored one dimmed, with a "Show again" button. A restart forgets what was ignored.
- **A printer's details**: its state and percent, time left, the job's name, layer, nozzle and bed
  temperatures, its notification, and a card per filament slot in the filament's colour: A1-A4 of the
  AMS and Ext (the spool on the back; alone when there is no AMS), each with the type or sub-brand
  ("PETG HF"). The slot feeding the nozzle has a white frame and says "now"; other slots the job uses
  say "job". "?" means the printer didn't report a colour. Only the first AMS is shown. < and > (or the
  dots) go to the other printers; a tap anywhere else, or BOOT, goes back to the tiles, and so does the
  screen dimming. The settings page's /api/state carries the same data.
- **Queue**: Bambuddy's print queue, read only. Printing jobs first (with the printer's percent, time
  left and a thin bar), then the waiting ones in queue order (print time, or "manual start",
  "scheduled", or "plate to clear" when their printer is waiting for one). Each job shows its filament
  colour and its printer, or "any A1 Mini" when it isn't assigned yet. Refreshed every 20 s and right
  after a clear. A tap on the list shows the next screenful; the board keeps the first 16 jobs. The
  settings page lists the queue too.
- **Network**: Wi-Fi, signal, the board's IP (DHCP or fixed), Bambuddy's address, the last HTTP reply,
  whether an API key is set, firmware, free memory.
- The back LED blinks amber at full brightness when a plate needs clearing: a fast burst first, then
  one blink per waiting printer and a pause. It keeps blinking until that printer's tile is tapped, even
  if the status goes stale (the tile then stays amber and says "no status", and a tap dismisses it). A
  plate cleared somewhere else (Bambuddy's page, the printer, another device) shows as an amber
  "cleared" tile; it ends by itself once Bambuddy has said cleared for a minute (each printer's status
  is read every few seconds), or sooner with a tap. A clear that went through blinks green three
  times; a failed one blinks red and the alert stays. A dim blue pulse means Bambuddy can't be reached.

A tap's result shows in a banner along the bottom for 4 seconds: `CLEARED`, the HTTP status Bambuddy
answered with, or why the board didn't send anything ("just sent, wait 5 s", "too many, wait a
minute").

## Prints started outside Bambuddy's queue

Bambuddy only asks for a plate clear after a job it dispatched from its queue. A print started from Bambu
Studio or the printer's own screen finishes as FINISH with awaiting_plate_clear false (checked
2026-11-27), so its tile just says finished: no amber tile, no LED, and nothing to clear from the board.

## Safety rules

- Only a printer that Bambuddy says is awaiting a plate clear can be cleared, and only on a status at
  most 3 seconds old (the board fetches it again right before the POST if it's older). A status over
  30 s old makes the tile say "no status" and a tap sends nothing.
- At most one clear per printer every 5 s, and 8 a minute in all (Bambuddy allows 10).
- When the screen is dimmed, the first touch only wakes it.
- The printer list is read with a JSON filter: only id and name are kept. The list also carries each
  printer's access code, which never reaches the board's memory or screen.

## Settings page

Once the board is on your network, open http://<board IP>/ (the Network screen shows the IP) from a
phone or PC: brightness, screen orientation, dim after, screen off after, the LED and its level, plus a
list of the printers (with their notifications and an Ignore/Show button) and the queue. "Test the LED" plays each LED pattern;
"Printer notice" puts a made-up notification on the first printer's tile for 20 s. Changes save on the board as you make them. Wi-Fi and Bambuddy settings aren't
on this page; they stay in the setup network below, so no password goes over your home network. Anyone
on your network can open the page: it only changes display settings.

The screen dims after 2 minutes without a touch and turns off after 10 (it stays dimmed while a plate
waits). The first touch on a dimmed or dark screen only wakes it.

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
{"type":"cfg","rot":3,"brightness":120,"dim":120,"off":600,"led":"status","ledlvl":60}
```

## Build

```
pio run                                        # e32r28t (touch)
pio run -e e32r28t -t upload --upload-port COM12
pio device monitor                             # 115200
node tools/fake_bambuddy.js 8000               # a fake Bambuddy with five printers, for testing
```

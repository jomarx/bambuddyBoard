# bambuddyBoard

A Bambuddy plate-clear panel on a 2.8" ESP32-32E display board (E32R28T, ST7789 240x320, XPT2046 touch).
Firmware only, in `src/` (PlatformIO, Arduino, TFT_eSPI configured in `platformio.ini`). The board talks
HTTP to a Bambuddy server over Wi-Fi; USB serial (newline-delimited JSON, `src/protocol.h`) is only for
setup and watching. Forked 2026-11-27 from claudeBoard (remote `claudeBoard`); the companion is gone.

## Commands

There is no test suite or linter; verification is building, flashing and looking at the board.

```
pio run                                        # build default env (e32r28t, touch)
pio run -e e32r28t -t upload --upload-port COM12
pio device monitor                             # 115200; hello/cfg/net/printers/event JSON
node tools/fake_bambuddy.js 8000               # fake Bambuddy, 5 printers, stdin commands (await N, fail N CODE, ...)
```

## Architecture

- `main.cpp` (loop() on core 1) owns the screen and the UI's copy of the printers (`g_printers`,
  `model.h`). Each pass: USB messages, the setup portal, results from the Bambuddy task, input, dim,
  banner timeout, LED, then `uiRender()` only if `dirty`.
- `bambuddy.cpp`: one FreeRTOS task on core 0 does all HTTP. **Nothing mutable is shared with loop()**:
  loop() sends an intent (`bbRequestClear(slot)`, with the printer id) on one queue; the task posts
  complete `BbResult` records (list, one status, a clear's outcome, link up/down) on another. The task
  alone owns the rate limits (5 s per printer, 8 POSTs a minute) and the decision to POST. The only
  cross-task reads are `bbReachable()`/`bbLastHttp()` (volatile ints) and `netSettings()`, which only
  changes right before a restart (the task is paused first).
- Clear gating, twice: the UI refuses a tap unless the tile's status is fresh (< 30 s,
  `STATUS_FRESH_MS`) and awaiting; the task refuses unless its own status is <= 3 s old (it GETs again
  if not) and awaiting. Refusals come back as a Clear result with http 0 and show as a grey banner;
  nothing was sent. Keep both gates when changing either side.
- Polling: the list (`GET /api/v1/printers/`, trailing slash required, filtered to id/name because it
  also carries access codes) at start and every 5 min; one printer's status every 1.5 s, round robin.
  `useHTTP10(true)` so replies are never chunked and ArduinoJson reads the stream directly.
  The queue (`GET /api/v1/queue/?status=pending,printing`, ~1.8 KB a job, filtered) every 20 s and 4 s
  after a good clear. It doesn't fit a `BbResult`, so the task fills a `QueueSnap` under a spinlock and
  posts a `BbKind::Queue` result; main.cpp copies it into `g_queue` (`bbQueueCopy`). Read only.
- `net.cpp`: station only, DHCP unless a fixed IP is stored; NVS namespace `bbnet` holds `NetSettings`
  (ssid, pass, host, port, API key, optional ip/gw/mask/dns). Password and key never leave the board.
  Wi-Fi loss is left to auto-reconnect: the board never restarts by itself (that would reset the limits).
- `portal.cpp`: BOOT held 5 s, USB `setup`, or nothing stored opens AP `bambuddyBoard-XXXX` with a form
  at 192.168.4.1; the Bambuddy task is paused while it's open. Saving (or a USB `wifi` message) stores
  and restarts.
- `ui.cpp`: band sprite (76.8 KB, two halves per frame), views Printers / Queue / Network / Setup. Tile grid
  adapts to the count and rotation (`gridShape`). The result banner replaces the nav bar for 4 s.
- Detail (`View::Detail`, not pageable, over Printers like Setup; slot in `g_ui.detail`, printer id in
  `detailId` so `applyList` can follow it or fall back to the tiles): a tap on a tile that isn't awaiting
  (or isn't fresh) opens it; < > step printers (`stepPage` while shown), header/content tap or BOOT
  short go back, and so does dimming (`setScreenLevel`). `handleTap` hit-tests `shown`. Data is
  `PrinterInfo` (`model.h`), filled by `readInfo` in bambuddy.cpp from the same status GET: job,
  layers, temperatures, `ams[0].tray[0..3]` and `vt_tray[0]` (type, sub-brand, colour "RRGGBBAA" without
  #, alpha 00 = unknown), `tray_now` and `ams_mapping` (Bambu tray numbers: AMS n tray t = n*4+t, 254
  external, 255 none). Checked against the live farm via /api/state 2026-11-28; not yet seen on the glass.
- `webui.cpp`: settings page on port 80 at the board's station IP (display/LED fields only, through
  `protocolApplyConfig`, so USB and the page share one path). Changes only by JSON POST with Host = the
  board's IP (no CSRF, no DNS rebinding). Stopped while setup is open, since the portal has port 80 then.
- Screen: dim after `dim` s, off after `off` s idle (`setScreenLevel` in main.cpp); a latched alert keeps
  it at dimmed. Each printer's `alert` latches when it starts awaiting; a tap ends it (a clear that went
  through, or a dismiss when there's nothing to clear), and so does `ALERT_DROP_MS` (60 s) of fresh
  statuses all saying not awaiting (cleared elsewhere; `clearedSinceMs`, a stale gap restarts it).
  A stale status alone never ends it. The LED blinks per alert. Seen 2026-11-28 on two plates cleared
  outside the board: both alerts ended 68-73 s after Bambuddy first said not awaiting (60 s plus the
  7.5 s status round robin).
- `settings.cpp`: NVS namespace `bbb` (brightness, rot, dim, off, led, ledlvl). A new setting goes in
  `Settings` (`model.h`), `protocolApplyConfig`/`protocolSendSettings` (`protocol.cpp`), `settings.cpp`, and the page (`webui.cpp`).

## Bambuddy API (checked against the live server 2026-11-27)

- `GET /api/v1/auth/status` -> `{"auth_enabled":false}` on this install: no key needed, but the board
  sends `X-API-Key` when one is stored.
- `GET /api/v1/printers/{id}/status` is 2.4-4.2 KB: state (RUNNING, PREPARE, SLICING, PAUSE, FINISH,
  FAILED, IDLE), connected, progress, remaining_time (minutes), awaiting_plate_clear, ...
- Status `hms_errors`: [{code, attr, module, severity, actions, job_id, full_code, description}]. Seen
  2026-11-27 on printer 5 (a1 jom) while RUNNING: severity 2, "The resonance frequency of the X axis is
  low. The timing belt may be loose." The board keeps the count and the most severe one's text
  (`Printer::hms`, 80 chars); `POST .../hms/clear` exists but the board never calls it. Ignoring one is
  board-only, in RAM: `Printer::hmsIgnored` holds the `hmsKey()` (FNV of text + severity, not the
  count) that was ignored, and `hmsShown()` gates the tile frame, the LED and the new-notice flash.
  A notice counts as new (flash, ignore dropped) only when its key changes or it was gone
  `HMS_FORGET_MS` (60 s; `hmsLastKey`/`hmsGoneMs`), so a missed poll changes nothing. Set from the
  Detail screen's button (`Hit::DetailIgnore`, which acts on what the button says at the tap) or `POST /api/hms` {slot, id, key, ignore}; a slot whose printer
  id or key no longer matches is refused (409). The LED plays red (notices) then amber (plates) in one
  cycle (`alertLit` in led.cpp).
- `POST /api/v1/printers/{id}/clear-plate` (empty body): worked from the board on printer 4 on 2026-11-27; FINISH + awaiting went to RUNNING and the next queued job started. Reply body not captured yet.
- `GET /api/v1/queue/` keeps every job ever (648 on 2026-11-27); `status` takes a comma list
  (pending, printing, completed, failed, skipped, cancelled). `printer_id` null means any printer of
  `target_model`. The 4 printing jobs that day came back as 7 KB.
- Settings: require_plate_clear = true on this install.

## Hardware facts (from https://www.lcdwiki.com/2.8inch_ESP32-32E-7789)

- LCD on HSPI: SCK 14, MOSI 13, MISO 12, CS 15, DC 2, RST tied to EN, backlight GPIO 21 (high = on).
  The panel needs `TFT_INVERSION_ON` and `TFT_RGB_ORDER=TFT_BGR`.
- Touch XPT2046 on its own bus (VSPI in `src/input.cpp`): SCK 25, MOSI 32, MISO 39, CS 33, IRQ 36;
  calibrated in portrait (raw X mirrored, no swap), remapped per rotation.
- RGB LED 22/16/17 (low = on), speaker amp enable 4 (low = on, kept off), battery ADC 34, BOOT GPIO 0.
- CH340 auto-reset: DTR/RTS drive EN and GPIO0; the firmware ignores BOOT until it reads released.
- The e32n28t (no touch) env builds but has no way to clear a plate yet (BOOT only pages).

## Status (0.2.0)

Flashed 2026-11-27 (the CH340 was COM8). Set up from a phone through the setup network (fixed IP 192.168.68.200), polls all five printers on the live Bambuddy, and a tap on A1 MINI JOM's amber tile cleared its plate (banner CLEARED). Rotation 3 (landscape) checked on the glass. Settings page tested from the PC (load, save, 415 on a form post,
403 on a foreign Host). Prints started outside the queue never set awaiting_plate_clear. Queue page (2026-11-27): the board fetched the live queue (4 printing) per /api/state; its layout, pending jobs and paging not yet seen on the glass (`tools/fake_bambuddy.js` has a queue with pending, unassigned, manual and scheduled jobs, and `queue N` for paging). Ignoring the a1 jom belt notice via /api/hms checked 2026-11-27 (held across polls; 409 on a wrong key or printer id, 400/403/415); the banner button and the red-then-amber LED checked on the glass by the user; the frame on a waiting tile not yet seen. Not yet tried: the fake's failure cases (4xx/429/timeouts), landscape, the e32n28t env, the LED blinks and screen-off on the glass.

## Build notes (Windows)

- If the TFT_eSPI install fails with "filename too long", set `PLATFORMIO_WORKSPACE_DIR` to a short path.
- If building fails with `No module named intelhex`, `pip install intelhex` into PlatformIO's Python.

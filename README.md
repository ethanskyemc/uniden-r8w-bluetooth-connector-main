# Uniden R8W Bluetooth connector

Flashable Uniden detector viewer for the Waveshare ESP32-S3-Touch-AMOLED-1.91.
The original Seeed XIAO ESP32-C3 + 6x10 LED matrix build remains in git
history; this tree drives a 536×240 AMOLED HUD instead of pixel-art faces.

## Hardware

- Waveshare **ESP32-S3-Touch-AMOLED-1.91** (or the non-touch 1.91 twin)
- 1.91" AMOLED, **536 × 240**, RM67162 over QSPI
- 16 MB flash, 8 MB OPI PSRAM
- Phone re-pairing: hold **BOOT** (GPIO 0) ~3 s

This firmware is Uniden-only. Escort support required Bluetooth Classic SPP,
which was dropped with the C3 move. The recovered Escort frame codec survives
under `escort_protocol/`, but no runtime uses it.

## Current behavior

`arduino/r8w_status_monitor/r8w_status_monitor.ino`:

1. On power-up starts scanning immediately, while the panel selftest and a
   dim smiley greeting (~1.6 s) play on their own task — with a saved
   detector the reconnect is usually underway before the greeting ends, and
   a displayable alert cuts the greeting short.
2. With no saved detector, scans over NimBLE and selects the first
   connectable R3/R3W, R4/R4W, or R8/R8W advertisement, then runs the
   bond-backed, fail-closed enrollment.
3. Later boots attempt only the saved detector address, authenticated by a
   validated bond identity. Pairing a replacement detector requires a full
   flash erase after a lock is written — unless `SANDBOX_ALLOW_REPAIRING` is
   set, see below.
4. Displays detection status and auto-reconnects with a 3 s backoff whenever
   the link drops.
5. Speaks one configuration protocol over two transports: BLE for the
   companion phone app (see "Companion app" below — every display setting,
   custom screen art, K-band behavior, detector pairing, live dashboard)
   and USB serial for the desktop page `web/serial-panel.html` (see
   "Configuration over USB"). Everything persists in NVS. Nothing is
   served over WiFi: a WiFi web panel exists in the tree but is compiled
   out by default.
6. On every connect to a revision-confirmed R4/R4W or R8/R8W, silences the
   unit: speaker volume to 0 via the recovered `BTreqSETC:101=0` setting
   command (acks logged from the command-response channel). Display
   brightness should follow, but no dimmer setting index is confirmed in
   the recovered contract — capture one with the app and set
   `SANDBOX_DIMMER_SETC_INDEX`; until then the detector's display is left
   untouched. `SANDBOX_QUIET_DETECTOR_ON_CONNECT=0` disables all of it.

Display: a landscape radar HUD on the AMOLED, not the old LED faces.

- **Alert**: band (Ka / K / X / LASER), frequency, direction (R8 front / rear /
  side), and an 8-bar strength meter. Secondary alerts stack as a compact list.
- **Link**: scanning, connecting, phone re-pairing, and retry are their own
  full screens (large SCANNING / CONNECTING / PAIR PHONE / RETRY). Connected
  idle is the PPI radar ping (4 s cycle, color in Settings → Radar ping),
  centered left of the speed-limit plate, with no READY copy. The OSM street
  name sits under the scope. The posted **speed-limit** plate is drawn only
  when the companion has a limit; otherwise it is hidden. The board has no
  GNSS; the companion app looks up OpenStreetMap `maxspeed` at the phone GPS
  fix and pushes `r8w:road=65:mph:US-101`. WzSabre cannot fill this plate (its
  optional `speed_limit` is a camera-enforcement figure, not the road you are
  on). The companion can **download an offline OSM extract** (Los Angeles, or
  a box around the current GPS) so the plate still updates without cell data;
  GPS stays on the phone. The 1.91 board has a microSD slot for a later
  onboard map — not used yet.
- **Touch** (FT3168, whole panel): tap a Waze strip to dismiss it. Tap a radar
  alert to mute it for this encounter; hold to lock it out for the session
  (HUD-local — the detector speaker is already forced off). Triple-tap idle to
  play a mock Ka (front 1→8 bars, side, rear fading); tap at any time to
  cancel. The non-touch 1.91 SKU has no chip and ignores gestures.
- **Waze**: with the companion toggle on, the Pixel asks **WzSabre** for
  nearby police / camera / crash reports and pushes `r8w:waze=Police 0.4 mi`.
  Empty / `r8w:waze=clear` hides the strip. One report owns the HUD for 90 s
  from first display (identical refreshes do not extend it), then clears so a
  parked cop cannot sit on the strip forever; a dropped phone is covered by
  the same clock. Off by default. Waze's live-map HTTP feed is blocked (403);
  WzSabre is required.
- **Silent** mode still hides idle chrome down to a status dot; alerts display
  in full. Night dimming still follows the phone-relayed clock.

The 6×10 pixel-art protocol remains so the existing companion app keeps
working; the AMOLED does not draw those grids.

Muting follows detector-reported mute types, including auto-mute memory.
Explicit clear frames are authoritative, with a conservative stale-frame
safety timeout.

Ordinary alert frames are current-limited in software to about 250 mA. The
attention and laser frames are not: the default all-`#` laser screen lights
every pixel full red (~1.2 A) and the daytime Ka blip does the same
(the night blip is the top half, further scaled by the night dim).
Boot no longer
exercises those paths — it draws a dim smiley for 1.6 s (~81 mA peak) instead
of replaying K/Ka/Laser — so size the test supply for a real laser alert
rather than for what you see at startup.

## Companion app (BLE)

`app/` is a Flutter iOS/Android app that owns the everyday configuration:
a live dashboard mirroring the matrix, every setting (brightness, night
brightness, per-band colors and enables, K-band hold-off, blips,
quiet-on-connect), a 6x10 pixel editor for all 14 screens with live
preview on the physical panel, live on-panel preview while picking face
and band colors, a one-tap demo that tours every screen on the real
matrix (Screens tab ▶ — volatile, ends back on live state), the auto-dim
relay below, optional Waze police/camera/crash reports on the HUD, and
detector management (unpair/re-enroll without a flash erase).

The firmware advertises one service (`c0de0001-8f7a-...`) tunneling the
same `r8w:` line protocol USB speaks (`panel_protocol.h`), so the two can
never drift. Ownership is a first-phone lock: a never-claimed unit accepts
its first phone bond only during the **60 s after power-on**, then stops
advertising; hold **BOOT ~3 s** to open a 5-minute re-pairing window
(pulsing magenta face), which forgets the current phone. An owned unit
advertises for its owner indefinitely; other phones are refused at the
bonding layer without disturbing the detector link.

Build/test the app with the Flutter SDK: `cd app && flutter test` (unit,
widget, and full-app e2e against the in-process simulator — no hardware
needed), `flutter build apk` for Android. The simulator device is also
reachable from the app's scan screen for playing with the UI.

### Day/night auto-dim

The panel runs **full brightness in daylight and dims to `night_pct`
percent (default 25) between sunset and sunrise**. The unit has no RTC,
so the phone is its clock: `r8w:clock=<now>:<sunrise>:<sunset>` (minutes
since local midnight; `0:1440` = polar day, equal values = polar night)
seeds it, and the firmware free-runs on `millis()` and flips at the sun
times entirely on its own — no live link is needed at sunset. An unsynced
unit counts as day, i.e. behaves exactly like the pre-clock firmware.

The app relays the clock two ways: every interactive session hands it
over during the handshake, and the **auto-dim relay** (toggle on the scan
screen or in Settings → Day & night) watches passively for the panel's
advertisement. The advertisement carries a clock-synced flag in
manufacturer data (`FF FF 'R' '8' <flags>`, bit0 = synced), so a fresh
power-on is visible without connecting; the watcher then connects for a
few seconds, sends the time plus sunrise/sunset computed on-phone (NOAA
formulas from a coarse, cached location fix — nothing leaves the phone;
no fix falls back to 6:00/18:00), and disconnects. Everything it does is
narrated in the app's status card and, on Android, in the foreground
service notification that keeps it alive in the background. On iOS the
`bluetooth-central` background mode keeps the service-UUID scan running
while the app is backgrounded (a force-killed iOS app stops watching
until reopened; the next session handshake still syncs the clock).

### Waze HUD strip

The panel has no GNSS and no internet. With **Waze alerts** on (scan screen
or Settings → Waze; off by default), the Android app asks an installed
**WzSabre** plugin (`app.sabre.wzsabre`, the same source Highway Radar
uses) for nearby police / camera / crash / closure reports and pushes one
line over BLE. Waze's public live-map HTTP feed now returns 403, so the
plugin is required on a Pixel. Range is about 2 miles / 3.2 km. The
firmware expires the strip 90 s after the last push.

This is unofficial. Location is sent to WzSabre as a lat/lon + radius,
the same handshake Highway Radar uses. SABRE Plus currently replies only
to Highway Radar; official WzSabre is the plugin this app talks to.

### Offline posted limits

Overpass is used when the phone is online. Under **Posted speed limit**,
**Download Los Angeles** (or **This area**) pulls highway `maxspeed` + geometry
into app storage so the HUD plate still updates in a canyon with no cell.
GPS remains on the Pixel. If Overpass rate-limits mid-download, tap again —
finished tiles are kept. The board's microSD slot is for a later onboard
map; it is not used yet.

## Testing without hardware

`tools/host-e2e/run.sh` compiles the protocol + config stack against an
in-memory NVS fake and asserts ~90 wire-exact cases (framing, bounds,
persistence across a simulated reboot, migration, screens, events). Run it
with a filename argument to refresh `transcript.golden`, which
`app/test/transcript_test.dart` replays through the Dart codec so firmware
and app stay byte-compatible.

`tools/e2e-ble.py` (pip install bleak) is the hardware end-to-end: run it
from any BLE-capable computer next to a freshly power-cycled panel and it
exercises bonding, every command, screen previews on the real matrix, and
the live event stream.

### Bench checklist (what only real hardware can prove)

Everything above runs off-device. These need the unit, and none of them
has been exercised yet — flash this firmware and work down the list:

1. **Flash and watch the log** (115200). Expect `BLE panel: service up`,
   `ENROLLMENT …`, and `PHONE claim window closed` ~60 s later if no phone
   bonds.
2. **Claim window**: power-cycle, then connect the app (or
   `tools/e2e-ble.py`) within 60 s — it should pair and report
   `OWNER phone enrolled`. Wait past 60 s on a fresh unit and the panel
   should vanish from scans until a power-cycle or BOOT hold.
3. **BOOT hold ~3 s**: the panel shows the pulsing magenta pairing face,
   the log prints `PHONE window open`, and a second phone can take over.
   The first phone should then be refused (the app shows the
   "belongs to another phone" screen), and the detector link must stay up
   through all of it.
4. **Radio coexistence**: with the detector connected, confirm the app
   stays responsive and alerts keep flowing; a command sent while the unit
   is mid-detector-connect should be answered late, not dropped (the app
   shows "unit busy").
5. **Live edits on the matrix**: brightness slider, band colors, a painted
   screen with "Show on panel" on, and `preview=ka:7:F`.
6. **Persistence**: power-cycle and confirm settings and screen overrides
   survive; `screen-clear=all` returns the compiled art.
7. **Detector swap**: app → Unpair detector → the panel wears the scanning
   face and enrolls the next supported detector.
8. **Power**: a laser alert draws the most current of anything the panel
   does — and since the day/night change, the **daytime Ka blip draws the
   same ~1.2 A** (all 60 LEDs full red). Measure with your intended supply
   before driving with it.
9. **Auto-dim relay**: with the toggle on and the app backgrounded,
   power-cycle the panel — the phone should connect within ~10 s, the log
   prints `CLOCK synced`, and a night-time sync visibly dims the panel.
   Confirm the manufacturer-data flag flips (a second power-cycle syncs
   again; a unit left powered is left alone), that iOS keeps watching in
   the background, and that a mid-detector-connect sync is answered late
   rather than dropped.
10. **Day/night flip on the bench**: sync a clock with sunset a minute
    away (`r8w:clock=1099:360:1100` over USB serial) and watch the panel
    dim on its own; the daytime Ka blip should fill the panel, the night
    one only the top half.

## Configuration web panel (WiFi — compiled out by default)

**Nothing is served over WiFi in a default build.** The WiFi panel below
stays in the tree but compiles to empty stubs unless the firmware is built
with `SANDBOX_WEB_PANEL=1`; configuration is otherwise USB-only (next
section). When enabled: at boot the unit raises a WiFi access point — SSID
**R8W Panel**, password **r8wsetup1** — and a browser at
<http://192.168.4.1/> gets a single page (most phones pop it automatically
as a captive portal): pick **Normal** or **Silent**, and the same page
previews every screen the selected mode will draw — idle faces or the
corner pixel, each alert band at an example strength, the direction
screens, and the one-shot blips. The screen previews are rendered from the
screen art this build actually compiled in, so an edited `screen_art.h`
previews true (the two blip tiles mirror the firmware's hard-coded blip
constants instead — keep them in step if you change those); colors are
brightened for LCD visibility. Changes apply instantly and
persist in NVS: an ordinary sketch upload keeps the setting, a full flash
erase resets to normal.

To spare the battery the AP closes 5 idle minutes after the last request,
unless a client is still associated; press the XIAO's **BOOT** button to
reopen it. WiFi and BLE share the C3's one radio — with the AP up,
scanning and alerts keep working but page loads can be sluggish, and a
page load can stall for the ~10 s a blocking connection attempt takes.
Both are normal.

Build knobs (defines, same fallback pattern as the rest):
`SANDBOX_WEB_PANEL=1` compiles the panel in (default 0, fully out);
`SANDBOX_WEB_AP_SSID` / `SANDBOX_WEB_AP_PASSWORD` (under 8 characters runs
the AP open); `SANDBOX_WEB_PANEL_WINDOW_MS` (default 300000, 0 keeps the AP
up forever); `SANDBOX_WEB_PANEL_BUTTON_PIN` (default 9 = BOOT, -1 disables
the button). The panel uses only WiFi, WebServer, and DNSServer from the
esp32 core — Arduino IDE builds need nothing new from Library Manager.

## Configuration over USB (desktop website)

`web/serial-panel.html` is the wired counterpart of the WiFi panel: the
same mode cards and previews, but talking to the unit over the USB cable
through the browser Web Serial API. It is one self-contained file with no
dependencies — host it on any static site (over **https**: browsers only
expose Web Serial in secure contexts, and the page says so if opened over
plain http) or open it straight from disk, which also counts as secure;
it works offline and sends nothing anywhere but down the cable. Because
the page lives off-device, it pairs with the eventual flash-encryption
plan: nothing of it needs to be readable in flash.

Browser support is the whole story for this page: **Chrome, Edge, or Opera
on desktop** (Windows/macOS/Linux/ChromeOS). The page checks at load and,
on Safari, Firefox, Brave (Web Serial off by default), or any phone or
tablet — where no browser can do USB serial at all — it explains why and
tells the user how to program the unit anyway: from a desktop with a
supported browser, since configuration is USB-only in a default build.
On supported browsers it walks through plugging in and picking the port,
with troubleshooting for busy ports and Linux permissions.

The wire protocol (`arduino/r8w_status_monitor/serial_panel.{h,cpp}`) is
newline-framed lines prefixed `r8w:` on the same USB serial the log uses —
`r8w:ping?`, `r8w:panel?`, `r8w:link?`, `r8w:mode=normal|silent`, answered
by `r8w:pong=`, `r8w:panel=`, `r8w:link=`, `r8w:mode-ack=` JSON lines.
Unprefixed input is ignored, so typing in a serial terminal stays harmless,
and the page shows everything else the unit prints as a live device log.
A command landing while a BLE connection attempt blocks the loop (~10 s)
is answered late; the page retries with generous timeouts to cover it.
`SANDBOX_SERIAL_PANEL=0` compiles the channel out.

## Build and flash

Arduino IDE: open the sketch, install "NimBLE-Arduino" 2.5.0 (h2zero) and
"GFX Library for Arduino" (moononournation), board **ESP32S3 Dev Module**
(esp32 boards package 3.x), **Flash Size 16MB**, **PSRAM: OPI PSRAM**,
**USB CDC On Boot: Enabled**, then upload.

PlatformIO (builds the same sketch — `src_dir` points at it):

The `.venv-platformio/` virtualenv that used to hold the `pio` CLI is gone; the
downloaded toolchains under `~/.platformio/packages` are still cached, so
reinstalling the CLI is quick:

```sh
python3 -m venv .venv-platformio
.venv-platformio/bin/pip install platformio
```

Then, from the repository root:

```sh
.venv-platformio/bin/pio run                    # build
.venv-platformio/bin/pio run -t upload          # flash
.venv-platformio/bin/pio device monitor         # 115200 baud
```

K-band unmuted hold-off defaults via `SANDBOX_K_CONFIRM_MS` (500 ms, 0
disables). Posted speed limit (`r8w:road=`) is live-only and not persisted.
Waze text (`r8w:waze=`) is live-only, not persisted, and expires 90 s after
that text first appeared (a matching refresh does not extend the clock).

### Replacing the detector

Use the app's **Unpair detector** (or `r8w:unpair-detector!` over USB): the
unit forgets the detector, deletes its bond, and reopens enrollment
scanning immediately — no flash erase, and the phone owner is untouched.

`SANDBOX_ALLOW_REPAIRING` at the top of `r8w_monitor.cpp` now defaults to
**0** (reset, power-cycle, and sketch uploads all preserve the locks). It
remains as a bench-only escape hatch: at 1, every boot wipes the detector
lock, the phone owner, and every bond, so a power-cycle pairs whatever
advertises. Never ship it on.

## Flashing from another machine

Build here, then flash the merged image (all partitions in one file) at
offset **0x0** with any esptool-compatible flasher, e.g. the browser-based
<https://espressif.github.io/esptool-js/> in Chrome/Edge:

```sh
.venv-platformio/bin/python \
  ~/.platformio/packages/tool-esptoolpy/esptool.py --chip esp32c3 merge_bin \
  -o merged-flash-0x0.bin --flash_mode dio --flash_freq 80m --flash_size 4MB \
  0x0 .pio/build/seeed-xiao-esp32c3/bootloader.bin \
  0x8000 .pio/build/seeed-xiao-esp32c3/partitions.bin \
  0xe000 ~/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin \
  0x10000 .pio/build/seeed-xiao-esp32c3/firmware.bin
```

## Testing without a real detector

The mock peripheral firmware (`tools/rtach-mock-peripheral`, env `mock-c3-good`)
is no longer checked out here — restore it from git history if you need it. It
advertises as "R8w Mock" and replays a scripted alert scenario (K alert,
auto-mute, double Ka, clear) on loop, which this firmware will find and
display. Real-R8W wire behavior is hardware-unverified; the grammar comes
from the recovered R/TACH 1.0.9 app.

R3 compatibility is a user-supplied requirement that reuses this transport.
The R/TACH 1.0.9 artifact — also now only in git history — enumerates R4, R8,
R9, and AE903i names but does not contain an R3 name token. Treat R3 discovery
and wire behavior as physically unverified until a user-run R3 capture is
retained.

Escort support no longer ships here (see Hardware). The frame codec under
`escort_protocol/` is retained, and the reverse-engineering record that was in
`docs/escort-compatibility.md` is recoverable from history: that work was based
on static analysis and host-side protocol vectors, never a physical detector
test, and none of it was ever physically validated. Anything built on it should
start from that caveat.

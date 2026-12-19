# CarRemoteESP

A telematics and remote lock/unlock unit for a 2011 Honda CR-Z, built on a **Waveshare ESP32-S3-SIM7670G-4G** board (ESP32-S3R8 + SIM7670G Cat-1 modem + GNSS) with a Lemon Mobile IoT SIM. It reports position, cabin temperature and battery to **Firebase Realtime Database**, and a static web page (Firebase Hosting, `carremote-crz.web.app`) shows it on a map and sends commands. Lock/unlock will work by pressing the buttons of a spare Honda remote (transponder removed) through PhotoMOS relays, and only with commands signed in the browser.

**Current firmware:** `phase2.5-0.26` (position model: `status/lastFix`, measured-only history positions, hourly parked GPS, cell tower), published for OTA 2026-12-19 (includes 0.25, state kept through a brownout reset), not installed; the board runs `phase2.5-0.24`. See PHASE2.md and `firmware/src/app/config.h`. **Current phase:** finishing Phase 2 (power) and 2.5 (improvements); Phase 3 (fob) is next.

## Repository layout

| Path | What |
|---|---|
| `firmware/` | PlatformIO project. Env `bringup` = Phase 0 AT console; env `app` = the device firmware |
| `firmware/src/app/` | App firmware: `main.cpp` (states, check-in, commands), `firebase.*` (auth + REST), `wifi_link.*` (Wi-Fi check-ins, TLS with Google roots), `stream.*` (live command stream, cellular or Wi-Fi), `sensors.*` (gauge, BME/BMP280, SHT40, LIS2DH12), `ota.*`, `log.*` (RTC ring buffer), `status_led.*`, `config.h` (all thresholds and intervals) |
| `firmware/lib/Sim7670/` | Modem driver: AT port, power on/off (GPIO21), LTE attach, GNSS, TLS socket + HTTP/1.1 client |
| `firmware/include/secrets.example.h` | Template for `secrets.h` (Firebase device user, Wi-Fi networks). `secrets.h` is git-ignored |
| `firmware/tools/ota_publish.py` | Builds and publishes firmware to `/ota/<car>` for over-the-air update |
| `web/` | Firebase Hosting site: main page (`public/index.html`, `app.js`), graphs (`graph.html`, `graph.js`), debug page (`debug.html`, `debug.js`), data reference (`data.html`), field list (`fields.js`), battery estimates (`battery.js`), shared `common.js` / `style.css`, installable-app files (`manifest.webmanifest`, `sw.js`, icons), database rules |
| `tools/ppk_log.py` | Nordic PPK2 current logger (source meter or ampere mode, phase markers from the logic port). Runs on the PC or on the Pi trip logger |
| `tools/ppk_web.py` | Web viewer for the PPK2 run CSVs (tables, graphs, live follow); runs on the Pi as `ppk-web`, reached through playit.gg |
| `docs/` | Design and phase notes (below) |

## Documentation

| Doc | Contents |
|---|---|
| [docs/DESIGN.md](docs/DESIGN.md) | Overall design: hardware list, wiring, power budget (measured), firmware architecture, data model, security design, phase plan, risks, long-term ideas |
| [docs/PHASE0.md](docs/PHASE0.md) | Bench bring-up: board, SIM, network, GNSS checks and results |
| [docs/PHASE1.md](docs/PHASE1.md) | Firebase project setup, rules, web page, first cloud loop |
| [docs/PHASE2.md](docs/PHASE2.md) | Power states, deep sleep, sensors, PPK2 measurements, trip tests, current findings |
| [docs/PHASE2_5.md](docs/PHASE2_5.md) | Improvements A1–A9 (LED, trip state, heat, debug commands, Wi-Fi, remote log, OTA) and their test results |
| [docs/NOTES.md](docs/NOTES.md) | Your own working notes: dated entries, ideas, questions, parts |
| [docs/device-flow.html](docs/device-flow.html) | Flow chart of a wake / check-in |
| [docs/ppk2_logic_pinout.csv](docs/ppk2_logic_pinout.csv), [docs/ppk2_phase_codes.csv](docs/ppk2_phase_codes.csv) | PPK2 logic port wiring and phase codes (firmware 0.19+) |
| [docs/pin-out back.png](<docs/pin-out back.png>) | Board header pinout |
| `web/public/data.html` (on the site: `/data.html`) | Every database path and field explained |

## Quick start

From `firmware/`:

```
pio run -e app -t upload
pio device monitor
```

Publish an OTA update (from `firmware/`), then trigger it from the page's Debug panel:

```
python tools/ota_publish.py "release notes"
```

Deploy the page and rules (from `web/`):

```
firebase deploy --only database,hosting
```

Board setup for low sleep current: DIP switches **CAM, HUB, 4G off; USB on**, camera unplugged (the modem is powered from GPIO21 on demand). See PHASE2.md.

## Status (2026-12-19)

### Done
- **Phase 0, bench bring-up (2026-11-09):** board, SIM, Cat-1 data, GNSS all pass. SIM roams on Vodafone (505-03); it has also used Telstra (505-01).
- **Phase 1, cloud pipeline (2026-11-09):** Firebase Auth (device user + owner via Google), per-car ACL rules, raw-TLS HTTP client on the modem (true `PATCH`, keep-alive), live page with map, ping → pong.
- **Phase 2, power (firmware):** three states (moving / parked / shutdown), deep sleep between check-ins, motion wake (LIS2DH12) with confirmation, GPS movement detection, cabin temperature (BME280/BMP280/SHT40, auto-detected), low-battery and shutdown handling with sag filtering, history buffering while offline, trips split on the page with a per-trip table and CSV download.
- **Power measured (PPK2):** sleep floor ~7.9 mA is board hardware; ~8.3 mA parked on Wi-Fi (~15 days on a sound 3000 mAh cell), ~10–12.8 mA on cellular. Modem powered on demand via GPIO21 (0.15).
- **Phase 2.5 improvements, all built and bench-tested:** LED off in sleep and colour per phase (0.18), trip state survives power loss, cabin heat alert, board heat protection, debug commands (diag, reboot, log, fakes, resetdata, wifiscan), instant commands while moving, Wi-Fi check-ins with verified TLS and cellular fallback, RTC remote log with crash upload, OTA with rollback, settings mirrored to `/config`, debug "live" mode on external power, GPS and modem-restart watchdogs (0.16–0.17).
- **Test tooling:** `ppk_log.py` with ampere mode, phase markers on the PPK2 logic port (0.19), Raspberry Pi trip logger service.
- **Battery run on a tested 2000 mAh cell (2026-12-09/11, PPK2 + Pi):** 356 mAh in 35.9 h, 8.45 mA quiet / 9.9 mA with motion wakes, sleep floor 7.7 mA, no brownouts; ~8.6 days projected on this cell, ~12.8 on 3000 mAh. The Dec 5-8 fast drain (~52 mA) was the board, not the cell. PPK2 logic D0 wire fixed.
- **Firmware 0.20 (2026-12-13), built and published, not installed or tested yet:** back-off after failed check-ins (120 s doubling up to the mode's interval), `moved_wifi` only when a Wi-Fi scan positively saw home missing, failed check-ins kept in history as `net: "failed"`, stricter motion confirmation (200 mg, 2 samples, 3 events over ≥ 10 s), and confirmed motion at home re-checks Wi-Fi instead of alerting. Details and bench test plan in PHASE2.md.
- **Trips:** two-day 500 km trip (2026-11-17/19) and a logged evening trip (2026-11-21); fixes from them are in 0.16/0.17.

### To do
The direction is set by [docs/NOTES.md](docs/NOTES.md) (2026-12-07 notes and the reviews under them). Tags: **FW** firmware, **WEB** website, **HW** hardware, **CAR** work or measurement in the car.

**Suggested order**
1. Finish the battery run, then install 0.21 (includes 0.20) and test 0.20's changes (false motion wakes, back-off); power figures everything else depends on.
2. Website W1 + W1b (no firmware needed to start).
3. Position model and hourly GPS (P1–P5) with website W2.
4. Socket power and voltage sense (C), then the in-car trial.
5. 1 Hz tracks (P6–P9) with website W3; push alerts (E1) with W4.
6. Lock/unlock: pick a method, lock-state sensing, signed commands (B).

**0. Now: battery and power**
- [ ] Finish the 2000 mAh cell run to shutdown (~2026-12-16/18; 727 mAh used by 12-13, ~2100 mAh by the gauge) for a measured usable capacity; write it up in PHASE2.md.
- [x] **FW** False motion wakes, back-off after failed check-ins, no `moved_wifi` from "no network" alone: built in 0.20 (above).
- [ ] **FW 0.25** Install (published 2026-12-14; now via 0.26, which includes it); after the next brownout check the log for `[boot] brownout: state kept` and that tracking carried on.
- [ ] **HW** Brownouts at modem power-on with the PPK2 in series (3 on the 12-14 trip home, cell ~3.70 V): fit a 470-1000 µF low-ESR capacitor across BAT; check whether they happen without the PPK2.
- [ ] **FW 0.24** Installed 2026-12-14; on the next drive check: no `lowbatt` from a Wi-Fi wake, `[motion] home Wi-Fi weak` and tracking within ~1 min of leaving, log uploaded with "trip with late GPS fix" if the first fix takes 5 min or more.
- [ ] Slow first GPS fix even with A-GPS (7.4 min on 12-14): bench cold starts with and without A-GPS; maybe a GPS refresh every few hours when parked away from home (PHASE2.md, 12-14 trip).
- [ ] Install 0.21 (includes 0.20) by OTA after the run ends and run its bench tests (PHASE2.md): router off for 3 check-ins → no `moved_wifi`, backed-off retries, `net: failed` rows; desk tap not confirmed; 15 s shake confirmed with no alert at home; short drive raises `moved` within a couple of minutes.
- [ ] **HW** Decide the cell for the car (tested 2000 mAh now; Molicel P28A or another genuine 3000 mAh for ~12.8 days).
- [ ] **HW** 470–1000 µF low-ESR capacitor across BAT; shorter, thicker leads on the PPK2 rig.
- [ ] 7-day battery run without the PPK2.

**P. Position (NOTES §1)**
- [x] P1 **FW** `status/lastFix` `{lat, lon, ts, sats, hdop, source}`, overwritten only by a real fix. `source`: `gnss`, `home-wifi`, `cell`.
- [x] P2 **FW** History rows carry coordinates only when a fix was taken in that row; otherwise `fix: "failed"` or `"skipped"`. Stop writing `stale` repeats.
- [x] P3 **FW** Hourly GPS attempt while parked, even at home; no back-off after failures (decided 2026-12-19).
- [x] P4 **FW** Log the cell tower (`AT+CPSI?`) on cellular check-ins, for a rough position (~1–5 km) via OpenCelliD.
- *P1-P4 in `phase2.5-0.26` (published 2026-12-19), not installed or tested: see PHASE2.md. Bench test and measure the hourly GPS cost (PPK2) before relying on it.*
- [ ] P5 **HW** Fit an active external GPS antenna; measure cold-start time to fix with it against the 45 s parked timeout. Investigate AGNSS on the SIM7670G.
- [ ] P6 **FW** 1 Hz GPS sampling while moving, buffered on the device.
- [ ] P7 **FW** Send the buffer every 5–15 s as one packed write (`[t, lat×1e5, lon×1e5, kmh]`) to `/track/<trip>/<chunk>`; optional thinning (heading change > ~15° or every 50 m).
- [ ] P8 **FW** Trip index at trip end: `/trips/<id> {start, end, km, maxKmh, startPos, endPos, points}`.
- [ ] P9 **FW** While moving, status sends only changed fields, or once a minute. Measure data per driving hour against the ~0.5 MB estimate.

**B. Lock and unlock (NOTES §2)**
- [ ] B1 Get a blade-only key cut from the key code (no transponder) as the lockout backup.
- [ ] B2 Choose a method: A new remote paired as remote only (check for a DIY CR-Z pairing sequence), B relays on the door lock switch, C OBD CAN, D aftermarket central-locking module.
- [ ] B3 **CAR** If C is in the running: listen-only CAN sniff on the OBD port (ESP32-S3 TWAI + SN65HVD230) to find lock/door messages.
- [ ] B4 **HW** Lock-state sensing: lock-position switch wire in the driver's door into an optocoupler input (or from CAN).
- [ ] B5 **FW/WEB** Phase 4 signed commands: browser ECDSA P-256 key (WebCrypto, non-extractable), signed `{seq, action, exp}`, device verification, rate limits, bad-signature alert. Test with `ping` / `locate`.
- [ ] B6 **FW** Lock/unlock driver for the chosen method; unlock always allowed within a window after a remote lock; refuse lock on low battery.

**C. Car power and sensing (NOTES §3; replaces the PC817 ignition input and the Phase 6 hardwire). Step-by-step wiring worksheet with pins and parts: [DESIGN.md §2.3](docs/DESIGN.md).**
- [ ] C1 **HW** Socket plug with a short 12 V lead into a small board: 5 V regulator, TVS, fuse, and a divider to the ESP32 ADC.
- [ ] C2 **FW** Socket voltage reading: > ~9 V = ACC on, > ~13.2 V = engine running. Drop the `ign` setting's dependence on GPIO8.
- [ ] C3 **HW/FW** Instant "car on" wake: divider from the board's USB 5 V into an RTC GPIO.
- [ ] C4 **CAR** Measure ACC, running, charging (~14 V expected), idle-stop dips; set the thresholds from it.
- [ ] C5 **HW/FW** Optional: sense-only lead to permanent 12 V (OBD pin 16 or a fuse tap) through the 1 MΩ divider; resting voltage and a "car battery weak" alert.

**D. Website (NOTES "website revision")**
- [x] W1 **WEB** New layout (where / is it OK / what happened / do / settings); Debug panel to `debug.html`; battery days-left and 7-day chart; history pruning (setting, off by default); installable page; several owner accounts. *Built 2026-12-13, deployed 2026-12-19.*
- [x] W1b **WEB** `graph.html` with a shared `fields.js` (labels, units, formats) used by the graph, trip CSV and `data.html`; ranges in the URL; bands for moving/charging/low battery/no data; alert markers; CSV of what's shown. *Built 2026-12-13, deployed 2026-12-19.*
- [x] W1b **FW** `phase2.5-0.21`: `boardC`, `rh`, `wifiRssi`, `csq`, `crate`, `dataKB` on each report's history row. *Published for OTA 2026-12-14 (replaces 0.20), not installed yet.* Rows from failed check-ins (sent later) don't carry them: the RTC buffer has no room (120 points; adding them overflowed RTC memory by 1.2 KB).
- [ ] W2 **WEB** Marker from `status/lastFix` with age and quality; source icons (GPS + accuracy circle, home, cell-area circle); hourly GPS strip (needs P1–P3).
- [ ] W3 **WEB** Trip list from `/trips`, 1 Hz track on demand with speed shading, live follow while moving, day picker (needs P6–P8).
- [ ] W4 **WEB** Alerts in one timeline with acknowledge; push settings (needs E1).
- [ ] W5 **WEB** Car tile (off / ACC / running) and per-trip voltage (needs C2).
- [ ] W6 **WEB** Lock tile, hold-to-confirm Lock/Unlock, "walked away unlocked" alert (needs B4–B6).
- [ ] **WEB** Mobile data against the 200 MB plan with a month-end projection; installable (PWA manifest and service worker).

**E. Other gaps (NOTES review)**
- [ ] E1 **FW** Push alerts from the device via ntfy.sh (or a Telegram bot): moved, battery low, heat, crashed.
- [ ] E2 Write down the stolen-device response: disable the device's Firebase user, change the Wi-Fi password.
- [ ] E3 **FW** SIM data alert past a monthly threshold; reminder before plan renewal.

**Phase 2 / 2.5 leftovers**
- [ ] A2 (Phase 2.5): moved-alert suppression across a power cut on a real move.
- [ ] A7 (Phase 2.5): force `moved_wifi` (router off for two check-ins).
- [ ] A9 (Phase 2.5): corrupt-chunk and power-cut-mid-download OTA tests.
- [ ] Confirm the 0.17 fixes on a drive: `gnssRestarts` / `modemReboots`, no false `moved` alerts, `battRestMv` vs `battMv`.
- [ ] Firmware ideas from the trips: end moving mode sooner once GPS shows the car stationary (~8 mAh per trip); keep the "Wi-Fi failed recently" skip across a brownout restart; optionally lower Wi-Fi TX power to cut ~400 mA peaks.
- [ ] Phase 1 checklist items never recorded: LTE antenna unplug recovery, reset reconnect with saved token.

**Later phases** (DESIGN.md §7, adjusted for NOTES)
- [ ] **Phase 5, in-car trial:** 2 weeks unattended on the accessory socket (after C1–C4).
- [ ] **Solar (was Phase 6):** only if the in-car trial shows driving alone doesn't keep the cell up.
- [ ] **Phase 7, hardening:** TLS certificate check on the cellular path, OTA image signing (before the car install), flash encryption, BLE local unlock, final install.
- [ ] Phase 8 (optional, see DESIGN.md §8 cautions): door pop.

**Smaller items**
- [ ] Quiet hours; stretch the interval near the data cap.
- [ ] PC unit tests for the GNSS / chunked / SSE parsers.
- [ ] Wi-Fi credentials over BLE provisioning (they are compiled in now).
- [ ] Investigate: TLS session resumption on the modem, 18650 charging in heat, WS2812/board idle draw (hardware), Lemon on Telstra/Optus.

**Admin**
- [ ] Tell the insurer before the device goes in the car permanently (DESIGN.md §0.4).
- [ ] Note the SIM plan renewal date (plan started 2026-11-09).

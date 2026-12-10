# CarRemoteESP

A telematics and remote lock/unlock unit for a 2011 Honda CR-Z, built on a **Waveshare ESP32-S3-SIM7670G-4G** board (ESP32-S3R8 + SIM7670G Cat-1 modem + GNSS) with a Lemon Mobile IoT SIM. It reports position, cabin temperature and battery to **Firebase Realtime Database**, and a static web page (Firebase Hosting, `carremote-crz.web.app`) shows it on a map and sends commands. Lock/unlock will work by pressing the buttons of a spare Honda remote (transponder removed) through PhotoMOS relays, and only with commands signed in the browser.

**Current firmware:** `phase2.5-0.19` (see `firmware/src/app/config.h`). **Current phase:** finishing Phase 2 (power) and 2.5 (improvements); Phase 3 (fob) is next.

## Repository layout

| Path | What |
|---|---|
| `firmware/` | PlatformIO project. Env `bringup` = Phase 0 AT console; env `app` = the device firmware |
| `firmware/src/app/` | App firmware: `main.cpp` (states, check-in, commands), `firebase.*` (auth + REST), `wifi_link.*` (Wi-Fi check-ins, TLS with Google roots), `stream.*` (live command stream, cellular or Wi-Fi), `sensors.*` (gauge, BME/BMP280, SHT40, LIS2DH12), `ota.*`, `log.*` (RTC ring buffer), `status_led.*`, `config.h` (all thresholds and intervals) |
| `firmware/lib/Sim7670/` | Modem driver: AT port, power on/off (GPIO21), LTE attach, GNSS, TLS socket + HTTP/1.1 client |
| `firmware/include/secrets.example.h` | Template for `secrets.h` (Firebase device user, Wi-Fi networks). `secrets.h` is git-ignored |
| `firmware/tools/ota_publish.py` | Builds and publishes firmware to `/ota/<car>` for over-the-air update |
| `web/` | Firebase Hosting page (`public/index.html`, `app.js`), data reference page (`public/data.html`), database rules |
| `tools/ppk_log.py` | Nordic PPK2 current logger (source meter or ampere mode, phase markers from the logic port). Runs on the PC or on the Pi trip logger |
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

## Status (2026-12-04)

### Done
- **Phase 0, bench bring-up (2026-11-09):** board, SIM, Cat-1 data, GNSS all pass. SIM roams on Vodafone (505-03); it has also used Telstra (505-01).
- **Phase 1, cloud pipeline (2026-11-09):** Firebase Auth (device user + owner via Google), per-car ACL rules, raw-TLS HTTP client on the modem (true `PATCH`, keep-alive), live page with map, ping → pong.
- **Phase 2, power (firmware):** three states (moving / parked / shutdown), deep sleep between check-ins, motion wake (LIS2DH12) with confirmation, GPS movement detection, cabin temperature (BME280/BMP280/SHT40, auto-detected), low-battery and shutdown handling with sag filtering, history buffering while offline, trips split on the page with a per-trip table and CSV download.
- **Power measured (PPK2):** sleep floor ~7.9 mA is board hardware; ~8.3 mA parked on Wi-Fi (~15 days on a sound 3000 mAh cell), ~10–12.8 mA on cellular. Modem powered on demand via GPIO21 (0.15).
- **Phase 2.5 improvements, all built and bench-tested:** LED off in sleep and colour per phase (0.18), trip state survives power loss, cabin heat alert, board heat protection, debug commands (diag, reboot, log, fakes, resetdata, wifiscan), instant commands while moving, Wi-Fi check-ins with verified TLS and cellular fallback, RTC remote log with crash upload, OTA with rollback, settings mirrored to `/config`, debug "live" mode on external power, GPS and modem-restart watchdogs (0.16–0.17).
- **Test tooling:** `ppk_log.py` with ampere mode, phase markers on the PPK2 logic port (0.19), Raspberry Pi trip logger service.
- **Trips:** two-day 500 km trip (2026-11-17/19) and a logged evening trip (2026-11-21); fixes from them are in 0.16/0.17.

### To do
**Phase 2 / 2.5 leftovers**
- [ ] Replace the NACCON cell (≈250 mAh real, high internal resistance, causes brownouts) with a genuine low-resistance 18650 (Molicel P28A first choice).
- [ ] Repeat the PPK2 run on the new cell; add a 470–1000 µF low-ESR capacitor across BAT and use shorter, thicker leads; fix the PPK2 logic D0 (GPIO14) wire.
- [ ] 7-day battery run without the PPK2.
- [ ] Wire the PC817 ignition input (GPIO8) and set the ignition setting back to `auto`.
- [ ] A2: moved-alert suppression across a power cut on a real move.
- [ ] A7: force `moved_wifi` (router off for two check-ins).
- [ ] A9: corrupt-chunk and power-cut-mid-download OTA tests.
- [ ] Confirm the 0.17 fixes on a drive: `gnssRestarts` / `modemReboots`, no stale rows, no false `moved` alerts, `battRestMv` vs `battMv`.
- [ ] Firmware ideas from the trips: end moving mode sooner once GPS shows the car stationary (~8 mAh per trip); keep the "Wi-Fi failed recently" skip across a brownout restart; optionally lower Wi-Fi TX power to cut ~400 mA peaks.
- [ ] Phase 1 checklist items never recorded: LTE antenna unplug recovery, reset reconnect with saved token.

**Next phases** (DESIGN.md §7)
- [ ] **Phase 3, fob interface:** open the spare key, remove the transponder, wire PhotoMOS (AQY212EH) across the buttons plus fob power gating; fob driver firmware; 100-press test.
- [ ] **Phase 4, security:** browser ECDSA P-256 key enrolment (WebCrypto, non-extractable), signed `{seq, action, exp}` commands, device verification, rate limits, bad-signature alert. Lock/unlock stay refused until this lands.
- [ ] **Phase 5, in-car trial:** 2 weeks unattended on the accessory socket.
- [ ] **Phase 6, hardwire + solar:** fuse tap, input protection, buck, solar panel, measured solar mAh/day.
- [ ] **Phase 7, hardening:** TLS certificate check on the cellular path, OTA image signing, flash encryption, BLE local unlock, final install.
- [ ] Phase 8 (optional, see DESIGN.md §8 cautions): door pop.

**Smaller items (PHASE2_5.md "Later")**
- [ ] History pruning: nothing deletes old `/history` yet, though the data page says ~30 days.
- [ ] Monthly data budget (stretch the interval near the cap), quiet hours, push notifications.
- [ ] PC unit tests for the GNSS / chunked / SSE parsers.
- [ ] Wi-Fi credentials over BLE provisioning (they are compiled in now).
- [ ] Investigate: TLS session resumption on the modem, AGNSS, 18650 charging in heat, WS2812/board idle draw (hardware), Lemon on Telstra/Optus.

**Admin**
- [ ] Tell the insurer before the device goes in the car permanently (DESIGN.md §0.4).
- [ ] Note the SIM plan renewal date (plan started 2026-11-09).

---
name: new-board-setup
description: Set up a new or re-flashed Waveshare ESP32-S3-SIM7670G board, or a fresh clone of this repo, covering secrets.h, the Phase 0 bring-up console checks (chip, gauge, modem, SIM, LTE, data, GNSS), then flashing the app firmware. Use for "new board", "fresh setup", "bring-up", "flash a board", or a missing secrets.h.
---

# New board setup

Board: Waveshare ESP32-S3-SIM7670G-4G V2 (ESP32-S3R8, 16 MB flash, 8 MB PSRAM). USB-C goes
through the CH343, so the serial port is UART0 at 115200. Full detail is in `docs/PHASE0.md` and `docs/PHASE1.md`.

## 1. Secrets
If `firmware/include/secrets.h` is missing, copy it from `secrets.example.h`. **The user fills in the values**:
- `FIREBASE_API_KEY`, `FIREBASE_DB_HOST` (Firebase console, project `carremote-crz`)
- `DEVICE_EMAIL`, `DEVICE_PASSWORD` (the device's Email/Password user in Firebase Auth)
- `CAR_ID` (default `crz`), and optional `WIFI_NETWORKS`

Never type, read out, print or commit these values. `secrets.h` is git-ignored: confirm with
`git check-ignore firmware/include/secrets.h`. A new car also needs its `acl/<car>` entry
(owner and device uid). That is set by hand in the Firebase console.

## 2. Hardware
- SIM inserted the right way round. LTE and GNSS antennas fitted.
- For bring-up, **4G DIP on** (the bring-up console doesn't drive GPIO21). For battery use later,
  CAM, HUB and 4G go off (see the `sleep-check` skill).

## 3. Phase 0 console
From `firmware/`:
```
pio run -e bringup -t upload
pio device monitor
```
`pio device monitor` is interactive, so the user runs it in their terminal. Ask them to type
`!all` and paste the output. Read the results against the table in `docs/PHASE0.md` § 3:
ESP32 chip (expect S3R8), battery gauge (board V1/V2), modem UART, SIM ICCID, LTE registration
(Cat-1, band), data/HTTP 204, GNSS fix (outdoors, 1-3 min; `!gnss 300`). For any failure, give
the fix from that table (e.g. `!apn <name>`, then `!data`).

## 4. App firmware
```
pio run -e app -t upload
```
Then check the board reports in: `firebase database:get /cars/<car>/status` from `web/` should
show a fresh time and the current `FW_VERSION`. After that, updates go over the air
(`ota-release` skill).

## 5. Record
Add a dated results section to `docs/PHASE0.md` (see `phase-notes`), as in
"Results: 2026-11-09", noting board version, SIM network and band, and anything that failed.

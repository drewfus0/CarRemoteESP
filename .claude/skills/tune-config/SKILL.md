---
name: tune-config
description: Change a firmware threshold or interval in firmware/src/app/config.h (report intervals, battery limits, GPS/motion thresholds, heat limits, modem timeouts) and estimate the effect on battery life and mobile data. Use when the user wants to tune, adjust or change how often, how sensitive, or at what level the device does something.
---

# Tune config.h

All thresholds and intervals live in `firmware/src/app/config.h`. Change them only there, never as literals in `main.cpp`.

## Steps

1. **Find the constant.** Read `config.h` and pick the constant that matches what the user wants. Quote
   its current value and comment. If the user's wish maps to a **page setting** instead (parked
   interval, cabin heat alert level, ignition mode), say so: those change from the page,
   and `config.h` only holds the default and the limits (`DEFAULT_PARKED_INTERVAL_S`,
   `MIN_/MAX_PARKED_INTERVAL_S`, `HOT_ALERT_DEFAULT_C`).

2. **Check related constants** so the change stays consistent, for example:
   - `LOW_BATT_MV` > `SHUTDOWN_MV`, both with `BATT_HYSTERESIS_MV`; `BATT_SAG_CONFIRM_S` filters radio-load sag.
   - `BOARD_HOT_C` > `BOARD_HOT_CLEAR_C`, `BOARD_CRIT_C` > `BOARD_CRIT_CLEAR_C`, crit > hot.
   - `GNSS_FIX_TIMEOUT_S` < `PARKED_AWAKE_LIMIT_S`; `MODEM_BOOT_TIMEOUT_MS` < `MODEM_RETRY_MS`.
   - Motion: `MOTION_THRESHOLD_MG`, `MOTION_DURATION_SAMPLES`, `MOTION_CONFIRM_EVENTS`/`_S`
     work together (2026-11-18 trip: single bumps gave false "moved").
   - `HIST_BUF` sits in RTC memory, so check the size before raising it.
   Grep `firmware/src/app/` for each constant's uses before changing it.

3. **Estimate the effect** with figures from the docs, and label them as estimates:
   - Parked: ~7.9 mA floor plus wake charge per check-in. Use the latest measured wake charge in
     `docs/PHASE2.md`, or a PPK2 run, rather than invented numbers. Days on a 3000 mAh cell = 3000 / avg mA / 24.
   - Data on cellular: per report ≈ payload + `TLS_HANDSHAKE_BYTES` (5000) when a new
     connection is needed. Reports per day × bytes = daily data.
   - Moving: `MOVING_REPORT_S` sets the report rate while driving.

4. **Edit** `config.h`. Keep the comment style: one line saying what it is and why, and the date
   and test that led to the value if there was one.

5. **Build** with `pio run -e app` from `firmware/` to make sure it compiles.

6. Offer to release it with the `ota-release` skill (it bumps `FW_VERSION` and commits). Do not
   bump the version here.

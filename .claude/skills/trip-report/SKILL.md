---
name: trip-report
description: Write up a car trip or test run from the device's data (Firebase history, alerts and remote log) and, when there is one, the Raspberry Pi PPK2 trip log, covering distance, reports, gaps, modem/GNSS problems, battery and current draw. Use when the user asks how a trip went, wants a trip summary, or asks to write up a road test.
---

# Trip report

## 1. Pin down the trip
Ask for the dates/times if the user didn't give them, plus firmware version, cell, DIP settings
and anything special (debug mode, Wi-Fi at either end). Times are local (Australia).

## 2. Get the data (read-only)
From `web/` with the Firebase CLI (admin read, project `carremote-crz`):
```
firebase database:get /cars/crz/history --order-by-key --start-at <fromKey> --end-at <toKey> > <scratchpad>/history.json
firebase database:get /cars/crz/alerts > <scratchpad>/alerts.json
firebase database:get /cars/crz/log > <scratchpad>/log.json
firebase database:get /cars/crz/status > <scratchpad>/status.json
```
Look at one history entry first to see the key format and the fields before filtering by time.
Save the files in the scratchpad, not in the repo. **Never write to the database** in this skill.

If the Pi logged the trip, copy its CSVs (see the `ppk-run` skill):
```
scp "tester@rpi-PPK2.local:ppk/ppk_runs/*trip*.csv" tools\ppk_runs\
```

## 3. Analyse (write a Python script in the scratchpad)
- Track: start/end, distance (haversine over fixes that pass `GPS_MIN_SATS`/`GPS_MAX_HDOP`),
  driving time, stops. Split trips the way the page does.
- Reports: count by mode (moving/parked/shutdown), gaps longer than the expected interval, and
  points sent late from the buffer.
- Network: Wi-Fi vs cellular, failed check-ins, reattach/restart events, GNSS watchdog restarts.
- Alerts: moved (true/false positive?), heat, low battery.
- Battery: voltage/SOC curve, sag under load, lowest value, mode changes.
- Current (if PPK2): total mAh, average and peak, per-phase table, lined up by time with the history.
- Log: crashes, resets, anything unexpected.

## 4. Write it up
Add a dated section to the PHASE doc that matches the firmware (currently `docs/PHASE2.md`),
using the same style as "Trip with the Pi logger: 2026-11-21 evening": a heading with the date,
firmware and setup, one paragraph of figures, then a short list of problems found, each with a
proposed fix (and the `config.h` constant or code area it touches). Keep claims to what the data shows.

Offer to put the problems on the README to-do list, and to fix any of them.

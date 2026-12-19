---
name: ppk-run
description: Run, fetch or analyse a Nordic PPK2 current-draw log of the board with tools/ppk_log.py. Covers bench runs (source-meter or ampere mode), copying trip logs from the Raspberry Pi logger, per-phase breakdowns from the logic port, and comparing runs. Use for "measure current", "sleep current", "PPK run", "power log", or a CSV in tools/ppk_runs.
---

# PPK2 run

`tools/ppk_log.py` logs current with a PPK2 and writes `tools/ppk_runs/<time>-<label>.csv`
(one row per 100 ms: mean and max mA, plus logic bits). It never overwrites an earlier file.
Run it with the project venv: `tools/.venv/Scripts/python tools/ppk_log.py ...`.

## Wiring check (ask the user, don't assume)
- **Source-meter mode** (default, `--mv 3800`): PPK2 VOUT to battery holder +, GND to -.
  No cell fitted, **USB unplugged** (USB powers the board and hides the battery draw).
- **Ampere mode** (`--ampere`): PPK2 in series with a real cell.
- **Logic port** (fw 0.19+): D0-D3 = phase code, D4 = motion INT, D5 = modem RI, VCC to 3V3.
  After 0.26 also D6 = GNSS on (GPIO1, header left 20), D7 = Wi-Fi on (GPIO2, left 16); CSV columns `gnss_on`, `wifi_on`.
  See `docs/ppk2_logic_pinout.csv`. The D0 (GPIO14) wire has been unreliable, so if phases look
  wrong (codes jumping by 1), suspect D0 first.
- DIP switches CAM, HUB, 4G off for a real sleep figure (see the `sleep-check` skill).

## Bench run
```
tools/.venv/Scripts/python tools/ppk_log.py --label <what-changed> --minutes 10
```
Other options: `--ampere`, `--mv`, `--wake-ma`, `--cycle`, `--keep-power`, `--live-s`, `--port`
(run `--help` for their meaning). Start it in the background for long runs. Pick a label that
names the firmware and the condition, e.g. `0.20-wifi-10min`.

## Trip logs from the Pi
The Pi (`rpi-PPK2.local`, user `tester`) runs the `ppk-trip` service and writes
`~/ppk/ppk_runs/*trip*.csv`. Copy them back with:
```
scp "tester@rpi-PPK2.local:ppk/ppk_runs/*trip*.csv" tools\ppk_runs\
```
Peaks above 1 A (LTE transmit) are clipped. Averages still hold.

## Analysis
Report, for each run:
- run length, total mAh, average mA, peak mA
- **sleep floor** (the board's hardware floor is ~7.9 mA; ~8.3 mA parked on Wi-Fi)
- wakes: count, typical length and charge, and what each wake did (phase codes, from
  `docs/ppk2_phase_codes.csv`: Boot, Wifi, Lte, Gnss, Send, Ota, Live, Ok, OkCell, Queued, Fail, LowBatt, and from fw 0.27
  MotionCheck, Tracking, NoLink)
- per-phase table: time, mAh, share of the total, peak
- battery-life estimate: 3000 mAh / average mA, in days (say what cell it assumes)

When comparing runs, show the two side by side with the deltas and say which firmware and
setup each used. For a trip, line the CSV up with `/cars/crz/history` and the device log by time.

Put results in the matching PHASE doc as a dated section (see `phase-notes`), in the style of
"Overnight run on the real cell: 2026-11-21" in `docs/PHASE2.md`.

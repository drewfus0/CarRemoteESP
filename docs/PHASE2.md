# Phase 2: power modes, sleep, sensors

Goal: the device lives on its 18650 while parked, checking in every 10 minutes from deep sleep. It wakes immediately on ignition or motion, and while driving it gets commands within seconds over a live stream.

**Done when:** measured PARKED average current is recorded below, and a 7-day bench run on the 18650 behaves as the budget predicts.

## What's new in the firmware (`pio run -e app`, version `phase2-0.2`)

> **Since firmware 0.11** the modes below are collapsed into three states: **moving** (ignition on, or moved; was driving/moved), **parked** with a reason (just parked, low battery, board hot, normal; was parked_recent/parked/low_batt) and **shutdown**. The page's mode setting only overrides the ignition (`auto` / `on` / `off`). Intervals and thresholds are unchanged; `firmware/src/app/config.h` has the current values. Since 0.15 the modem is powered from GPIO21 only when needed, so the "modem stays registered in its own sleep" note below applies only with the 4G DIP switch on.

| Mode | When | Behaviour | Commands arrive |
|---|---|---|---|
| **driving** | ignition on (GPIO8 low), or forced | awake, GNSS on, report every 60 s, live command stream | within seconds |
| **moved** | parked and the accelerometer fires, **or** a parked GPS fix is >150 m from where the car parked | awake, GNSS on, report every 60 s for 10 min (extended while motion continues), "Car moved" alert | next report (≤60 s) |
| **parked_recent** | first 30 min after ignition off | deep sleep, check in every 5 min | next check-in |
| **parked** | otherwise | deep sleep, check in every 10 min (set from the page). GNSS only if no accelerometer is fitted | next check-in |
| **low_batt** | cell < 3.55 V | deep sleep, check in hourly, "battery low" alert | next check-in |
| **shutdown** | cell < 3.35 V | radio off, wake only on ignition, "shut down" alert | — |

Battery thresholds have 100 mV hysteresis so the device doesn't flap between modes.

- **Deep sleep:** the ESP32 sleeps. The modem can't be switched off by GPIO on this board (the 4G DIP switch powers it), so it's put into its own sleep with `AT+CSCLK=1` + DTR high and stays registered on the network. DTR is held high through deep sleep with `gpio_hold`.
- **Kept through sleep (RTC memory):** login token, clock, last GNSS fix, data counters, mode history. The Firebase token survives, so a check-in needs no sign-in, just one TLS handshake plus two requests (~8–9 KB).
- **Command stream (driving):** Firebase REST streaming on the modem's second TLS session. Firebase sends a keep-alive every ~30 s, which also stops the network closing the connection. Requests (status, acks) use the first session.
- **GPS movement detection (0.2):** works without the accelerometer. The first good fix after driving (≥4 sats, HDOP ≤4) is the parked "anchor". Each parked check-in takes a fix; if it's more than **150 m** from the anchor, or shows >20 km/h with HDOP ≤2, the device switches to **moved** (60 s tracking, "Car moved (GPS)" alert) and re-anchors. Continued movement keeps extending moved; when it stops, the device drops to parked_recent and the new spot becomes the anchor. At most one alert per trip (none within 30 min of the last moved period). Status shows `moveM` (distance from the anchor). **Limits:** detection only at the next check-in (up to the parked interval, 10 min), it costs a GNSS fix per check-in (~5–25 s awake), and a fix in a multi-storey car park can wander. The 4-sat/HDOP filter rejects most bad fixes, but if you get false alerts, raise `GPS_MOVE_M` in config.h.
- **Sensors are optional and auto-detected** at each boot. Without the accelerometer the device takes a GNSS fix at every parked check-in (more power). Without the SHT40 the page shows board temperature.
- **New commands from the page:** `locate` (fresh fix now / next check-in), `mode` auto/driving/parked (force a mode for bench testing), `interval` (parked check-in, 1–60 min).
- **Data estimate** on the page now includes ~5 KB per TLS handshake and persists through sleep (resets on power loss).

## Parts to buy
| Part | Example | Notes |
|---|---|---|
| SHT40 or SHT45 breakout | Adafruit 4885, Pimoroni, generic "SHT40 module" | 3.3 V, I²C 0x44. Better accuracy, and has humidity |
| *or* BMP280 / BME280 (GY-BMP280 "GY-BME/P 280") | already have one | 3.3 V only (no regulator on the 6-pin board). I²C 0x76 or 0x77. BMP280 = temp only (chip id 0x58), BME280 = temp + RH (0x60); the firmware detects which |
| LIS2DH12 breakout | SparkFun/Pimoroni or generic "LIS2DH12 module" | 3.3 V, I²C 0x18 or 0x19. Must break out **INT1** |
| PC817 optocoupler + 4.7 kΩ + 1N4148 | any | ignition sense |
| Nordic **PPK2** | ~A$150 | for the current measurements below. A multimeter can't see the sleep/wake profile |
| Dupont leads, small perfboard | | |

## Wiring (V2 board, left header)
```
SHT40  VIN → 3V3    GND → GND    SDA → GPIO15    SCL → GPIO16
GY-BMP280 VCC → 3V3  GND → GND  SCL → GPIO16  SDA → GPIO15  CSB → 3V3 (I²C mode)  SDO → GND (0x76) or leave open
LIS2DH12 VCC → 3V3  GND → GND    SDA → GPIO15    SCL → GPIO16    INT1 → GPIO7
Ignition:  ACC +12V ─[4.7 kΩ]─┬─► PC817 pin 1 (anode)
                              └─ 1N4148 (cathode to anode side) protects the LED from reverse voltage
           PC817 pin 2 (cathode) → car GND
           PC817 pin 4 (collector) → GPIO8      PC817 pin 3 (emitter) → board GND
```
- GPIO15/16 is the same I²C bus as the board's battery gauge. The breakouts' pull-up resistors are fine in parallel.
- Mount the accelerometer **rigidly** to the enclosure. Mount the SHT40 in the cabin on its lead (1–2 m of twisted pair is OK at 100 kHz), out of direct sun.
- **Bench stand-in for ignition:** a jumper from GPIO8 to GND = ignition on. Remove it = ignition off.

## Measuring power (do this with USB unplugged)
USB powers the CH343 and the charger, so readings with USB connected are meaningless.
1. Remove the 18650. Set the PPK2 to **Source meter, 3.8 V** and connect it to the battery holder terminals (watch polarity). Battery switch ON.
2. Let the device run 30+ minutes in **parked** mode (interval 10 min). Record:
   - Sleep floor (between check-ins): _____ mA
   - Check-in: duration _____ s, charge _____ mAh
   - Average over a full interval: _____ mA → _____ mAh/day
3. Repeat with the accelerometer fitted and not fitted (GNSS per check-in), and once in driving mode.
4. Put the numbers in DESIGN.md §3.3 and recompute days of parked runtime.

**Things to look at while measuring:**
- Whether the modem really sleeps: the floor should be a few mA, not 20+ mA. If not, try `AT+CSCLK=2`, or check that the board's USB DIP switch isn't keeping the modem's USB awake.
- Whether the visited network grants PSM/eDRX (`AT+CPSMS?`, `AT+CEDRXRDP` in the bring-up console). Probably not on a roaming SIM.
- The red network LED and blue power LED draw current. Note their contribution (desolder later if worthwhile).

**Logging script:** `tools/ppk_log.py` (venv in `tools/.venv`, `pip install ppk2-api`). It powers the board from the PPK2, saves 100 ms bins to `tools/ppk_runs/*.csv`, and prints the sleep floor, each wake's length and charge, and the average.
```
tools/.venv/Scripts/python tools/ppk_log.py --label baseline --minutes 10 --cycle
```
Close nRF Connect's Power Profiler first (it holds the port). The PPK2 cuts the board's power when the script exits.

**On a real cell (ampere-meter mode):** `--ampere` puts the PPK2 in series with the battery: cell + → PPK2 VIN, PPK2 VOUT → board BAT +, cell − → board BAT −, PPK2 GND → board GND, board USB unplugged. Live lines every 5 min with the running mAh total.
```
tools/.venv/Scripts/python tools/ppk_log.py --ampere --label overnight
```
**Phase markers (firmware `phase2.5-0.19`):** the status LED phase is also written as a 4-bit code to GPIO 14/39/41/42 (held at 0 in deep sleep). Wire them to the PPK2 logic port D0-D3, motion INT (GPIO7) to D4, modem RI (GPIO40) to D5, logic GND to GND and logic VCC to 3V3: [ppk2_logic_pinout.csv](ppk2_logic_pinout.csv), codes in [ppk2_phase_codes.csv](ppk2_phase_codes.csv). The CSV then has `phase`, `phase_name`, `int_low` and `ri_low` per 100 ms bin, and the summary gives time, mAh and peak current per phase plus motion/RI pulse counts.

**On the road (Raspberry Pi `rpi-PPK2`, user `tester`):** the same script in `~/ppk` runs as a systemd user service, `ppk-trip`, started at boot (`--ampere --label trip`, new CSV in `~/ppk/ppk_runs/` per start, restarts within 10 s if the PPK2 drops out). The CSV is fsynced every 10 s, so a power cut loses at most ~10 s. Power the Pi from a power bank (not the car's socket, which goes off with the ignition and would take the board with it) and use the phone hotspot so the Pi's clock is set. The Pi 3B+ keeps up at ~55 kS/s with logic decoding. Copy logs back with `scp "tester@rpi-PPK2.local:ppk/ppk_runs/*trip*.csv" tools\ppk_runs\`. Peaks above 1 A (LTE transmit) exceed the PPK2's range, so peaks are clipped on cellular; the averages still hold.

**Watching the Pi logs from the web:** `tools/ppk_web.py` (+ `ppk_web.html`) is a read-only viewer for the run CSVs on one timeline across files. Each file is placed by its last row (the Pi has no RTC, so a file can start on a stale clock; `t_s` gives the earlier rows), files less than 24 h apart form a session (a whole battery run, power cuts shown as gaps), and a per-minute index of each file is kept in `ppk_runs/.ppk_web_index/` so days of logging load at once; windows under ~4 h use the 100 ms rows. The page has summary tiles (charge, average, quiet ≤ 20 mA, floor, awake %, peak, days on 3000 mAh), the current graph, a **Components** lane chart (Awake from the current; "Awake, no phase" for awake time with phase code 0; Motion check, Wi-Fi, Modem up + LTE, GNSS wait, Send, Tracking, OTA/Live and Result from the logic-port phase code; Motion INT low and "Modem on (RI high)" from the pin levels), a charge-used graph, and tables of runs by session, time and mAh per component and phase, wakes (≤ 36 h windows) and the plotted points, with CSV downloads. Drag or scroll (on the current graph) to zoom, middle-button drag to pan along the time, double-click to zoom out, presets 1 h to 7 d; under ~2.5 min every 100 ms row is plotted with a dot (the finest the log keeps: `ppk_log.py` stores a mean and peak per 100 ms); the live file is followed every 10 s. Limits: the phase code is one phase at a time, so lanes never overlap (GNSS while LTE is attached shows as one of them), and RI also reads low whenever the modem is off, so it's not a modem-power signal; wiring GPIO21 (modem power) to logic D6 would give a true modem lane. Since 2026-12-13 `ppk_log.py` writes the full local date and time in `wall` (was time of day only); the copy on the Pi takes effect when `ppk-trip` next restarts (old one kept as `ppk_log.py.bak-20261213`). Locally: `python tools/ppk_web.py` then http://localhost:8080; `--list` prints every file's place on the timeline. On the Pi it runs as the user service `ppk-web` on 127.0.0.1:8080, behind Caddy (`tools/Caddyfile.ppk`, Debian's `caddy`), which serves https://ppk2.drewster.org/ with its own Let's Encrypt certificate (http redirects to https) and http://rpi-PPK2.local/ on the local network (avahi mDNS, also advertised as an `_http._tcp` service from `tools/ppk-web-avahi.xml`). The playit.gg agent on the Pi (Premium, external domain; `tools/playit_install.sh`) passes the domain through unchanged: http to local 80, https to local 443. playit does not terminate TLS, so the Pi must hold the certificate. Install steps are at the top of `tools/ppk-web.service`; `tools/ppk_web_https.sh` does the root part. Password in `~/ppk/ppk_web.env` (mode 600), any user name works. Nothing on the page can change the logger. **numpy is optional** (2026-12-20): with Debian's `python3-numpy` installed (on the Pi since 12-20) the viewer builds points and totals with array operations, otherwise it uses the standard-library code; both give identical results. Full loads on the Pi: 20 min 152 → 69 ms, 1 h 276 → 89 ms, 3 h 673 → 150 ms. `PPK_WEB_NUMPY=0` turns it off; the service log says which is used. While following live, most 10 s ticks fetch only the new points (a few kB, ~4 ms) and a full load runs once a minute.

(Fixed 2026-11-21: samples arrive in chunks spanning several 100 ms bins, and earlier versions put each chunk in one bin and skipped the rest, so the mAh totals and per-wake charge read ~40 % low; averages were right. Earlier PHASE2 wake charges, e.g. 0.053 mAh per Wi-Fi check-in, are low by about that much: it's ~0.08 mAh.)

## Sleep current hunt: 2026-11-16/17 (PPK2, 3.8 V, `phase2.5-0.14`, 2-min interval)

DIP switches on the back: 1 CAM, 2 HUB, 3 4G, 4 USB. All four were ON as delivered.

| # | Setup | Sleep floor | Notes |
|---|---|---|---|
| 1 | All DIPs on, camera + BME280 fitted, on cellular | **38.7 mA** | Check-ins ~3 s / 0.085 mAh. Average 53 mA → 2.4 days per 3000 mAh |
| 2 | 4G off (modem unpowered) | 32.0 mA | Modem registered = ~6.7 mA |
| 3 | 4G, HUB, CAM off | **8.4 mA** | **HUB was ~24 mA**: it powers the CH334F USB hub + CH343P from the battery (`UVSET` enables the `UV3V3` buck). Awake current also fell 67 → 43 mA |
| 4 | 4G on, HUB/CAM off, on Wi-Fi (modem radio off, CFUN=0) | 14.5 mA, flat | Modem with radio off still ~6 mA: not really sleeping |
| 4 | same, but registered on cellular | ~17 mA avg (14.2 floor + paging) | |
| 5 | 4G off, ESP32 held in RESET | 9.9 mA | ESP32 off and still ~8–10 mA → the rest is **board hardware**, not our sleep code |
| 6 | 4G off, camera unplugged | 8.0 mA | Camera ~0.4 mA |
| 7 | + BME280 unplugged, USB DIP off | **7.86 mA** | Both together ~0.14 mA |

**Findings**
- **Keep HUB and CAM off.** The hub still gets power from USB VBUS when a cable is plugged in (`UVSET` is also fed from `UVBUS`), so serial flashing should still work. Not yet re-checked.
- **Unplug the camera** (or keep CAM on). With CAM off, a fitted camera pulls camera pins low through its input protection: GPIO8 (ignition sense) read LOW and the board stayed awake in `moving (ignition)` mode. The ignition setting was set to `off` as a workaround; set it back to `auto` once IO8 reads high.
- The board's own I²C pull-ups (R71/R73 on GPIO15/16) go to the **camera** rail `CV3V3`. With CAM off, the gauge and BME280 rely on the breakout's pull-ups. Fine while the BME280 is fitted; needs external 4.7 kΩ pull-ups to 3V3 if it's removed.
- **~7.9 mA is the board's floor** with everything optional removed. The EA3036C regulator is rated ~0.2 mA, so the rest is likely the LEDs (WS2812 idle, blue power LED) and the USB chips being part-powered through their signal lines. Only fixable with hardware rework (desolder, cut traces).
- **Modem:** ~6 mA even with CFUN=0 + CSCLK=1. Next step is firmware `0.15`: 4G DIP off, power the modem from **GPIO21** only while it's needed, `AT+CPOF` before cutting it. Cold attach costs ~20 s × ~120 mA ≈ 0.7 mAh, less than ~1.4 mAh for staying registered over a 10-min interval.
- **Estimate after 0.15** (10-min interval, Wi-Fi at home): ~7.9 mA sleep + ~0.1 mA for check-ins ≈ **8 mA → ~190 mAh/day → ~15 days per 3000 mAh**. On cellular, slightly less.

### Firmware `phase2.5-0.15`: modem powered on demand (2026-11-17)
**Setup: DIP switches 1 CAM off, 2 HUB off, 3 4G off, 4 USB on. Camera unplugged.** GPIO21 powers the modem only for cellular, GPS, diagnostics or locate; before sleep or any restart it gets `AT+CPOF` and loses its supply (GPIO21 held low). A cold boot detects which supply is fitted: a modem that answers within 12 s with GPIO21 low is on the DIP switch, and then the old behaviour applies (CFUN=0 on Wi-Fi, CSCLK=1). Status/diag show `modemPwr` (`gpio`/`dip`) and `modemRadio: power off`.

| Measured (PPK2, Wi-Fi at home, 2-min interval) | |
|---|---|
| Sleep floor | **8.0 mA** (same as with the modem switched off) |
| Wi-Fi check-in, modem never powered | **3.4 s, 0.053 mAh**, peak ~450 mA |
| Cold boot (probe + one GPS try for the parked spot + CPOF) | 64 s, 0.93 mAh |
| **At the 10-min interval** | 8.0 + 0.32 ≈ **8.3 mA → ~200 mAh/day → ~15 days per 3000 mAh** (was 2.4 days) |

USB flashing works with HUB off (the hub is powered from VBUS).

| Measured (PPK2, home Wi-Fi switched off, so cellular; 2-min interval) | |
|---|---|
| Sleep floor | **8.0 mA** (modem unpowered between check-ins) |
| Cellular check-in | **~63 s, ~0.8 mAh**, peaks ~800 mA: modem power-on + attach + report ≈ 0.32 mAh, plus the **45 s GPS attempt** at ~60 mA ≈ 0.48 mAh (no motion sensor, so every check-in away from home tries GPS; indoors it never gets a fix) |
| **At the 10-min interval** | 8.0 + 4.8 ≈ **12.8 mA → ~310 mAh/day → ~10 days** per 3000 mAh |
| Same with the LIS2DH12 fitted (no GPS per check-in) | 8.0 + ~1.9 ≈ **~10 mA → ~12 days** |

Staying registered between check-ins (0.14) averaged ~17 mA in sleep alone, so on-demand power wins on cellular too. The biggest remaining cellular cost is the GPS attempt, which the motion sensor removes.

## Bench results: 2026-11-09 (USB-powered, no SHT40/LIS2DH12/ignition wiring yet)
Driven through modes with admin writes to `/cars/crz/cmd`, serial log captured.

| Test | Result |
|---|---|
| Parked check-in → deep sleep → timer wake, 60 s interval | ✅ 4 cycles. Awake **2–11 s** per check-in (GNSS fix 0–6 s, warm). |
| Token survives deep sleep | ✅ No sign-in or refresh on timer wakes. |
| Data per parked check-in | **~8 KB** (1 TLS handshake + PATCH + GET) → ~1.1 MB/day at 10 min ≈ **35 MB/month** |
| `mode driving` from parked | ✅ Applied at the same check-in, stayed awake, stream opened 2 s later |
| Ping while driving | ✅ Acked via stream ~7–8 s after the CLI write started (most of that is CLI latency), between reports |
| Driving data | ~2 KB/min, **no TLS reconnects** (stream keep-alives hold the connection) |
| `mode auto` → parked_recent → sleep → timer wake | ✅ |

**Bugs found and fixed during the test**
1. Immediate re-wake after every sleep: internal pull-ups on wake pins need `esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ON)`. Also added a guard: a pin wake with no pin actually asserted goes straight back to sleep without using the network.
2. A "fix" with 0 satellites (the module's stored position) right after GNSS power-up was treated as fresh. Now rejected.
3. After leaving driving, the sleep was shortened by the whole driving time. Now the full interval.

**Not yet verified:** sleep current (needs PPK2, USB unplugged), motion wake and ignition wake (need the LIS2DH12 and the ignition input/jumper), SHT40 readings, low-battery modes (need a partly discharged cell), a 7-day battery run.

## 2026-11-10: phase2-0.2
- Added BMP280/BME280 cabin temperature (forced mode, sleeps at ~0.1 µA between readings). SHT40 is preferred if both are fitted. Status shows `cabinSensor`.
- Added GPS movement detection (see above). Flashed and bench-checked: first fix set the anchor (34 sats, HDOP 0.9, `moveM` 0). Not yet tested by actually moving the car.

## Trip test: 2026-11-17 to 19 (`phase2.5-0.15`, LIS2DH12 fitted, DIPs 1-3 off)
Two-day trip, about 250 km each way, loose in the car. 716 history points.

**Worked**
- No reporting gaps: every minute while moving, every 5-10 min parked, Wi-Fi and cellular both.
- Motion sensor started tracking as the car left (Tue 13:23). Outbound drive: 136 km, 102 of 106 points fresh fixes.
- Low-battery mode below 3.55 V (Wed 08:43-12:44): hourly check-ins as designed.
- About 2.5 MB of cellular data for the trip.

**Problems**
- **GPS lost for the whole drive home** (Wed from 15:31). Reports kept going every minute, but each repeated the last fix, so the page showed the car standing still. It started soon after USB was unplugged (the phone needed the car socket). Likely a modem reset on battery that switched GNSS off while the firmware still thought it was on.
- **Battery drained fast parked overnight:** 3.94 → 3.55 V in 15 h (Tue 16:27 → Wed 07:43), roughly 60 % of a cell, where ~10 mA should use under 10 %. Check-ins were normal (~10 min apart, no motion). The cell is marked "NACCON 18650 2600mAh", a brand with no datasheet; its real capacity is probably far lower. History only had volts, so this can't be settled from the data.
- **False "moved" alerts:** about 8 motion wakes at home with the car still. Each kept the board awake on cellular for 10 min (~13 mAh on battery). A single bump over 128 mg was enough.

## Firmware `phase2.5-0.16` (2026-11-19)
- **Motion confirmation:** a motion wake first watches the accelerometer for up to 30 s with the modem still off. Only 3 more motion events count as a drive (alert + tracking); otherwise it goes back to sleep until the check-in already due. While moving, only a burst of 3 events within 30 s extends tracking, so bumps on a parked car don't keep it awake.
- **GPS watchdog:** in awake modes, no fix for 3 min → log `CGNSSPWR?`, restart GNSS. `gnssRestarts` in status.
- **History points** add `battPct` (fuel gauge), `awakeS` (seconds awake this run), `kmh` (fresh fixes) and `stale: true` when the position is the last fix but older than 3 min.
- **Page:** selecting a trip shows a table of every history row in it (time, mode, position, step/total km, speed, battery mV and %, cabin °C, awake s, note), with stale rows shown but not drawn on the map. Tap a row to show it on the map; "Download CSV" saves the table.

**To do:** confirm real cell capacity from `battPct` over a parked day (or replace with a known cell, e.g. Molicel P28A / Samsung 35E / LG MJ1). *Done 2026-11-21, see the overnight run below.*

## Overnight run on the real cell: 2026-11-21 (PPK2 ampere mode, `phase2.5-0.17`)
NACCON "2600 mAh" 18650 in an external holder, PPK2 in series (jumper wires), DIPs 1-3 off, BME280 + LIS2DH12 fitted, parked at home on Wi-Fi, 10-min interval. Log `tools/ppk_runs/20261121-030507-overnight-naccon.csv`.

| | |
|---|---|
| Run | 8.4 h (03:05-11:30), **70.2 mAh** |
| Average | **8.34 mA ≈ 200 mAh/day** (hourly 8.1-8.5 mA) → ~15 days on a sound 3000 mAh cell |
| Sleep floor | 7.63 mA all night |
| Wi-Fi check-ins | 49, 3-5 s, ~0.08 mAh each, peaks ~400 mA |

**The board meets the budget on a real cell. The cell doesn't:**
- **Brownouts:** `crashed` alerts with reset reason 9 (`ESP_RST_BROWNOUT`) at 04:55, 08:06 and 10:36, each during an ordinary Wi-Fi check-in (peaks 400-515 mA) with the cell resting at ~3.77 V, followed by a cold boot (~0.5-1.2 mAh). Three more at 11:32-33. The jumper leads and the PPK2 shunt add some series resistance, so this run alone doesn't separate cell from wiring, but the trip's modem restarts on the bare cell point the same way.
- **Shallow charge:** 4.25 V on the charger, but 3.86 V resting after only a few mAh, and ~3.79 V for most of the night. A full healthy cell rests near 4.15 V. With high internal resistance the charger reaches 4.2 V early and stops, so the cell only ever gets to ~40-50 %. That explains the "empty in under a day" from before.
- **Capacity (corrected):** the earlier parked run went from 4047 mV to ~3370 mV in ~30.5 h at ~8 mA, i.e. **~250 mAh** usable, about 10 % of the label. Whatever this cell once tested at, it doesn't hold that now (a healthy 2000 mAh cell would take ~8 days over that range). Confirm with a charger capacity test or a PPK2 run to shutdown.
- **Fuel gauge % is meaningless on this cell:** it jumped 30 ↔ 69 % between readings minutes apart. Use the voltage.

**Next:** a genuine low-resistance cell (Molicel P28A first choice for the modem's transmit bursts; Samsung 35E / LG MJ1 fine on Wi-Fi), the same PPK2 run on it (no brownouts → it was the cell; brownouts → shorter, thicker leads), then the 7-day run without the PPK2. Optional: lower Wi-Fi TX power to cut the ~400 mA peaks.

## Firmware `phase2.5-0.17` (2026-11-20): gaps in the 0.16 fixes
Built and installed by OTA 2026-11-21 (confirmed on Wi-Fi).
- **GPS kept on while driving:** 0.16's watchdog only acted while the firmware believed GPS was on. If switching it on failed once (modem slow at wake, or the watchdog's own restart), GPS stayed off for the rest of the awake run. In awake modes GPS is now retried every 30 s (`GNSS_RETRY_S`) whenever it's off.
- **Modem restart detection:** the modem's boot banner (`RDY` / `*ATREADY`) is now noticed when we didn't power it up (30 s grace after our own power-on). The device logs `[modem] restarted by itself (battery N mV)`, restores echo-off, drops the data link and TLS service, and turns GPS straight back on. `modemReboots` in status. This should confirm or rule out the "modem reset on battery" theory for the lost drive home.
- **Battery for mode decisions:** with the modem powered and its radio on, a weak cell sags under transmit current. A lower reading now only counts for low_batt/shutdown after it has stayed lower for 3 min (`BATT_SAG_CONFIRM_S`), using the highest reading in that window; with the modem off it's taken as read. Status and history add `battRestMv` (history only when it differs from `battMv`); the trip CSV has a `batt_rest_mv` column.
- **Accelerometer duration filter:** INT1 only fires for motion over the threshold for more than one sample (`MOTION_DURATION_SAMPLES` = 1, 100 ms at 10 Hz), so a single knock doesn't wake the board at all. Applies to motion while driving too: if drives stop extending tracking, set it to 0.

**To check on the next drive:** `gnssRestarts` / `modemReboots` in status and `[gnss]` / `[modem]` lines in the log, especially after unplugging USB; no stale rows in the trip table; no false `moved` alerts parked; `battRestMv` vs `battMv` over a cellular check-in.

## Trip with the Pi logger: 2026-11-21 evening (PPK2 ampere mode, `phase2.5-0.19`, NACCON cell)
Logged by the Pi (`ppk-trip` service) 18:34-20:28, lined up with the history track and device log. 113 min, 74.4 mAh, 39.6 mA average, peak 764 mA (under the PPK2's 1 A, so cellular peaks weren't clipped). CSVs in `tools/ppk_runs/20261121-1*-trip.csv`.

**Logic port caveat:** only codes 0, 2, 4 and 8 ever appeared, so **D0 (GPIO14) read 0 throughout** (wire not making contact). Lte (3) logged as Wifi (2), Send (5) as Gnss (4), OkCell (9) as Ok (8), Boot (1) as Off. The numbers below account for that.

| Period | What | Charge |
|---|---|---|
| 18:38-19:12 | Parked at home, Wi-Fi check-ins every 5 min (recent window) | 3-5 s, **0.06-0.11 mAh** each; floor 7.8 mA |
| 19:12-19:37 | Drive 1: ~7 min driving (up to 74 km/h), then 10 min tracking tail after stopping | 1522 s, **27.8 mAh**, ~66 mA |
| 19:37-20:03 | Parked away, cellular check-ins every 5 min | clean **0.33-0.67 mAh** (18-31 s); 1.3-1.8 mAh when a brownout restarted it |
| 20:03-20:28+ | Drive 2 home, still in moving mode when the log ended | 1495 s so far, **30.9 mAh**, 70-80 mA |

- **Moving mode: 65-80 mA** (modem connected, GPS on, ESP32 awake). A short drive costs ~30 mAh, of which ~11-13 mAh is the 10-min tail after the car stops. Ending it sooner when GPS shows the car stationary would save ~8 mAh a trip.
- **Cellular parked check-in: 0.33-0.67 mAh**, below the ~1.1 mAh estimated from the corrected bench numbers. The 0.67 ones include a ~10 s scan for known Wi-Fi (`[wifi] no known network 9.8 s`); the "failed recently" skip avoids it, but a brownout restart loses that state.
- **Brownouts: 26 on 2026-11-21, none before** (the only other `crashed` alerts, 2 on 11-11, were panics), all since the PPK2 has been in series. The cell was resting ~3.95 V. They hit at modem power-on, on Wi-Fi peaks, and at the start of a drive (4 in a row at 19:12-19:16; 4 more at 18:36 during the cellular OTA). So it's series resistance in the rig (PPK2 shunt and range switching, jumper leads, holder) on top of a weak cell. Each costs a restart plus a repeated Wi-Fi scan, ~0.5-1 mAh.

**Next:** fix the D0 wire; add a 470-1000 µF low-ESR capacitor across the board's BAT input (board side of the PPK2, so it's still measured) and use shorter, thicker leads; another short drive to see whether the brownouts stop and to get Lte/Send/OkCell properly labelled. Firmware ideas from this: end moving mode sooner once GPS shows the car stationary; keep the "Wi-Fi failed recently" skip across a brownout restart.

## Battery run on a tested 2000 mAh cell: 2026-12-09 to 11 (PPK2 ampere mode, `phase2.5-0.19`, Pi logger)
Cell tested at 2000 mAh beforehand, charged overnight on the board. DIPs all off except USB, board on the bench at home, Wi-Fi check-ins, 10-min interval. Logged by the Pi (`ppk-trip`); still running. CSVs on the Pi: `20261128-030514-trip.csv`, `20261210-113924-trip.csv`, `20261211-042150-trip.csv`. The first and second file names carry the Pi's stale boot clock; the wall times inside are right once it syncs.

**Why this run:** in the two discharges before it (2026-12-05 and 12-07, same cell, no PPK2) the cell went 4.26 V to the 3.30 V shutdown in 33.6 h. With 2000 mAh that means ~52 mA average, against ~8.5 mA measured on the bench. The voltage in this run falls about 7× slower at the same current, so the board was drawing ~50 mA then, most likely with DIPs left on.

**Pi power cuts:** the Pi runs on power banks and went off twice (2026-12-10 11:39-17:46 and 12-11 04:24-06:28). The PPK2 is in series, so the board lost power too: device history has the same gaps and it cold-booted on return. No charge was drawn during the gaps, so the logged total is the whole discharge.

| Segment | Logged | Charge | Average |
|---|---|---|---|
| 12-09 15:58 → 12-10 11:39 | 19.7 h | 207.6 mAh | 10.5 mA (4 motion wakes, 3 while connecting the rig) |
| 12-10 17:46 → 12-11 04:24 | 10.6 h | 100.7 mAh | 9.5 mA (1 motion wake) |
| 12-11 06:28 → 12:04 | 5.6 h | 47.3 mAh | **8.45 mA** (quiet) |
| **Total** | **35.9 h** | **355.6 mAh** | **9.9 mA** |

- **Sleep floor 7.6-7.7 mA** all run. Wi-Fi check-ins at −61 dBm. No `crashed`, brownout or low-battery alerts; nothing queued. Peaks 440-900 mA in normal running, 1686 mA only at the cold boots after the power cuts.
- **Logic port D0 fixed:** Lte, Send, OkCell and Boot now all appear.
- **Cell:** 4.25 V on the charger, 4.13 V resting after unplugging, **4.02 V resting** after 356 mAh. Gauge 94 → 79 % over ~350 mAh, which points to **~2000-2300 mAh**, in line with the test. The first reading after each cold boot reads ~60 mV low (4.00, 3.98 V); the next check-in is back to rest.
- **False motion wakes on a still bench:** 2 more tracking wakes after setup (2026-12-10 02:42 and 19:30, each with a `moved` alert, ~10 min on cellular, **~9-10 mAh**), plus 4 unconfirmed ~70 s wakes. Tracking wakes were ~13 % of the charge used in this run.

**Runtime (~87 % usable, from ~4.11 V rest to the 3.30 V shutdown):**

| Cell | Quiet (8.45 mA) | As in this run (9.9 mA) |
|---|---|---|
| 2000 mAh, ~1750 mAh usable | ~8.6 days | ~7.4 days |
| 3000 mAh, ~2600 mAh usable | ~12.8 days | ~10.9 days |

**Next (as of 12-11):** let it run to shutdown (around 2026-12-17 to 18) and take the PPK2 total as the measured usable capacity. Look at the motion threshold / confirmation: false wakes on a still board are the biggest avoidable cost.

### Update: 2026-12-11 to 13
Three more Pi power cuts (12-11 17:03-22:00, 12-12 08:22-17:43, plus a ~2 min restart at 12-12 00:09); history has the same gaps, so the board was off too and the total still covers the whole discharge. Later CSVs: `20261211-170312-trip.csv`, `20261212-000846-trip.csv`, `20261212-081833-trip.csv`.

| Segment (on battery) | Logged | Charge | Average | What happened |
|---|---|---|---|---|
| 12-09 15:58 → 12-11 12:04 | 35.9 h | 355.6 mAh | 9.9 mA | Above |
| 12-11 12:04 → 17:03 | 5.0 h | 124.1 mAh | **~25 mA** | Wi-Fi and LTE both failing (below) |
| 12-11 22:00 → 12-12 08:22 | 10.4 h | 104.5 mAh | ~10 mA | 1 false motion wake (00:20) |
| 12-12 17:43 → 12-13 02:06 | 8.4 h | 143.2 mAh | 17 mA | Short drive to the supermarket 21:57-23:07, board in a cardboard box on the passenger seat (844 motion interrupts, 2 `moved` alerts, ~1 h tracking; no GPS fix, see the 0.22 section); cabin sensor now SHT40 |
| **Total** | **59.7 h** | **727 mAh** | **12.2 mA** | |

- **Cell:** 3.875 V resting, gauge 60 %. Gauge 94 → 60 % over ~720 mAh → **~2100 mAh**, in line with the 2000 mAh test. ~1000 mAh of ~1750 usable left: ~5 days quiet (8.5 mA), ~3.5 days at this run's average.
- **Sleep floor rises as the cell falls:** 7.6 mA at ~4.1 V, 8.0 mA at ~3.88 V, i.e. constant power (~31 mW), as from a switching regulator. Expect ~8.5 mA near 3.5 V.
- No `crashed` or brownout alerts; nothing queued. Logic port now also shows `Queued`.

**Wi-Fi and LTE failing together (12-11 ~12:40-16:45).** From the device log uploaded at 15:45 ("after failed check-ins"): every check-in skipped Wi-Fi (`failed recently`), powered the modem, got `[net] attach failed` after 61 s, and slept only **120 s** before trying again. Each try: 64 s awake, ~1 mAh, against ~0.08 mAh for a Wi-Fi check-in. When LTE finally attached (505-03, CSQ 17, RSRP −114), the device found no home Wi-Fi and no GPS fix, raised **`moved_wifi`** and tracked for 10 min on cellular (~12 mAh). This happened 3 times (13:55, 15:45, 16:26); history has 30-58 min gaps. LTE PPK2 phase: 39 min, 46 mAh in the segment. Cause of both networks failing at once not known (board moved or covered, router off?).

**Firmware fixes from this:**
- Back off after failed check-ins: double the retry interval up to the normal 10 min instead of a fixed 120 s.
- Don't raise `moved_wifi` when the only evidence is "no network": require a GPS fix away from home, or Wi-Fi missing on a check-in where the scan itself worked (other networks seen).
- False motion wake on a still board again (12-12 00:20): the motion threshold item stands.

**Next:** unchanged. Run to shutdown (now ~12-16 to 18) for the measured usable capacity.

### Update: 2026-12-13 to 14, and firmware 0.23 installed mid-run
Two more Pi power cuts: 12-13 05:07-15:28 (10.4 h) and 12-14 02:01-02:12 (the Pi rebooted; `ppk_log.py` now writes full dates in `wall`). The board cold-booted after each; no charge is drawn while it's off.

| Segment (on battery) | Logged | Charge | Average | What happened |
|---|---|---|---|---|
| 12-09 15:58 → 12-13 02:06 | 59.7 h | 727 mAh | 12.2 mA | Above |
| 12-13 02:06 → 12-14 09:57 | 21.3 h | 199 mAh | 9.3 mA (quiet 8.05) | 12-13 22:03 `moved`: the board moved around at home, ~10 min tracking on cellular, 14.3 mAh |
| **Total to 12-14 09:57** | **81.0 h** | **926 mAh** | **11.4 mA** | |

- **Cell:** 3.795 V resting, gauge 39 %; the page's voltage curve gives ~42 %. ~90 % → ~40 % over 926 mAh puts the cell at **~1900-2000 mAh to the 3.35 V shutdown**, so ~800 mAh left: ~3.7-4 days at 8.6-9.3 mA (shutdown ~12-17 evening to 12-18 if the Pi stays up).
- **Sleep floor** 8.08 mA at 3.80 V (7.63 at 4.11 V), still constant power.
- **Sag under LTE:** 3.49 V while resting at 3.85 V (~350 mV). Near the end (rest ~3.70 V) that reaches the 3.35 V shutdown; `BATT_SAG_CONFIRM_S` should stop an early shutdown, and the last day will test it.
- **Correction:** the 12-12 21:57-23:07 activity was a drive to the supermarket, not handling (see the 0.22 section: no GPS fix).

**Firmware 0.23 installed 2026-12-14 10:53:42-10:54:16 over Wi-Fi** (from the Debug panel; download and flash 28 s, 0.76 mAh, the whole check-in under 1 mAh; reset reason 3, software restart; `otaStatus` confirmed). The run's goal is the usable capacity, which the PPK2 total measures whatever the firmware. What changes on the bench is motion only (0.20: 200 mg, 2 samples, 10 s span, Wi-Fi check before a `moved` alert at home), so false tracking wakes (~10-14 mAh each, about one a day on 0.19) should stop. Sleep, check-in intervals and the battery limits (3.55 V low, 3.35 V shutdown) are the same as 0.19. Compare averages before and after 10:54 with that in mind. First check-in on 0.23 at 11:03:58: Wi-Fi, 2 s awake, 3.791 V, nothing queued, no alerts. First 11 min after the install: 8.4 mA average, floor 8.11 mA (8.08 mA before), so sleep is unchanged. (During the flash the cell read 3.64-3.70 V under load.)


## Firmware `phase2.5-0.20` (2026-12-13): fixes from the 2000 mAh battery run
Built (`pio run -e app`), not installed yet: the battery run on 0.19 is still going.
- **No false `moved_wifi` from "no network":** a check-in only counts as "home Wi-Fi missing" when this run's Wi-Fi attempt positively saw home was gone (a scan found other networks but no home one, or it connected straight to a non-home network). Wi-Fi skipped after recent failures, or a scan that found nothing, no longer counts. The log shows `[wifi] scan: N network(s), home seen/not seen`. On 2026-12-11 skipped check-ins counted as misses and raised 3 false alerts.
- **Back-off after failed check-ins:** 120 → 240 → 480 s and so on, never longer than the mode's interval (10 min parked), instead of a fixed 120 s. `[checkin] failed N in a row; next try in Ns`.
- **No history gaps on failed check-ins:** the point (battery, temperature, awake s) is kept in the RTC buffer before sleeping and sent with the next good report, marked `net: "failed"`. Before, a check-in that couldn't connect logged nothing.
- **Motion harder to confirm:** threshold 128 → **200 mg**, duration 1 → **2 samples** (200 ms), and the 3 confirming events must span **≥ 10 s** of the 30 s window. Each event logs its time and the peak change in acceleration (`[motion] event 2 at 4.3s, peak 352 mg`) for tuning in the car.
- **Motion at home checks Wi-Fi first:** confirmed motion with home Wi-Fi still connecting → no `moved` alert, a normal Wi-Fi check-in, and the next check-in in 2 min (`MOTION_HOME_RECHECK_S`). A car driving away is out of range by then, and driving retriggers the motion wake. Away from home, or with Wi-Fi skipped, it alerts as before.

**To test (bench):** router off for 3 check-ins → no `moved_wifi`, sleeps back off, history rows with `net: failed` appear once it reconnects. Tap the desk → not confirmed (peak logged). Shake 15 s → confirmed, "home Wi-Fi is still here", no alert, check-in 2 min later. Then a short drive: `moved` within a minute or two of pulling away.

## Firmware `phase2.5-0.22` (2026-12-14): GPS on the 12-12 trip
**What happened:** on the 12-12 drive (21:57-23:07, board in a cardboard box on the passenger seat, Pi logger along) the board tracked the whole time, but the GPS never got a fix in ~70 min. Every report carried the saved home spot (`est`), so the page saw a 0 km trip and listed none ("Parked, no trips in 7 days"). Earlier 0.19 trips did get fixes (11-21, 11-23, 11-24, 12-04), but the first fix often came late (16 min on 11-23) and several short moves got none. The modem is powered off between check-ins, so every trip is a cold start with no assistance data. 0.19 restarted the receiver every 3 min without a fix, which may restart a slow cold-start search each time. The drive also had ~8 min of LTE re-attach and sag to ~3.5 V under transmit, so a modem reset is possible. The device log from that night was overwritten, and the status fields that count GPS and modem restarts are overwritten by the next report, so the cause isn't known.

Built and published for OTA on 2026-12-14 (1029 KB, 63 chunks; replaces 0.21), not installed: the battery run on 0.19 is still going.
- **A-GPS:** once per run in an awake mode, with no fix yet and the data link up, `AT+CAGPS` asks the modem for assistance data (`GNSS_AGPS`, `AGPS_TIMEOUT_S`). Not yet seen working on this board: the full reply is logged (`[gnss] A-GPS ok/failed after Ns without a fix: ...`), and a plain ERROR stops it until the next boot. A few KB of mobile data per trip.
- **Gentler watchdog before the first fix:** while the receiver reports itself on (`AT+CGNSSPWR?`), a cold start is left searching up to 15 min (`GNSS_COLD_WATCHDOG_S`) instead of being restarted every 3 min. After a fix, or if the modem reports GPS power off (as after a modem reset), the 3 min watchdog works as before.
- **GPS and modem stats on history rows:** `ttffS` (first fix this long after GPS on), `gpsWaitS` (GPS on this long without any fix), `gnssR` (GPS restarts), `modemR` (modem restarts it did by itself, seen from its `RDY` / `*ATREADY` boot banner), `agps` (`ok` / `failed`). Only on each report's own row, not on rows sent late from the buffer.
- **End-of-trip summary and log upload:** when tracking ends the log gets one line, `[trip] GPS first fix after N s / no fix in N s, N GPS restarts, N modem restarts, A-GPS ..., battery N mV`. The log is uploaded after the final report if GPS ran 5 min or more without a fix (`NOFIX_LOG_MIN_S`) or the modem restarted by itself.

**To test (bench):** cold boot, shake to start tracking, and look for the A-GPS line in the log (Debug panel → upload log) and `gpsWaitS` / `ttffS` on the history rows. Then a short drive with the board in the same box: compare the first fix time with 11-23's 16 min.

### Firmware `phase2.5-0.23` (2026-12-14): A-GPS again after a modem restart
Published for OTA (1029 KB, 63 chunks; replaces 0.22), not installed. A modem restart it didn't ask for (seen from its boot banner) most likely loses the A-GPS data and the satellites found so far, so A-GPS is requested again once the link is back, even after earlier fixes. A modem that answered ERROR stays skipped. How long SIMCom's A-GPS data stays valid isn't documented; other vendors' online assistance lasts about 2-4 h, enough for one trip.

## Trip: 2026-12-14 evening (`phase2.5-0.23`, cellular, Pi offline so no current log)
From the history rows, alerts, status, diagnostics and the device log uploaded on request at 18:07. First motion wake at home 17:48:01; home Wi-Fi was still seen at 17:48, 17:49:38 and 17:50:08 (RSSI -71, -84, -79), so `moved` and moving mode only started at 17:51:07, with GPS on from about 17:50:10. Drive ~17:50-18:07, about 12 km: 9.5 km along the GPS fixes plus ~2.3 km (straight line) before the first fix; top speed 95 km/h. Arrived 18:07, moving mode ran on to 18:17:08 (the 10-min tail), then parked check-ins on cellular at 18:22:55 and 18:28 (42-44 s awake, first fix in 10-12 s). **GPS:** first fix **441 s** after GPS on (31 sats, 0 GPS restarts, 0 modem restarts, **A-GPS ok**; the first time A-GPS has worked on this board), at 73 km/h, 2.3 km from home. Every row before it carried the saved home spot (`est`). After it, a fix on every report; speed is missing on 3 rows where GPS read 0 km/h. On 12-12 (0.19) there was no fix in 70 min, and on 11-23 the first fix took 16 min. **Reports:** 27 in moving mode, all on time (one a minute), none failed or sent late. **Network:** cellular throughout; 505-02 band 40, then 505-03 band 1 from 18:00; CSQ 18-31, 4 once (18:04). **Data:** 102 KB for the trip and the two parked check-ins, including A-GPS and the requested log and diagnostics. **Battery:** resting 3.69-3.71 V while moving (~35-40 % on the page's curve), lowest reading 3.50 V under transmit at 18:00. The gauge read 3-15 %, which isn't usable here. **Temperatures:** board 31.7-34.7 °C, cabin 26-30 °C.

- **Slow first fix even with A-GPS:** 7.4 min from cold. Two later starts, with the modem powered off in between, fixed in 10-12 s, so the modem seems to keep satellite data across a GPIO21 power-off for a while. The cold start is then about data that's out of date (no fix since the 12-13 22:13 move at home; the 16:12 parked cellular check-in gave up after 46 s). **To try:** (a) bench cold starts with and without A-GPS to see whether it shortens the first fix at all; (b) when parked away from home Wi-Fi, a short GPS refresh every few hours (`GNSS_FIX_TIMEOUT_S`, a new interval in `config.h`) to keep that data fresh, for perhaps 1-3 mAh a day. Measure that before adopting it.
- **False `lowbatt` at 17:48:01:** the motion wake read 3532 mV under Wi-Fi load. `decisionMv()` only allows for sag while the modem is loaded (`modemLoaded()`), so a reading taken under Wi-Fi counts as resting. Today's Wi-Fi rows ranged 3.36-3.79 V while the cellular resting readings were 3.69-3.78 V. Worse, `battLow` stops movement tracking without ignition; it only cleared because the next reading on cellular, 3653 mV, was 3 mV over the 3650 mV needed to clear it. **Fix:** in `decisionMv()`, treat Wi-Fi as a load too, or take the reading before any radio is on at wake.
- **Home Wi-Fi check delayed tracking ~3 min** (0.20 `MOTION_HOME_RECHECK_S`): Wi-Fi was still seen at -84 dBm while driving off. **Fix:** count a weak home signal (say below -80 dBm) as leaving, or shorten the recheck to 60 s.
- **No log upload at trip end:** the 0.22 rule uploads only when the trip got no fix at all (`gpsWaitS()` reads 0 after a fix), so a 441 s first fix didn't upload, and the `[trip]` summary line was never seen. The log uploaded on request at 18:07 only covers from +237 s, so the A-GPS reply was already gone. **Fix:** also upload when `ttffS >= NOFIX_LOG_MIN_S` (`main.cpp`, trip-end block).
- **10-min tail after arriving** (18:07-18:17, fixes within 10 m): as on 11-21. End moving mode sooner once GPS shows the car stationary.

### Firmware `phase2.5-0.24` (2026-12-14): fixes from the 12-14 trip
Built (RAM 15.7 %, flash 15.7 %) and published for OTA 2026-12-14 (1006 KB, 63 chunks; replaces 0.23), not installed.
- **No false `lowbatt` from Wi-Fi sag:** `decisionMv()` treats Wi-Fi being up as load, like the modem, so a lower reading only counts once it has lasted `BATT_SAG_CONFIRM_S`. `setup()` takes the first battery reading right after `sensors.begin()`, before Wi-Fi or the modem, so the resting value starts from an unloaded reading.
- **Weak home Wi-Fi counts as leaving:** on a confirmed motion wake, home Wi-Fi weaker than `MOTION_HOME_WEAK_RSSI` (-78 dBm) means the car is driving off: `[motion] home Wi-Fi weak (N dBm): treating as leaving`, then `moved` and tracking on cellular. Parked in the garage it reads -60 to -71 dBm (27 rows since 0.21), so the margin is ~7 dB; watch for false `moved` alerts. The home recheck after a strong-signal motion wake is now 60 s (`MOTION_HOME_RECHECK_S`, was 120).
- **Log upload after a late first fix:** the trip-end upload also runs when the first fix came `NOFIX_LOG_MIN_S` (5 min) or more after GPS on, with reason "trip with late GPS fix". The `[trip]` summary now gives when A-GPS answered (`A-GPS ok at N s`), since the full reply has usually left the 3 KB log by the end of a trip.

**To test:** on the bench, a Wi-Fi check-in should no longer drop `battRestMv` below the cellular resting value. On the next drive: tracking starts within about a minute of pulling away, and no `lowbatt` while the resting voltage is above 3.55 V.

## Trip home: 2026-12-14 evening (`phase2.5-0.24` installed on the way, PPK2 ampere mode, Pi logger)
Pi log `tools/ppk_runs/20261214-115756-trip.csv` (11:57-19:31, lined up with the history rows and the crash log uploaded at 19:12). **Parked away** 18:28-18:47: cellular check-ins every 5 min, 22-25 s awake, 0.5-0.6 mAh each, floor 8.2 mA, **12.8 mA average**. **0.24 installed over cellular** 18:48-18:52 (4 min download and flash, 6.2 mAh, about 1.4 MB of mobile data); it first ran 18:57:41 and confirmed in 14 s. **Drive** from about 19:08 to 19:24, about 13 km: 7.9 km along the fixes, plus 5.5 km (straight line) before the first fix; up to 78 km/h. **Moving mode while driving: 70 mA** (12.9 mAh for 11 min). **GPS:** first fix 107 s after GPS on, A-GPS ok. The previous fix was an hour earlier (18:28). The first two minutes of driving had no GPS because of the brownouts below. **Arriving home** (garage, CSQ 5): 3 reports failed (20 s each) and were sent from the buffer at 19:25:19. Then **86 mA** in moving mode on a weak cell signal, still tracking at 19:32, 8 min after stopping. **Home during the day** (12:00-17:48): 8.9 mA average.

- **Three brownouts at modem power-on at the start of the drive** (reset reason 9: 19:08:15, ~19:08:27, ~19:10:55; `crashed` alerts with `c: 9`). Each time it was the moment GPIO21 switched the modem on: right after a motion wake with Wi-Fi skipped (twice), and once right after a 9.7 s Wi-Fi scan. Peaks reached the PPK2's 1 A limit. The cell was resting at ~3.70 V. The parked check-ins away, also on a 3.70 V cell, powered the modem on cleanly (peaks 1.0 A, no reset), so it's marginal, not every time. It's the same rig as the 11-21 brownouts (PPK2 shunt and leads in series with the cell). The 470-1000 µF capacitor across BAT suggested then is still the hardware fix to try. Without the PPK2 in series it may not happen at all; that's not tested yet.
- **A brownout wipes the trip state.** A brownout counts as a crash, so `setup()` clears the RTC state. The motion wake is forgotten, the board restarts in parked mode, there's no `moved` alert (the move was only reported as `moved_wifi` once home had been missing twice, at 19:12:14), and tracking started ~4 min after the car started moving. Each restart also re-scans Wi-Fi for 9.7 s (~0.27 mAh), because "Wi-Fi failed recently" was lost too. **Fix:** treat a brownout like a deep-sleep wake, not a crash: keep the RTC state (it's valid; only the supply dipped), still send the `crashed` alert and the log. Keep the wake reason (motion) so tracking goes on. And maybe power the modem on in 2 steps or wait ~100 ms after Wi-Fi is off (main.cpp `setup()`; `modemPowerOn()`).
- **Tracking at home on a weak cell:** 86 mA in moving mode in the garage, with 3 failed reports, for 10+ min after the car stopped. **Fix (known):** end moving mode early when GPS shows the car stopped at home, or home Wi-Fi is back (connect and report over Wi-Fi), instead of the full `MOVED_TRACK_S` tail.
- **What worked:** 0.24 installed by cellular OTA without trouble. Every report while driving went on time. A-GPS answered on every start.

### Firmware `phase2.5-0.25` (2026-12-14): keep state through a brownout
Built (RAM 15.7 %, flash 15.7 %; RTC state still fits) and published for OTA 2026-12-14 (63 chunks; replaces 0.24), not installed. A brownout reset keeps RTC memory (the 12-14 log ring survived each one) but loses the clock, and 0.24 and earlier cleared the RTC state on it like a crash.
- **State kept:** on reset reason 9 with valid RTC state, `setup()` no longer clears it, so the trip, the motion wake's tracking window (`movedUntilEpoch`), queued history, a pending command ack and the Wi-Fi skip all carry on. The `crashed` alert and the log upload still happen. Other crashes (panic, watchdogs) still start fresh.
- **Clock put back:** the time is saved in RTC at the start of each run and just before modem power-on (`clockEpoch`). After a brownout it's restored from there (behind by at most that run's awake time) until the next server reply sets it properly. Without it the tracking window and the Wi-Fi skip can't be checked.
- **Moved alert not lost:** a queued `moved` / `moved_gps` / `moved_wifi` is kept in RTC (`movedPending`) until a report with alerts goes through, and re-queued after a brownout.
- Log line: `[boot] brownout: state kept, clock restored, moved alert re-queued`.
- `RTC_MAGIC` changed, so the first boot of 0.25 starts with fresh RTC state; the trip comes back from flash.

**To test:** hard to make a brownout on demand. On the PPK2 rig with the cell around 3.70 V, the start of a drive did it 3 times on 12-14. After one: no `[state] restored trip from flash`, mode moving, a `moved` alert, and tracking carrying on.

## Firmware `phase2.5-0.26` (2026-12-19): position model (README P1-P4)
Published for OTA 2026-12-19 (1009 KB, 64 chunks; replaces 0.25), not installed. Includes 0.25. The RTC state layout changed (magic bumped), so the first boot after the update starts with an empty history buffer and restores the trip from flash.
- **P1 `status/lastFix`:** `{lat, lon, ts, source, sats, hdop}`, the last real position. `ts` is epoch seconds (the status `ts` is server milliseconds). `source` is `gnss` (a GPS fix, with `sats` and `hdop`) or `home-wifi` (on home Wi-Fi with a saved parked spot, so the car is there; renewed every home check-in). A GPS fix replaces a home-wifi one. Kept in flash (`lastfix`) so a power-on still reports it: saved when the position or source changes, otherwise at most every 6 h (`LASTFIX_SAVE_S`). Written inside every status, since a status write replaces the whole `status` node. `status.lat/lon/posSrc/fixAgeS` stay as before for the current page.
- **P2 history rows:** coordinates (and `kmh`) only when a new fix was taken for that row; each fix goes on one row only. Otherwise `fix: "failed"` (GPS was on this run) or `fix: "skipped"`. The `stale` repeats and the `est` saved-spot rows are gone. The page's trip start (lead-in) still works from the last row that had a position.
- **P3 hourly GPS while parked:** a fix attempt every hour (`PARKED_GPS_S`), also at home on Wi-Fi, whether or not the last one got a fix; not on a low battery, in shutdown or with the board hot. A fix taken for any other reason counts as that hour's attempt. No back-off after failures (decided 2026-12-19: hourly is the goal). Log: `[gnss] parked fix failed (N in a row): next try in 60 min`. Diag shows `trip.nextGps` and `trip.gpsFails`. On home Wi-Fi a fix never raises `moved_gps` (garage GPS can wander 50-100 m); it still updates `lastFix` and `moveM`.
- **P4 cell tower:** on cellular check-ins, `status.tac` and `status.cellId` from `AT+CPSI?` (LTE online only), and `cell: "<plmn>/<tac>/<cell id>"` on the report's history row. The page can look these up in a cell database (OpenCelliD) for a ~1-5 km position (W2).
- **Pages (deployed 2026-12-19):** `data.html` explains `lastFix`, `tac`, `cellId`; history notes read "GPS tried, no fix" / "no GPS this check-in"; `fix` and `cell` aren't offered as graph values.

**Cost (est.):** one parked GPS try is ~0.5-0.8 mAh (modem boot plus up to 45 s of GPS), so hourly tries add ~0.5-0.8 mA: on the 2000 mAh cell ~8.6 → ~8 days. Measure with the PPK2. While on Wi-Fi the modem is powered for GPS with its radio on (as the old one-off "learn the parked spot" fix did), so it may also register on LTE during the try; check on the PPK2 whether `AT+CFUN=0` before the fix saves current and still gets a fix.

**To test (bench):** after the update `status/lastFix` appears with `source: home-wifi` at the first home check-in. Within an hour a check-in powers the modem for GPS (`[gnss] fix in` or `parked fix failed`), and `lastFix` turns `gnss` if it got one. Indoors, failures keep retrying hourly (`next try in 60 min`). History rows: `fix: skipped` on home check-ins without GPS, coordinates only on rows with a new fix. On a cellular check-in (Wi-Fi off) `tac`, `cellId` and the row's `cell` appear.

**P5 (hardware, not started):** active external GPS antenna and a cold-start time-to-fix test against the 45 s parked timeout. A-GPS (`AT+CAGPS`) has been asked on trips since 0.22 but isn't used on parked fixes, where the modem has no data link on Wi-Fi.

## PPK2 phase codes 13-15 and viewer lanes (2026-12-19, firmware 0.27)
From the PPK2 log of 12-19 20:36-22:31 (two drive legs, 66.4 mAh): the Components lanes followed the LED, not the board.
- The **motion check** (`confirmMotion`, 30 s at ~41 mA) runs before `led(Led::Boot)`, so it had phase code 0: awake with no lane (20:44, 21:09, 21:38).
- While **tracking**, the LED holds the last result (OkCell), so ~35 min of driving showed as "Result" and the GNSS lane was nearly empty although GNSS was on throughout.
- A **failed check-in** (`failedCheckIn`) went from Lte straight to sleep with no result code (4 attaches at 21:42-21:57, CSQ 12).
- The **RI** lane was mostly "modem off": RI reads low whenever the modem is unpowered.

Firmware (in the working tree, not in 0.26 as published; ships with the next version): `statusled::phase()` writes only the logic-port code, leaving the LED alone. Code 13 MotionCheck at the start of `confirmMotion`, 14 Tracking in the awake loop once the result pattern has played, 15 NoLink at the start of `failedCheckIn`. Codes in [ppk2_phase_codes.csv](ppk2_phase_codes.csv). No current cost (GPIO writes only).

Viewer (`tools/ppk_web.py`/`.html`): lanes renamed and reordered; new "Awake, no phase" (awake with code 0: catches any step still unlabelled), Motion check and Tracking lanes; NoLink joins Result; RI shown inverted as "Modem on (RI high)". Index version 3 (the per-minute index rebuilds once). Scroll on the current graph zooms around the pointer; single 100 ms rows get dots; the tooltip no longer shows the old point's duration after a zoom. Older logs still show tracking as Result.

**Radio markers on D6/D7 (same firmware):** the phase code shows one step at a time, so Wi-Fi looked off during Send and GNSS off while tracking. Two free header pins now carry radio levels that can overlap the phase: **GPIO1 (header left 20) → PPK2 D6 = GNSS on** (follows `gnssOn`; every change goes through `setGnssFlag`) and **GPIO2 (left 16) → D7 = Wi-Fi on** (set when `wifilink::connect` or a scan turns the radio on, cleared in `wifilink::off`). Both held low in deep sleep. Neither is a strapping pin or used by the app (GPIO2 is the V1 board's gauge SCL, only probed by the bringup console). `ppk_log.py` adds `gnss_on` and `wifi_on` columns (1 if high at any point in the 100 ms bin; bits 0x40/0x80) and prints on-time and mAh for each; the logger on the Pi needs restarting to pick it up. The viewer adds "GNSS on (D6)" and "Wi-Fi on (D7)" lanes when a file has the columns (index version 4). Modem power is still read from RI.

## Firmware `phase2.5-0.27` (2026-12-20): PPK2 logic markers
Built and published for OTA 2026-12-20 (1033168 bytes, 64 chunks, sha256 b3aaa8a0...; the device was running 0.26). Installed 2026-12-20 (0.28 found it running). Contents: the phase codes 13-15 and the GNSS-on (GPIO1 → D6) / Wi-Fi-on (GPIO2 → D7) markers above; nothing else changed from 0.26. No current cost (GPIO writes only).

**To test (PPK2 rig, D6/D7 wired):** after the install, a Wi-Fi check-in shows "Wi-Fi on (D7)" from the connect until sleep, covering Send and Result; a parked GPS try or a drive shows "GNSS on (D6)" for as long as GNSS is powered; a drive shows Tracking between reports instead of Result; a motion wake shows "Motion check" (no more "Awake, no phase" there); a check-in with no link ends in NoLink.

## Firmware `phase2.5-0.28` (2026-12-20): orange LED for the motion check
Built and published for OTA 2026-12-20 (1033168 bytes, 64 chunks, sha256 05cbfb97...; the device was running 0.27). Not installed yet. The only change from 0.27: a motion wake shows solid orange (`Led::MotionCheck`, RGB 40/8/0, redder than the GNSS yellow) while `confirmMotion` watches the accelerometer, instead of staying dark. Not a drive: dark again and back to sleep. A drive: Wi-Fi/modem colours follow. Cost ~1-2 mA for up to 30 s, about 0.01 mAh per motion wake. PPK2 code 13 as in 0.27.

**To test:** tap or move the board while it sleeps: the LED turns orange within a moment and goes dark after up to 30 s if the motion stops.

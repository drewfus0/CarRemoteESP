## 2026-12-07

revision.

Change of design

1. GPS/position data info
Position of the car is a primary requirement.
Logs should only contain known measured at time data.
Device should try to acquire GPS coord every hour. Can log as fail if un successful.
Status in rtdb to have last known coords, (with time stamp and detail of quality. Logs only have coords when measured.
Position improvements when the car is moving. Coords every second when GPS acquired.
Breakup data sending to only send minimal/changed data to enable more frequent updates for things like coords, when moving
Feel free to suggest/revise this.

2. Secondary key is lost/misplaced.
Secondary objective of the device is to know if the car is locked and to be able to lock, unlock the car when not near it. Eg left the car unlocked when I walked away. Note Kay might be in the car so will need to unlock on return.
Seeking alternative ways to achieve this?
Aware of insurance and security implications, but mostly interested in technical solutions to think thru how this could be done.

3. in DESIGN.md we talk about 4 inputs from the car.
Car power → 5 V	Pololu D36V28F5 (5 V 3.2 A buck, 50 V input, EN pin) or a quality hardwired 12→5 V USB-C car adapter	Feed 5 V to the board's USB-C/5 V input.
Input protection	3 A fuse (fuse tap) → SS34 Schottky (reverse polarity) → SMBJ24A TVS to ground → 100 µF 35 V electrolytic	The car rail sees spikes (cranking, load dump). Don't skip this.
Car voltage sense	1 MΩ / 150 kΩ divider + 100 nF to ground → ESP32 ADC	~10 µA draw. Reads up to ~25 V. Calibrate against a multimeter.
Ignition (ACC) sense	PC817 optocoupler, 4.7 kΩ series resistor from ACC, ESP32 input pull-up	Isolated, survives car spikes. Can wake the ESP32 from deep sleep.

car power will come from acc voltage trough the sigerat ligther socket and usb plug device. is only powered when car is on.
and Car voltage sense which handles the full voltage range expected.
these two points should cover all points needed?
we could even get advance diagnoistic from just this two.
the voltage level would tell us the car is on as it would be 13+v, or off when under. 

### Review of the 2026-12-07 notes (Claude, 2026-12-08)

#### 1. Position data

**Only measured positions in the logs: agreed.** Today (0.16+) history repeats the last fix with `stale: true`, which mixes measured and carried-forward data. Proposed model:
- `status/lastFix`: `{lat, lon, ts, sats, hdop, source}`, overwritten only by a real fix. The page shows its age.
- History rows carry coordinates only when a fix was taken in that row; otherwise none, or `fix: "failed"` / `"skipped"` so the attempt is still recorded.
- `source`: `gnss`, `home-wifi` (on the home network, so position known), or `cell`.

**Hourly GPS attempt while parked.**
- Pros: catches moves the motion sensor misses (sensor fault, slow tow, ferry, transporter); regular proof of position.
- Cons: the GPS is in the modem, so each attempt powers the modem up even at home: ~0.5–0.8 mAh per try, ~+0.5–0.8 mA average, about one day off the ~15-day estimate. Acceptable.
- **Real problem:** the modem is unpowered between check-ins, so every fix is a cold start (168 s measured in Phase 0) against a 45 s parked timeout. Many hourly tries will fail.
- Fixes:
  - an active external GPS antenna (essential in the boot)
  - investigate AGNSS (assisted GPS, satellite data over the network)
  - back off where fixes keep failing (garage): after 3 failures with no motion, try every 4 h; the motion sensor still covers a real move
  - log the cell tower ID (`AT+CPSI?`) at every cellular check-in for free; the page can turn it into a rough position (~1–5 km) via OpenCelliD

**1 Hz while moving: sample every second, send in batches.** The ~950-character login token goes in every request URL, so each request is ~1.2 KB regardless of content.

| Approach | Per driving hour | Per month at 1 h/day |
|---|---|---|
| One request per second | ~4.3 MB | ~130 MB (most of the 200 MB plan) |
| 1 Hz samples, batched every 10 s | ~0.5 MB | ~15 MB |
| Current (60 s reports) | ~0.12 MB | ~4 MB |

- Read GPS every second into a device buffer; send every 5–15 s as one compact write (packed array e.g. `[t, lat×1e5, lon×1e5, kmh]`, ~25 bytes/point) to a separate path like `/track/<trip>/<chunk>`.
- Optional thinning: keep a point only on a heading change > ~15° or every 50 m.
- Status separate and small: send only changed fields, or once a minute (already `PATCH`, so easy).
- **Storage catch:** 1 Hz adds ~300 KB per driving hour and nothing prunes history yet; the page reads all of it. Add pruning and per-trip loading first.

#### 2. Spare key lost: other ways to lock/unlock

This blocks Phase 3 as designed.

| Option | How | Pros | Cons |
|---|---|---|---|
| A. New remote, never programmed as a key | Buy a replacement CR-Z remote; pair only the remote part, never cut a blade or register its immobiliser chip | Same plan as Phase 3, safer (no transponder to remove) | Pairing may need a dealer/locksmith with Honda's tool; check for a DIY pairing sequence |
| B. Relays across the driver's door lock switch | Like the fob-button plan, on the door switch | No fob, no radio, no rolling codes | Wiring inside the door; inside-switch locking usually doesn't arm the factory alarm |
| C. OBD port CAN bus | ESP32-S3 built-in CAN controller + transceiver (SN65HVD230, ~$3) | Read lock/door status, permanent 12 V, diagnostics; listen-only is low risk | Sending lock commands needs reverse engineering; body CAN may not be on the OBD pins; writing to the bus can upset modules |
| D. Aftermarket central-locking/alarm module | Module on the lock motors, triggered by the ESP32 | Proven parts, arms its own alarm | More wiring into the car |

**Knowing whether it's locked** (separate from locking it):
- Best: tap the lock-position switch wire in the driver's door into an optocoupler input (real state).
- Via CAN (option C): lock/door state likely broadcast on the body bus.
- Indirect (events, not state): 433 MHz receiver (CC1101) hears the remote; light sensor on the indicator flash; accelerometer sees door slams.

**Lockout risk (key inside):**
- Get a blade-only key cut (no transponder) from the key code: opens doors, can't start the car. Worth doing anyway with the only key possibly lost.
- Firmware: always allow an unlock within a window after a remote lock; refuse a lock on low battery.

#### 3. Socket power only, plus voltage sense

Good simplification, with one catch: **the socket is off when the car is off.** A voltage sense on the socket:
- reads 0 V parked, so it says nothing about the 12 V battery when it matters (the CR-Z's battery is small)
- doubles as ignition sense, so the PC817 isn't needed
- even simpler for ignition: a divider on the board's USB 5 V into an RTC GPIO gives an instant wake on "car on" (the gauge-based external-power check is slower)

**Thresholds:** key at ACC with the engine off reads ~12.4 V, so use two: > ~9 V = ACC on, > ~13.2 V = engine running and charging.

**Diagnostics while driving:** DC-DC charging voltage (~14 V expected), idle-stop dips, drop under load. Measure in the car first; the cranking dip is mostly hidden because the socket usually cuts out while cranking.

**For 12 V battery health parked:** add one sense-only wire to permanent 12 V (OBD pin 16 or a fuse tap) through the 1 MΩ divider (~10 µA, current-limited). Power still only from the socket, so no drain risk. Gives resting voltage, slow-drain detection, a "car battery weak" alert.

**Practical:** a USB adapter only gives 5 V, so the sense needs its own 12 V lead. A socket plug with a short 12 V lead into a small board (5 V regulator + divider + TVS) is neater.

**Bonus:** the cell only charges while driving (cabin usually cooled), which sidesteps most of the hot-car charging risk (DESIGN §3.4).

#### Other gaps and improvements
1. **Alerts nobody sees:** moved / battery-low only show on the page. Push them from the device (ntfy.sh or a Telegram bot), no paid Firebase plan needed.
2. **Stolen-device plan:** firmware holds the device and Wi-Fi passwords, flash readable until encryption is on. Response: disable the device's Firebase user, change the Wi-Fi password.
3. **Cellular OTA doesn't check the server certificate:** only allowed with `cell:true`, but signed firmware should come before the car install.
4. **SIM expiry and data use:** alert past a monthly data threshold; reminder before renewal.
5. **Replace the cell first:** brownouts on the current cell make other measurements suspect.
6. **Phase order:** Phase 4 (signed commands) can go ahead with `ping` / `locate` as test commands. Phase 3 becomes "choose A–D" plus lock-state sensing.


## 2026-12-07
## website revision

### Website revision proposal (Claude, 2026-12-11)

The main page today is one long column: status tiles, map, trips (last 24 h), commands, alerts, and a large Debug panel. `data.html` documents every database path. It works on the bench, but in daily use the questions are "where is the car, is it OK, what happened", and the page answers them in that order only partly. The 2026-12-07 design changes (measured-only positions, hourly GPS, 1 Hz tracks while moving, socket voltage, lock state) also need new places on the page.

#### 1. Page layout: answer the main questions first
Mobile first (it'll mostly be opened on the phone), in this order:

| Order | Block | Shows |
|---|---|---|
| 1 | **Where** | Map with the last measured position, its age and quality, and a one-line "Parked at home since 14:05" / "Moving, 62 km/h, 2 min ago" |
| 2 | **Is it OK** | A row of small tiles: device battery (days left), car 12 V, lock state (when wired), cabin temp, last check-in. Each is green / amber / red; anything not green sorts to the front |
| 3 | **What happened** | One timeline of trips, alerts and notable events (charge started, GPS failed 3×, reboot), newest first, by day |
| 4 | **Do** | Commands: Locate now, Ping, and later Lock / Unlock |
| 5 | Settings | Interval, mode, heat alert, push notifications |

Move the Debug panel (test tools, log, Wi-Fi scan, diagnostics, OTA) to its own `debug.html`, linked from the footer next to `data.html`. It's the biggest part of the page and only needed at the bench.

#### 2. Position (matches the measured-only model in §1 of the review above)
- **Map marker = `status/lastFix` only.** Label it with its age ("fix 2 h 14 min ago, 9 sats, ±6 m"). Grey it out past ~2 h so an old fix never looks current.
- **Source shown on the marker:** GPS = pin with an accuracy circle (from HDOP); home Wi-Fi = house icon on the saved spot; cell tower = a 1–5 km shaded circle, no pin.
- **Hourly GPS attempts:** a small strip under the map, one tick per hour for the last 24 h: green = fix, red = failed, grey = skipped (backed off). Shows at a glance whether the car is somewhere GPS can't reach (garage).
- **History rows without a fix** stay in tables but are never drawn on the map (already true for `stale` rows; becomes the rule).

#### 3. Trips and 1 Hz tracks
- **Trip index** written by the device at trip end: `/trips/<id> {start, end, km, maxKmh, startPos, endPos, points}`. The page lists trips from this small index instead of rebuilding them from all of history, so a month of trips loads in a few KB.
- **Track on demand:** tapping a trip loads only its `/track/<trip>/<chunk>` arrays. Draw the 1 Hz line with speed shading (slow = blue, fast = red), start/end markers, and stops > 2 min as dots.
- **Live follow while moving:** when `mode` is `moving`, listen to the current trip's newest chunk and move the marker every 5–15 s (one chunk per write), with a "follow" toggle so you can still pan around.
- **Day picker** (as on `data.html`) for older trips; keep the CSV download per trip.

#### 4. Device battery
- **Days left** as the headline instead of volts: remaining mAh from a voltage→% table for the fitted cell (the gauge % works on the new cell; it didn't on the NACCON) ÷ the average drain over the last 24 h. From the 2026-12-09/11 run: ~8.5 mA quiet → ~8.6 days on the 2000 mAh cell.
- **Chart, last 7 days:** voltage line, with charging periods shaded and motion wakes as ticks, so a jump in drain is visible and has an obvious cause (false wakes cost ~9–10 mAh each).
- **Cell setting** in Settings: capacity (mAh) and name, so the estimate follows a cell swap.

#### 5. Car (socket voltage, §3 of the review)
- **Tile:** off / ACC (~12.4 V) / running and charging (>13.2 V), with the last driving voltage.
- **Per trip:** min/avg/max socket voltage in the trip summary (charging-system health).
- **If the permanent-12 V sense wire is added:** resting voltage over 7 days in the same chart style as the device battery, with a "car battery weak" alert below ~12.2 V resting.

#### 6. Lock state and lock/unlock (Phase 3/4, after a method A–D is chosen)
- **Lock tile:** Locked / Unlocked / Unknown, with the source (door switch, CAN, or "last remote press heard") and its age. Unknown is shown as Unknown, never guessed.
- **Lock / Unlock buttons** only after Phase 4 signing. Hold-to-confirm (not a single tap), show the outcome from the device's ack, and refuse Lock while the device battery is low.
- **"Walked away unlocked" alert:** car parked, unlocked, no motion for N minutes → push alert with a Lock button.

#### 7. Alerts that reach you
- **Push via ntfy.sh** (free, no paid Firebase plan): the device posts on `moved`, `battery low`, `heat`, `crashed`; the ntfy app on the phone shows them. Settings page holds the topic name and which alert types to send.
- **On the page:** alerts move into the timeline (§1). Each can be acknowledged, so the "Is it OK" row stops showing it as new.

#### 8. Data and housekeeping
- **History pruning:** nothing deletes old `/history`. Do it from the page (on open, delete keys older than 30 days; the rules already let the owner write) or from the device after a Wi-Fi check-in. Same for `/track` chunks.
- **Mobile data:** show cellular use against the 200 MB plan with a month-end projection, and an amber tile past 70 %.
- **Installable (PWA):** a manifest and a small service worker so it opens from the home screen and shows the last known status while offline.
- **Keep the stack:** plain JS modules, Leaflet, Firebase SDK from the CDN, no build step. For charts, a small library (uPlot, ~45 KB) or hand-drawn SVG.

#### 9. Graphs: one page for any value (`graph.html`)
Yes, its own page. Graphs need width and a few controls, and they'd crowd the main page. The main page keeps only the small 7-day battery chart (§4) and links to `graph.html` from each tile ("Battery → graph").

**What it does**
- **Pick values** from a list (checkboxes), grouped: Battery (voltage, resting voltage, %, drain mA), Temperature (cabin, board/chip, humidity), Radio (Wi-Fi dBm, CSQ, RSRP), Driving (speed), Device (awake s per check-in, data used), Car (socket voltage, once wired).
- **Pick a range:** 6 h / 24 h / 7 d / 30 d, or two dates. Pan and zoom by dragging; the range goes in the URL (`graph.html?v=battMv,cabinC&from=…&to=…`), so a view can be bookmarked or linked from a tile.
- **Two y-axes at most,** grouped by unit (V on the left, °C on the right). A third unit opens a second graph stacked below, sharing the time axis, so lines with different units never share a scale.
- **Background bands** for context: moving (blue), charging (green), shutdown/low battery (red), gaps with no data (hatched, never joined by a line). Alerts as small markers along the top.
- **Hover/tap** shows all selected values at that moment, plus the mode.
- **CSV download** of exactly what's on screen.

**One list of values, used everywhere.** A single table in a shared `fields.js` (key, label, unit, group, how to format, sensible axis range), as `data.html` already has for the history columns. The graph page, the trip table, `data.html` and the CSV export all read from it, so a new firmware field shows up everywhere by adding one line. Fields the page doesn't know yet still appear in the list under "Other", as `data.html` does today.

**Where the data comes from**
- `/history` already has: `battMv`, `battRestMv`, `battPct`, `cabinC`, `kmh`, `awakeS`. These can be graphed with no firmware change.
- **Only in `status` now (latest value, no history):** `boardC` (chip/board temp), `rh`, `wifiRssi`, `csq`, `crate`, `dataKB`. Firmware change: add them to each history row (~40 bytes a row, under 0.5 MB a month at 10-min check-ins, nothing extra sent).
- **Drain in mA** is worked out on the page from the change in `battPct` × cell capacity over time, smoothed over a few hours. It's labelled "estimated"; the PPK2 CSVs remain the measured source.
- **1 Hz tracks (§3)** add speed and, if the firmware sends them, satellites/HDOP per second. The graph reads them only for a range inside one trip.
- **Loading:** one day of history is ~150 rows (~30 KB), so 30 days is ~1 MB. It's fetched once per range and cached in the browser (IndexedDB), so going back over the same days costs nothing. Past ~7 days, points are averaged into 10-min buckets before drawing.

**Later:** PPK2 runs uploaded as summary rows (1-min averages and phase totals) under `/power/<run>`, so measured current can sit on the same graph as the voltage.

#### Suggested order

| Step | Needs firmware? | What |
|---|---|---|
| W1 | No | New layout (§1), Debug to its own page, battery days-left + 7-day chart (§4), history pruning (§8) |
| W1b | No, then a small one | `graph.html` and shared `fields.js` (§9) on the values history already has; then firmware adds `boardC`, `rh`, `wifiRssi`, `csq`, `crate`, `dataKB` to history rows |
| W2 | Yes: `lastFix`, fix attempts in history | Position marker, source icons, hourly GPS strip (§2) |
| W3 | Yes: trip index + `/track` chunks | Trip list from index, 1 Hz tracks, live follow (§3) |
| W4 | Yes: ntfy posts | Push alerts, timeline with acknowledge (§7) |
| W5 | Hardware: socket voltage sense | Car tile and per-trip voltage (§5) |
| W6 | Phase 3/4 | Lock tile, signed Lock/Unlock (§6) |

#### Questions for you
1. Phone only, or does it need to work well on a desktop too (side-by-side map and timeline)?
2. Is anyone else going to use the page (a second owner account), or just you?
3. ntfy.sh is public-by-topic-name (a long random topic is effectively private). OK, or prefer a Telegram bot?
4. W1 can start now without firmware changes. Want it next?


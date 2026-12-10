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


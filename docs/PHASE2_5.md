# Phase 2.5: improvements (no new hardware)

Goal: tidy the Phase 2 firmware while the Phase 2/3 parts are on order. Make it cheaper to run, safer in the heat, and easier to test and debug before it goes into the car.

**Firmware version:** `phase2.5-0.x`. **Done when:** every item below passes its test on the bench (or in the car on USB), and the results are recorded at the end of this file.

Scope:
- **Part 1 (built):** A1–A6 from the improvement list.
- **Part 2 (planned 2026-11-11):**
  - **A7 Wi-Fi when parked**
  - **A8 remote log**
  - **A9 OTA updates**

  Together these let the board run untethered on its 18650 during bench testing: no USB, with logs, diagnostics and updates done remotely.

Other B and C items (signed commands, data budget, page charts, modem power GPIO, TLS resumption, etc.) are listed at the bottom for later.

---

## A1. Status LED off during sleep

**Why:** the WS2812 keeps showing its last colour through deep sleep (usually green). That's a few mA all night, likely as much as the rest of the sleeping board.

**Plan**
- `goToSleep()` sets the LED to black before sleeping.
- Check-in feedback stays: blue while working, then a short green (or red) flash for ~300 ms before sleep.
- Awake modes (driving, moved) keep the current behaviour.

**Note:** even when black, the WS2812 draws ~0.5–1 mA idle. Removing that needs a hardware change (cut its supply), so it's listed under "later" and will be quantified with the PPK2.

**Test:** watch the LED through a check-in: blue → brief green → off. It stays off during sleep.

**Since 0.18:** one colour per phase (`src/app/status_led.h` has the table). Dim white on wake, cyan while joining Wi-Fi, blue for modem power-up and LTE attach, yellow while waiting for a GNSS fix, white while sending, blinking magenta during OTA. Results: green with one blink = sent over Wi-Fi; green then a blue blip = sent over cellular; yellow with two blinks = failed but the point is kept for later; red with two blinks = failed and nothing could be kept; three quick red blinks = going into shutdown sleep. Live mode stays dim purple. Since 0.28 a motion wake shows solid orange while it watches the accelerometer (up to 30 s, radios off); dark again if it wasn't a drive. Result patterns play once (~0.8 s before sleep), then hold their colour while awake.

---

## A2. Keep trip state through power loss

**Why:** today's drive produced three "moved" alerts, because each car-USB power cut wiped RTC memory: the parked anchor, `movedUntil`, the alert suppression time and the data counters.

**Plan**
- Mirror the important fields into NVS (flash) in one small blob: anchor lat/lon + set flag, `movedUntilEpoch`, `lastMovedAlertEpoch`, `ignOffEpoch`, cumulative data bytes and TLS opens, plus `lastHotAlertEpoch` (A3).
- **Restore** from NVS on power-on (when the RTC magic is missing). Deep-sleep wakes keep using RTC as now.
- **Write only when something changes:** anchor moved, alert sent, mode change. Data counters are saved at most once per hour. That's roughly tens of writes a day, far inside flash endurance (NVS wear-levels across its partition).
- Alert suppression uses the stored `lastMovedAlertEpoch`, not `movedUntilEpoch`. The rule becomes "no new moved alert within 30 min of the last one".
- The data estimate survives power loss and is reported as "since <date>". A `resetdata` command zeroes it, e.g. at the start of each plan month.
- Stale-state guard: if the restored state is older than 7 days (from the clock once it's set), drop the anchor and moved state rather than trusting them.

**Test**
1. Let it anchor, then pull power and restore it. The serial log shows "restored state from flash" with the same anchor, and there's no new alert at the next check-in.
2. Force a move (temporarily lower `GPS_MOVE_M`, or carry it down the street), cut power mid-trip, then restore it. There should be no second alert within 30 min.
3. The data counter on the page continues from before the power cut.

---

## A3. Cabin heat alert

**Why:** the car sits in Australian sun; the cabin reached 36.8 °C on an ordinary November afternoon.

**Plan**
- Read the cabin temperature at every check-in (already done).
- Raise a `hot` alert when the cabin is at or above the threshold (default **50 °C**). It re-arms only after the cabin drops 5 °C below the threshold (hysteresis), so there's one alert per hot spell.
- The threshold is set from the page with a new command `hotalert <°C>` (range 30–80, 0 = off), stored in NVS.
- The alert includes the temperature. The page shows "Cabin hot: 52.3 °C".
- With no cabin sensor fitted, nothing happens. Board temperature is handled by A4, not this alert.

**Test:** set the threshold just above room temperature (e.g. 25 °C) and warm the BMP280 with your fingers: one alert. Hold it warm for another check-in: no second alert. Let it cool 5 °C below and warm it again: a new alert.

---

## A4. Protect the board in the heat

**Why:** the ESP32-S3R8 is rated to 65 °C ambient, and a closed car can pass that. The modem and GNSS add heat while awake.

**Plan**
- Measure the chip temperature (`temperatureRead()`) **at wake, before** starting the modem or GNSS, so the device's own heat doesn't inflate it. Send `boardC` from that reading. The die runs a few °C above ambient, so the thresholds allow for that.
- **Hot (≥ 60 °C die):**
  - parked interval at least 30 min
  - skip GNSS fixes unless a `locate` was asked for
  - stream not opened
  - one `board_hot` alert
- **Critical (≥ 70 °C die):** report once and sleep 60 min with the radio off (`CFUN=0`), still waking on ignition. Then try again.
- Clear the hot state when the reading falls back below 55 °C (hysteresis).
- **Driving is exempt** from the slow-down: the car is moving and usually air-conditioned. Critical still applies.
- The status shows `heat: ok | hot | critical`, and the page tints the board temperature.

**Test:** add a `fakeboard <°C>` debug value (part of A5) to simulate 62 °C and 72 °C. Check the mode, the interval, that no fix is taken, and the alerts. Clearing it returns to normal.

**Later:** the 18650's own charging and storage limits in heat (no charge above ~45 °C) is a hardware question. It's under "Investigate later" below.

---

## A5. Debug commands

New page commands (owner only, same `cmd` path and sequence-number rules as now):

| Command | Action |
|---|---|
| `reboot` | Ack first, then `ESP.restart()` after the ack is sent. |
| `diag` | Writes a one-off `/cars/crz/diag` object: firmware and build date, modem revision (`AT+CGMR`), ICCID, `AT+CPSI?` line, CSQ/RSRP, the APN in use, reset reason, uptime, wakes, free heap/PSRAM, the RTC/NVS state (anchor, `movedUntil`, alert times, heat state, overrides), the sensor list and the battery voltage/%. |
| `fakebatt <mV>` | Pretends the cell is at that voltage to exercise low-battery (3.55 V) and shutdown (3.35 V). `0` clears it. RTC-only: a power cycle clears it, and it **expires automatically after 60 min**, so it can't strand the device in shutdown. |
| `fakeboard <°C>` | Same idea for the A4 heat logic. `0` clears it; expires after 60 min. |
| `resetdata` | Zeroes the persistent data counter (A2). |

- Any active fake value appears in status as `fake: {...}`. The page shows a red "TEST VALUES ACTIVE" banner.
- **Shutdown safety with fakebatt:** shutdown normally waits for ignition, which isn't wired. Sleep in shutdown therefore always uses a timer when a fake value is active, so the device wakes, finds the fake expired and recovers.
- **Database rules:** add `diag` as device-write, owner-read. Commands keep the existing validation; the device refuses unknown values.
- **Page:** a collapsed "Debug" panel with Reboot, Diagnostics (shows the latest diag JSON), Fake battery, Fake board temp and Reset data counter.

**Test**
- `diag` populates the page panel.
- `reboot` acks, and the next status shows reset reason 3 (software).
- `fakebatt 3500` → `low_batt` mode, hourly interval, "battery low" alert.
- `fakebatt 3300` → `shutdown`, "shut down" alert, wakes on the timer, expires, back to parked.
- `fakebatt 0` restores normal immediately at the next check-in.

---

## A6. Instant commands while moving

**Why:** without the ignition input, "moved" is how a drive shows up. Commands currently wait up to 60 s for the next report in moved mode.

**Plan**
- Open the command stream in **moved** mode as well as driving, using the same code path.
- Status/ack `via: stream` confirms it.
- Data cost: about 1–2 KB/min while moved. That's acceptable because moved periods are short.
- With heat ≥ hot (A4), don't open the stream.

**Test:** force moved (carry it, or `fakemove` below), send a ping, and check it's acked `via stream` within ~5 s.
- Small extra debug aid: a `fakemove` command sets `movedUntil` = now + 10 min without an alert, to test this indoors.

---

# Part 2: untethered testing

## A7. Wi-Fi check-ins when parked

**Why:** most parked hours are at home, in Wi-Fi range.
- **Free data:** a check-in over Wi-Fi costs nothing from the SIM plan.
- **Modem radio off:** while on Wi-Fi the modem doesn't need to stay registered with Vodafone. That is probably the largest part of the sleep current (confirm with the PPK2).
- **Better security:** Wi-Fi can verify Google's TLS certificates. The modem path can't yet (Phase 7).

**Credentials:** up to 5 networks in `include/secrets.h` (git-ignored). `secrets.example.h` gains a commented template:
```c
// Optional. Name, password, and whether it's "home" (skip the GPS fix there).
#define WIFI_NETWORKS { {"HomeWiFi", "password", true}, {"Work", "password", false} }
```
No `WIFI_NETWORKS` = Wi-Fi disabled, so behaviour is exactly as now. Later the list moves to NVS, filled over Bluetooth provisioning (Phase 7/BLE). The passwords are protected once flash encryption is on.

**Parked check-in flow**
1. Wake. Try the **last good network first** with its cached channel and BSSID (kept in RTC/NVS): fast connect, typically 0.5–1.5 s. Time out at 4 s.
2. If that fails, do one scan (~2 s), then try the strongest known network. Time out at 8 s total.
3. **On Wi-Fi:**
   - Check in over Wi-Fi.
   - If the modem radio is on, switch it off (`AT+CFUN=0`); it stays off while Wi-Fi keeps working.
   - On a `home` network, skip the GPS fix (the car is home).
   - Disconnect and sleep.
4. **No Wi-Fi:**
   - Radio on (`attach()` already sends `CFUN=1`).
   - Check in over cellular as now. Re-attaching after the radio has been off takes ~5–30 s; that's the cost of the saving.
5. **Awake modes** (driving, moved) always use cellular, including the command stream. That keeps this change small; Wi-Fi in awake modes can come later.
6. **Bound the time:** a failed Wi-Fi attempt never adds more than ~8 s before falling back to cellular. If Wi-Fi fails on 3 check-ins in a row, skip it for an hour.

**Home Wi-Fi lost = possible move**
- If the last check-in was on a `home` network and now no known network is seen, the ignition is off, and there's no override: take a GPS fix and run the normal GPS move check.
- If there's no usable fix (garage, indoors) and home Wi-Fi is missing at **two** check-ins in a row: raise a `moved_wifi` alert and enter moved mode. Same 30-min alert quiet period as the other moved alerts.

**Code changes**
- Introduce a small transport interface `HttpsTransport { request(host, method, path, body, resp, contentType); bytes/opens counters }`:
  - `TlsClient` (modem) implements it.
  - A new `WifiHttps` (Arduino `WiFiClientSecure` + the same HTTP parsing) implements it.
  - `FirebaseClient` takes the interface and is pointed at whichever transport is up. `CommandStream` stays on the modem.
- **Certificates on Wi-Fi:** use the ESP32 CA bundle if it's available in this Arduino core. Otherwise pin Google's roots (GTS Root R1/R4, GlobalSign R4) as PEM in the firmware. Verify on the bench which works.
- **Data counter:** count cellular and Wi-Fi bytes separately. Only cellular counts toward the plan. The page shows both.
- **Status:**
  - `net: "wifi" | "cell"`
  - `wifiSsid`, `wifiRssi`
  - `modemRadio: on | off`
- **New debug command `wifiscan`:** scan and write `/cars/crz/wifiscan` (SSID, RSSI, channel, known yes/no). Use it to check reception from where the board will sit in the car before relying on it. The car body and boot block a lot of 2.4 GHz.

**Tests**
1. No `WIFI_NETWORKS`: identical behaviour to `phase2.5-0.1`.
2. Home network configured, on the bench:
   - Check-ins show `net: wifi`.
   - The cellular data counter doesn't move.
   - The modem radio goes off (`diag` shows `CFUN: 0`).
   - No GPS wait at home.
   - Awake time per check-in is noted.
3. Turn off the router (or change the password in a test build):
   - The next check-in falls back to cellular within ~8 s of extra time.
   - The radio comes back on.
   - The data counter moves.
4. Home Wi-Fi gone for two check-ins with no GPS fix → `moved_wifi` alert, once.
5. `wifiscan` from the car's parked spot. Record the RSSI (needs about −80 dBm or better for a reliable connect).
6. **Later, with the PPK2:** sleep floor with the modem radio off vs on. This is the number that decides how valuable all this is.

---

## A8. Remote log

**Why:** once the board runs off USB (bench on the 18650, then in the car), the serial log is the first thing you lose and the thing you most need.

**Plan**
- **Log calls:**
  - A `LOG(...)` macro replaces `Serial.printf` in the app.
  - It prints to serial as now and also appends to a **ring buffer of ~6 KB** with a prefix per line: wake number, seconds since wake, and the epoch time when known.
  - Library code (AtPort's verbose AT echo) stays serial-only, to keep the buffer for meaningful lines.
- **Survives crashes:**
  - The buffer lives in `RTC_NOINIT` memory with a magic number and length check. It survives deep sleep **and** software reset, watchdog, panic and brownout; only full power loss clears it.
  - So after a crash the lines leading up to it are still there.
  - The buffer covers the last several wakes, enough to see a pattern.
- **Upload:**
  - **On request:** a `log` command uploads the buffer to `/cars/crz/log` (`{ts, wakes, resetReason, text}`), overwriting the previous upload. About 6 KB, which is fine over cellular when asked for.
  - **Automatically after a bad reset:** if the reset reason is panic, task/interrupt watchdog or brownout, upload the buffer at the first successful report, once. Add an `alerts` entry `crashed` with the reset reason.
  - **Optionally automatic after repeated failures:** after 3 failed check-ins in a row, upload with the next successful one.
- **Log level:** a `loglevel` command (`info` / `debug`). `debug` adds detail such as AT traffic summaries and TLS timings. It's stored in RTC (not flash) and drops back to `info` after a power cycle, so a verbose setting can't be forgotten in the car.
- **Page:**
  - The Debug panel gets "Get log" and shows the text with its upload time.
  - A "Crashed" alert label.
- **Rules:** `log` device-write, owner-read.

**Tests**
1. `log` from the page shows the last check-ins, matching the serial output.
2. Force a crash with a debug-only `crash` command (`abort()`; refused unless a `-DDEBUG_COMMANDS` build flag is set): after reboot a `crashed` alert appears and the log shows the lines before the abort.
3. Deep sleep cycles keep accumulating lines. A power cycle clears the buffer.
4. Data cost of one log upload noted.

---

## A9. OTA (over-the-air) firmware updates

**Why:** reflashing over USB stops being possible once the board is hidden in the car. It's also inconvenient for untethered bench tests on the 18650.

**Partitions:** the build already uses `default_16MB.csv`, which has two app slots (`app0`/`app1`, about 6.25 MB each) and an `otadata` partition. With the Wi-Fi stack the firmware is **~1 MB** (it was ~420 KB), so there's still plenty of room and no partition change is needed.

**Where the firmware is hosted:** in the Realtime Database, in chunks, readable only by the device.
- Firebase Hosting is public, and the current binary contains secrets (device password, API key, Wi-Fi passwords), so it must not go there.
- Firebase Storage now needs the paid plan.
- The free RTDB tier (1 GB stored, 10 GB/month downloaded) easily covers a few updates.
- **Layout:**
  - `/ota/crz/manifest`: `{version, size, sha256, chunkSize, chunks, notes, publishedAt}`
  - `/ota/crz/chunks/<n>`: base64 of `chunkSize` bytes (16 KB)
- **Rules:** device + owner read. Writes only from the Firebase CLI (admin), not from the page.

**Publishing:** a new script `firmware/tools/ota_publish.py` (run from `firmware/` as `python tools/ota_publish.py "notes"`):
1. Builds `pio run -e app`.
2. Reads `.pio/build/app/firmware.bin`, computes SHA-256, and splits it into base64 chunks.
3. Writes the chunks first, then the manifest (via `firebase database:set`).
4. Prints the command to send.

The version comes from `FW_VERSION`. The script refuses to publish a version equal to the one the device reports.

**Device side**
- **Trigger:** an `ota` command (`value: "<version>"`) from the page. The device checks the manifest version matches, so a stale command can't install the wrong thing.
- **Wi-Fi only by default.** Over cellular the update costs **~1.35 MB** (1 MB firmware as base64, plus overhead), so it needs `{"value":"<version>","cell":true}`. Without Wi-Fi it acks "waiting for Wi-Fi".
- **Download:**
  - Chunks are fetched sequentially over the open connection (16 KB per GET).
  - Each one is written with the Arduino `Update` library into the inactive slot.
  - The SHA-256 is computed on the fly.
  - Progress goes to `/cars/crz/otaStatus` every ~10 chunks.
  - **Resumable:** the chunk index is saved in RTC. If a check-in's time runs out, the next one continues. A complete download is retried at most 3 times.
  - On the bench over Wi-Fi, expect well under a minute.
- **Install:** if the SHA-256 matches, `Update.end()`, ack, then reboot into the new slot. If it doesn't match, abort; the slot isn't marked bootable.
- **Rollback (the safety net):**
  - The new firmware boots in a **pending** state.
  - It's marked good (`esp_ota_mark_app_valid_cancel_rollback()`) only after its first **successful Firebase report**.
  - If it crashes, the watchdog fires, or it fails to report within 3 boots / 10 minutes, the device switches back to the previous slot and reboots, with an `ota_rolled_back` alert.
  - Arduino's `verifyRollbackLater()` hook is used if this core's bootloader supports rollback (to be checked on the bench). Otherwise the same logic is implemented with a boot counter in RTC/NVS and `esp_ota_set_boot_partition()`.
- **Status fields:**
  - `fw`
  - `fwSlot`
  - `otaState: idle | downloading n/N | installed, pending | confirmed | rolled_back | failed: <reason>`
- **Page:**
  - The Debug panel gets "Update firmware". It shows the published manifest version and notes, and a confirm dialog with the data cost if there's no Wi-Fi.
  - A progress readout from `otaStatus`.

**Security note:**
- Only the owner (and the CLI) can publish or trigger an update, and the SHA-256 guards against corruption.
- Not yet covered: a man-in-the-middle swapping the image *and* manifest on the unverified cellular TLS path.
- Wi-Fi OTA with certificate verification (A7) closes that for the default path.
- Proper code signing (ECDSA, reusing the Phase 4 key setup) or ESP secure boot is a Phase 7 item.

**Tests**
1. Publish `phase2.5-0.3`, trigger it from the page on Wi-Fi: it downloads, reboots and reports the new `fw`, and `otaState` shows confirmed.
2. A **bad build** (a debug flag that makes it crash at boot, or never report): the device rolls back to the previous version and raises the `ota_rolled_back` alert.
3. A corrupted chunk (edit one in the console): SHA mismatch, install refused, old firmware keeps running.
4. Pull the power mid-download: the next check-in resumes from the saved chunk; the old firmware is unaffected.
5. `ota` without Wi-Fi and without `cell:true`: acks "waiting for Wi-Fi", nothing downloaded.
6. Data used for one OTA over cellular, measured once.

---

## Order of work
**Part 1 (done):** A5 + A1, A2, A3 + A4, A6, page/rules, tests.

**Part 2 (done 2026-11-11/12, steps 1–5; results below):**
1. **A8 remote log first.** It's small, and it makes A7 and A9 debuggable untethered.
2. **A7 Wi-Fi:**
   - transport interface
   - `wifiscan`
   - check-in flow
   - modem radio off
   - home-lost logic
3. **A9 OTA:** publish script, rules, download/install, rollback. Test over Wi-Fi first.
4. **Page and rules:**
   - log viewer, Wi-Fi status, separate data counters, OTA panel
   - alert labels (`crashed`, `moved_wifi`, `ota_rolled_back`)
5. **Untethered bench run:**
   - Board on the 18650 (protection re-armed with USB first), USB unplugged, on home Wi-Fi.
   - Then: one OTA, a few `log` pulls, a router-off test, and a day of check-ins.
6. Record the results below and bump `FW_VERSION` at each flash.

**Still open (2026-12-04):** everything in Part 1 and Part 2 has passed except
- A2: moved-alert suppression across a power cut with a real move.
- A7: `moved_wifi` with the router off for two check-ins.
- A9: corrupt chunk and power cut mid-download.

## Later (not in this phase)
- **B:**
  - **signed commands** (Phase 4 core, can be done before the fob)
  - **fob driver firmware** (Phase 3 code, LED test)
  - **data budget** (monthly cap → longer interval)
  - **page** (trip polyline, charts, offline warning, home-screen install)
  - **history pruning** (> 30 days)
  - **PC unit tests** for the GNSS/chunked/SSE parsers
  - **quiet hours**
  - **Wi-Fi in awake modes / for the stream**
  - **Wi-Fi credentials over Bluetooth provisioning**
  - **firmware signing**
- **C: investigate:**
  - modem power control by GPIO (FAQ claims GPIO33/22; likely wrong for the S3R8; test with the PPK2)
  - removing the WS2812 idle draw (hardware)
  - TLS session resumption on the SIM7670G
  - AGNSS
  - 18650 charging/storage in heat
  - why Telstra/Optus don't attach (ask Lemon)
  - phone push notifications without a paid plan
  - BLE unlock (after Phase 4)

## Results (bench, USB-powered, indoors so no GNSS fix): firmware `phase2.5-0.1`

| Item | Result | Date |
|---|---|---|
| A1 LED off in sleep | ✅ Brief result flash, then dark through sleep: seen on `phase2.5-0.7` (green flash on a good check-in, after the red/green swap fix; see the first drive test below). | 2026-11-13 |
| A2 state survives power loss | ✅ After three resets: trip state restored from flash ("restored trip from flash"), moved-until and ignition-off carried over (rebooted into moved, then parked_recent), data counter continued (57 → 75 → 95 KB) and gained a "since" date. ⏳ Moved-alert suppression across a power cut not yet tried with a real move. | 2026-11-10 |
| A3 cabin heat alert | ✅ `hotalert 15` refused, 30 and 50 accepted, threshold shown on the page. ✅ Alert fired for real (`phase2.5-0.16`): `hotalert 30`, BME280 warmed with a hair dryer, cabin 20.5 → 27.4 → 32.2 °C, one `hot` alert at 32.2 °C with position; threshold set back to 50. | 2026-11-21 |
| A4 board heat protection | ✅ `fakeboard 62` → hot, "Device overheating: 62 °C" alert, stream closed. Cleared → back to ok on the next report. ✅ `fakeboard 72` → critical, alert, then "radio off for an hour" sleep. | 2026-11-10 |
| A5 debug commands | ✅ `diag` (modem rev, ICCID, CPSI, PDP, PSM, heap, trip, counters) shown on the page. ✅ `fakebatt 3500` → low_batt, "battery low" alert, hourly sleep. ✅ `fakemove`, fake banner. ✅ `resetdata` (0.16): counter 3631 KB (since 2026-11-03) → 1 KB with a new since date, TLS opens 0. ✅ `reboot`: back up with reset reason 3 (software), data counter continued (1 → 25 KB, same since), debug mode and trip state kept. ✅ `fakebatt 3300`: mode `shutdown` ("battery flat"), `shutdown` alert with position, then silent; timer wake ~60 min later (02:11, reset 8) back to `parked`/normal on the real 4255 mV, fake cleared, no further alerts. | 2026-11-21 |
| A6 stream in moved | ✅ Pings and commands acked `via stream` in moved mode. ✅ Stream closes while hot and reopens when cool. | 2026-11-10 |
| A7 Wi-Fi check-ins | ✅ `wifiscan` lists 10 networks, strongest first. ✅ Check-ins report `net: wifi`, `modemRadio: off`; the cellular counter stays flat (244 KB across an hour of check-ins). ✅ Wi-Fi up in ~1.5 s on a timer wake (cached BSSID/channel), ~7 s after a reset (scan). ✅ The router moved from ch 1 to ch 6 and the scan fallback found it. ✅ At home a timer check-in is awake ~3 s with no GPS (`phase2.5-0.4`). ✅ Fallback seen for real: one check-in found no known network in 9.7 s, came up on cellular, took a GPS fix (home missing), no false `moved_wifi` alert, next check-in back on Wi-Fi. **Fixed:** RTDB's `print=silent` PATCH answers `204` with no Content-Length, and the Wi-Fi parser waited 30 s for the connection to close on every write; 204/304/1xx now have no body (`phase2.5-0.3`). **Fixed:** after a reboot `lastFixEpoch == 0` forced a GPS attempt (46 s indoors) on every check-in at home; at home the saved anchor is now enough (`phase2.5-0.4`). ⏳ `moved_wifi` with the router off for two check-ins not forced yet. | 2026-11-11 |
| A8 remote log | ✅ `log` uploads the ring buffer (~1 KB after a few minutes) and the page shows it. ✅ `loglevel debug` acked. ✅ `crash` → panic (reset 4) → `crashed` alert + automatic log upload (reason `crash`), with the lines from before the crash intact. RTC log buffer is 3 KB (RTC memory is shared with the token and state). | 2026-11-11 |
| A9 OTA with rollback | ✅ 0.2 → 0.3 → 0.4 over Wi-Fi from `tools/ota_publish.py` + `ota` command: 1 MB in 21–25 s, slot app0 ↔ app1, cellular counter unchanged. ✅ 0.4 booted as `installed, pending`, stayed awake, and confirmed after its first report (`confirmed phase2.5-0.4`). ✅ Requested while on cellular → `waiting for Wi-Fi`, installed at the next Wi-Fi check-in. ✅ Rollback: `phase2.5-0.4-bad` (built with `-DOTA_BAD_TEST`, aborts in `setup()`) installed, panicked, the bootloader went back to 0.4, and the page got `crashed` + `ota_rolled_back` alerts; otaStatus `rolled_back from phase2.5-0.4-bad`. **Fixed:** the core declares `verifyRollbackLater()` in a `.c` file, so our C++ override was name-mangled and ignored; the core then marked every new image valid at boot and rollback could never happen (0.3 had this). Now `extern "C"` (0.4). ⏳ Corrupt chunk / power cut mid-download not forced yet. | 2026-11-11 |
| Untethered bench run (18650, no USB, home Wi-Fi) | ✅ Check-ins every 10 min, exactly on time (23:36, 23:46, 23:56, 00:06), all timer wakes (reset 8, wakes 14 → 17): no brownout or watchdog resets, no new alerts. On Wi-Fi at −63 to −67 dBm with the modem radio off; cellular counter flat at 264 KB. Battery 4065 → 4063 mV (gauge 88 → 86 %) over 30 min. Board 21.7 °C. ⏳ Leave it running overnight and read the drain per day from `battMv`. | 2026-11-12 |
| Sleep current (from the untethered run) | ❌ **Overnight: far too much drain.** 4063 mV / 86 % (00:06) → 3657 mV / 6 % (23:27), about 23 h, so roughly **60–90 mA average** against a design budget of ~8 mA (13 days per 18650). Check-ins kept working (wake 157, all timer wakes, ~3 s awake on Wi-Fi), so the current is drawn **during deep sleep**. `phase2.5-0.5` logs the modem state at wake: `cfun 0, gnss 0, csclk 1`, so the radio is off, GNSS is off and modem sleep is allowed (the GNSS-left-on theory is ruled out; GNSS is now forced off at sleep anyway). Suspects left, in order: modem not actually sleeping (DTR on GPIO45 not reaching it, or the module's idle floor with CFUN=0), the board's power path (charger/boost regulator quiescent current), always-on LEDs, active GNSS antenna LNA. There's no modem power GPIO (only the 4G DIP switch), so this needs the **PPK2** to split up. 0.5 also writes `battMv` into every history entry, so the drain rate per hour can be read from `/history`. | 2026-11-12 |
| Sleep current, measured from battery history (`phase2.5-0.6`) | Cell: 2600 mAh (label). Fully charged, then unplugged at ~01:50. Steady stretch 02:58 → 04:49 (1 h 51 min, 12 check-ins on Wi-Fi, 1–4 s awake each): **4067 → 4033 mV** (≈ 4.8 % by a typical Li-ion curve ≈ **68 mA**) and gauge **88 → 82 %** (≈ **84 mA**). Matches the overnight run (86 → 6 % in 23 h ≈ 89 mA). Awake time accounts for only ~0.5 mA, so **~70–85 mA is drawn during deep sleep**, about 10× the ~8 mA budget: **~30 h per charge** instead of ~13 days. Not a firmware-config issue at sleep (modem `cfun 0, gnss 0, csclk 1`). Needs the PPK2, or a DIP-switch A/B test (modem off vs on). **Fixed in 0.6:** history was only written after a GPS fix since boot, so at home after a reboot nothing was logged; now battery/temperature are always recorded, position only with a fix. | 2026-11-13 |
| First drive test (`phase2.5-0.6`, loose in the car) | **Out, no ignition wire, on a power bank:** left ~11:10. The 11:20 parked check-in got a GPS fix ~3 km away, raised `moved_gps` and switched to 1-min tracking; 52 points to the destination, then `parked_recent` 8 min after stopping (12:13) and `parked` from 12:43. Detection lag is up to one parked interval (10 min) because there's no motion sensor yet. The power bank wasn't actually charging (battery read ~4.01 V, not ~4.2 V); probably its low-current auto-off. **Home, ignition jumper on:** woke on ignition at 13:05 (within 2 min of a check-in), `driving` with 1-min reports all the way home (49 points). ❌ **At home (13:54–14:02) every report failed with `HTTP 0`** while the modem showed attached (CSQ 11–15): the modem had hopped 505-03 → **505-01 (Telstra, so the roaming SIM can use it)** at CSQ 4 → 505-03, the data context dropped, and recovery only re-checked registration; the modem's TLS service (CCHSTART) was never restarted, so every CCHOPEN failed until the ignition went off. ❌ **LED red/green swapped:** this board's WS2812 takes the other colour order, so successful reports showed red and failures green (A1's manual check would have caught it). **Fixed in 0.7:** `led()` swaps red/green; recovery now does `TlsClient::reset()` (CCHSTOP) on both clients plus `AT+CGACT=0,1` so the next attach is real; and in awake modes, after 2 failed cellular reports with a known Wi-Fi in range, the report goes over Wi-Fi. ✅ LED confirmed on 0.7: a successful check-in now flashes green, then the LED goes dark (also covers the A1 manual check). | 2026-11-13 |

**Bugs found and fixed during testing**
1. **Stream session never really closed (pre-existing since Phase 2).** The stream TLS client was never `start()`ed, so its `close()` skipped `AT+CCHCLOSE`. Session 1 stayed open on the modem, and any reopen failed silently. This would also have broken the stream after a deep-sleep wake. Fixed: both TLS clients are started when the network comes up. Stream open failures are now logged.
2. **Low-battery alert delayed an hour** when dropping into low_batt from an awake mode. It's now queued with the mode-change report.
3. **A `fakeboard` value set at a parked check-in only took effect at the next wake.** Heat is re-evaluated after commands, and reported before acting.
4. **The data counter "since" date was only set when restoring from flash.** It's now set at the first report with a known clock.
5. **Shutdown could only wake on ignition (not wired yet).** It now also wakes every 6 h to recheck the cell, with no network unless the cell recovered.

**Still to check** (LED, heat alert, `reboot`, `resetdata` and `fakebatt 3300` all passed, see the table)
- Moved-alert suppression across a power cut on a real drive.
- `moved_wifi` with the router off; OTA corrupt chunk / power cut.

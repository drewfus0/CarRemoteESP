---
name: sleep-check
description: Checklist to run before a sleep-current or battery-life test of the Waveshare ESP32-S3-SIM7670G V2 board, covering DIP switches, GPIO21 modem power, USB, camera, firmware and settings. Also explains an unexpectedly high sleep current. Use before a PPK2 run, a 7-day battery run, or when sleep current looks too high.
---

# Sleep-current checklist

Expected figures (fw 0.15+): sleep floor ~7.9 mA (board hardware), ~8.3 mA average parked on
Wi-Fi, ~10-12.8 mA parked on cellular. Anything well above that means one of the points below is
wrong. Go through them with the user and ask about the physical ones. Do not guess.

## Hardware
1. **DIP switches: CAM, HUB, 4G off; USB on.**
   - 4G on = modem always powered. Off = firmware powers it through GPIO21 only when needed
     (fw 0.15+). With all three off, sleep went from 38.7 to 8.0 mA (docs/PHASE2.md, 2026-11-17).
   - HUB on = USB hub + CH343 powered from the battery (~24 mA).
   - CAM on = camera rail powered. Also, with CAM off a fitted camera pulls GPIO8
     (ignition sense) low, so **unplug the camera**.
2. **USB unplugged** during the measurement. VBUS powers the board and hides the battery draw.
3. **Cell:** say which one. The NACCON cell is weak (≈250 mAh real, high internal resistance,
   brownouts). Prefer a low-resistance 18650 (Molicel P28A). A 470-1000 µF low-ESR cap across
   BAT and short, thick leads help when on the PPK2.
4. **Sensors fitted** (LIS2DH12, SHT40/BME280) and ignition wiring: note them, as they change the floor slightly.

## Firmware and settings
5. Running firmware is 0.15 or later: `firebase database:get /cars/crz/status/fw` (from `web/`).
6. **Debug mode off.** On external power, debug mode gives fast check-ins and "live" mode
   (stays awake). It switches itself off after an hour (`DEBUG_TTL_S`), but check the page.
7. **No fakes active** (fakebatt, fakemove...). They expire after `FAKE_TTL_S`.
8. **Parked interval:** note the page setting (default 10 min). For the first 30 min after a drive it is 5 min,
   and while the board is hot it is at least 30 min. Let the car sit 30 min after moving before
   measuring "parked".
9. **Network:** Wi-Fi check-ins (known network in `WIFI_NETWORKS`) cost far less than cellular. Say which one is expected.

## Then
Start the measurement with the `ppk-run` skill and compare the floor and wake charge with the
figures above. If the floor is high, the cause is almost always a DIP switch, USB or the camera.
If wakes are long, look at the phase breakdown (Lte or Gnss time).

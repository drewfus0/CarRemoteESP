# CarRemoteESP — Design (v0.1)

Honda CR-Z 2011 (bladed key with remote buttons, transponder immobiliser, auto-relock ~30 s).
Hardware base: Waveshare ESP32-S3-SIM7670G-4G. SIM: Lemon Mobile IoT SIM (4G LTE Cat-1, data only, APN `mobile`, advertised Telstra + Optus).
Back end: Firebase Realtime Database + static web page.

> Numbers marked *(est.)* are estimates. Measure them in Phase 2 and update this doc.

---

## 0. Things to fix before going further

### 0.1 SIM and modem: Cat-1 is the right choice
The SIM is the **Lemon Mobile IoT SIM** (lemonmobile.com.au/products/iot-sim-card-australia): standard 4G LTE, **data only (no voice/SMS)**, APN `mobile`, advertised as multi-network **Telstra + Optus**. It explicitly does **not** support LTE-M or NB-IoT. So the Cat-1 SIM7670G is the correct modem; an LTE-M board would *not* work with this SIM.

- **Phase 0 result:** Cat-1 registration, data and HTTP all work. The ICCID (`89852…`) shows a Hong Kong-issued roaming SIM. It attached to **505-03 (Vodafone AU) on band 5**, which is *neither* of the advertised networks (Telstra = 505-01, Optus = 505-02). Ask Lemon whether Vodafone is an intended partner, and test whether Telstra/Optus are reachable (PHASE0.md follow-up). *Update 2026-11-13:* on the first drive test the modem registered on **505-01 (Telstra)** for a while, so the SIM is allowed there; Optus is still unseen.
- **No SMS:** the SMS fallback idea is dropped. All commands go over data.
- **Plan validity started on first connection (2026-11-09).** Note the expiry date and set a reminder to renew; the SIM just stops when it lapses.
- **Measured on your board:** module **SIM7670G-MNGV**, firmware `SIM767XM5_B01V01_241209`. It accepts `AT+CPSMS` (PSM) and `AT+CEDRXS` (eDRX), but roaming IoT SIMs rarely get these from the visited network. Check `AT+CPSMS?` / `AT+CEDRXRDP` in Phase 2. The power budget below doesn't rely on them.

### 0.2 The ESP32 on your board is rated to 65 °C
Waveshare's docs confirm the board uses the **ESP32-S3R8** (8 MB octal PSRAM), which is **rated only to 65 °C ambient**. (The S3R2 is rated to 85 °C.) A car boot in an Australian summer can go past 65 °C. The Phase 0 `!chip` check confirms the variant on your actual board. That's fine for the bench and testing. For permanent install, keep it out of direct sun and expect occasional brown-outs/resets on 45 °C days. The firmware recovers from them (§4.6).

### 0.3 The spare key's immobiliser chip must not live in the car
Your spare key has two parts: the **remote PCB** (lock/unlock radio) and a **transponder chip** (in Hondas of this era, a small glass or plastic chip in the key head, separate from the remote PCB). The transponder is what lets the engine start.

**Only the remote PCB goes in the car.** Remove the transponder and the metal blade and store them at home, or destroy them. Then the device can unlock the car but nothing in the car can start it. This is the most important safety step in the project.

### 0.4 Insurance and roadworthiness
- Tell your insurer about it before installing it in the car: "aftermarket telematics device with remote lock/unlock via a genuine Honda remote". A device that can unlock the car is exactly what an assessor will look for if the car is stolen with no forced entry.
- Phases 0–5 (no wiring to vehicle systems, powered from the accessory socket) don't affect roadworthiness. Phase 8 (door actuators) does. See §8.

---

## 1. Hardware list

| Function | Recommended | Notes / alternatives |
|---|---|---|
| MCU + Cat-1 modem + GNSS | **Waveshare ESP32-S3-SIM7670G-4G** (you have it) | Verified working with the SIM in Phase 0. (LTE-M boards won't work: the SIM is LTE-only.) |
| LTE antenna | Board-supplied LTE antenna, mounted vertically, away from metal | Later: a low-profile adhesive window LTE antenna (SMA/IPEX, 700–2700 MHz). |
| GNSS antenna | **Active GNSS patch antenna** (3–5 V, IPEX/SMA to suit board) on the rear parcel shelf or hatch glass | The onboard ceramic antenna will be weak inside the boot. |
| Device battery | **1× 18650 Li-ion with a high temperature rating**: Molicel P28A / Samsung 35E / LG MJ1, genuine, from a reputable AU supplier | **Do NOT fit a LiFePO4 18650 in the board's holder.** The onboard charger charges to 4.2 V and will overcharge LiFePO4. |
| Cabin temp sensor | **Sensirion SHT40/SHT45 breakout** (I²C, −40…125 °C) | Alt: DS18B20 waterproof probe (1-Wire, −55…125 °C). Mount it in the cabin, on a lead, out of direct sun. |
| Motion sensor | **LIS2DH12 or LIS3DH breakout** (I²C, wake-on-motion interrupt, ~6 µA) | The big power saver: GNSS only runs when the car has moved. Also gives a "car moved / bumped" alert. |
| Car power → 5 V | **Pololu D36V28F5** (5 V 3.2 A buck, 50 V input, EN pin) *or* a quality hardwired 12→5 V USB-C car adapter | Feed 5 V to the board's USB-C/5 V input. |
| Input protection | 3 A fuse (fuse tap) → **SS34 Schottky** (reverse polarity) → **SMBJ24A TVS** to ground → 100 µF 35 V electrolytic | The car rail sees spikes (cranking, load dump). Don't skip this. |
| Car voltage sense | 1 MΩ / 150 kΩ divider + 100 nF to ground → ESP32 ADC | ~10 µA draw. Reads up to ~25 V. Calibrate against a multimeter. |
| Ignition (ACC) sense | **PC817 optocoupler**, 4.7 kΩ series resistor from ACC, ESP32 input pull-up | Isolated, survives car spikes. Can wake the ESP32 from deep sleep. |
| Fob button switches | **2× Panasonic AQY212EH** (Mouser AU 769-AQY212EH; the TLP222A is not stocked there and is a pin-compatible alternative) PhotoMOS solid-state relays, DIP-4 | A fully isolated "electronic finger" across each button. No polarity guessing, no current through the fob's ground. 330 Ω series resistor on each LED (from 3.3 V GPIO, ~7 mA). |
| Fob power switch | **TLP222A** (3rd one) or a P-MOSFET (e.g. AO3401) high-side, from 3.3 V via **1N5819** Schottky (drops it to ~3.0 V) | The fob is powered **only during a command**. Zero leakage, and it can't transmit at any other time. |
| Solar | **6 V, 1–2 W panel** (~140×110 mm) on the parcel shelf or hatch glass, to the board's solar input | Check the board's solar input voltage range on the Waveshare wiki before connecting. |
| Enclosure | ABS project box, ~120×80×40 mm, vented, foam-mounted; cable glands | Avoid sealed black boxes in sun. Keep the 18650 in the coolest part of the boot. |
| Bench tools | **Nordic PPK2** (~A$150) or a µCurrent Gold + multimeter; USB-C power meter | You can't tune sleep current without measuring µA–mA. PPK2 is the best value. |

---

## 2. Block diagram and wiring

```
                    ┌───────────────────────── CR-Z cabin / boot ──────────────────────────┐
  Car 12V (ACC) ──[fuse tap 3A]──[SS34]──┬──[SMBJ24A]─GND                                   │
  (Phase 5: accessory socket instead)    ├──[1M/150k divider]──────────────► ESP32 ADC  VCAR │
                                         ├──[4.7k]──PC817──────────────────► ESP32 GPIO IGN  │
                                         └──[Pololu D36V28F5 EN◄─ ESP32 CAR_EN]──5V──┐       │
                                                                                     ▼       │
  6V solar panel ─────────────────────────────────────────────► ┌───────────────────────────┐│
                                                                │ Waveshare ESP32-S3-SIM7670G││
  18650 (in board holder) ◄────────────── charger ─────────────►│  ESP32-S3 ◄─UART─► SIM7670G││
                                                                │      │            │   │   ││
                                                                │   I²C│ GPIO       LTE GNSS ││
                                                                └──────┼──┼──────────┼───┼───┘│
                  SHT40 (cabin, on lead) ◄────────────────────────────┤  │          ant  ant  │
                  LIS2DH12 (INT1 ──────────────────────► ESP32 GPIO MOTION, RTC-wake)          │
                                                                       │  │                    │
                  3.3V──1N5819──TLP222A(FOB_PWR)──► fob coin-cell + pad│  │                    │
                  TLP222A(FOB_LOCK)   across LOCK button pads   ◄──────┘  │                    │
                  TLP222A(FOB_UNLOCK) across UNLOCK button pads ◄─────────┘                    │
                  Fob coin-cell − pad ── 3.3V-domain GND                                       │
                    └──────────────────────────────────────────────────────────────────────┘
```

### 2.1 Pin plan (logical; assign GPIOs after checking the Waveshare schematic)

| Signal | Direction | Requirement |
|---|---|---|
| `I2C_SDA`, `I2C_SCL` | bidir | Any free pair; 4.7 kΩ pull-ups (breakouts usually have them). |
| `MOTION_INT` | in | Must be an **RTC GPIO** (GPIO0–21 on the S3) so it can wake from deep sleep. |
| `IGN_SENSE` | in | RTC GPIO; active low via PC817 with internal pull-up. |
| `VCAR_ADC` | analog | ADC1 channel (GPIO1–10). ADC2 is unreliable while radio is active. |
| `CAR_EN` | out | Buck EN; add a 100 kΩ pull-down so the car feed defaults to **off** while the ESP32 is in reset. |
| `FOB_PWR`, `FOB_LOCK`, `FOB_UNLOCK` | out | Any free GPIO; add 100 kΩ pull-downs so the fob stays powered-off/unpressed during boot. |

**Already used on the board** (from Waveshare's docs): modem UART **17/18**, modem DTR **45**, RI **40**, USB **19/20**, RGB LED **38**, TF card **4/5/6** (+ card detect 46), MAX17048 gauge I²C **15/16** (V2 board) or **3/2** (V1). The modem is powered by the 4G DIP switch; there's no PWRKEY GPIO. Camera pins **7–16, 39, 41, 42** are free since we don't use a camera.

**Candidate assignment (V2 board):** share the gauge's I²C bus on **15/16** for the SHT40 and LIS2DH12 (different addresses). `MOTION_INT` → **GPIO 7**, `IGN_SENSE` → **GPIO 8** (both RTC-capable). `VCAR_ADC` → **GPIO 9** (ADC1_CH8). `CAR_EN` → **GPIO 10**. `FOB_PWR`/`FOB_LOCK`/`FOB_UNLOCK` → **GPIO 11/12/13**. Avoid strapping pins **0, 3, 45, 46**. Confirm against the header labels on your board revision before wiring.

### 2.2 Identifying the fob button contacts (safely)
1. Open the spare key and **take out the coin cell** (Honda remote heads of this era usually use CR1616 or CR2016; check yours). Photograph both sides of the PCB.
2. Remove the transponder chip and blade (see §0.3).
3. Each tactile button has four legs: two pairs that are joined internally. With the meter on continuity, find which legs short **only when the button is pressed**. Those two pads are the button contacts.
4. Usually one side of every button goes to the micro's input and the other to GND (or VCC). Note which pad is common to both buttons. It doesn't matter for the PhotoMOS approach, because the TLP222A just shorts the two pads like a finger.
5. Solder fine wire (30 AWG Kynar or enamelled wire) to the button pads and the battery +/− pads. Strain-relieve with a dab of hot glue or epoxy. **Don't wire the panic button, if there is one.**
6. Powering: 3.3 V → 1N5819 → TLP222A (FOB_PWR) → fob battery "+" pad. Fob battery "−" pad → board GND. The PhotoMOS for the buttons needs no common ground with the fob, but powering the fob from 3.3 V does create one, which is fine.
7. Bench test: power the fob and short a button with tweezers. The LED should flash and the car should respond. Then repeat via the PhotoMOS.

Press timing: power on, wait 100 ms, press for 300 ms, release, wait 200 ms, power off. Rolling codes stay in sync because the fob always transmits within range of the car.

### 2.3 Car wiring worksheet: socket power only (2026-12-19, README items C1[socket power board] to C5[car battery sense])

This replaces the fuse tap, the PC817 ignition input and `CAR_EN` in the §2 diagram (NOTES 2026-12-08 review, §3). The accessory socket is off when the car is off, so the device can't drain the car battery and needs no low-voltage cutoff. Not built or measured yet.

```
Socket plug (+ tip, 2 A fuse)──[SS34]──┬──[SMBJ24A]──GND
                                       ├──100µF 35V──GND
                                       ├──1MΩ──┬──150kΩ──GND        → GPIO 9 (header right 23)  socket volts
                                       │      └──100nF──GND
                                       └──D36V28F5 VIN   (EN not connected = on)
                                            5V OUT──┬──USB-C pigtail → board USB-C
                                                    └──100kΩ──┬──150kΩ──GND  → GPIO 8 (header right 21)  "car on" wake
Socket plug (− sleeve) ─────────────── GND ── board GND (header right 37)
Optional C5[car battery sense]: OBD pin 16 ──1MΩ (at the OBD end)── wire ──┬──150kΩ──GND → GPIO 10 (header right 25)
                                                        └──100nF──GND
```

**Step 0: measure first C4[car volts survey].** Multimeter at the socket, nothing plugged in.
- [ ] Key out, wait a few minutes: expect **0 V**. If it isn't, the socket is permanent 12 V and this plan changes.
- [ ] Record volts at ACC (~12.4 V expected), ON, READY/running (~14 V expected), during idle-stop, and while cranking (the socket probably cuts out). These set the C2[socket volts reading] thresholds.

**Step 1: power path C1[socket power board].**
- [ ] Socket plug with its own fuse, set to 2 A; short lead, red +, black −.
- [ ] **SS34** in series on +, band towards the board (reverse polarity).
- [ ] **SMBJ24A** from + to GND after the diode, band on +; then **100 µF 35 V** electrolytic.
- [ ] **Pololu D36V28F5**: VIN, GND, 5V OUT. EN left unconnected (pulled up on the module).
- [ ] Bench test on a 12–14 V supply before connecting the board: 5.0 V out. Reverse the supply: 0 V out, nothing warm.
- [ ] Feed the board through a **USB-C pigtail** into its USB-C port, so the 5 V goes through the board's charger as now. Don't use the header 5V pin (right 35) until its connection is confirmed.

**Step 2: socket-voltage sense C2[socket volts reading].**
- [ ] 1 MΩ from + (after the diode) to the junction, 150 kΩ junction to GND, 100 nF across the 150 kΩ.
- [ ] Junction to **GPIO 9 (header right 23, ADC1_CH8)**. Ratio 0.130: ~1.9 V at 14.5 V, ~3.1 V at 24 V. The 1 MΩ keeps spike currents in the µA range.
- [ ] Bench check at 12.0 V and 14.0 V and note the pin voltage for calibration. It reads ~0.35 V low because of the diode; calibration covers that.

**Step 3: instant "car on" wake C3[car-on wake].**
- [ ] 100 kΩ from the regulator's 5 V output, 150 kΩ to GND; junction (~3.0 V) to **GPIO 8 (header right 21, RTC GPIO)**, the old IGN pin.
- [ ] With the car off the 150 kΩ holds the pin low and the divider draws nothing.

**Step 4 (optional): car battery while parked C5[car battery sense].**
- [ ] Sense-only wire from **OBD pin 16** (permanent 12 V). Put the **1 MΩ at the OBD end** so the whole wire is current-limited if it chafes.
- [ ] At the board: 150 kΩ and 100 nF to GND, junction to **GPIO 10 (header right 25, ADC1_CH9)**. ~10 µA.
- [ ] Socket ground only; no second ground from OBD pins 4/5.

**Step 5: firmware and car.**
- [ ] **FW** ADC reads on GPIO 9/10, wake on GPIO 8 high, thresholds > ~9 V = ACC and > ~13.2 V = running (from Step 0), and drop the `ign` setting's dependence on the old GPIO8 input.
- [ ] Test in the car, then the 2-week Phase 5 trial.

**Parts:** SS34, SMBJ24A, 100 µF 35 V electrolytic, Pololu D36V28F5, 1 MΩ ×2, 150 kΩ ×3, 100 kΩ, 100 nF ×2, fused socket plug, USB-C pigtail.

#### Shopping list: have vs need (2026-12-19, against Mouser order 282892587 of 2026-11-09)

**Worksheet (C1–C5): none of it bought yet.**

| Part | Need | Have | Buy |
|---|---|---|---|
| SS34 Schottky (reverse polarity) | 1 | 0 | 1 (a spare 1N5819 will do for the prototype, see below) |
| SMBJ24A TVS | 1 | 0 | 1 |
| 100 µF 35 V electrolytic | 1 | 0 | 1 |
| Pololu D36V28F5 5 V buck | 1 | 0 | 1 |
| 1 MΩ resistor | 2 (C2, C5) | 0 | 2 |
| 150 kΩ resistor | 3 (C2, C3, C5) | 0 | 3 |
| 100 kΩ resistor | 1 (C3) + 3 fob pull-downs | 0 | 4 |
| 100 nF ceramic | 2 | 0 | 2 |
| Fused socket plug (2 A) | 1 | 0 | 1 |
| USB-C pigtail | 1 | 0 | 1 |
| 470–1000 µF low-ESR capacitor across BAT (brownout fix) | 1 | 0 | 1 |

SS34 stand-in: the 1N5819 (1 A, 40 V) carries the ~0.5 A or less the board draws at 12 V, but runs warm. One of the four is kept for the fob supply. Use the SS34 (3 A) in the final build.

**Fob (§2.2): covered.** AQY212EH ×4 (3 needed), 330 Ω ×10 (3 needed), 1N5819 ×4 (1 needed). Missing only the 100 kΩ pull-downs (in the table). Depends on B2: the spare remote is lost (NOTES §2).

**Fitted already:** PPK2, LIS2DH12 (STEVAL-MKI151V1), SHT40 ×2, SHT45.

**Bought, no longer in the plan:** PC817 ×3 and 4.7 kΩ ×10 (old ignition input, replaced by C2/C3; a PC817 suits B4 lock-state sensing). 1N4148 ×5, spare.

**Rest of the §1 list, not bought:** active GNSS antenna (P5), genuine 3000 mAh 18650 (e.g. Molicel P28A; running on the tested 2000 mAh cell), enclosure, 6 V solar panel (only if the in-car trial needs it).

---

## 3. Power design and budget

### 3.1 Choose how the device is fed from the car
**Option A: ACC-switched feed (recommended to start).**
Tap an ACC/IGN-switched fuse in the interior fuse box with a fuse tap (or use the accessory socket during Phase 5). The device charges only while the car is on. When parked it runs on its 18650 plus solar. **It physically cannot drain the car battery**, so it needs no low-voltage cutoff.

**Option B: permanent 12 V feed + low-voltage cutoff (only if A + solar turns out to be insufficient).**
The ESP32 reads `VCAR` and drives `CAR_EN`:
- `VCAR > 13.2 V`, or IGN active → car running → feed on, charge.
- IGN off and `VCAR < 12.2 V` for > 60 s → feed off (latched until `VCAR > 13.0 V` or IGN on).
- In the off state only the divider (~10 µA) and PC817 (0 µA with ACC off) draw from the car.
- Ignore dips while IGN is on. The CR-Z has idle-stop and the voltage sags during stops and cranking.

> The CR-Z is a hybrid (IMA). Its 12 V battery is charged from the IMA DC-DC converter, not an alternator, and it's a small battery. It still has to be healthy for the car to power up. Option A avoids the issue entirely.

### 3.2 Operating modes

| Mode | When | Activity |
|---|---|---|
| **DRIVING** | IGN on | Modem connected, GNSS on, report every **60 s**, poll commands every **15 s**, BLE on, charging |
| **PARKED_RECENT** | First 30 min after IGN off | Report every 5 min, BLE on (fast local unlock when you walk back) |
| **PARKED_STILL** | Parked, no motion | Heartbeat (temp, battery, command poll) every **10 min**. **No GNSS**: position hasn't changed. |
| **PARKED_MOVED** | Motion interrupt while parked & IGN off | GNSS on, report every 60 s for 10 min, raise a "car moved" alert, then return to STILL |
| **LOW_BATT** | 18650 < 3.55 V | Heartbeat every 60 min, no BLE, GNSS only on motion |
| **SHUTDOWN** | 18650 < 3.35 V | Modem off, deep sleep; wake on IGN, or every 6 h to re-check the cell (no network unless it recovered) |

You asked for a location every 5–10 min while parked. Gating GNSS on motion gives you that in effect (the position is known to be unchanged) for a fraction of the power.

### 3.3 Budget

**Measured 2026-11-15/16 (PPK2, `phase2.5-0.15`, details in PHASE2.md):** DIPs 1–3 (CAM, HUB, 4G) off, 4 (USB) on, camera unplugged, modem powered from GPIO21 only during check-ins.

| Item | Measured |
|---|---|
| Board floor in deep sleep (LEDs, regulator, USB chips; ESP32 ruled out) | ~7.9 mA |
| Wi-Fi check-in at home (~3.4 s awake) | 0.053 mAh |
| Cellular check-in (modem power-up, attach, report ~0.32 mAh + 45 s GPS try ~0.48 mAh) | ~0.8 mAh |
| **PARKED_STILL on Wi-Fi, 10-min interval** | **~8.3 mA ≈ 200 mAh/day (~15 days / 3000 mAh)** |
| **PARKED_STILL on cellular, 10-min interval** | **~12.8 mA ≈ 310 mAh/day (~10 days)** |

The floor is board hardware, not the firmware, so the original ~1 mA sleep estimate below was optimistic; the per-cycle cost came in under the estimate. The estimate is kept for reference.

*Original estimate (Cat-1 SIM7670G):*

Per 10-min heartbeat cycle with the modem powered off between cycles:

| Step | Current | Time | Charge |
|---|---|---|---|
| ESP32 wake + sensor read | 40 mA | 2 s | 0.02 mAh |
| Modem power-up + LTE attach | ~120 mA avg | 20 s | 0.67 mAh |
| TLS + 2 HTTPS requests | ~150 mA avg | 8 s | 0.33 mAh |
| Modem shutdown | 50 mA | 3 s | 0.04 mAh |
| **Per cycle** | | | **~1.1 mAh** |

| Item | Avg current |
|---|---|
| Heartbeats (6/h × 1.1 mAh) | 6.6 mA |
| Board + ESP32 deep sleep + LIS2DH12 + divider | ~1 mA (depends on board LEDs/regulators; measure) |
| **PARKED_STILL total** | **~7–8 mA ≈ 180 mAh/day** |
| GNSS tracking cycle instead (adds ~30 s GNSS @ 40 mA) | ~+2 mA → ~230 mAh/day if run every 10 min |

The alternative is to keep the modem registered in DRX sleep (`AT+CSCLK=1` with DTR high). That costs a similar average (~3 mA idle + shorter cycles) but gives faster commands. Measure both and keep the lower one.

**Runtime parked (18650, ~2,500 mAh usable, no solar):** ~**13 days** at 10-min heartbeats. LOW_BATT mode then stretches it another ~2 weeks before SHUTDOWN.

**Weekly balance:** a week parked uses ~1,250 mAh. A 30-min drive at ~0.5–1 A charge restores only ~250–500 mAh, so **driving alone won't keep up. Solar is needed for indefinite operation.**

**Solar:** 1.5 W panel × ~2 peak-sun-hours (southern AU winter) × ~30% (tinted glass, angle, charger losses) ≈ 0.9 Wh ≈ **240 mAh/day**. That breaks even in winter and runs a surplus in summer. Tinted glass is the big unknown. Measure the panel's output behind your actual glass.

### 3.4 Heat
- Li-ion: **charge only 0–45 °C, store ≤ 60 °C.** Check whether the Waveshare charger has an NTC thermistor input. If not, the firmware must read the SHT40/board temp and **stop charging above 45 °C** (if the charger has an enable pin) or at least alert you. Keep the cell in the boot floor well (coolest spot), never on the parcel shelf.
- SHT40: fine to 125 °C. SIM7670G: −40…+85 °C typical for SIMCom (check the datasheet). ESP32-S3R8: 65 °C (§0.2).
- The solar panel will get very hot behind glass. Use one with an aluminium or epoxy back, not a thin PET laminate, which delaminates.

---

## 4. Firmware architecture

**Toolchain:** PlatformIO + Arduino-ESP32 (core 2.0.17 / ESP-IDF 4.4 via espressif32 6.12.0), using FreeRTOS tasks. Modem via our own small driver (`firmware/lib/Sim7670`): AT commands plus the module's **TLS socket** (`AT+CCHOPEN/CCHSEND`), with HTTP/1.1 built in firmware. *Decided in Phase 1:* the module's HTTP commands cap URLs at ~600 characters, too short for a Firebase ID token in `?auth=`. The TLS socket also gives true `PATCH` and keep-alive reuse. TLS still runs on the module, so the ESP32 needs no mbedTLS for transport.

### 4.1 Modules
*Planned layout (kept for reference).* **As built (firmware `phase2.5-0.19`)**, power, modes, commands and the check-in live in `src/app/main.cpp`; the rest is split as:
```
src/app/
  main.cpp            states (moving / parked / shutdown), check-in, commands, settings, sleep
  config.h            intervals, thresholds, FW_VERSION
  firebase.cpp/.h     sign-in, token refresh, RTDB REST over any HttpsTransport
  wifi_link.cpp/.h    known-network connect (cached BSSID/channel), WifiHttps with Google root CAs
  stream.cpp/.h       live command stream (Firebase SSE) over cellular or Wi-Fi
  sensors.cpp/.h      MAX17048 gauge, SHT40 / BME280 / BMP280, LIS2DH12 motion
  ota.cpp/.h          chunked OTA from RTDB, SHA-256, rollback
  log.cpp/.h          RTC ring-buffer log, uploaded on request or after a crash
  status_led.cpp/.h   WS2812 colour per phase, phase code on GPIO 14/39/41/42, GNSS/Wi-Fi markers on GPIO 1/2
lib/Sim7670/          AtPort, Modem (GPIO21 power, attach, GNSS), TlsClient (CCH* TLS + HTTP/1.1)
```
Not written yet: `fob`, `security` (signatures), `ble`.

Original plan:
```
src/
  main.cpp            boot, mode state machine, sleep decisions
  power.cpp/.h        VCAR/IGN/battery sense, CAR_EN, charge-temp guard, mode thresholds
  modem.cpp/.h        power on/off, attach, HTTPS request, GNSS on/off/read, recovery ladder
  cloud.cpp/.h        Firebase auth (token refresh), status PATCH, command GET/ACK
  sensors.cpp/.h      SHT40, LIS2DH12 (motion INT config)
  fob.cpp/.h          FOB_PWR/LOCK/UNLOCK sequencing, rate limit
  security.cpp/.h     ECDSA P-256 verify, seq/expiry checks, NVS key store
  ble.cpp/.h          local challenge-response unlock (NimBLE)
  ota.cpp/.h          manifest check, signed image download, rollback
  config.h            intervals, thresholds, Firebase URL, public keys
```

### 4.2 Wake cycle (PARKED modes)
```
deep sleep ──(timer | MOTION_INT | IGN_SENSE)──► wake
  read reason, battery, VCAR, temp
  decide mode (§3.2)
  modem on → attach (timeout 60 s)
     if mode needs GNSS: start GNSS in parallel with attach, wait fix ≤ 45 s (store last fix in RTC RAM)
  HTTPS: PATCH /cars/crz (status + history entry)       ─┐ one TLS session
         GET   /cars/crz/cmd                             ─┘
  if new valid command → execute → PATCH ack → fast-poll 30 s × 5 min
  modem off
  set next timer per mode; arm MOTION/IGN wake; deep sleep
```
DRIVING mode doesn't sleep. It runs tasks: `gnssTask` (1 Hz read, 60 s report), `cloudTask` (report + 15 s command poll), `bleTask`, `powerTask` (1 s).

### 4.3 Commands
`lock`, `unlock`, `locate` (force a GNSS fix next cycle), `fastpoll` (30 s polling for 10 min), `ble_on` (enable BLE for 30 min), `set_interval`, `ota_check`. Only `lock`/`unlock` need signing beyond Firebase rules, but signing everything is simpler.

### 4.4 Firebase data model
*Original sketch below.* The real paths are `/cars/<car>/{status, history, cmd, ack, alerts, config, ui, diag, log, wifiscan, otaStatus}`, `/ota/<car>/{manifest, chunks}` and `/acl/<car>/{owner, owners/<uid>, device}`; see `web/database.rules.json`, and the site's `/data.html` page for every field. Rules use the per-car ACL instead of hard-coded UIDs.
```
/cars/crz/status      {ts, lat, lon, hdop, fixTs, cabinC, battMv, carMv, ign, mode, rssi, fw}
/cars/crz/history/<ts> {lat, lon, cabinC, battMv}      ← device writes; web prunes > 30 days
/cars/crz/cmd         {seq, action, exp, sig}          ← web writes
/cars/crz/ack         {seq, result, ts}                ← device writes
/cars/crz/alerts/<ts> {type: "moved"|"lowbatt"|"badsig", ...}
```
**Device auth:** create a Firebase Auth email/password user for the device. On first provisioning, store the **refresh token** in NVS and exchange it hourly for an ID token (`securetoken.googleapis.com`). Never use the legacy database secret.

**Rules (sketch):**
```json
{ "rules": { "cars": { "crz": {
  ".read":  "auth.uid === 'OWNER_UID' || auth.uid === 'DEVICE_UID'",
  "status":  { ".write": "auth.uid === 'DEVICE_UID'" },
  "history": { ".write": "auth.uid === 'DEVICE_UID' || auth.uid === 'OWNER_UID'" },
  "ack":     { ".write": "auth.uid === 'DEVICE_UID'" },
  "alerts":  { ".write": "auth.uid === 'DEVICE_UID'" },
  "cmd":     { ".write": "auth.uid === 'OWNER_UID'" }
}}}}
```

**Data use *(est.)*:** each cycle ≈ 6–8 KB (the TLS handshake with Google's cert chain dominates). 144 heartbeats/day + driving ≈ **25–35 MB/month**. That fits Lemon's smallest plan (Standard, 100 MB/month) with room for OTA updates (~0.4 MB each). Polling every 5 min parked doubles it.

### 4.5 OTA
- Partition table: `factory`-less, **two OTA slots** + NVS + otadata.
- `/ota/manifest` in RTDB: `{version, url, sha256, sig}`. The image lives in Firebase Storage. The device checks on `ota_check` or daily, **only when IGN is on or battery > 3.9 V**.
- The device verifies the ECDSA signature of the manifest (same key family as commands, separate key), then the image SHA-256. It reboots into the new slot and **rolls back automatically** unless the new firmware completes a successful cloud check-in within 5 min (`esp_ota_mark_app_valid_cancel_rollback()`).
- Keep USB flashing available on the bench. The boot install should still be reachable.

### 4.6 Watchdog and failure recovery
- **Task WDT** on all tasks (30 s) and an **RTC WDT** on the deep-sleep wake path (120 s max awake in parked modes). A hang means a reset, not a flat battery.
- **Modem recovery ladder** (count stored in RTC RAM): AT timeout → `AT+CFUN=1,1` → PWRKEY power cycle → full modem power-off 60 s → ESP32 restart → after 5 consecutive failed cycles, back off to 60-min heartbeats.
- **Brown-out detector** on. On reset, log `esp_reset_reason()` into the next status upload.
- **Fob safety:** GPIOs for the fob have pull-downs. Firmware asserts them low at the very start of `setup()`. A press is a bounded one-shot (max 500 ms) that can't latch on.
- **Time:** from network (`AT+CCLK?` with `AT+CTZU=1`) or GNSS. Command expiry checks refuse to run if the clock is unknown.

---

## 5. Back end and UI

**Firebase Hosting** static page (free tier is plenty):
- Firebase Auth sign-in (Google account, your UID only per rules).
- Leaflet + OpenStreetMap map with the last position and the past-24 h trail from `/history`.
- Tiles: cabin °C, device battery, car voltage, mode, last-seen age ("12 min ago" in orange if > 2 intervals).
- **Lock / Unlock** buttons → sign command in the browser (§6) → write `/cmd` → show "queued… delivered at hh:mm (result)" from `/ack`.
- Alerts list (car moved, low battery, bad signature).
- Optional: make it a PWA (add to home screen). Firebase Cloud Messaging for push alerts later.

You could also host the same page locally. Firebase is the one dependency either way.

---

## 6. Security design

Threats: someone writes a command to Firebase (stolen Firebase creds, misconfigured rules); someone replays a captured command; someone sniffs or relays BLE; someone gets the device itself.

### 6.1 Layers
1. **Transport:** HTTPS/TLS to Firebase, with Google root CAs pinned on the modem (GTS Root R1 + GlobalSign Root R4 as backup).
2. **Firebase Auth + rules:** only your UID can write `/cmd`; only the device UID can write status.
3. **End-to-end command signatures (the critical layer):** even if Firebase is fully compromised, nobody can produce a valid unlock.
   - On enrolment, your browser generates an **ECDSA P-256 key pair with WebCrypto, `extractable: false`**, stored in IndexedDB. Only the **public key** is copied into the firmware (`config.h` / NVS). The device holds no secret that could forge commands.
   - Command: `{seq, action, exp}`, where `seq` is a strictly increasing integer (browser stores the last one used; device stores highest accepted in NVS) and `exp` = now + 15 min (10-min parked interval + margin).
   - `sig = ECDSA-P256-SHA256(privKey, "crz|" + seq + "|" + action + "|" + exp)`.
   - Device accepts only if: the signature verifies **and** `seq > lastSeq` **and** `now < exp` **and** the clock is known. Then it persists `lastSeq` **before** executing.
   - Enrol a second key on another device (phone + laptop) as a backup. The firmware holds a small list of public keys.
4. **Rate limits / behaviour:** max 3 unlocks per 10 min; 3 bad signatures → alert + ignore commands for 30 min. Every command and its result is logged to `/ack` and `/alerts`. The car's own 30-s auto-relock covers an unlock with nobody there.
5. **Device at rest:** enable **flash encryption** (release mode) once the firmware is stable, so the NVS refresh token and keys can't be read off the flash. **Secure Boot v2** is optional: it's irreversible eFuse burning, so do it only on a final board.
6. **Physical:** a thief who finds the device gets only a remote that unlocks the car they're already in. There's no transponder (§0.3). Hide it and don't label it.

### 6.2 BLE local unlock (fast path)
- NimBLE GATT service. The phone connects → device sends a 16-byte random **challenge** → phone returns `ECDSA(sign "crz-ble|" + challenge + "|" + action)` → device verifies with the same public key list. A fresh challenge per attempt defeats replay. A 10-s window and a single use per challenge limit relay attacks.
- BLE only advertises in DRIVING, PARKED_RECENT (30 min), or for 30 min after a cloud `ble_on` command. This keeps parked current down and removes an always-on attack surface.
- **Phone question:** Web Bluetooth works in Chrome on Android (and desktop). **It doesn't work in iPhone Safari**, so an iPhone needs a small native app (or the Bluefy browser). Tell me which phone you use.

---

## 7. Phased build and test plan

| Phase | Goal | Done when |
|---|---|---|
| **0. Bench bring-up** | Board + SIM + antennas on USB. AT terminal. | **Done 2026-11-09:** all checks pass (see PHASE0.md). GNSS fix outdoors (`AT+CGNSSPWR=1`, `AT+CGNSSINFO`). Chip variant confirmed (§0.2). |
| **1. Cloud pipeline** | Firebase project, rules, device user, HTTPS PATCH/GET via modem. Static page with map. See PHASE1.md. **Core loop working 2026-11-09:** live status on carremote-crz.web.app, ping → pong. | Page shows live position/temp from the bench, updated every minute. |
| **2. Power** | Deep-sleep cycle, modes, motion wake, PPK2 measurements. See PHASE2.md. **Firmware done and bench-tested 2026-11-09;** current measured 2026-11-15/16 with the PPK2 (§3.3: ~8.3 mA parked on Wi-Fi, ~12.8 mA on cellular). LIS2DH12 motion wake and BME280 fitted. ⏳ 7-day run blocked: the current 18650 ("NACCON 2600") went 83 → 2 % in ~17 h parked, far beyond the measured budget; check the real current in series with the cell (PPK2 ampere mode), likely replace the cell. ⏳ PC817 ignition input not wired yet. | Measured PARKED_STILL average current recorded here. 7-day bench run on the 18650 with logs. |
| **2.5 Improvements** | No new hardware: LED off in sleep, trip state kept through power loss, cabin heat alert, board heat protection, debug commands (diag/reboot/fake battery/fake board temp), command stream in moved mode. **Part 2:** Wi-Fi check-ins when parked (modem radio off at home), remote log, OTA updates with rollback, for untethered testing. See PHASE2_5.md. **Built 2026-11-10** (phase2.5-0.1), now at phase2.5-0.19 (also GPIO21 modem power, motion confirmation, GPS and modem-restart watchdogs, trip table, LED colour per phase, PPK2 phase markers). All Part 1 manual checks passed by 2026-11-21. Left: moved-alert suppression across a power cut with a real move (A2), `moved_wifi` with the router off, OTA corrupt chunk / power cut. | Every item's test passes and is recorded in PHASE2_5.md. |
| **3. Fob interface (bench)** | Fob mod (§2.2), PhotoMOS drive, fob power gating. | 100 lock/unlock presses near the car with 100 % response. Fob draws 0 µA when idle. |
| **4. Security** | Enrolment, signing in browser, verification on device, seq/exp, rate limits. | Replayed, expired, modified and unsigned commands all refused (write test cases for each). |
| **5. In-car trial (boot)** | Powered from the 12 V accessory socket via a USB-C adapter. GNSS antenna on the parcel shelf. | 2 weeks unattended: no lock-ups, commands work within one interval, battery behaves per budget. |
| **6. Hardwire + solar** | Fuse tap (ACC) + protection + buck, IGN sense, solar panel. | Measured solar mAh/day behind your glass. Battery stays > 50 % over a normal week. |
| **7. Hardening** | Flash encryption, OTA with rollback, BLE path, move to the final hidden location, tidy wiring with loom and fuse. | 4-week soak including a hot spell. One successful OTA. |
| **8. (Optional) Door pop/close** | See §8. | — |

---

## 8. Stretch goal: door pop and close (read before starting)

- **Legal:** ADR 2/00 (*Side Door Latches and Hinges*) covers door retention. Modifying latch or release mechanisms can make the car unroadworthy, and in most states modifications to safety-related systems need engineer sign-off (VSB 14). Pulling the release cable with a solenoid is a smaller change than altering the latch itself, but it's still a modification to declare to your insurer.
- **Safety:** a powered door closer is a **crush/pinch hazard** (fingers, children, pets). Any closer needs current-sensing obstruction detection plus a manual override, and must never run unattended. A door that pops open remotely can swing into traffic, cyclists or other cars, and wind can over-extend the CR-Z's long, heavy doors and damage the hinges and check strap.
- **Practical:** the CR-Z has frameless-style long doors and a mechanical (not electric) latch. A pop-out spring has to overcome the seals, and pulling the door shut fully onto the secondary latch needs a lot of force, which is what OEM soft-close latches are engineered for.
- **Suggestion:** reconsider whether you need this. Lock/unlock covers most real use. If you go ahead, do "pop only" (solenoid on the interior release cable + gas strut or spring), with no powered close. Only do it while you can see the car (BLE only, never via cloud).

---

## 9. Risks, failure modes, open questions

**Risks / failure modes**
- ~~SIM won't attach on Cat-1~~: resolved in Phase 0, it attaches and carries data (§0.1).
- Weak or high-resistance 18650 → brownouts on modem/Wi-Fi peaks and days of runtime lost (seen with the NACCON cell, PHASE2.md). Use a genuine low-resistance cell.
- Board ESP32 variant rated 65 °C → heat resets in summer (§0.2).
- Li-ion charging in heat → cell degradation; worst case, thermal event. Use the temp guard, a quality cell and the coolest location (§3.4).
- Prepaid SIM plan lapses → device silently goes dark. Set a calendar reminder; the web page flags "last seen > 1 h".
- Firebase refresh token revoked or the Auth user disabled → device can't report. Re-provision over USB; keep a serial console accessible.
- Poor GNSS in the boot → no or poor fixes. Use an active external antenna.
- Command latency up to ~10 min parked (by design); BLE for immediate.
- Rolling-code desync: unlikely, since the fob is always in range. If it happens, resync the fob per the Honda procedure.
- Device unlocks the car unexpectedly (bug) → the car auto-relocks in ~30 s. Rate limits and signature checks are the defence; test Phase 4 thoroughly.

**Open questions for you**
1. Result of the Phase 0 SIM attach test on Cat-1. **Answered:** works (PHASE0.md).
2. ESP32-S3**R2** or **R8** on your board? **Answered:** S3R8 (PHASE0.md).
According to the official Waveshare documentation for this board, the core SoC integrates 8 MB of stacked Octal PSRAM (along with 16 MB external Flash), which corresponds to the R8 variant.
3. iPhone or Android (decides the BLE approach)?
Android
4. Which Lemon plan tier did you buy (100 MB–2 GB/month), and for how many years?
200mb / month for 8 years
5. Option A (ACC-switched) acceptable, or do you want the permanent feed + LVC from the start?
6. Fob coin-cell type and a photo of the opened PCB, to confirm the button pads.

---

## 10. Long-term ideas (not scheduled)

### 10.1 Proximity tag: the car senses you approaching

A small battery tag on your keyring, which the car listens for over BLE. Thought project only, so nothing here is planned yet.

**What it could do, safest first:**
1. **Approach awareness:** the car notices you nearby. It wakes, gets ready (BLE on, link up), and records "owner near/left" in the log.
2. **Walk-away lock:** the tag hasn't been heard for N seconds after the ignition goes off, so lock. Failing safe here just means it doesn't lock.
3. **Button on the tag:** one press unlocks, but only when the car also hears the tag up close. This replaces carrying the phone for the Phase 3/4 unlock.
4. **Passive entry** (unlock just by walking up): leave this until last, and only with relay protection (UWB, see below). Relay attacks on RSSI-based keyless entry are exactly how most keyless cars get stolen.

**Device options:**

| Option | Parts (approx.) | Battery life | Security | Notes |
|---|---|---|---|---|
| A. Off-the-shelf BLE beacon tag | iBeacon/Eddystone keyring tag (Minew, Blue Charm, Feasycom), ~$15–30 | 1–2 years on a coin cell | **None.** It broadcasts a fixed ID that anyone can copy. | Good for **approach awareness only** (1–2 above). Never unlock on it. |
| B. DIY secure tag | Seeed XIAO nRF52840 (or a bare nRF52832 module) + CR2032/LiPo + button, 3D-printed case, ~$20 | Months (sleeps at a few µA, advertises every 0.5–1 s) | Rolling counter + HMAC (or ECDSA, as in Phase 4) in each advert or answer, so a recording can't be replayed. | **Recommended path.** It's the same signing idea as Phase 4, just in a tag instead of the browser. Arduino or Zephyr. |
| C. The phone | — | — | ECDSA challenge-response (§6.2) | Already planned. Phones throttle background BLE (iPhone especially), so "approach" detection is unreliable without a native app. |
| D. UWB tag + UWB in the car | Qorvo DWM3001C (nRF52833 + DW3110) at both ends, ~$40 each | Weeks to months (UWB only fires when BLE has woken it) | **Distance bounding**: time of flight measured to ~10 cm defeats relay attacks. | The only sound basis for real passive entry. Most work, and needs a second radio in the car. |
| ✗ AirTag / Tile / SmartTag | — | — | — | Not usable. Their IDs rotate and are tied to Apple/Google/Samsung networks, so the ESP32 can't reliably recognise *your* tag. |

**How it would work (option B):**
- **Tag:** sleeps, wakes every ~1 s, and sends a short BLE advert carrying `tagId, counter, HMAC(key, counter)`. The counter only goes up, so an old advert is rejected. A button press sends a burst flagged "unlock request", signed the same way.
- **Car:** the ESP32-S3 scans with NimBLE, checks the HMAC and that the counter is newer than the last one seen, and smooths RSSI over a few adverts so one reflection doesn't trigger it.
  - Approaching: RSSI goes from "absent" to above a threshold, for example −75 dBm sustained for 3 s.
  - Leaving: not heard for, for example, 30 s.
  - Thresholds are tuned in the car, because the body shell and tag position change RSSI by 10–20 dB.
- **Wi-Fi and BLE together:** both run on the ESP32-S3 (they share the 2.4 GHz radio by time-slicing). Expect shorter Wi-Fi throughput and occasional missed adverts, not failure.

**The real constraint is the car's listening power, not the tag:**
- The car only hears the tag while it's scanning. Today it's in deep sleep except for a few seconds every 10 min, so it would miss you walking up.
- Choices:
  1. **Scan only in PARKED_RECENT** (first 30 min after ignition off) and after a `ble_on` command. This is cheap and covers walk-away lock plus coming back from a short stop.
  2. **Duty-cycled scanning** while parked (for example 300 ms every 3 s, with light sleep between). Somewhere around 2–5 mA average on the ESP32-S3 (*est.; measure with the PPK2*), which costs about 2–4 days of an 18650's ~13-day parked runtime. Realistic once hardwired with solar (Phase 6).
  3. **A low-power scanner in the car**: a separate nRF52 that scans at ~0.5–1 mA and wakes the ESP32 by GPIO only when it hears your tag. This is the best option for battery and is the same chip as the tag.
- **Option 3 in detail (nRF52 as the car's "ears"):**
  - **Hardware:** an nRF52840 (XIAO, ~$10) on the board's 3.3 V rail, rated −40 to 85 °C, so better than the ESP32 in a hot car.
  - **Detection on the nRF52:** it does all the scanning and the approach/depart processing:
    - smooths the signal strength, with separate thresholds for arriving and leaving
    - adaptive scanning: about 5 % duty with nobody around, faster once the tag is heard
    - checks the HMAC and counter (it has hardware AES/SHA/ECC)
  - **Telling the ESP32:** only when there's an outcome, it raises a wake line to an RTC GPIO on the ESP32-S3 (ext1 wake), then sends a short event over UART: `APPROACH` / `DEPART` / `BUTTON` with tag ID, signal strength and counter.
  - **Unlock is checked twice:** for `BUTTON` (unlock), the nRF52 forwards the raw signed message and the ESP32 verifies it again. A fault or compromise in the nRF52 can then at worst cause a false "approach", never an unlock.
  - **Phone BLE could move too:** the nRF52 could later take over the phone path (§6.2), so the ESP32 never runs BLE and there's no Wi-Fi/BLE sharing of the radio.
  - **Cost (est.):** ~0.3–0.6 mA average (receive is ~5 mA while scanning).
- Detection range is roughly 5–30 m depending on where the car unit and tag sit, which is plenty of warning for "getting ready".

**Suggested order if it goes ahead (after Phase 4, since it reuses the signing):**
1. Off-the-shelf beacon, approach awareness in PARKED_RECENT, logging RSSI only. This shows how reliable detection is around the CR-Z.
2. Build the DIY nRF52 tag with signed adverts. Add walk-away lock and the button unlock.
3. Measure the scanning cost and decide between options 2 and 3 above.
4. Only then consider UWB for true passive entry.

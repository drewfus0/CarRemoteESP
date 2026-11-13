# Phase 0: bench bring-up

Goal: prove the board, SIM, LTE network, data path and GNSS work before writing any real firmware.
Firmware: `firmware/` (PlatformIO env `bringup`).

## 1. Hardware setup
1. **DIP switches (back of board):** `4G` **ON**. `CAM` off. Leave the USB selector on its default (modem USB ↔ ESP32), so the USB-C port shows up as the CH343 serial port.
2. **Antennas:** connect the LTE antenna to the LTE connector and the GNSS antenna to the GNSS IPEX connector. Never transmit without an LTE antenna fitted.
3. **SIM:** insert the Lemon Mobile SIM with the board unpowered. Make sure the SIM plan is activated.
4. **18650 (optional for Phase 0):** if fitted, check the polarity. The yellow LED means it's in backwards. USB power alone is enough for these tests, but a battery helps with modem current peaks on weak USB ports.
5. Plug in USB-C. The blue power LED should light. The red network LED flashes every 200 ms once the modem has registered.

## 2. Build, flash, open the console
From the `firmware/` folder:

```bash
pio run -t upload
```

```bash
pio device monitor
```

If `pio` isn't on your PATH, use `%USERPROFILE%\.platformio\penv\Scripts\pio.exe`, or the PlatformIO toolbar in VS Code. The CH343 has auto-download, so you don't need to press BOOT/RESET. If the port isn't found, install the WCH CH343 driver.

## 3. Run the checks
Type `!all` and press Enter. It runs, in order:

| Check | What it proves | If it fails |
|---|---|---|
| ESP32 chip | Variant: S3R8 (65 °C rating) or S3R2 | Expect S3R8, per Waveshare's docs |
| Battery gauge | MAX17048 answers, reads cell voltage | Fine to fail with no 18650 / battery switch off. Also tells you board V1 or V2 |
| Modem UART | ESP32 ↔ SIM7670G link, finds the pin order | 4G DIP switch off, or the modem is still booting. Run `!detect` again |
| SIM | SIM detected, ICCID read | Reseat the SIM, check the orientation |
| LTE network | **Registers on Telstra over Cat-1** and shows the band | See the decision table below |
| Data/HTTP | Gets an IP and makes an HTTP request (expects 204) | Set the APN: `!apn <name>` (ask Lemon Mobile), then `!data` |
| GNSS fix | Gets a position, gives a Google Maps link | Go outdoors. A first fix can take 1–3 min. Run `!gnss 300` |

Each check can also run on its own (`!help` lists them). Anything you type without `!` goes straight to the modem, e.g. `AT+CSQ`.

## 4. The key decision: does the SIM work on Cat-1?

| `!net` result | Meaning | Next step |
|---|---|---|
| Registered, `PLMN 505-01`, `EUTRAN-BAND28` or `BAND3`, and `!data` passes | The SIM works on Cat-1. **Keep this board.** | Phase 1 |
| `Registration DENIED` (CEREG stat 3) | SIM not activated, or the network refused it | Contact Lemon support with the ICCID |
| Registered but no IP address | APN problem | `!apn <name>` from Lemon, retry |
| Not registered after 120 s, no denial | Coverage or antenna problem, or the plan isn't active | Check the antenna and try near a window. `AT+COPS=?` lists visible networks (takes up to 3 min) |

## 5. Record results
Copy the `!all` summary and these values into DESIGN.md §9 (open questions):
- ESP32 variant and board revision (V1/V2)
- ICCID, PLMN, band, CSQ (signal) at your bench location
- Whether an APN was needed, and which one
- Time to first GNSS fix (cold), and time for a second fix (warm)

## Results: 2026-11-09 (bench, indoors near a window)
All 7 checks **PASS**.

| Item | Value |
|---|---|
| ESP32 | ESP32-S3R8 rev 0, 16 MB flash, 8 MB PSRAM. **Board V2** (gauge on GPIO15/16) |
| Modem | SIM7670G-MNGV, firmware `SIM767XM5_B01V01_241209`. UART: ESP RX=GPIO17, TX=GPIO18, 115200 |
| SIM | Lemon IoT SIM (LTE only, data only, advertised Telstra + Optus). ICCID prefix `89852…` = **issued in Hong Kong**, i.e. a roaming SIM |
| Network | **PLMN 505-03 (Vodafone AU)**, not one of the advertised networks; roaming, LTE **band 5 (850 MHz)**, CSQ 20, RSRP −107 dBm, RSRQ −17 dB |
| APN | Network default `mobile` worked; nothing to set |
| Data | IP 10.34.4.131 (private/CGNAT); HTTP 204 in 0.9 s |
| Clock | Network time OK (`+44` = UTC+11, AEDT) |
| GNSS | Cold fix in **168 s**, HDOP 1.99. `+CGNSSINFO` on this firmware gives **decimal degrees** with an extra satellite-count field |
| Battery | 4.26 V, gauge reports 109 % (not yet calibrated); check the cell with a multimeter |

**Implications**
- **The SIM is a roaming SIM and it chose Vodafone, though Lemon advertises Telstra + Optus.** Vodafone has noticeably less regional/rural coverage. Next, check whether Telstra (505-01) or Optus (505-02) are allowed (see below), and ask Lemon about Vodafone.
- Private IP behind carrier NAT: the car can't be reached from the internet, only make outbound connections. That matches the design (device polls Firebase).
- Roaming IoT SIMs often don't get PSM/eDRX from the visited network. Check `AT+CPSMS?` / `AT+CEDRXRDP` in Phase 2 and don't count on them.
- Cold GNSS fix ~3 min. Warm/hot fixes should be much faster. Measure them in Phase 2. Consider an active external antenna for the boot.

**Network test, 2026-11-09 (bench, indoors):**
- `AT+COPS=?` scan found **only 505-03 (Vodafone)**. No Telstra or Optus cells were listed at all.
- The modem's LTE band mask (`AT+CNBP?` = `0x1E20B0E18DF`) has bands **1, 2, 3, 4, 5, 7, 8, 12, 13, 18, 19, 20, 25, 26, 28, 34, 38–41** enabled, including Telstra/Optus's B3 and B28. So band configuration isn't the cause.
- Manual select of 505-01 (Telstra) and 505-02 (Optus): **no cell found** in 90 s each (CEREG stat 2 "searching", CSQ 99). That's *not* a denial (stat 3), so it says nothing yet about whether the SIM is allowed on them.
- Back on automatic: Vodafone again, now on **band 3**, RSRP −112 to −114 dBm (weak).
- **Conclusion:** inconclusive. Overall signal at the bench is weak, and only Vodafone was heard. Repeat the scan with the LTE antenna outdoors or at a window (and check it's on the LTE connector, not GNSS). If Telstra/Optus show up and are refused, or never show anywhere, raise it with Lemon support with the ICCID.

**Follow-up test: are Telstra/Optus available to this SIM?**
`AT+COPS=?` scans and lists visible networks (takes 1–3 min). Then `AT+COPS=1,2,"50501"` attempts Telstra manually (`"50502"` for Optus). If it registers, it's allowed. `AT+COPS=0` returns to automatic selection.

## Useful raw AT commands
| Command | Purpose |
|---|---|
| `AT+CPSI?` | Serving cell: system, PLMN, band, RSRP/RSRQ |
| `AT+CSQ` | Signal quality (10–31 good, 99 unknown) |
| `AT+COPS?` / `AT+COPS=?` | Current operator / scan all networks |
| `AT+CEREG?` | LTE registration state (1 home, 5 roaming, 3 denied) |
| `AT+CGNSSPWR=1`, `AT+CGNSSINFO` | GNSS power on / read position |
| `AT+CCLK?` | Network time |
| `AT+CFUN=0` / `AT+CFUN=1` | Radio off / on |

#pragma once
#include <stdint.h>

// Waveshare ESP32-S3-SIM7670G-4G pin map (board V2).
// Source: docs.waveshare.com/ESP32-S3-SIM7670G-4G, verified on the bench in Phase 0.
// Modem supply (V2 schematic): a P-FET switched by the "4G" DIP switch OR'd with GPIO21 (100k
// pull-down). DIP ON = always powered. DIP OFF = GPIO21 HIGH powers it, LOW cuts it. PWRKEY is
// pulled low by a transistor whenever the supply is up, so the modem boots on power-up.
constexpr int PIN_MODEM_PWR = 21;

constexpr int PIN_MODEM_RX = 17;   // ESP32 receives here (modem TXD)
constexpr int PIN_MODEM_TX = 18;   // ESP32 transmits here (modem RXD)
constexpr uint32_t MODEM_BAUD = 115200;
constexpr int PIN_MODEM_DTR = 45;  // strapping pin; only driven after boot. LOW = keep modem awake.
constexpr int PIN_MODEM_RI = 40;   // ring indicator, pulses low on URC

constexpr int PIN_RGB_LED = 38;  // WS2812B

// MAX17048 fuel gauge (I2C 0x36). Pins differ between board revisions.
constexpr int PIN_GAUGE_SDA_V2 = 15, PIN_GAUGE_SCL_V2 = 16;
constexpr int PIN_GAUGE_SDA_V1 = 3, PIN_GAUGE_SCL_V1 = 2;
constexpr uint8_t GAUGE_ADDR = 0x36;

// Project wiring (DESIGN.md 2.1). Both are RTC GPIOs so they can wake the ESP32 from deep sleep.
// SHT40 and LIS2DH12 share the gauge's I2C bus on GPIO15/16.
constexpr int PIN_MOTION_INT = 7;  // LIS2DH12 INT1, configured active-low
constexpr int PIN_IGN_SENSE = 8;   // PC817 collector to GPIO, emitter to GND: LOW = ignition on

// Phase markers for the PPK2 logic port (0.19): the status LED phase as a 4-bit code, bit 0 first,
// so each current sample can be tied to what the firmware was doing (docs/ppk2_logic_pinout.csv).
constexpr int PIN_PHASE[4] = {14, 39, 41, 42};
// Radio markers for the PPK2 logic port (next after 0.26): high while that radio is on, so they
// can overlap the phase code. Header left 20 and left 16; nothing else uses them on V2.
constexpr int PIN_MARK_GNSS = 1;  // PPK2 D6: modem GNSS powered
constexpr int PIN_MARK_WIFI = 2;  // PPK2 D7: ESP32 Wi-Fi radio on (connecting, connected or scanning)

// TF card (SDMMC 1-bit), unused: CLK 5, CMD 4, D0 6, CD 46.
// Camera pins (unused in this project): 7-16, 39, 41, 42, 46 (V2).

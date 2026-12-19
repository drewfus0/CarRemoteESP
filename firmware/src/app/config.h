#pragma once

#if __has_include("secrets.h")
#include "secrets.h"
#define SECRETS_CONFIGURED 1
#else
#warning "include/secrets.h not found: building with placeholder values from secrets.example.h"
#include "secrets.example.h"
#define SECRETS_CONFIGURED 0
#endif

#define FW_VERSION "phase2.5-0.27"

// States
//   MOVING    ignition on (page "driving" counts as on), or moved without it (until 10 min after
//             the last movement): awake, GNSS on, report every 60 s, commands via stream
//   PARKED    deep sleep between check-ins. Interval: the page setting (default 10 min);
//             5 min for the first 30 min after a drive; at least 30 min while the board is hot;
//             hourly (plus a "battery low" alert) below 3.55 V
//   SHUTDOWN  cell below 3.35 V: radio off, wake on ignition or every 6 h
constexpr uint32_t MOVING_REPORT_S = 60;     // moving (ignition on, or moved without it)
constexpr uint32_t MOVED_TRACK_S = 600;
constexpr uint32_t RECENT_WINDOW_S = 1800;
constexpr uint32_t RECENT_INTERVAL_S = 300;
constexpr uint32_t DEFAULT_PARKED_INTERVAL_S = 600;
constexpr uint32_t MIN_PARKED_INTERVAL_S = 60;
constexpr uint32_t MAX_PARKED_INTERVAL_S = 3600;
constexpr uint32_t LOW_BATT_INTERVAL_S = 3600;
constexpr int LOW_BATT_MV = 3550;
constexpr int SHUTDOWN_MV = 3350;
constexpr int BATT_HYSTERESIS_MV = 100;

// GPS movement detection (works without the accelerometer, but only notices at the next
// check-in). A fix further than GPS_MOVE_M from where the car was parked, or a confident speed
// reading, counts as moved. Fixes with few satellites or poor HDOP are ignored: in car parks and
// garages GPS can wander by 50-100 m.
constexpr float GPS_MOVE_M = 150.0f;
constexpr float GPS_MOVE_KMH = 20.0f;
constexpr int GPS_MIN_SATS = 4;
constexpr float GPS_MAX_HDOP = 4.0f;

// LIS2DH12 wake threshold; tune in the car. 128 mg until 0.19: 3 confirmed false wakes in 60 h on a
// still bench (2026-12-09/12), so 0.20 raises it.
constexpr uint16_t MOTION_THRESHOLD_MG = 200;
// A motion wake is only a move once it keeps going: this many more motion events within the
// window (no modem, ~40 mA). Trip test 2026-11-18: single bumps indoors gave 8 false "moved".
constexpr uint8_t MOTION_CONFIRM_EVENTS = 3;
constexpr uint32_t MOTION_CONFIRM_S = 30;
// ...and those events must spread over at least this long, so one burst (a door slam, someone
// walking past) can't confirm in the first second (0.20).
constexpr uint32_t MOTION_CONFIRM_SPAN_S = 10;
// Confirmed motion with home Wi-Fi still connected: no alert, normal check-in, then look again
// this soon. A car driving away is out of range by then (0.20).
constexpr uint32_t MOTION_HOME_RECHECK_S = 60;  // 120 until 0.23
// ...and a home signal weaker than this counts as leaving, not home (0.24; parked in the garage
// it reads -60 to -71 dBm, driving off on 12-14 it was -84 then -79).
constexpr int MOTION_HOME_WEAK_RSSI = -78;
// The accelerometer only signals motion that stays over the threshold this many samples in a
// row (10 Hz, so 1 = over 100 ms), so a single knock doesn't wake the board at all. Tune in the car.
constexpr uint8_t MOTION_DURATION_SAMPLES = 2;  // 1 (100 ms) until 0.19
constexpr uint32_t GNSS_RETRY_S = 30;            // awake modes: GPS off when it should be on -> retry
// Battery under radio load: a reading below the resting one only counts for mode decisions once
// it has stayed lower this long (the highest reading in that time is used). Trip test 2026-11-18.
constexpr uint32_t BATT_SAG_CONFIRM_S = 180;
constexpr uint32_t MODEM_BOOT_GRACE_MS = 30000;  // ignore the boot banner this long after our own power-on
constexpr uint32_t GNSS_WATCHDOG_S = 180;        // awake modes: no fix this long -> restart GPS
// ...but before the first fix of a run (a cold start: the modem is powered off between check-ins,
// so it keeps no satellite data) a restart throws away the search. While the receiver still
// reports itself on, wait this long before restarting it (0.22; 12-12 trip: no fix in 70 min
// with a restart every 3 min).
constexpr uint32_t GNSS_COLD_WATCHDOG_S = 900;
// A-GPS (0.22): once per run in an awake mode, with no fix yet and the data link up, ask the
// modem to download assistance data (AT+CAGPS). A few KB of mobile data per trip. Not yet seen
// working on this board: the reply is logged, and an ERROR stops it until the next boot.
// Asked again after a modem restart we didn't ask for, while there's no fix yet (0.23).
constexpr bool GNSS_AGPS = true;
constexpr uint32_t AGPS_TIMEOUT_S = 30;
// A trip that had GPS on this long without one fix, or a modem restart we didn't ask for,
// uploads the device log when it ends (0.22), and so does a first fix that came this late (0.24).
constexpr uint32_t NOFIX_LOG_MIN_S = 300;
// Position model (0.26, README P1-P3). status/lastFix holds the last real position: a GPS fix,
// or the saved parked spot while on home Wi-Fi. History rows carry coordinates only when a new
// fix was taken for that row; otherwise fix: "failed" (GPS tried) or "skipped".
// Parked: a GPS attempt every hour, even at home, whether or not the last one got a fix (catches
// a tow or a move the motion sensor missed; ~0.5-0.8 mAh a try, est.).
constexpr uint32_t PARKED_GPS_S = 3600;
constexpr uint32_t LASTFIX_SAVE_S = 6 * 3600;   // an unchanged lastFix is re-saved to flash at most this often
constexpr uint32_t GNSS_FIX_TIMEOUT_S = 45;     // parked check-in: give up on a fix after this
constexpr uint32_t PARKED_AWAKE_LIMIT_S = 150;  // parked check-in: never stay awake longer
// A failed parked check-in retries after this, doubling each failure in a row (120, 240, 480 s...),
// never longer than the mode's normal interval (0.20).
constexpr uint32_t FAILED_CHECKIN_RETRY_S = 120;
constexpr uint8_t FAILED_CHECKIN_MAX_DOUBLINGS = 5;
constexpr int HIST_BUF = 120;    // history points kept (in RTC memory) while reports fail: 2 h of driving
constexpr int HIST_BATCH = 30;   // buffered points sent per report, to keep each request small

// Phase 2.5
constexpr uint32_t MOVED_ALERT_QUIET_S = 1800;    // at most one "moved" alert per 30 min
constexpr float HOT_ALERT_DEFAULT_C = 50.0f;      // cabin heat alert (0 = off), set from the page
constexpr float HOT_ALERT_HYST_C = 5.0f;          // re-arms once the cabin is this much cooler
constexpr float BOARD_HOT_C = 60.0f;              // chip temp at wake: slow down
constexpr float BOARD_HOT_CLEAR_C = 55.0f;
constexpr float BOARD_CRIT_C = 70.0f;             // chip temp: radio off, sleep an hour
constexpr float BOARD_CRIT_CLEAR_C = 65.0f;
constexpr uint32_t HOT_MIN_INTERVAL_S = 1800;     // parked interval while hot
constexpr uint32_t CRIT_SLEEP_S = 3600;
constexpr uint32_t SHUTDOWN_RECHECK_S = 6 * 3600;  // shutdown: check the cell (no network) this often
constexpr uint32_t FAKE_TTL_S = 3600;             // debug fake values expire after this
constexpr uint32_t DEBUG_TTL_S = 3600;            // debug mode switches itself off after this
// Debug mode on external power (USB or car 5 V): faster check-ins, and on Wi-Fi a "live" fake
// sleep that stays awake with a command stream instead of deep sleeping.
constexpr int EXT_POWER_MV = 4150;               // cell held at/above this and not discharging...
constexpr float EXT_POWER_CRATE = -0.6f;         // ...(CRATE above this, %/h) = external power
constexpr float CHARGING_CRATE = 0.5f;           // CRATE above this = charging, so external power
constexpr uint32_t DEBUG_FAST_INTERVAL_S = 60;   // parked check-ins on external power, Wi-Fi
constexpr uint32_t DEBUG_FAST_CELL_INTERVAL_S = 180;  // same, on cellular (data costs)
constexpr uint32_t LIVE_INTERVAL_S = 30;         // live (fake sleep): full check-in this often
constexpr float LIVE_MIN_SOC = 90.0f;            // live needs the cell at least this full
constexpr uint32_t LIVE_LOG_S = 15;              // live: upload the log this often if it grew
// Modem power (0.15): with the 4G DIP switch off, GPIO21 powers the modem only while needed.
constexpr uint32_t MODEM_DIP_PROBE_MS = 12000;    // cold boot: a switch-powered modem answers by now
constexpr uint32_t MODEM_BOOT_TIMEOUT_MS = 25000; // GPIO power-on until it answers AT
constexpr uint32_t MODEM_RETRY_MS = 60000;        // after a failed power-on, wait before trying again
constexpr uint32_t MODEM_POWEROFF_MS = 3000;      // after AT+CPOF, before cutting the supply
constexpr uint32_t STATE_STALE_S = 7 * 86400;     // restored trip state older than this is dropped
constexpr uint32_t COUNTER_SAVE_S = 3600;         // data counters saved to flash at most hourly
constexpr uint32_t LED_FLASH_MS = 800;            // result pattern before sleep (one play-through)

// Rough TLS handshake cost (Google's certificate chain), for the data estimate.
constexpr uint32_t TLS_HANDSHAKE_BYTES = 5000;

// Recovery (awake modes)
constexpr uint32_t REATTACH_AFTER_FAILURES = 3;
constexpr uint32_t RESTART_AFTER_FAILURES = 10;
constexpr uint32_t WATCHDOG_TIMEOUT_S = 300;

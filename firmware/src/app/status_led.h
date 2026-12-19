#pragma once
#include <Arduino.h>

// The board's RGB status LED: one colour (and blink pattern) per phase of a check-in.
//
//   Boot      dim white          woke up, before any radio work
//   Wifi      cyan               connecting to a known Wi-Fi network
//   Lte       blue               modem power-up and LTE attach
//   Gnss      yellow             waiting for a GNSS fix
//   Send      white              writing the report to Firebase
//   Ota       magenta, blinking  downloading/installing an update
//   Live      dim purple         live (fake sleep) debug mode
//   Ok        green, 1 blink     report sent over Wi-Fi
//   OkCell    green + blue blip  report sent over cellular
//   Queued    yellow, 2 blinks   report failed, the point is kept for the next one
//   Fail      red, 2 blinks      report failed and nothing could be kept (no clock yet)
//   LowBatt   red, 3 quick       going into shutdown sleep (battery low)
//   MotionCheck orange           woke on motion, watching the accelerometer (radios off, up to 30 s)
//
// Result patterns play once and then hold their colour; Ota repeats until the state changes.
// Blink counts differ between ok and fail so they can be told apart without the colour.
// Each state's number is also written to PIN_PHASE (4 bits) for the PPK2 logic port.
// MotionCheck (13) is a normal state since 0.28 (orange); the last two are phase codes only
// (statusled::phase), for steps the LED doesn't show:
//   Tracking     14  awake mode between reports; the LED keeps the last result's colour
//   NoLink       15  check-in failed to get a link (Wi-Fi and LTE); shutting down for sleep
enum class Led : uint8_t { Off, Boot, Wifi, Lte, Gnss, Send, Ota, Live, Ok, OkCell, Queued, Fail, LowBatt,
                           MotionCheck, Tracking, NoLink };

namespace statusled {
void set(Led state);
Led get();
// Writes only the PPK2 phase code, leaving the LED and get() as they are.
void phase(Led code);
// True once the current pattern has played through once.
bool played();
// Blocks until the current pattern has played through once (or `maxMs`), e.g. before sleep.
void finish(uint32_t maxMs);
// PPK2 radio markers (PIN_MARK_GNSS, PIN_MARK_WIFI): high while that radio is on.
enum class Mark : uint8_t { Gnss, Wifi };
void mark(Mark which, bool on);
// Before deep sleep, after set(Led::Off): keep the PPK2 phase and marker pins as they are
// (0, with the radios off) instead of floating.
void holdPhasePins();
}  // namespace statusled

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
//
// Result patterns play once and then hold their colour; Ota repeats until the state changes.
// Blink counts differ between ok and fail so they can be told apart without the colour.
// Each state's number is also written to PIN_PHASE (4 bits) for the PPK2 logic port.
enum class Led : uint8_t { Off, Boot, Wifi, Lte, Gnss, Send, Ota, Live, Ok, OkCell, Queued, Fail, LowBatt };

namespace statusled {
void set(Led state);
Led get();
// Blocks until the current pattern has played through once (or `maxMs`), e.g. before sleep.
void finish(uint32_t maxMs);
// Before deep sleep, after set(Led::Off): keep the PPK2 phase pins at 0 instead of floating.
void holdPhasePins();
}  // namespace statusled

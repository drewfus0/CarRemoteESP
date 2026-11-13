#pragma once
#include <Arduino.h>

// Log to serial and to a ring buffer in RTC memory that survives deep sleep, software resets,
// watchdog resets, panics and brownouts (cleared only by power loss), so it can be uploaded
// remotely when the board runs without USB (A8).
//
// Each line is prefixed "w<wake> +<s>s [hh:mm:ssZ] ".

void logBegin(uint32_t wake, bool powerOn);
void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void logDebugf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Debug-level lines (kept in RTC memory: reverts to info on power loss).
void logSetDebug(bool on);
bool logDebug();

// The buffer as text, oldest first (starts at a line boundary).
String logText();
size_t logBytes();

#define LOG(...) logf(__VA_ARGS__)
#define LOGD(...) logDebugf(__VA_ARGS__)

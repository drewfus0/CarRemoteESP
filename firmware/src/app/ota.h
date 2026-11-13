#pragma once
#include <Arduino.h>

#include "firebase.h"

// Over-the-air updates from the Realtime Database (A9).
//
// Published by tools/ota_publish.py:
//   /ota/<car>/manifest   {version, size, sha256, chunkSize, chunks, notes, publishedAt}
//   /ota/<car>/chunks/<n> base64 of chunkSize bytes
//
// The image is written straight into the inactive app slot, chunk by chunk, so a download can
// resume after deep sleep or power loss. After a full SHA-256 check the slot is made bootable.
// The new firmware boots "pending verify": it must make one successful report and confirm()
// before any reboot (deep sleep included), otherwise the bootloader rolls back.
namespace ota {

// At boot. Returns an alert type to raise ("ota_rolled_back") or nullptr.
const char* begin();

// Running a new image that hasn't been confirmed yet.
bool pendingVerify();
// Mark the running image good (after a successful report). Safe to call any time.
void confirm();
// Give up on the running image and reboot into the previous one.
[[noreturn]] void rollback(const char* why);

// From the "ota" command. Returns the ack text.
String request(const String& version, bool allowCell);
bool wanted();
bool allowCell();

// Download/install step. Runs until done, failed or `budgetMs` used. On success it reboots.
// Returns false on failure (state() says why).
bool run(FirebaseClient& fb, uint32_t budgetMs);

String state();     // "idle", "downloading 12/27", "failed: sha mismatch", ...
String slot();      // running partition label
bool rebootNeeded();  // an update was installed: report, then ESP.restart()
bool statusDirty();  // state changed since last report
void clearDirty();
}  // namespace ota

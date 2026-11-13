#pragma once
#include <Arduino.h>
#include <TlsClient.h>

#include "firebase.h"

// Firebase REST streaming (Server-Sent Events) on its own TLS session, so commands arrive within
// seconds while the device is awake and powered (driving mode). Firebase sends a keep-alive event
// every ~30 s, which also stops the mobile network from closing the idle connection.
class CommandStream {
 public:
  CommandStream(TlsClient& tls, FirebaseClient& fb) : tls_(tls), fb_(fb) {}

  // Call often. Keeps the stream open and parses incoming events. Returns true when the watched
  // value changed: `json` then holds the new value, or is empty if it must be fetched with a GET.
  bool service(const String& path, String& json);

  // Open and heard from within the last 90 s.
  bool healthy() const;

  void close();

 private:
  bool open(const String& path);
  bool parseEvents(String& json, bool& changed);
  void decodeBody();

  TlsClient& tls_;
  FirebaseClient& fb_;
  String host_;  // set if Firebase redirected us to another server
  bool open_ = false;
  bool chunked_ = false;
  long chunkLeft_ = 0;
  String text_;  // decoded event-stream text not yet parsed
  uint32_t lastActivityMs_ = 0;
  uint32_t nextAttemptMs_ = 0;
  uint32_t failures_ = 0;
};
